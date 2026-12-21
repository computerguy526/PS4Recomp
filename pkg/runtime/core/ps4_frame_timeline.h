// Frame timeline (late-frame attribution). Off unless PS4_FRAME_TIMELINE is set:
//   PS4_FRAME_TIMELINE=<file>   lines go to that file
//   PS4_FRAME_TIMELINE=1        <PS4_SCREENSHOT_DIR>/../timeline.txt (the run dir), else ./timeline.txt
//   PS4_FRAME_TIMELINE_SAMPLE_MS=<n>  per-thread CPU sample period (default 100, 0 = no thread samples)
// One text line per record, all times in ms on the host's monotonic clock (CLOCK_UPTIME_RAW, the
// clock of mach_absolute_time, CACurrentMediaTime and Metal's GPU/presented times):
//   F <seq> <t> <frame> <cp> <enc> <enc_cpu> <cp_wait> <gpu> <shaders> <shader_ms> <psos> <pso_ms>
//     <uploads> <upload_ms> <io> <vm> <mtlbuf> <texlock> <shader_fs> <tex_new> <tex_hash> <tex_copy>
//     <commits> <expand> <pending>                         renderer, at each flip (ps4_gnm_draw.mm)
//   P <seq> <render> <take> <due> <ready> <shown> <held>   presenter, when the frame was shown
//   T <t> <tid> <cpu_ms> <name>                            a thread's CPU time over the last sample
// tools/frame_timeline.py joins them and gives every shown interval > 33.3 ms a cause.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int ps4_tl_enabled(void);
double ps4_tl_now_ms(void);
void ps4_tl_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// In-run A/B (PS4_AB_FRAMES=<n>): the renderer calls ps4_ab_flip(seq) at each flip; switches that
// support it read ps4_ab_arm(): -1 = no A/B (use the setting), 0 = arm A (off), 1 = arm B (on),
// alternating every n flips. The timeline's F and P lines carry the arm of their flip.
void ps4_ab_flip(uint64_t seq);
int ps4_ab_arm(void);
// The same value as ps4_ab_arm(), for code that must not make a call (the guest PAUSE hook).
extern _Atomic int g_ps4_ab_arm;
int ps4_ab_arm_of(uint64_t seq);
// PS4_AB_WHAT names the one switch an in-run A/B alternates: even (the default), upscale, spin, drain, gpuclock, none.
// ps4_ab_what_match(setting, name): whether that setting selects name (pure, for the unit test);
// ps4_ab_what_is(name): the same for this process's PS4_AB_WHAT. Every switch that reads the arm must
// check its own name, so one A/B never toggles two switches.
int ps4_ab_what_match(const char *setting, const char *name);
int ps4_ab_what_is(const char *name);
// Path from the two settings (exposed for the unit test); buf gets "" when off.
void ps4_tl_resolve_path(const char *setting, const char *shot_dir, char *buf, unsigned long n);

#ifdef __cplusplus
}
#endif
