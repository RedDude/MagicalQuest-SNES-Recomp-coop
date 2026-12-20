/* Co-op mod, free passes: host-added CPU passes whose cycles the beam does not see (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

static uint64_t s_fp_t0[FP_N], s_fp_sum[FP_N];
/* Taking the clocks back at the end was not enough: the interpreter walks
 * the beam after every opcode and the beam driver's frame deadline
 * ($interp_bridge_set_master_deadline) ends the field in the middle of a
 * long pass, so the split view's passes still made every other frame a lag
 * frame (game logic at 30 fps). A free pass now holds the beam and lifts the
 * deadline; at its end the clocks are taken back and the deadline is put at
 * the beam's next V=225 again, as the driver sets it. */

static int s_fp_free;                      /* a free pass is running (they don't nest) */
static void fp_begin_ex(int k, int free_pass)
{
    s_fp_t0[k] = g_cpu.master_cycles;
    if (free_pass && g_snes && !s_fp_free) {
        snes_sync_master_clock(g_snes, g_cpu.master_cycles);   /* pay what the beam is owed first */
        snes_beam_hold(1);
        interp_bridge_set_master_deadline(0);
        s_fp_free = k + 1;
    }
}
void fp_begin(int k) { fp_begin_ex(k, k != FP_P2); }
void fp_end(int k, int refund)
{
    uint64_t d = g_cpu.master_cycles > s_fp_t0[k] ? g_cpu.master_cycles - s_fp_t0[k] : 0;
    s_fp_sum[k] += d;
    if (refund && g_cpu.master_cycles >= d) g_cpu.master_cycles -= d;
    if (s_fp_free == k + 1) {
        s_fp_free = 0;
        snes_beam_hold(0);
        uint32_t to_vb = snes_master_clocks_until_line(g_snes, 225);
        interp_bridge_set_master_deadline(g_snes->beamMasterLast + (to_vb ? to_vb : 357368u));
    }
}
void MickeyCoopCycReport(void)
{
    static int on = -1;
    if (on < 0) { const char *v = getenv("MQ_COOP_CYC"); on = v && *v == '1'; }
    if (on) fprintf(stderr, "cyc f=%u build2=%llu spawn2=%llu p2=%llu (field %u)\n", snes_frame_counter,
                    (unsigned long long)s_fp_sum[0], (unsigned long long)s_fp_sum[1], (unsigned long long)s_fp_sum[2], 357368u);
    memset(s_fp_sum, 0, sizeof s_fp_sum);
}
