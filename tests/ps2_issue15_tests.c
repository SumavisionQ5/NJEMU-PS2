#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>

#include "common/input_state.h"
#include "ps2/ps2_input_sample_cache.h"
#include "ps2/ps2_pad_presence.h"
#include "ps2/ps2_pad_packet.h"
#include "ps2/ps2_video_filter_policy.h"
#include "ps2/ps2_native_240p_policy.h"
#include "ps2/ps2_input_event_queue.h"

static void test_single_transport_gap(void)
{
    ps2_input_sample_cache_t cache = {0};
    input_state_t sample = {0};
    input_state_t out = {0};

    sample.buttons = PLATFORM_PAD_B1 | PLATFORM_PAD_RIGHT;
    sample.lx = INPUT_ANALOG_NEUTRAL;
    sample.ly = INPUT_ANALOG_NEUTRAL;
    assert(!ps2_input_sample_cache_update(&cache, true, false, NULL, &out));
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &out));
    assert(out.buttons == sample.buttons);
    assert(ps2_input_sample_cache_update(&cache, true, false, NULL, &out));
    assert(out.buttons == sample.buttons);
    assert(!ps2_input_sample_cache_update(&cache, true, false, NULL, &out));
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &out));
    sample.buttons = 0;
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &out));
    assert(out.buttons == 0);
}

static void test_disconnect_does_not_stick_buttons(void)
{
    ps2_input_sample_cache_t cache = {0};
    input_state_t sample = {0};
    input_state_t out = {0};

    sample.buttons = PLATFORM_PAD_B1;
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &out));
    assert(!ps2_input_sample_cache_update(&cache, false, false, NULL, &out));
    assert(!ps2_input_sample_cache_update(&cache, true, false, NULL, &out));
}

static void test_invalid_pad_packet_is_not_all_buttons(void)
{
    ps2_input_sample_cache_t cache = {0};
    input_state_t sample = {0}, output = {0};
    const size_t button_end = 4;

    assert(!ps2_pad_packet_valid(3, button_end, 0x73, 0xffef));
    assert(!ps2_pad_packet_valid(4, button_end, 0, 0xffef));
    assert(!ps2_pad_packet_valid(4, button_end, 0x73, 0));
    assert(ps2_pad_packet_valid(4, button_end, 0x41, 0xffff));
    assert(ps2_pad_packet_valid(4, button_end, 0x73, 0xffef));

    sample.buttons = PLATFORM_PAD_B3 | PLATFORM_PAD_RIGHT;
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &output));
    assert(ps2_input_sample_cache_update(&cache, true,
        ps2_pad_packet_valid(4, button_end, 0, 0),
        NULL, &output));
    assert(output.buttons == sample.buttons);
    assert(!ps2_input_sample_cache_update(&cache, true,
        ps2_pad_packet_valid(4, button_end, 0, 0),
        NULL, &output));
    sample.buttons = 0;
    assert(ps2_input_sample_cache_update(&cache, true, true, &sample, &output));
    assert(output.buttons == 0);
}

static void test_pad_command_does_not_change_controller_order(void)
{
    uint8_t port0_ready = 0;
    uint8_t port1_ready = 0;
    uint8_t just_opened = 0;

    /* A controller still configuring cannot displace an established pad. */
    assert(!ps2_pad_presence_update(&just_opened, true, false, true, false));
    assert(ps2_pad_presence_update(&port0_ready, true, true, false, false));
    assert(ps2_pad_presence_update(&port1_ready, true, true, false, false));

    /* The first controller must remain logical P1 while PADMAN is busy. */
    assert(ps2_pad_presence_update(&port0_ready, true, false, true, false));
    assert(ps2_pad_presence_update(&port1_ready, true, true, false, false));
    assert(ps2_pad_presence_update(&port0_ready, true, true, false, false));

    /* A real removal immediately drops it from the active list. */
    assert(!ps2_pad_presence_update(&port0_ready, true, false, false, true));
    assert(!ps2_pad_presence_update(&port0_ready, true, false, true, false));
    assert(ps2_pad_presence_update(&port1_ready, true, true, false, false));
    assert(!ps2_pad_presence_update(&port1_ready, false, false, false, false));

    /* A discovery/reconnect phase is not a harmless command transition. */
    assert(ps2_pad_presence_update(&port0_ready, true, true, false, false));
    assert(!ps2_pad_presence_update(&port0_ready, true, false, false, true));
    assert(!ps2_pad_presence_update(&port0_ready, true, false, true, false));
}

