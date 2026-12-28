#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <libpad.h>
#include <libmtap.h>
#include <kernel.h>
#include <delaythread.h>
#include <ps2_joystick_driver.h>
#if defined(PS2_EXTERNAL_IRX_IMAGE)
#include <ps2_drivers_img.h>
#endif
#if defined(PS2_FREEPAD_INPUT_STACK)
#include "ps2/ps2_input_irx.h"
#endif
#include "common/input_driver.h"
#include "ps2/ps2_input_sample_cache.h"
#include "ps2/ps2_pad_presence.h"
#include "ps2/ps2_pad_packet.h"
#include "ps2/ps2_input_event_queue.h"

#define PS2_MAX_PORT      2 /* each ps2 has 2 ports */
#define PS2_MAX_SLOT      4 /* maximum - 4 slots in one multitap */
#define MAX_CONTROLLERS   (PS2_MAX_PORT * PS2_MAX_SLOT)
#define PS2_ANALOG_STICKS 2
#define PS2_ANALOG_AXIS   2
#define PS2_BUTTONS       16
#define PS2_TOTAL_AXIS    (PS2_ANALOG_STICKS * PS2_ANALOG_AXIS)
#define PS2_INPUT_SAMPLER_STACK_SIZE  0x2000

/* Build-configurable through -DPS2_INPUT_SAMPLER_INTERVAL_US=... . The default
 * is deliberately NOT an integer divisor of a 16.67 ms emulated frame: a
 * sampler locked to the frame cadence aliases short taps into the same phase
 * on every frame. Combined with the deterministic jitter below, the sampler
 * keeps drifting across the frame boundary instead of sitting in its blind
 * spot. Real VBlank alignment happens on the IOP side: PS2SDK's padman (the
 * freepad implementation used by BOTH the bundled and the external IRX stacks)
 * drives SIO2 from VB_START/VB_END event flags. An EE thread cannot do that
 * through libpad's snapshot API, so an EE-side sampler can only reduce EE/frame
 * aliasing -- it cannot raise the IOP's physical sampling rate. */
#ifndef PS2_INPUT_SAMPLER_INTERVAL_US
#define PS2_INPUT_SAMPLER_INTERVAL_US 4000
#endif
#define PS2_INPUT_SAMPLER_JITTER_US 250

struct JoyInfo
{
    uint8_t padBuf[256];
    ps2_input_sample_cache_t sample_cache;
    /* Ordered input transitions published by the sampler, consumed one per
     * emulated frame. Replaces the old OR latch. */
    ps2_input_event_queue_t events;
    /* Latest valid physical sample. Written only by the sampler, read only
     * under DIntr()/EIntr() by the frame loop. */
    input_state_t snapshot;
    volatile uint32_t generation;
    volatile int32_t pad_state;
    uint16_t btns;
    uint8_t analog_state[PS2_TOTAL_AXIS];
    uint8_t port;
    uint8_t slot;
    uint8_t analog_mode_configured;
    uint8_t was_ready;
    int8_t rumble_ready;
    int8_t opened;
} __attribute__((aligned(64)));

struct JoyInfo joyInfo[MAX_CONTROLLERS];

typedef struct ps2_input {
	uint8_t mtap_opened[PS2_MAX_PORT];
	int sampler_thread_id;
	void *sampler_stack;
	volatile uint8_t sampler_running;
	volatile uint8_t edge_capture_enabled;
	uint8_t freepad_active;
} ps2_input_t;

static bool configureJoyInfoAnalogMode(struct JoyInfo *info);

static uint32_t decodePadButtons(uint16_t pad_buttons)
{
	uint32_t buttons = 0;
	uint32_t pressed = 0xffffu ^ pad_buttons;
	buttons |= (pressed & PAD_UP) ? PLATFORM_PAD_UP : 0;
	buttons |= (pressed & PAD_DOWN) ? PLATFORM_PAD_DOWN : 0;
	buttons |= (pressed & PAD_LEFT) ? PLATFORM_PAD_LEFT : 0;
	buttons |= (pressed & PAD_RIGHT) ? PLATFORM_PAD_RIGHT : 0;
	buttons |= (pressed & PAD_CIRCLE) ? PLATFORM_PAD_B1 : 0;
	buttons |= (pressed & PAD_CROSS) ? PLATFORM_PAD_B2 : 0;
	buttons |= (pressed & PAD_SQUARE) ? PLATFORM_PAD_B3 : 0;
	buttons |= (pressed & PAD_TRIANGLE) ? PLATFORM_PAD_B4 : 0;
	buttons |= (pressed & PAD_L1) ? PLATFORM_PAD_L : 0;
	buttons |= (pressed & PAD_R1) ? PLATFORM_PAD_R : 0;
	buttons |= (pressed & PAD_START) ? PLATFORM_PAD_START : 0;
	buttons |= (pressed & PAD_SELECT) ? PLATFORM_PAD_SELECT : 0;
	return buttons;
}

