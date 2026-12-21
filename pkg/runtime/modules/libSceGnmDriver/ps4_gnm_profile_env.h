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
}

} // namespace ps4gnm
