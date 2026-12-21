// SPDX-License-Identifier: GPL-2.0-or-later
// PS4_PAD_LOG: the line maker (ps4_pad_log.h), the event clock (ps4_event_clock.h) and the lines scePadReadState writes for a
// scripted press and release (PS4_PAD_SCRIPT on the frames clock), one per change only.

#include "ps4_event_clock.h"
#include "ps4_pad.h"
#include "ps4_pad_log.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

volatile uint64_t g_ps4_videoout_flip_count;
int ps4_host_setting_vibration(void) { return 1; }
volatile int g_ps4_screenshot_request;
volatile int g_ps4_gnm_dump_request;
volatile int g_ps4_gnm_gpu_capture_request;
void ps4_metal_screen_request_close(void) { abort(); }
void ps4_metal_screen_request_terminate(void) { abort(); }

static uint32_t ReadAtFlip(int32_t handle, uint64_t flip) {
    __atomic_store_n(&g_ps4_videoout_flip_count, flip, __ATOMIC_RELAXED);
    OrbisPadData data;
    assert(scePadReadState(handle, &data) == 0);
    return data.buttons;
}

int main(int argc, char** argv) {
    assert(argc == 2);
    // the line maker
    char b[200];
    assert(!ps4_pad_log_enabled(NULL) && !ps4_pad_log_enabled("0") && !ps4_pad_log_enabled("yes") && ps4_pad_log_enabled("1"));
    assert(ps4_pad_log_line(b, sizeof(b), 1.5, 0x4000, 0x4000, 10) == 0 && b[0] == 0);
    assert(ps4_pad_log_line(b, sizeof(b), 12.3456, 0x0010, 0x4010, -1) > 0);
    assert(!strcmp(b, "[pad] at 12.346 s: buttons 0x04010 pressed 0x04000 released 0x00000"));
    assert(ps4_pad_log_line(b, sizeof(b), 2.0, 0x4000, 0x0020, 1500) > 0);
    assert(!strcmp(b, "[pad] at 2.000 s: buttons 0x00020 pressed 0x00020 released 0x04000 (script clock 1500 ms)"));
    assert(ps4_pad_log_line(b, 8, 2.0, 0, 1, 5) > 0 && strlen(b) == 7); // cut, never past the buffer
    assert(ps4_pad_log_line(b, 0, 2.0, 0, 1, 5) == 0);
    // the event clock: from the process start, the same zero every call, monotonic
    const double c0 = ps4_event_clock_s();
    assert(ps4_event_clock_start_ns() > 0);
    assert(c0 > 0.0 && c0 < 600.0);
    usleep(20000);
    const double c1 = ps4_event_clock_s();
    assert(c1 - c0 >= 0.019 && c1 - c0 < 1.0);
    assert(ps4_event_clock_at_s(0) == 0.0);

    // scePadReadState with PS4_PAD_LOG=1: Cross from 1000 ms for 500 ms on the frames clock (30 flips a second)
    assert(freopen(argv[1], "w", stderr));
    assert(setenv("PS4_PAD_LOG", "1", 1) == 0);
    assert(setenv("PS4_BACKGROUND_WINDOW", "1", 1) == 0);
    assert(setenv("PS4_PAD_CLOCK", "frames", 1) == 0);
    assert(setenv("PS4_PAD_SCRIPT", "1000:4000:500", 1) == 0);
    const int32_t handle = scePadOpen(1, 0, 0, NULL);
    assert(handle > 0);
    assert(ReadAtFlip(handle, 0) == 0);
    assert(ReadAtFlip(handle, 30) == ORBIS_PAD_BUTTON_CROSS);
    assert(ReadAtFlip(handle, 31) == ORBIS_PAD_BUTTON_CROSS);
    assert(ReadAtFlip(handle, 45) == 0);
    assert(ReadAtFlip(handle, 46) == 0);
    assert(scePadClose(handle) == 0);
    fflush(stderr);

    FILE* f = fopen(argv[1], "r");
    assert(f);
    char line[512];
    int n = 0, press = 0, release = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "[pad] at ", 9) != 0) continue;
        n++;
        double at = -1;
        assert(sscanf(line, "[pad] at %lf s:", &at) == 1 && at >= c1 - 0.001); // the line prints 3 decimals: rounding may fall just under c1
        if (strstr(line, "buttons 0x04000 pressed 0x04000 released 0x00000 (script clock 1000 ms)")) press++;
        if (strstr(line, "buttons 0x00000 pressed 0x00000 released 0x04000 (script clock 1500 ms)")) release++;
    }
    fclose(f);
    if (n != 2 || press != 1 || release != 1) {
        fprintf(stdout, "pad log: %d lines, %d press, %d release\n", n, press, release);
        return 1;
    }
    return 0;
}
