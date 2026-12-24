// SPDX-License-Identifier: GPL-2.0-or-later
// PS4_GNM_TESS_CHECK's bounds check of one compute tessellation's outputs (ps4_gnm_tess_check.h), on synthetic outputs:
// a correct one passes, each kind of out-of-bounds value is named.
#include "ps4_gnm_tess_check.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using ps4gnm_tess_check::Check;
using ps4gnm_tess_check::Result;

static int g_fail = 0;
static void Expect(bool ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_fail++;
    }
}

struct Out {
    Result r{};
    std::vector<uint32_t> idx;
    std::vector<float> pts;
};

// patches triangles of 3 points each (point i of patch p = p * 3 + i), all kept
static Out Make(uint32_t patches, uint32_t point_cap) {
    Out o;
    o.pts.assign((size_t)point_cap * 4, 0.0f);
    for (uint32_t p = 0; p < patches; ++p)
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t v = p * 3 + i;
            o.pts[(size_t)v * 4 + 0] = i == 0 ? 1.0f : 0.0f;
            memcpy(&o.pts[(size_t)v * 4 + 3], &p, 4);
            o.idx.push_back(v);
        }
    o.r.draw[0] = (uint32_t)o.idx.size();
    o.r.draw[1] = 1;
    o.r.needed_points = patches * 3;
    o.r.needed_indices = patches * 3;
    return o;
}

static bool Run(const Out& o, uint32_t point_cap, uint32_t index_cap, uint32_t patches, std::string* why) {
    char buf[256] = "";
    const bool ok = Check(o.r, o.idx.data(), o.pts.data(), point_cap, index_cap, patches, buf, sizeof(buf));
    *why = buf;
    return ok;
}

int main() {
    std::string why;
    {
        Out o = Make(8, 64);
        Expect(Run(o, 64, 64, 8, &why) && why.empty(), "a correct tessellation passes");
        o.r.draw[0] = 0;
        Expect(Run(o, 64, 64, 8, &why), "no indices pass");
    }
    {
        Out o = Make(8, 64);
        o.r.draw[0] = 65;
        Expect(!Run(o, 64, 64, 8, &why) && why.find("index count 65 > capacity 64") != std::string::npos,
               "an index count past the capacity (stale indirect arguments) is named");
    }
    {
        Out o = Make(8, 64);
        o.r.draw[1] = 0x7fffffff;
        Expect(!Run(o, 64, 64, 8, &why) && why.find("instance count") != std::string::npos, "a wrong instance count is named");
    }
    {
        Out o = Make(8, 64);
        o.idx[5] = 30; // past the 24 points written
        Expect(!Run(o, 64, 64, 8, &why) && why.find("index[5] = 30 (points kept 24") != std::string::npos,
               "an index past the points written is named");
        o.idx[5] = 1000; // past the capacity
        Expect(!Run(o, 64, 64, 8, &why) && why.find("index[5] = 1000") != std::string::npos,
               "an index past the capacity is named");
    }
    {
        Out o = Make(8, 64);
        const uint32_t bad = 9;
        memcpy(&o.pts[(size_t)4 * 4 + 3], &bad, 4);
        Expect(!Run(o, 64, 64, 8, &why) && why.find("of patch 9 >= 8 patches") != std::string::npos,
               "a point of a patch past the patch count is named");
    }
    {
        // dropped patches: the kept prefix's points only; needed counts all, the capacity bounds them
        Out o = Make(8, 64);
        o.r.needed_points = 1000;
        o.r.dropped = 3;
        Expect(Run(o, 64, 64, 8, &why), "needed beyond the capacity (dropped patches) with kept indices passes");
    }
    if (g_fail) return 1;
    printf("tess_check_unit: OK\n");
    return 0;
}