static void decodePadState(const struct padButtonStatus *pad, input_state_t *out)
{
	input_state_reset(out);
	out->buttons = decodePadButtons(pad->btns);
	if (pad->ljoy_h || pad->ljoy_v || pad->rjoy_h || pad->rjoy_v) {
		out->lx = pad->ljoy_h;
		out->ly = pad->ljoy_v;
		out->axis_flags = INPUT_AXIS_LX | INPUT_AXIS_LY;
	}
}

/* Last-resort path when the sampler thread could not be created. It is the
 * old frame-coupled behaviour: less accurate, but still usable instead of a
 * completely dead controller. */
static bool ps2_sample_sync(struct JoyInfo *info, input_state_t *state)
{
	struct padButtonStatus pad = {0};
	int length;

	length = padRead(info->port, info->slot, &pad);
	if (!ps2_pad_packet_valid(length,
		offsetof(struct padButtonStatus, btns) + sizeof(pad.btns),
		pad.mode, pad.btns))
		return false;

	decodePadState(&pad, state);
	return true;
}

static void ps2_input_sampler_wait(uint32_t tick)
{
	/* Deterministic phase drift prevents the independent sampler clock from
	 * locking to the emulated frame loop. */
	DelayThread((int)(PS2_INPUT_SAMPLER_INTERVAL_US +
		(tick % 3u) * PS2_INPUT_SAMPLER_JITTER_US));
}

/* This thread is the ONLY caller of padGetState()/padRead()/padInfoMode() in
 * steady state. Every RPC is issued outside the interrupt-disabled section and
 * its result is published as an atomic snapshot. The emulated frame loop never
 * talks to PADMAN, so a slow frame can no longer stretch or phase-shift the
 * physical sampling clock. */
static void ps2_input_sampler(void *arg)
{
	ps2_input_t *ps2 = (ps2_input_t *)arg;
	uint32_t tick = 0;

	while (ps2->sampler_running) {
		int index;

		ps2_input_sampler_wait(tick++);
		if (!ps2->sampler_running)
			break;

		for (index = 0; index < MAX_CONTROLLERS; index++) {
			struct JoyInfo *info = &joyInfo[index];
			struct padButtonStatus pad = {0};
			input_state_t fresh;
			int state;
			int length;
			bool ready;
			bool disconnected;
			bool valid;

			if (!info->opened)
				continue;

			state = padGetState(info->port, info->slot);
			ready = (state == PAD_STATE_STABLE ||
				state == PAD_STATE_FINDCTP1);
			disconnected = (state == PAD_STATE_DISCONN ||
				state == PAD_STATE_ERROR ||
				state == PAD_STATE_FINDPAD);

			/* Publish presence exactly once per physical sample. The frame
			 * loop reads this cached state instead of issuing more RPCs. */
			DIntr();
			info->pad_state = state;
			ps2_pad_presence_update(&info->was_ready, 1, ready,
				state == PAD_STATE_EXECCMD, disconnected);
			if (disconnected) {
				info->analog_mode_configured = 0;
				info->sample_cache.valid = 0;
				info->sample_cache.missed = 0;
				ps2_input_event_queue_reset(&info->events);
				input_state_reset(&info->snapshot);
				info->generation++;
			}
			EIntr();

			if (!ready || disconnected)
				continue;

			/* Configuration RPCs happen here, at the sampler clock, and only
			 * until the pad reports DualShock mode. They must never be
			 * issued from the latency-sensitive game frame. */
			if (!info->analog_mode_configured)
				configureJoyInfoAnalogMode(info);

			length = padRead(info->port, info->slot, &pad);
			valid = ps2_pad_packet_valid(length,
				offsetof(struct padButtonStatus, btns) + sizeof(pad.btns),
				pad.mode, pad.btns);
			if (valid)
				decodePadState(&pad, &fresh);

			DIntr();
			{
				input_state_t unused = {0};

				if (valid) {
					/* Keep the existing transport-gap bookkeeping, but never
					 * replay a cached level: replaying a stale press overwrites
					 * the real release and is one of the original drop causes. */
					(void)ps2_input_sample_cache_update(
						&info->sample_cache, true, true, &fresh, &unused);
					info->snapshot = fresh;
					info->generation++;
					if (ps2->edge_capture_enabled && info->was_ready)
						ps2_input_event_queue_record(&info->events,
							fresh.buttons);
				} else {
					/* An invalid packet leaves the last good snapshot in
					 * place. The scratch output is intentionally discarded. */
					(void)ps2_input_sample_cache_update(
						&info->sample_cache, true, false, NULL, &unused);
				}
			}
			EIntr();
		}
	}
	ExitThread();
}

