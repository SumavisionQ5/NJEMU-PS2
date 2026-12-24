#ifndef NJEMU_PS2_INPUT_IRX_H
#define NJEMU_PS2_INPUT_IRX_H

/* Optional external-IRX loader for the PS2 joystick stack. DEFAULT OFF.
 *
 * IMPORTANT (verified against PS2SDK sources and libps2_drivers.a):
 * PS2SDK's "padman" IS the open-source freepad implementation -- its source
 * file is iop/input/padman/src/freepad.c, IRX_ID("padman", 3, 6). The bundled
 * padman_irx/sio2man_irx/mtapman_irx arrays inside libps2_drivers.a already
 * contain freepad / freesio2 / freemtap code (they carry "freepad:",
 * "FREEMTAP", "FREESD" strings and VB_START / TransferThread symbols). The
 * "freepad.irx" / "freesio2.irx" names used by other frontends are just FILE
 * names; the modules still register as "padman" / "sio2man" / "mtapman".
 *
 * So this is NOT a driver swap and it does NOT by itself fix dropped inputs.
 * Its only real purposes are:
 *   1. let a developer drop in a locally rebuilt/modified IRX without
 *      relinking libps2_drivers.a;
 *   2. pass freepad's "thpri=<hi>,<lo>" startup argument (see
 *      PS2_FREEPAD_THREAD_PRIORITY) to raise the IOP TransferThread /
 *      UpdatePadThread priorities. Defaults are hi=20 / lo=46. Whether that
 *      improves short-tap capture is UNVERIFIED and needs a real-hardware or
 *      PCSX2 measurement.
 *
 * When PS2_FREEPAD_INPUT_STACK is defined the EE loads the three modules
 * itself (SIO2 -> PAD -> MTAP dependency order) with SifExecModuleFile()
 * instead of letting init_joystick_driver() load its embedded arrays. The
 * EE-side libpad/libmtap API stays identical: padInit(0), padPortOpen(),
 * padRead() etc. still bind to the compatible RPC server names.
 *
 * The main input fix lives in ps2_input.c + ps2_input_event_queue.h: an
 * independent sampler thread publishes snapshots and an ordered FIFO of
 * press edges replaces the old OR latch and stale-sample replay. Calling
 * padRead() faster than the IOP refreshes its ~60 Hz VBlank snapshot cannot
 * recover a tap that never reached the IOP; the FIFO only preserves taps the
 * sampler actually observed.
 *
 * The IRX binaries are deliberately NOT committed to this repository.
 * CMake's PS2_FREEPAD_IRX_DIR points at the build-host copies to stage beside
 * the ELF, while PS2_FREEPAD_IRX_PREFIX is the runtime device prefix the EE
 * passes to SifExecModuleFile() (for example "mc0:/NJEMU/"). An empty prefix
 * makes the IOP resolve the file names against its current directory; if that
 * fails the loader retries with the runtime launchDir recorded by emumain.c,
 * so the experiment also works under loaders that require a device-qualified
 * path (e.g. PCSX2's "host:/"). */

typedef enum ps2_freepad_stack_status {
    /* All three modules loaded and libpad/libmtap initialized. */
    PS2_FREEPAD_STACK_OK = 0,
    /* No module was loaded (IRX files absent). Safe to fall back to the
     * bundled ps2_drivers joystick stack. */
    PS2_FREEPAD_STACK_MISSING = 1,
    /* At least one module was loaded but the stack is incomplete. Never mix
     * a partial free* stack with libps2_drivers: both register "padman". */
    PS2_FREEPAD_STACK_BROKEN = 2
} ps2_freepad_stack_status_t;

ps2_freepad_stack_status_t ps2_freepad_stack_init(void);
void ps2_freepad_stack_deinit(void);

#endif /* NJEMU_PS2_INPUT_IRX_H */
