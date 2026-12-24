// Host test of the scene render-size tally (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_scene_size.h): which depth
// targets count as the scene, the largest offer of a frame wins, the window report, and offers from several threads.
#include "ps4_gnm_scene_size.h"

#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

using namespace ps4gnm_scene;

static int g_fail = 0, g_checks = 0;
#define CHECK(x)                                                   \
    do {                                                           \
        g_checks++;                                                \
        if (!(x)) {                                                \
            g_fail++;                                              \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);   \
        }                                                          \
    } while (0)

int main() {
    // shape: 16:9 within 2 %, at least 320 wide
    CHECK(SceneShaped(1920, 1080));
    CHECK(SceneShaped(1664, 936));
    CHECK(SceneShaped(1280, 720));
    CHECK(SceneShaped(832, 468));
    CHECK(SceneShaped(960, 544)); // 4-aligned 540p (0.7 % off)
    CHECK(!SceneShaped(2048, 2048)); // shadow map
    CHECK(!SceneShaped(1024, 512));
    CHECK(!SceneShaped(1920, 1200));
    CHECK(!SceneShaped(256, 144)); // too small
    CHECK(!SceneShaped(1920, 0));

    Tally t;
    char buf[512];
    // frame 1: shadow + full + half res -> 1920x1080
    t.Offer(2048, 2048);
    t.Offer(960, 540);
    t.Offer(1920, 1080);
    t.Offer(1280, 720);
    t.Present();
    // frames 2-4: 1280x720 (the floor)
    for (int i = 0; i < 3; ++i) {
        t.Offer(640, 360);
        t.Offer(1280, 720);
        t.Present();
    }
    // frame 5: no scene pass (menu)
    t.Offer(512, 512);
    t.Present();
    t.Report(buf, sizeof buf, 5);
    CHECK(strcmp(buf, "[gnm-scene] render size over the last 5 presents: 1280x720 x3, 1920x1080 x1, no scene pass x1") == 0);
    if (g_fail) fprintf(stderr, "got: %s\n", buf);

    // a new window starts empty
    t.Present();
    t.Report(buf, sizeof buf, 1);
    CHECK(strcmp(buf, "[gnm-scene] render size over the last 1 presents: no scene pass x1") == 0);

    // more distinct sizes than slots: the rest are counted together
    for (uint32_t i = 0; i < Tally::kSizes + 2; ++i) {
        t.Offer(1600 + 16 * i, 900 + 9 * i);
        t.Present();
    }
    t.Report(buf, sizeof buf, Tally::kSizes + 2);
    CHECK(strstr(buf, ", other sizes x2") != nullptr);
    CHECK(strstr(buf, "1600x900 x1") != nullptr);

    // concurrent offers: the largest survives
    for (int round = 0; round < 50; ++round) {
        std::vector<std::thread> th;
        for (int k = 0; k < 4; ++k)
            th.emplace_back([&t, k] {
                for (int i = 0; i < 200; ++i) t.Offer(k == 2 ? 1920 : 1280, k == 2 ? 1080 : 720);
            });
        for (auto& x : th) x.join();
        t.Present();
    }
    t.Report(buf, sizeof buf, 50);
    CHECK(strcmp(buf, "[gnm-scene] render size over the last 50 presents: 1920x1080 x50") == 0);

    // a tiny buffer is never overrun
    t.Offer(1280, 720);
    t.Present();
    char small[24];
    memset(small, 'z', sizeof small);
    t.Report(small, 20, 1);
    CHECK(small[19] == 0 && small[20] == 'z');

    printf("scene_size_unit: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