static void ps2_stop_input_sampler(ps2_input_t *ps2)
{
	ps2->sampler_running = 0;
	if (ps2->sampler_thread_id >= 0) {
		TerminateThread(ps2->sampler_thread_id);
		DeleteThread(ps2->sampler_thread_id);
		ps2->sampler_thread_id = -1;
	}
	free(ps2->sampler_stack);
	ps2->sampler_stack = NULL;
}

static bool ps2_start_input_sampler(ps2_input_t *ps2)
{
	ee_thread_t thread = {0};
	extern void *_gp;

	ps2->sampler_stack = malloc(PS2_INPUT_SAMPLER_STACK_SIZE);
	if (!ps2->sampler_stack)
		return false;
	thread.func = ps2_input_sampler;
	thread.stack = ps2->sampler_stack;
	thread.stack_size = PS2_INPUT_SAMPLER_STACK_SIZE;
	thread.gp_reg = &_gp;
	/* One priority above emulation: physical sampling must not wait for a
	 * long emulated frame or for the audio producer. */
	thread.initial_priority = NJEMU_MAIN_THREAD_PRIORITY - 1;
	ps2->sampler_thread_id = CreateThread(&thread);
	if (ps2->sampler_thread_id < 0)
		goto failed;
	ps2->sampler_running = 1;
	if (StartThread(ps2->sampler_thread_id, ps2) >= 0)
		return true;
failed:
	ps2_stop_input_sampler(ps2);
	return false;
}

static void ps2_set_edge_capture(void *data, bool enabled)
{
	ps2_input_t *ps2 = (ps2_input_t *)data;
	int index;

	if (!ps2)
		return;
	/* Edges captured in menu screens must never replay as game controls.
	 * Arming (rather than a plain reset) makes a button held on entry a
	 * level, not a synthesized new tap. */
	DIntr();
	ps2->edge_capture_enabled = enabled ? 1 : 0;
	for (index = 0; index < MAX_CONTROLLERS; index++) {
		if (enabled)
			ps2_input_event_queue_arm(&joyInfo[index].events,
				joyInfo[index].snapshot.buttons);
		else
			ps2_input_event_queue_reset(&joyInfo[index].events);
	}
	EIntr();
}

static struct JoyInfo *getJoyInfo(uint32_t port, uint32_t slot)
{
	return &joyInfo[port * PS2_MAX_SLOT + slot];
}

static void closeJoyInfo(struct JoyInfo *info)
{
	if (!info->opened)
		return;

	padPortClose(info->port, info->slot);
	info->sample_cache.valid = 0;
	info->sample_cache.missed = 0;
	DIntr();
	ps2_input_event_queue_reset(&info->events);
	input_state_reset(&info->snapshot);
	info->pad_state = PAD_STATE_DISCONN;
	info->was_ready = 0;
	info->generation++;
	EIntr();
	info->analog_mode_configured = 0;
	info->opened = 0;
}

static void refreshJoyInfo(ps2_input_t *ps2)
{
	uint32_t port;

	for (port = 0; port < PS2_MAX_PORT; port++) {
		uint32_t slot;

		/* mtapPortOpen() can fail when no multitap is present at startup. Retry
		 * it during the periodic refresh so a multitap connected later becomes
		 * discoverable without requiring an emulator restart. */
		if (!ps2->mtap_opened[port])
			ps2->mtap_opened[port] = (mtapPortOpen(port) == 1);

		uint32_t max_slots =
			(ps2->mtap_opened[port] && mtapGetConnection(port) == 1) ?
			PS2_MAX_SLOT : 1;

		for (slot = 0; slot < PS2_MAX_SLOT; slot++) {
			struct JoyInfo *info = getJoyInfo(port, slot);

			if (slot >= max_slots) {
				closeJoyInfo(info);
				continue;
			}

			if (!info->opened) {
				info->port = (uint8_t)port;
				info->slot = (uint8_t)slot;
				if (padPortOpen(port, slot, (void *)info->padBuf) > 0) {
					info->opened = 1;
					/* refresh() runs outside gameplay, so one discovery
					 * RPC here is fine; the sampler then owns all steady
					 * state/packet reads. */
					info->pad_state = padGetState(port, slot);
				}
			}
		}
	}
}

