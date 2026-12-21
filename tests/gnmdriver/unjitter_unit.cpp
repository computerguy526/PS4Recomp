// Host test of the unjitter words and maths (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_unjitter.h). Synthetic data.
#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "ps4_gnm_unjitter.h"

using namespace ps4gnm;

static bool Near(double a, double b, double eps = 1e-6) { return fabs(a - b) <= eps; }

int main() {
    // keys: with and without an index count, upper/lower case hex, junk skipped
    UnjitterWords w = ParseUnjitter("4cccfcc7:402,ABCDEF01,zz,12:7", "5:70:71:2:-2:0.5");
    assert(w.src_ok && w.On());
    assert(w.keys.size() == 3);
    assert(w.Wants(0x4cccfcc7, 402) && !w.Wants(0x4cccfcc7, 401));
    assert(w.Wants(0xabcdef01, 1) && w.Wants(0xabcdef01, 99999)); // no count: every draw of that VS
    assert(w.Wants(0x12, 7) && !w.Wants(0x13, 7));
    assert(w.buf == 5 && w.wx == 70 && w.wy == 71 && w.kx == 2.f && w.ky == -2.f && w.centre == 0.5f);

    // no source, or a malformed one: off
    assert(!ParseUnjitter("4cccfcc7:402", nullptr).On());
    assert(!ParseUnjitter("4cccfcc7:402", "5:70:71:2:-2").On());
    assert(!ParseUnjitter("4cccfcc7:402", "5:70:71:2:-2:0.5:9").On());
    assert(!ParseUnjitter("4cccfcc7:402", "5:70:71:0:0:0.5").On());
    assert(!ParseUnjitter(nullptr, "5:70:71:2:-2:0.5").On());
    // the source buffer by its size (VS families that bind the view constants at different places)
    const UnjitterWords bs = ParseUnjitter("42dc0716:276", "s448:70:71:2:-2:0.5");
    assert(bs.On() && bs.buf_size == 448 && bs.buf == 0 && bs.wx == 70);
    assert(w.buf_size == 0);
    assert(!ParseUnjitter("42dc0716:276", "s2:70:71:2:-2:0.5").On()); // smaller than a word

    // jitter from the words: a uv-centre encoding (0.5 + j/2), y in the opposite direction
    float words[112] = {};
    words[70] = 0.499902f, words[71] = 0.499775f;
    float jx = 0, jy = 0;
    assert(JitterFromWords(w, words, 112, &jx, &jy));
    assert(Near(jx, -1.96e-4, 2e-6) && Near(jy, 4.5e-4, 2e-6));
    // the words lie outside the buffer: no jitter
    assert(!JitterFromWords(w, words, 71, &jx, &jy));
    // too large for a sub-pixel jitter, or not finite: no jitter
    words[70] = 0.6f;
    assert(!JitterFromWords(w, words, 112, &jx, &jy));
    words[70] = NAN;
    assert(!JitterFromWords(w, words, 112, &jx, &jy));

    // the viewport moves back by the jitter in pixels: x_w = (x + 1) w/2 + ox, y_w = (1 - y) h/2 + oy
    const double W = 1920, H = 1080;
    for (double h : {H, -H}) { // a viewport with a negative height (flipped y) too
        const float j[2] = {4.0e-4f, -3.0e-4f};
        const double x = 0.25, y = -0.5; // NDC of an unjittered vertex
        double ox = 10, oy = h > 0 ? 20 : 20 + H;
        const double want_x = (x + 1) * W / 2 + ox, want_y = (1 - y) * h / 2 + oy;
        assert(UnjitterViewport(&ox, &oy, W, h, j[0], j[1]));
        const double got_x = (x + j[0] + 1) * W / 2 + ox, got_y = (1 - (y + j[1])) * h / 2 + oy;
        assert(Near(got_x, want_x, 1e-6) && Near(got_y, want_y, 1e-6));
    }
    // more than a pixel at this viewport (0.002 NDC = 1.92 px at 1920): not a sub-pixel jitter, nothing moves
    double ox = 5, oy = 6;
    assert(!UnjitterViewport(&ox, &oy, W, H, 0.002f, 0.f) && ox == 5 && oy == 6);
    assert(!UnjitterViewport(&ox, &oy, W, H, 0.f, -0.002f) && ox == 5 && oy == 6);
    printf("unjitter_unit: OK\n");
    return 0;
}