static void test_240p_filter_policy(void)
{
    /* A 384x224 image stretched for 240p non-square output stays sharp. */
    assert(ps2_presentation_uses_nearest_filter(1, 384, 224, 656, 224));
    assert(ps2_presentation_uses_nearest_filter(1, 384, 224, 384, 224));
    assert(ps2_presentation_uses_nearest_filter(0, 384, 224, 768, 448));
    assert(!ps2_presentation_uses_nearest_filter(0, 384, 224, 656, 224));
    assert(!ps2_presentation_uses_nearest_filter(0, 0, 224, 656, 224));
    assert(!ps2_presentation_uses_nearest_filter(1, 384, 0, 656, 224));
}

static void test_native_cps_progressive_output(void)
{
    assert(PS2_CPS_NATIVE_WIDTH == 384);
    assert(PS2_CPS_NATIVE_HEIGHT == 224);
    assert(ps2_use_native_cps_240p(1, 1, 1));
    assert(!ps2_use_native_cps_240p(1, 1, 0));
    assert(!ps2_use_native_cps_240p(1, 0, 1));
    assert(!ps2_use_native_cps_240p(0, 1, 1));
}

static void test_event_queue_single_between_frame_tap(void)
{
    ps2_input_event_queue_t q = {0};

    /* A complete press/release between two emulated frames still yields one
     * punch, then the real released level. */
    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B3);
    ps2_input_event_queue_record(&q, 0);
    assert(ps2_input_event_queue_consume(&q, 0) == PLATFORM_PAD_B3);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
    assert(ps2_input_event_queue_pending(&q) == 0);

    /* Repeated identical sampler readings are not extra presses. */
    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, 0);
    assert(ps2_input_event_queue_consume(&q, 0) == PLATFORM_PAD_B1);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
}

static void test_event_queue_replays_taps_in_order(void)
{
    ps2_input_event_queue_t q = {0};
    ps2_input_event_queue_t other = {0};

    /* Two full taps inside one frame interval. The old OR latch merged these
     * into one held B3; the queue must deliver two distinct down-edges with a
     * release frame between them. Both presses and releases occupy a slot, so
     * four transitions are pending. */
    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B3);
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B3);
    ps2_input_event_queue_record(&q, 0);
    assert(ps2_input_event_queue_pending(&q) == 4);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B3) ==
        PLATFORM_PAD_B3);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B3) == 0);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B3) ==
        PLATFORM_PAD_B3);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);

    /* Each controller owns an independent queue. */
    ps2_input_event_queue_arm(&other, 0);
    ps2_input_event_queue_record(&other, PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&other, 0);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
    assert(ps2_input_event_queue_consume(&other, 0) == PLATFORM_PAD_B1);
}

static void test_event_queue_keeps_held_directions(void)
{
    ps2_input_event_queue_t q = {0};

    /* Walking right while mashing a punch: the injected release frame must
     * drop the punch but keep the direction held. */
    ps2_input_event_queue_arm(&q, PLATFORM_PAD_RIGHT);
    ps2_input_event_queue_record(&q,
        PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_RIGHT);
    ps2_input_event_queue_record(&q,
        PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_RIGHT);
    assert(ps2_input_event_queue_consume(&q,
        PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1) ==
        (PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1));
    assert(ps2_input_event_queue_consume(&q,
        PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1) == PLATFORM_PAD_RIGHT);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) ==
        (PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1));
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) ==
        PLATFORM_PAD_RIGHT);
}

static void test_event_queue_never_builds_menu_chords(void)
{
    ps2_input_event_queue_t q = {0};

    /* Start/Select are outside the edge mask, so two separate taps cannot be
     * replayed together as a menu shortcut. */
    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_START);
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_SELECT);
    ps2_input_event_queue_record(&q, 0);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);

    /* Two different attack buttons are delivered on separate frames and
     * never OR'd into a simultaneous chord. */
    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B2);
    ps2_input_event_queue_record(&q, 0);
    assert(ps2_input_event_queue_consume(&q, 0) == PLATFORM_PAD_B1);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
    assert(ps2_input_event_queue_consume(&q, 0) == PLATFORM_PAD_B2);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
}

static void test_event_queue_reset_and_arm(void)
{
    ps2_input_event_queue_t q = {0};

    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B3);
    ps2_input_event_queue_reset(&q);
    assert(ps2_input_event_queue_consume(&q, 0) == 0);
    assert(ps2_input_event_queue_pending(&q) == 0);

    /* Arming starts from the current physical level: a button already held
     * when gameplay begins is level-triggered, not a second tap. */
    ps2_input_event_queue_arm(&q, PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B1);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B1) ==
        PLATFORM_PAD_B1);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B1) ==
        PLATFORM_PAD_B1);
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_B1);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B1) == 0);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_B1) ==
        PLATFORM_PAD_B1);
}

