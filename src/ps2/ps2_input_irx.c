#include <stdio.h>
#include <string.h>

#include <libpad.h>
#include <libmtap.h>
#include <loadfile.h>

#include "common/runtime_paths.h"
#include "ps2/ps2_input_irx.h"

#ifndef PS2_FREEPAD_IRX_PREFIX
#define PS2_FREEPAD_IRX_PREFIX ""
#endif

#ifndef PS2_FREEPAD_THREAD_PRIORITY
#define PS2_FREEPAD_THREAD_PRIORITY ""
#endif

/* Order matters: SIO2MAN is the transport, PADMAN owns the ports, MTAPMAN
 * binds on top of PADMAN's RPC service. */
static const char *const ps2_freepad_modules[] = {
    "freesio2.irx",
    "freepad.irx",
    "freemtap.irx"
};

#define PS2_FREEPAD_PAD_INDEX 1u

/* LOADFILE takes a NUL-separated argv list whose arg_len includes the
 * terminating NUL. padman/freepad's _start() parses argv[1] as
 * "thpri=<hi>,<lo>" (defaults hi=20 / lo=46; lower number = higher IOP
 * thread priority). Leave the macro empty to keep the upstream defaults.
 * Whether raising these priorities helps short taps is UNVERIFIED. */
static const char ps2_freepad_priority_arg[] =
    "thpri=" PS2_FREEPAD_THREAD_PRIORITY;

#define PS2_FREEPAD_MODULE_COUNT \
    (sizeof(ps2_freepad_modules) / sizeof(ps2_freepad_modules[0]))

ps2_freepad_stack_status_t ps2_freepad_stack_init(void)
{
    size_t i;
    unsigned int loaded = 0;

    for (i = 0; i < PS2_FREEPAD_MODULE_COUNT; i++) {
        char path[256];
        const char *bases[2];
        size_t base_count = 0;
        size_t b;
        const char *args = NULL;
        unsigned int arg_len = 0;
        int mod_res = 0;
        int id = -1;
        int written;

        /* A bare filename only resolves when the IOP's current directory
         * happens to be the ELF directory. Most loaders (including PCSX2's
         * host filesystem) need a device-qualified path. emumain.c records
         * that directory in launchDir before input drivers are initialized,
         * so retry with it when the configured prefix fails. */
        bases[base_count++] = PS2_FREEPAD_IRX_PREFIX;
        if (launchDir[0] != '\0' &&
            strcmp(launchDir, PS2_FREEPAD_IRX_PREFIX) != 0)
            bases[base_count++] = launchDir;

        if (i == PS2_FREEPAD_PAD_INDEX &&
            PS2_FREEPAD_THREAD_PRIORITY[0] != '\0') {
            args = ps2_freepad_priority_arg;
            arg_len = (unsigned int)sizeof(ps2_freepad_priority_arg);
            printf("[ps2-pad] %s args=\"%s\"\n",
                ps2_freepad_modules[i], args);
        }

        /* SifExecModuleFile stages the IRX through IOP RAM, so memory-card
         * and other devices that SifLoadModule cannot read directly work. */
        for (b = 0; b < base_count; b++) {
            written = snprintf(path, sizeof(path), "%s%s",
                bases[b], ps2_freepad_modules[i]);
            if (written < 0 || written >= (int)sizeof(path)) {
                printf("[ps2-pad] IRX path too long (base=%s)\n", bases[b]);
                continue;
            }
            mod_res = 0;
            id = SifExecModuleFile(path, arg_len, args, &mod_res);
            if (id >= 0)
                break;
            printf("[ps2-pad] %s failed (%d)\n", path, id);
        }
        if (id < 0)
            return loaded == 0u ? PS2_FREEPAD_STACK_MISSING
                                : PS2_FREEPAD_STACK_BROKEN;
        loaded++;
        printf("[ps2-pad] %s loaded id=%d start=%d\n", path, id, mod_res);
    }

    /* libpad binds to the freshly loaded "padman" RPC server. padInit()
     * returns 1 on success; failing here means the modules are unusable. */
    if (padInit(0) != 1) {
        printf("[ps2-pad] padInit(0) failed\n");
        return PS2_FREEPAD_STACK_BROKEN;
    }
    /* The multitap is optional hardware. A failure here must not reject an
     * otherwise working two-port free* stack. */
    if (mtapInit() != 1)
        printf("[ps2-pad] mtapInit() unavailable; multitap disabled\n");

    printf("[ps2-pad] free* input stack active\n");
    return PS2_FREEPAD_STACK_OK;
}

void ps2_freepad_stack_deinit(void)
{
    padEnd();
}
