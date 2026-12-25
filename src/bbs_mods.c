/* Bishi Bashi Special: title hooks.
 *
 * 60 Hz: the European disc runs the console in PAL (50 Hz). Each of its three
 * programs calls libetc's SetVideoMode(1) once at start-up; the hook sits on
 * that function's first instruction and turns the argument into 0 (NTSC). The
 * expected instruction word guards each site, because the three programs share
 * one load address. BBS_PAL=1 keeps the original 50 Hz. */
#include <stdio.h>
#include <stdlib.h>
#include "mod_plugins.h"
#include "cpu_state.h"

extern int g_gpu_pal_band_to_ntsc;   /* gpu.c */

static void bbs_force_ntsc(struct CPUState *cpu, uint32_t address)
{
    static int pal = -1;
    if (pal < 0) {
        const char *e = getenv("BBS_PAL");
        pal = e && e[0] == '1';
    }
    fprintf(stderr, "[bbs] SetVideoMode(%u) at 0x%08X -> %s\n", cpu->gpr[4],
            address, pal ? "unchanged" : "NTSC 60 Hz");
    if (!pal) {
        cpu->gpr[4] = 0;
        g_gpu_pal_band_to_ntsc = 1;
    }
}

static void bbs_ntsc_activate(void) {}

PSX_MOD_CONSTRUCTOR(bbs_register_plugins)
{
    (void)psx_mod_register_activation_plugin("bbs.ntsc60", bbs_ntsc_activate);
    (void)psx_mod_register_instruction_plugin("bbs.ntsc60", 0x80019BCCu, 0x3C028003u, bbs_force_ntsc);
    (void)psx_mod_register_instruction_plugin("bbs.ntsc60", 0x80034758u, 0x3C028006u, bbs_force_ntsc);
    (void)psx_mod_register_instruction_plugin("bbs.ntsc60", 0x80035B44u, 0x3C028005u, bbs_force_ntsc);
}
