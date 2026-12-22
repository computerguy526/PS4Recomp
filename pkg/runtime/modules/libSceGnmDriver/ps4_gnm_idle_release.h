// sm8gb4: idle release of renderer memory for 8 GB Macs (default off; ps4_gnm_membudget.h for the words).
// Pure decisions, tested in tests/gnmdriver/idle_release_unit.cc.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ps4gnm_idle {

// PS4_GNM_TEMPLATE_LAZY=<s>: a translation-cache bucket whose templates no lookup used for s seconds goes back to
// "files not loaded" (its next lookup deserializes them again, ~0.3 ms a file). Never a bucket that is loading,
// has files still to load, has no templates, is being looked up (users), or while a store is still waiting for its
// file (pending: the file must exist before it can be read back). The read-ahead's index entries of an unloaded
// bucket are dropped by the caller (UnloadIdle).
inline bool BucketUnloadable(bool loading, size_t files_left, size_t entries, uint32_t users, uint64_t last_ns,
                             uint64_t now_ns, uint64_t idle_ns, size_t pending) {
    if (!idle_ns || loading || files_left || !entries || users || pending) return false;
    return now_ns >= last_ns && now_ns - last_ns >= idle_ns;
}

// PS4_GNM_PSO_IDLE_S=<s>: pipelines made before play that no draw asked for within s seconds of play are dropped
// once (at play_start + s); after that a render pipeline not looked up for s seconds is dropped. A dropped one is
// built again from its archive file when a draw asks (BuildClosed). nil entries (failed pipelines) stay.
inline bool PrebuiltPurgeDue(bool done, uint64_t play_start_ns, uint64_t now_ns, uint64_t idle_ns) {
    return idle_ns && !done && play_start_ns && now_ns >= play_start_ns && now_ns - play_start_ns >= idle_ns;
}

} // namespace ps4gnm_idle
