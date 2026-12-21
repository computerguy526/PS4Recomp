// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_prepared_marker.h: the GCN cache directory's marker names the abi the record was translated for.
#include "ps4_gnm_prepared_marker.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string dir = argv[1];
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::fprintf(stderr, "[FAIL] %s\n", what); ++fails; } };
    check(ps4gnm_prepared::PreparedFor("", 1), "no cache directory: nothing to fill");
    check(!ps4gnm_prepared::PreparedFor(dir, 0x1234), "new directory: not prepared");
    check(ps4gnm_prepared::SetPreparedFor(dir, 0xfedcba9876543210ull), "marker written");
    check(ps4gnm_prepared::PreparedFor(dir, 0xfedcba9876543210ull), "same abi: prepared");
    check(!ps4gnm_prepared::PreparedFor(dir, 0x1234), "another abi (new build): not prepared");
    check(access((dir + "/prepared.abi.tmp").c_str(), F_OK) != 0, "no temporary left");
    unlink((dir + "/prepared.abi").c_str());
    check(!ps4gnm_prepared::PreparedFor(dir, 0xfedcba9876543210ull), "emptied directory: not prepared");
    if (FILE* f = fopen((dir + "/prepared.abi").c_str(), "w")) { fputs("garbage\n", f); fclose(f); }
    check(!ps4gnm_prepared::PreparedFor(dir, 0), "damaged marker: not prepared");
    check(!ps4gnm_prepared::SetPreparedFor("", 1), "no directory: no marker");
    if (fails) return 1;
    std::printf("prepared_marker: PASS\n");
    return 0;
}
