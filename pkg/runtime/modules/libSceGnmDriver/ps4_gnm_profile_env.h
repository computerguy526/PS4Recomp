// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - the settings that change what the recompiler makes of a shader, from the environment.
 *
 * The renderer (ps4_gnm_draw.mm) and the first-start shader preparation both read them here: a text made
 * before play is found by its hash, so the two must translate with the same profile, or nothing made
 * before play is ever asked for (a title's profile sets these; play.sh exports it before the preparation).
 *
 *   PS4_GNM_LANE_PAST_END=1    gcn_profile::emulate_absent_lanes
 *   PS4_GNM_NAN_COORDS=1       gcn_profile::nan_coords_zero
 *   PS4_GNM_POINTER_READS=1    gcn_profile::lower_lane_pointers
 *   PS4_GNM_IMAGE_TABLE_CAP=n  gcn_profile::open_table_entries (1..64)
 *   PS4_GNM_DYNAMIC_STRIDES=1  gcn_profile::dynamic_buffer_strides
 *   PS4_GNM_NO_BOUNDS_EMIT     gcn_profile::needs_buffer_bounds_checks off (debug A/B)
 *   PS4_GNM_MEMTIME_TICKS=n    gcn_profile::memtime_ticks_per_read (s_memtime advances n per read; 0: constant 1)
 *   PS4_GNM_WAVE_LOOPS=1       gcn_profile::wave64_real_loops (wave64 compute: real loops, fewer LDS barriers)
 *   PS4_GNM_NO_ADDRESS_CHECK=1 no gcn_set_image_address_check (AddressCheckOn): see there
 *
 * No Metal; tested by TestGnmExtract (TestProfileEnv).
 */
#pragma once

#include <algorithm>
#include <cstdlib>

#include "gcn_recompiler.h"

namespace ps4gnm {

using EnvFn = char* (*)(const char*);

// The settings above applied to p (fields without a setting stay as they are).
inline void ApplyProfileEnv(gcn_profile* p, EnvFn env = ::getenv) {
    if (env("PS4_GNM_NO_BOUNDS_EMIT")) p->needs_buffer_bounds_checks = false;
    if (const char* e = env("PS4_GNM_LANE_PAST_END")) p->emulate_absent_lanes = e[0] == '1';
    if (const char* e = env("PS4_GNM_NAN_COORDS")) p->nan_coords_zero = e[0] == '1';
    if (const char* e = env("PS4_GNM_POINTER_READS")) p->lower_lane_pointers = e[0] == '1';
    if (const char* e = env("PS4_GNM_IMAGE_TABLE_CAP"); e && atoi(e) > 0) p->open_table_entries = (uint32_t)std::min(atoi(e), 64);
    if (const char* e = env("PS4_GNM_DYNAMIC_STRIDES")) p->dynamic_buffer_strides = e[0] == '1';
    if (const char* e = env("PS4_GNM_MEMTIME_TICKS"); e && atoi(e) > 0) p->memtime_ticks_per_read = (uint32_t)atoi(e);
    if (const char* e = env("PS4_GNM_WAVE_LOOPS")) p->wave64_real_loops = e[0] == '1';
}

// Whether the renderer tells a T# table entry at an unmapped guest address from a mapped one (the null image
// in place of the T#, gcn_set_image_address_check). Which addresses are mapped is the process's state at the
// moment: the preparation before play (it replays the recorded shaders on a freshly started process, where the
// game's heap is not mapped yet) and the recording (mid-game) see different tables, so a program whose open
// table entries lie in memory the game maps and frees (a table of reflection pictures) replayed to
// another specialization than it was recorded with and was translated live in play, with a new permutation in
// nearly every run. A title whose entries all are real T#s sets PS4_GNM_NO_ADDRESS_CHECK=1: the entries are
// then what their dwords say, in the recording, the replay, the list maker (no VM: it never had the check) and
// play. Default on (tables whose unused records hold other data need it).
inline bool AddressCheckOn(EnvFn env = ::getenv) {
    const char* e = env("PS4_GNM_NO_ADDRESS_CHECK");
    return !(e && e[0] == '1');
}

} // namespace ps4gnm
