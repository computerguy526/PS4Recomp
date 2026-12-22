// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - tessellation pipelines made before play (ps4_gnm_draw.mm PrebuildTessPipelines).
 *
 * A tessellation draw's pipelines depend on the draw's state, so a pipeline is named by the guest ids of its shaders and
 * the state bytes (ps4gnm_guest::TessPipe in guest.rec, shipped with the title's list). This file holds the two parts that
 * need no Metal: the state bytes (formats, write masks, blends, depth format, samples, alpha to coverage, discard: the
 * order of GetTessPipelines' key after the shader ids) and the table the warm-up fills and the draw takes from.
 * Tested by tests/gnm_metal_test/guest_record.mm.
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

#include "ps4_gnm_guest_key.h"

namespace ps4gnm_tess_pipe {

struct State {
    uint32_t color_fmt[8] = {};
    uint32_t write_mask[8] = {};
    uint32_t blend[8][7] = {}; // enable, source RGB, destination RGB, operation RGB, the same for alpha
    uint32_t depth_fmt = 0, samples = 1, alpha_to_coverage = 0, discard = 0;
};

inline std::string Encode(const State& s) {
    std::string t;
    t.reserve(160);
    const auto put = [&](const void* p, size_t n) { t.append((const char*)p, n); };
    for (int i = 0; i < 8; ++i) {
        put(&s.color_fmt[i], 4);
        if (!s.color_fmt[i]) continue;
        put(&s.write_mask[i], 4);
        put(s.blend[i], sizeof(s.blend[i]));
    }
    put(&s.depth_fmt, 4);
    put(&s.samples, 4);
    put(&s.alpha_to_coverage, 4);
    put(&s.discard, 4);
    return t;
}

// False if the bytes are not exactly a state.
inline bool Parse(const char* t, size_t n, State* out) {
    const char* const end = t + n;
    const auto take = [&](void* dst, size_t k) {
        if ((size_t)(end - t) < k) return false;
        memcpy(dst, t, k);
        t += k;
        return true;
    };
    State s;
    for (int i = 0; i < 8; ++i) {
        if (!take(&s.color_fmt[i], 4)) return false;
        if (!s.color_fmt[i]) continue;
        if (!take(&s.write_mask[i], 4) || !take(s.blend[i], sizeof(s.blend[i]))) return false;
    }
    if (!take(&s.depth_fmt, 4) || !take(&s.samples, 4) || !take(&s.alpha_to_coverage, 4) || !take(&s.discard, 4) || t != end)
        return false;
    if (s.samples < 1 || s.samples > 8) return false;
    *out = s;
    return true;
}

// What the warm-up made, by the record's id. A pipeline is handed out once (a second draw key of the same record builds its
// own: the objects hold per-pipeline buffers), and only to a draw whose pixel shader has the MSL hash it was made with.
template <typename T>
class Table {
public:
    bool Put(const ps4gnm_guest::Id& id, T value, uint64_t ps_msl) {
        return m_.emplace(id, Entry{std::move(value), ps_msl, false}).second;
    }
    bool Has(const ps4gnm_guest::Id& id) const { return m_.count(id) != 0; }
    // nullptr: none, taken already, or made with another pixel shader text.
    T* Take(const ps4gnm_guest::Id& id, uint64_t ps_msl) {
        auto it = m_.find(id);
        if (it == m_.end() || it->second.taken || it->second.ps_msl != ps_msl) return nullptr;
        it->second.taken = true;
        return &it->second.value;
    }
    // What Take would hand out, without taking it.
    bool Available(const ps4gnm_guest::Id& id, uint64_t ps_msl) const {
        auto it = m_.find(id);
        return it != m_.end() && !it->second.taken && it->second.ps_msl == ps_msl;
    }
    bool Empty() const { return m_.empty(); }
    size_t Size() const { return m_.size(); }

private:
    struct Entry {
        T value;
        uint64_t ps_msl;
        bool taken;
    };
    std::unordered_map<ps4gnm_guest::Id, Entry, ps4gnm_guest::IdHash> m_;
};

// The warm-up makes a pipeline with stand-in stages; the draw binds its buffers by its OWN stages' bindings, which
// only the set's translation (gcn_tess_msl_finish) gives them. A draw that took a warm-up pipeline without them bound
// the LS/HS inputs and outputs at the slots of the stages' plain translation: the HS wrote no tessellation factors
// where the tessellator read them and every tessellated draw of a warm start drew nothing. bind() gives the draw's
// stages the set's bindings (false: the set's translation is not at hand); only then is the pipeline taken, else the
// draw makes its own as on a first start.
template <typename T, typename Bind>
T* TakeBound(Table<T>& t, const ps4gnm_guest::Id& id, uint64_t ps_msl, Bind&& bind) {
    if (!t.Available(id, ps_msl) || !bind()) return nullptr;
    return t.Take(id, ps_msl);
}

} // namespace ps4gnm_tess_pipe