static int32_t joyInfoState(struct JoyInfo *info)
{
	if (!info->opened)
		return PAD_STATE_DISCONN;
	return info->pad_state;
}

static bool joyInfoReady(struct JoyInfo *info)
{
	int32_t state = joyInfoState(info);
	return state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1;
}

/* Read-only on the frame-loop side. was_ready is owned by the sampler, so a
 * slow frame must not mutate presence state any more. */
static bool joyInfoSelectable(struct JoyInfo *info)
{
	int32_t state = joyInfoState(info);
	bool ready = state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1;
	bool disconnected = state == PAD_STATE_DISCONN ||
		state == PAD_STATE_ERROR || state == PAD_STATE_FINDPAD;

	if (!info->opened || disconnected)
		return false;
	if (ready)
		return true;
	return state == PAD_STATE_EXECCMD && info->was_ready != 0;
}

static bool configureJoyInfoAnalogMode(struct JoyInfo *info)
{
	int modes;
	int mode;
	int32_t state;

	if (info->analog_mode_configured)
		return true;
	if (!joyInfoReady(info))
		return false;
	state = info->pad_state;

	/* A DualShock can power up in digital mode independently on every port
	 * (and multitap slot). Explicitly enable analog mode for each physical pad
	 * instead of relying on the controller's previous/default mode. */
	modes = padInfoMode(info->port, info->slot, PAD_MODETABLE, -1);
	for (mode = 0; mode < modes; mode++) {
		if (padInfoMode(info->port, info->slot, PAD_MODETABLE, mode) ==
			PAD_TYPE_DUALSHOCK) {
			if (padInfoMode(info->port, info->slot, PAD_MODECURID, 0) ==
				PAD_TYPE_DUALSHOCK) {
				info->analog_mode_configured = 1;
				return true;
			}

			/* A successful mode request is asynchronous. Skip this sample and
			 * wait for PADMAN to become stable again before reading axes. */
			if (padSetMainMode(info->port, info->slot,
				PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK) == 1)
				return false;

			/* Keep buttons usable if the request fails, but leave the mode
			 * unconfigured so a later sample can retry the analog transition. */
			return true;
		}
	}

	/* A newly connected pad can report FINDCTP1 before its mode table is
	 * populated. Retry after it becomes stable instead of caching it as a
	 * digital-only controller too early. */
	if (state == PAD_STATE_STABLE)
		info->analog_mode_configured = 1;
	return true;
}

static uint32_t activeJoyInfoCount(void)
{
	uint32_t count = 0;
	uint32_t slot;

	for (slot = 0; slot < PS2_MAX_SLOT; slot++) {
		uint32_t port;

		for (port = 0; port < PS2_MAX_PORT; port++) {
			struct JoyInfo *info = getJoyInfo(port, slot);
			if (joyInfoSelectable(info))
				count++;
		}
	}

	return count;
}

static struct JoyInfo *getActiveJoyInfo(uint32_t controller)
{
	uint32_t active_index = 0;
	uint32_t slot;

	/* Preserve the physical connector order used by the old backend:
	 * (0,0), (1,0), (0,1), (1,1), ... */
	for (slot = 0; slot < PS2_MAX_SLOT; slot++) {
		uint32_t port;

		for (port = 0; port < PS2_MAX_PORT; port++) {
			struct JoyInfo *info = getJoyInfo(port, slot);
			if (joyInfoSelectable(info)) {
				if (active_index == controller)
					return info;
				active_index++;
			}
		}
	}

	return NULL;
}

static uint32_t ps2_controllerCount(void *data)
{
	ps2_input_t *ps2 = (ps2_input_t *)data;

	if (!ps2)
		return 0;

	return activeJoyInfoCount();
}

static void ps2_refresh(void *data)
{
	ps2_input_t *ps2 = (ps2_input_t *)data;

	if (ps2) {
		refreshJoyInfo(ps2);
	}
}

