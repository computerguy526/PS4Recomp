// SPDX-License-Identifier: GPL-2.0-or-later
//
// the GCN translation cache directory holds the record's translations for one abi (play takes its shaders
// from there). A marker file in it names the abi PrepareGuestTexts last translated the record for; without it (a
// new, emptied or pruned directory) every recorded program is translated again before play, else play translates
// them live. dir empty: no cache, nothing to fill (true).
#pragma once

#include <stdint.h>
#include <stdio.h>

#include <string>

namespace ps4gnm_prepared {

inline std::string MarkerPath(const std::string& dir) { return dir.empty() ? std::string() : dir + "/prepared.abi"; }

inline bool PreparedFor(const std::string& dir, uint64_t abi) {
    const std::string m = MarkerPath(dir);
    if (m.empty()) return true;
    FILE* f = fopen(m.c_str(), "r");
    if (!f) return false;
    unsigned long long v = 0;
    const bool ok = fscanf(f, "%llx", &v) == 1 && v == abi;
    fclose(f);
    return ok;
}

// Written through a temporary file and a rename: a reader never sees half a marker.
inline bool SetPreparedFor(const std::string& dir, uint64_t abi) {
    const std::string m = MarkerPath(dir);
    if (m.empty()) return false;
    const std::string tmp = m + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return false;
    const bool ok = fprintf(f, "%016llx\n", (unsigned long long)abi) > 0;
    fclose(f);
    return ok && rename(tmp.c_str(), m.c_str()) == 0;
}

} // namespace ps4gnm_prepared
