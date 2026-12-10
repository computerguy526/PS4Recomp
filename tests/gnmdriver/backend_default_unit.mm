// Host test of the GNM renderer's choice of Metal backend (ps4_gnm_backend.mm, ChooseBackend with
// DefaultPrefersMetal4): Metal 4 by default where the GPU and the backend allow it, because Metal 3 cannot
// keep overlapping guest buffers consistent; PS4_GNM_METAL always decides. No device, no GPU.
// Build and run: tools/backend_default_unit.sh.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ps4_gnm_backend.h"

using namespace ps4gnm;

static void Check(const char* env, bool gpu4, uint32_t caps, bool only_clears, bool ok, GnmBackendKind kind, const char* why) {
    const GnmBackendChoice c = ChooseBackend(env, gpu4, caps, only_clears, DefaultPrefersMetal4());
    if (c.ok != ok || (ok && c.kind != kind) || !strstr(c.why.c_str(), why)) {
        fprintf(stderr, "PS4_GNM_METAL=%s gpu4 %d caps %x only_clears %d: ok %d %s \"%s\"; want ok %d %s \"%s\"\n",
                env ? env : "(unset)", gpu4, caps, only_clears, c.ok, BackendName(c.kind), c.why.c_str(), ok,
                BackendName(kind), why);
        assert(0);
    }
}

int main() {
    const auto m3 = GnmBackendKind::Metal3, m4 = GnmBackendKind::Metal4;
    // unset: Metal 4, else Metal 3 with the reason in the log
    Check(nullptr, true, kGnmCapAll, false, true, m4, "default: Metal 4");
    Check("", true, kGnmCapAll, false, true, m4, "default: Metal 4");
    Check(nullptr, false, kGnmCapAll, false, true, m3, "does not support MTLGPUFamilyMetal4");
    Check(nullptr, true, kGnmCapAll & ~kGnmCapDraws, false, true, m3, "lacks draws");
    Check(nullptr, true, 0, false, true, m3, "lacks render passes");
    // set: it decides, and what cannot be honoured is an error rather than the other backend
    Check("3", true, kGnmCapAll, false, true, m3, "PS4_GNM_METAL=3");
    Check("4", true, kGnmCapAll, false, true, m4, "PS4_GNM_METAL=4");
    Check("4", false, kGnmCapAll, false, false, m3, "use PS4_GNM_METAL=3");
    Check("5", true, kGnmCapAll, false, false, m3, "must be 3 or 4");
    printf("backend default: ok\n");
    return 0;
}