static void *ps2_init(void)
{
	ps2_input_t *ps2 = (ps2_input_t*)calloc(1, sizeof(ps2_input_t));
	uint32_t port = 0;

	if (ps2 == NULL)
		return NULL;
	ps2->sampler_thread_id = -1;
	/* The ROM browser and loading screens use ordinary polling. The common
	 * frame loop arms capture only once gameplay is actually underway. */
	ps2->edge_capture_enabled = 0;

#if defined(PS2_FREEPAD_INPUT_STACK)
	switch (ps2_freepad_stack_init()) {
	case PS2_FREEPAD_STACK_OK:
		ps2->freepad_active = 1;
		break;
	case PS2_FREEPAD_STACK_MISSING:
		printf("[ps2-pad] free* IRXs unavailable; using ps2_drivers\n");
		if (init_joystick_driver(true) < 0) {
			free(ps2);
			return NULL;
		}
		break;
	default:
		printf("[ps2-pad] partial free* stack; refusing mixed stacks\n");
		free(ps2);
		return NULL;
	}
#else
	if (init_joystick_driver(true) < 0) {
#if defined(PS2_EXTERNAL_IRX_IMAGE)
		ps2_drivers_img_discard_staged();
		ps2_drivers_img_forget_source();
#endif
		free(ps2);
		return NULL;
	}
#endif

#if defined(PS2_EXTERNAL_IRX_IMAGE) && !defined(PS2_FREEPAD_INPUT_STACK)
	if (ps2_drivers_img_staged_modules() != 0u ||
		ps2_drivers_img_staged_bytes() != 0u) {
		printf("[ps2_drivers] startup left staged modules=%u bytes=%u\n",
			(unsigned int)ps2_drivers_img_staged_modules(),
			(unsigned int)ps2_drivers_img_staged_bytes());
		deinit_joystick_driver(true);
		ps2_drivers_img_discard_staged();
		ps2_drivers_img_forget_source();
		free(ps2);
		return NULL;
	}

	ps2_drivers_img_forget_source();
#endif

	memset(joyInfo, 0, sizeof(joyInfo));

	for (port = 0; port < PS2_MAX_PORT; port++)
		ps2->mtap_opened[port] = (mtapPortOpen(port) == 1);

	refreshJoyInfo(ps2);
	if (ps2_start_input_sampler(ps2))
		printf("[ps2-pad] sampler thread active, interval=%d us, priority=%d\n",
			PS2_INPUT_SAMPLER_INTERVAL_US, NJEMU_MAIN_THREAD_PRIORITY - 1);
	else
		printf("[ps2-pad] sampler thread unavailable; falling back to frame-coupled padRead()\n");

	return ps2;
}

static void ps2_free(void *data)
{
	ps2_input_t *ps2 = (ps2_input_t*)data;
	uint32_t i = 0;

	if (ps2 == NULL)
		return;
	ps2_stop_input_sampler(ps2);

	for (i = 0; i < MAX_CONTROLLERS; i++) {
		struct JoyInfo *info = &joyInfo[i];
		closeJoyInfo(info);
	}

	for (i = 0; i < PS2_MAX_PORT; i++) {
		if (ps2->mtap_opened[i])
			mtapPortClose(i);
	}

#if defined(PS2_FREEPAD_INPUT_STACK)
	if (ps2->freepad_active)
		ps2_freepad_stack_deinit();
	else
		deinit_joystick_driver(true);
#else
	deinit_joystick_driver(true);
#endif

	free(ps2);
}

static bool ps2_sample(void *data, uint32_t controller, input_state_t *state) {
	ps2_input_t *ps2 = (ps2_input_t*)data;
	struct JoyInfo *info;
	uint32_t queued;
	bool valid;

	if (ps2 == NULL || state == NULL)
		return false;

	/* No padGetState(), padInfoMode() or padRead() here: the frame loop only
	 * reads the sampler's published snapshot. Rendering/CPU load therefore
	 * cannot change when physical input is observed. */
	info = getActiveJoyInfo(controller);
	if (info == NULL)
		return false;

	if (ps2->sampler_thread_id < 0)
		return ps2_sample_sync(info, state);

	DIntr();
	*state = info->snapshot;
	valid = info->sample_cache.valid != 0 && info->generation != 0;
	if (valid)
		queued = ps2_input_event_queue_consume(&info->events,
			state->buttons);
	else {
		ps2_input_event_queue_reset(&info->events);
		queued = 0;
	}
	EIntr();

	/* The queue owns gameplay buttons only. Start/Select and other non-edge
	 * buttons always come straight from the physical snapshot. */
	state->buttons = queued | (state->buttons & ~PS2_INPUT_EDGE_MASK);
	return valid;
}

input_driver_t input_ps2 = {
	"ps2",
	ps2_init,
	ps2_free,
	ps2_refresh,
	ps2_controllerCount,
	ps2_sample,
	ps2_set_edge_capture,
	NULL,
};