/* Regression: Cadillacs and Dinosaurs (and every CPS1 dash) needs a double tap
 * of the same direction. The frame loop usually drains the first press before
 * the player has released, so the release is recorded while the queue is
 * already empty. Queuing only down-edges lost exactly that release, and the
 * game saw two consecutive held frames instead of press/release/press. */
static void test_event_queue_replays_release_after_press_consumed(void)
{
    ps2_input_event_queue_t q = {0};

    ps2_input_event_queue_arm(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_RIGHT);
    /* Frame 1: the press reaches the game. */
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) ==
        PLATFORM_PAD_RIGHT);

    /* Release and second press both arrive after that frame. */
    ps2_input_event_queue_record(&q, 0);
    ps2_input_event_queue_record(&q, PLATFORM_PAD_RIGHT);

    /* Frame 2 must show the release; frame 3 the second press. Without the
     * release frame the dash never triggers. */
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) == 0);
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) ==
        PLATFORM_PAD_RIGHT);

    /* Holding the direction afterwards is level-triggered, not a new tap. */
    assert(ps2_input_event_queue_consume(&q, PLATFORM_PAD_RIGHT) ==
        PLATFORM_PAD_RIGHT);
}

static void test_event_queue_overflow_keeps_latest(void)
{
    ps2_input_event_queue_t q = {0};
    int i;
    uint32_t frames = 0;

    ps2_input_event_queue_arm(&q, 0);
    for (i = 0; i < 40; i++) {
        ps2_input_event_queue_record(&q, PLATFORM_PAD_B3);
        ps2_input_event_queue_record(&q, 0);
    }
    assert(ps2_input_event_queue_dropped(&q) > 0);
    assert(ps2_input_event_queue_pending(&q) <=
        PS2_INPUT_EVENT_QUEUE_CAPACITY);

    /* Draining an overflowed queue stays bounded and only ever returns the
     * levels that were actually observed. */
    while (ps2_input_event_queue_pending(&q) != 0) {
        uint32_t level = ps2_input_event_queue_consume(&q, 0);
        assert(level == 0 || level == PLATFORM_PAD_B3);
        frames++;
        assert(frames <= 2u * PS2_INPUT_EVENT_QUEUE_CAPACITY);
    }
    assert(frames != 0);
}

/* End-to-end timing simulation of the dash double tap: a 250 Hz sampler
 * feeding a 60 Hz frame loop, with a timeline a human actually produces
 * (hold 60 ms, release 40 ms, hold again). The frame-visible stream must
 * contain a release between the two presses, otherwise the game never
 * starts running. */
static void test_event_queue_dash_timeline(void)
{
    ps2_input_event_queue_t q = {0};
    const uint32_t frame_us = 16667u;
    const uint32_t sample_us = 4000u;
    uint32_t seen[128];
    int seen_count = 0;
    uint32_t t;
    uint32_t next_frame = frame_us;
    int i;
    int first_right = -1;
    int release_after_first = -1;
    int second_right = -1;

    ps2_input_event_queue_arm(&q, 0);

    for (t = 0; t < 200000u; t += sample_us) {
        uint32_t level = 0;

        if (t < 60000u || (t >= 100000u && t < 160000u))
            level = PLATFORM_PAD_RIGHT;
        ps2_input_event_queue_record(&q, level);

        while (next_frame < t + sample_us) {
            if (seen_count < (int)(sizeof(seen) / sizeof(seen[0])))
                seen[seen_count++] =
                    ps2_input_event_queue_consume(&q, level);
            next_frame += frame_us;
        }
    }

    for (i = 0; i < seen_count; i++) {
        if (first_right < 0) {
            if (seen[i] == PLATFORM_PAD_RIGHT)
                first_right = i;
            continue;
        }
        if (release_after_first < 0) {
            if (seen[i] == 0)
                release_after_first = i;
            continue;
        }
        if (seen[i] == PLATFORM_PAD_RIGHT) {
            second_right = i;
            break;
        }
    }

    assert(first_right >= 0);
    assert(release_after_first > first_right);
    assert(second_right > release_after_first);
}

int main(void)
{
    test_single_transport_gap();
    test_disconnect_does_not_stick_buttons();
    test_invalid_pad_packet_is_not_all_buttons();
    test_pad_command_does_not_change_controller_order();
    test_240p_filter_policy();
    test_native_cps_progressive_output();
    test_event_queue_single_between_frame_tap();
    test_event_queue_replays_taps_in_order();
    test_event_queue_keeps_held_directions();
    test_event_queue_never_builds_menu_chords();
    test_event_queue_reset_and_arm();
    test_event_queue_replays_release_after_press_consumed();
    test_event_queue_dash_timeline();
    test_event_queue_overflow_keeps_latest();
    return 0;
}
