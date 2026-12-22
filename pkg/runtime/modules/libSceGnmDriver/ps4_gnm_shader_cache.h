// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - persistent cache of GCN shader translations (see ps4_gnm_shader_cache.mm).
 *
 * Translating a GCN program (gcn_compile: GCN -> SPIR-V -> MSL) costs 1-20 ms and used to run
 * the first time every shader permutation appeared in each session. Translated shaders are
 * stored as gcn_shader_serialize() blobs under
 *   ~/Library/Caches/PS4Recomp/<title>/gcn/<config hash>/<key>_<content>.gsc
 * and recreated with gcn_shader_deserialize() instead of translating again.
 *
 * Environment:
 *   PS4_GNM_NO_SHADER_CACHE   disable every on-disk shader cache (MSL and GCN)
 *   PS4_GNM_NO_GCN_CACHE      disable only this cache
 *   PS4_GNM_GCN_RAM_MB=<n>    keep compressed copies of the entries in memory, n MiB at most
 *                             (0, the default: none); a hit then reads no file
 *   PS4_GNM_GCN_AHEAD=1       read the entries of the programs a command buffer names on other threads
 *                             while the command processor works its way to them (0, the default: off)
 *   PS4_GNM_GCN_AHEAD_MSL=1   with the read-ahead: also make the final MSL texts of what it rebuilds (ps4_gnm_ahead_msl.h)
 *   PS4_GNM_GCN_CACHE_VERIFY  translate every cache hit again and compare (debug)
 */
#pragma once

#include <stdint.h>
#include <string>

#include "gcn_recompiler.h"

namespace ps4gnm_shader_cache {

// Identifies the inputs of one translation that are known before translating: stage, program
// bytes and register-derived runtime info. The rest (bound resource properties) is checked per
// cached permutation with gcn_shader_is_compatible().
struct Key {
    uint64_t bucket = 0;     // hash of everything below; first part of the file name
    uint32_t hw = 0, sw = 0;
    uint32_t code_size = 0;
    uint64_t code_hash[2] = {0, 0}; // two independent 64-bit hashes of the program bytes
    gcn_runtime_info rt{};
};

// <cache root>/<title id>: the directory of every on-disk cache of this title (GCN translations,
// MSL sources, pipeline list and archive). Empty when no root is known (no HOME and no
// PS4RECOMP_CACHE_DIR). Logged once.
std::string TitleDir();

// Opens (and creates) the cache of this title and configuration and starts reading its entries
// on a background thread.
void Start(const gcn_profile& profile, const gcn_msl_options& msl);
bool Enabled();
// Where this build of the translator with its settings keeps its entries; empty: not enabled.
std::string Dir();
bool VerifyMode();

// Builds the key of the program at code_addr (reads its code through `read`). False when the
// program has no OrbShdr footer or is not readable (such shaders are not cached).
bool MakeKey(gcn_hw_stage hw, gcn_sw_stage sw, const gcn_runtime_info& rt, uint64_t code_addr,
             gcn_read_guest_fn read, void* ctx, Key* out);

// A new shader for code_addr from a cached permutation compatible with this draw, or nullptr.
// Only a hit reads the disk (its own entry), and nothing waits for the startup loader: a key whose
// entries are still being loaded or written misses. Permutations are
// indexed by their specialization hash (gcn_draw_spec_hash), so the cost does not grow with the
// number of permutations of the program.
gcn_shader* Lookup(const Key& key, uint64_t code_addr, const uint32_t ud[16],
                   gcn_read_guest_fn read, void* ctx);

// True if the cache holds at least one entry for this key's program+rt (a bucket exists; entries named at start-up
// count even while they load). the preparation re-translates a recorded program whose key has none.
bool HasKeyEntries(const Key& key);
// PS4_GNM_TEMPLATE_LAZY: frees the templates of buckets no lookup used for idle_ns (ps4_gnm_idle_release.h);
// returns the buckets unloaded, *templates the templates freed. Any thread.
size_t UnloadIdle(uint64_t now_ns, uint64_t idle_ns, size_t* templates);

// Diagnostics: why Lookup finds no entry of this key for the draw (bucket state; each same-key entry's mismatch).
std::string ExplainMiss(const Key& key, const uint32_t ud[16], gcn_read_guest_fn read, void* ctx);

// PS4_GNM_GCN_AHEAD=1: a command buffer is about to be processed (ps4_gnm_gcn_ahead.h). Returns at once;
// the words are read on another thread, through the kernel, so they may go away meanwhile.
bool AheadEnabled();
// Called on a read-ahead thread for every translation it rebuilt (before a draw takes it): the renderer's chance to
// do more of a shader's first-use work off the frame path (PS4_GNM_GCN_AHEAD_MSL). The shader stays the cache's.
using AheadHook = void (*)(const gcn_shader* sh, uint32_t hw, uint32_t sw);
void SetAheadHook(AheadHook hook);
void AheadSubmit(const uint8_t* mem_base, uint64_t mem_size, const uint32_t* words, uint32_t dwords);

// Stores a freshly translated shader (any thread). The file is written asynchronously.
void Store(const Key& key, const gcn_shader* sh);

// smcache: Store writes on its own queue. A process that ends before the queue drained leaves recorded programs
// without a cache entry (play then translates them live). Queued: files not written yet. Flush: waits until
// all are written (true) or timeout_s passed (false). The quit path and the preparation's marker call it.
size_t Queued();
bool Flush(double timeout_s);

// Debug: true if two shaders give identical results through the whole query API.
bool SameTranslation(const gcn_shader* a, const gcn_shader* b, std::string* why);

// One-line statistics ("[gnm-cache] ...") since the previous call.
void PrintStats();

// Size limit of each on-disk shader cache (GCN translations, MSL sources): when a directory
// exceeds it at startup, the least recently used files (by modification time; MarkUsed()
// refreshes it) are removed down to 3/4 of it. PS4_GNM_SHADER_CACHE_MB overrides the default.
uint64_t BudgetBytes(uint64_t default_mb);
void PruneDir(const std::string& dir, const char* suffix, uint64_t budget_bytes, const char* what);
// Records that a cache file was used in this session (asynchronously; at most once per file).
void MarkUsed(const std::string& path);

} // namespace ps4gnm_shader_cache
