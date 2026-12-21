// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace ps4gnm {

// A submit-side synchronization fence protects guest inputs from encoder overrun. A fixed-value
// completion label only permits eliding the present-side GPU drain.
class CompletionFenceState {
public:
    void NoteSubmitFence() {
        submit_side_.store(true, std::memory_order_relaxed);
        completion_label_.store(true, std::memory_order_relaxed);
    }

    void NoteCompletionLabel() {
        completion_label_.store(true, std::memory_order_relaxed);
    }

    bool HasSubmitSideFence() const {
        return submit_side_.load(std::memory_order_relaxed);
    }

    bool HasCompletionLabel() const {
        return completion_label_.load(std::memory_order_relaxed);
    }

    bool CanSkipPresentDrain() const {
        return HasSubmitSideFence() || HasCompletionLabel();
    }

private:
    std::atomic<bool> submit_side_{false};
    std::atomic<bool> completion_label_{false};
};

// When the CP thread waits for the encoder thread to have run everything queued (encq::Sync). The
// encoder reads guest memory on the CPU when it encodes, later than the CP saw the command: the
// indices of expanded draws, texture uploads, shader data read again after a GPU write
// (ResolveFlatHazards). The wait is what keeps the guest from rewriting those meanwhile.
//   EverySubmit: at each submission and at the flip (PS4_GNM_ASYNC_NO_FENCE unset).
//   FrameEnd:    at the flip only (PS4_GNM_ASYNC_NO_FENCE=frame): the guest cannot start the next
//                frame's data while the encoder still reads this frame's, at one wait per frame.
//   Never:       no wait (any other value): only the title's own waits for labels and flips protect.
enum class EncoderSync : uint8_t { EverySubmit, FrameEnd, Never };

inline EncoderSync ParseAsyncNoFence(const char* v) {
    if (!v) return EncoderSync::EverySubmit;
    return strcmp(v, "frame") == 0 ? EncoderSync::FrameEnd : EncoderSync::Never;
}

// ab_on: the a debug A/B run arm has the switch on (off: as with the variable unset).
inline bool SyncEncoderAtSubmit(EncoderSync m, bool submit_side_fence, bool ab_on = true) {
    return !submit_side_fence && (m == EncoderSync::EverySubmit || !ab_on);
}

inline bool SyncEncoderAtPresent(EncoderSync m, bool submit_side_fence, bool ab_on = true) {
    return !submit_side_fence && (m != EncoderSync::Never || !ab_on);
}

// The GPU drain at the flip (WaitAll): the guest's frame N+1 writes (camera matrices, dynamic buffers) over memory the
// GPU reads in place (guest memory is mapped no-copy), so the flip must wait for the GPU unless the title proves its own
// completion (a label or a submit-side fence: can_skip). PS4_GNM_ASYNC_NO_FENCE=frame only drops the per-submit wait for the
// ENCODER; it used to drop this drain too (any value did), and Spider-Man then flickered/jittered where the camera moved
// (matrices rewritten while the previous frame still drew). Only a value other than "frame" (Never) skips it now.
//   drain_override: PS4_GNM_PRESENT_DRAIN (-1 unset, 0 skip the drain, 1 drain); ab_arm: the in-run A/B arm when
//   PS4_AB_WHAT=drain (-1 none, 0 skip, 1 drain).
inline bool SkipPresentDrain(EncoderSync m, bool can_skip, int drain_override = -1, int ab_arm = -1) {
    if (can_skip) return true;
    if (m == EncoderSync::EverySubmit) return false;
    int drain = ab_arm >= 0 ? ab_arm : drain_override >= 0 ? drain_override : (m == EncoderSync::FrameEnd ? 1 : 0);
    return drain == 0;
}

} // namespace ps4gnm
