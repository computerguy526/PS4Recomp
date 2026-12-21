// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tessellation sets translated before play. PrepareTessSets translates every recorded set
// (SPIR-V -> MSL of LS x3, HS, DS: 50-100 ms of CPU each in Spider-Man) to compile its texts into the library
// store, but threw the translation away: play then translated every set it met again, on the encoder
// thread (24-28 sets a run, the 95-200 ms flip spikes). The store keeps the translations (gcn_tess_msl jobs)
// by their inputs; play's set takes a kept one whose inputs are the same in full (not only the hash), so the
// texts are the ones play would have made, and translates only what was not prepared.
//
// Job is opaque; Ops gives Key(job) -> uint64_t, Same(a, b) -> bool (inputs equal in full),
// Bytes(job) -> size_t, Free(job). Thread-safe; kept jobs live as long as the store.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace ps4gnm_tess_ready {

template <typename Job, typename Ops>
class Store {
public:
    Store() = default;
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    ~Store() {
        for (auto& [k, v] : m_)
            for (Job* j : v) Ops::Free(j);
    }

    // Keeps j (translated). False: one with the same inputs is kept already, j is freed.
    bool Put(Job* j) {
        if (!j) return false;
        const uint64_t k = Ops::Key(j);
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<Job*>& v = m_[k];
        for (Job* x : v)
            if (Ops::Same(x, j)) {
                Ops::Free(j);
                ++twins_;
                return false;
            }
        v.push_back(j);
        bytes_ += Ops::Bytes(j);
        ++size_;
        return true;
    }

    // The kept job with the same inputs as probe (an untranslated job of play's stages), or nullptr.
    Job* Find(const Job* probe) {
        if (!probe) return nullptr;
        const uint64_t k = Ops::Key(probe);
        std::lock_guard<std::mutex> lk(mu_);
        auto it = m_.find(k);
        if (it != m_.end())
            for (Job* x : it->second)
                if (Ops::Same(x, probe)) {
                    ++hits_;
                    return x;
                }
        ++misses_;
        return nullptr;
    }

    size_t Size() const { std::lock_guard<std::mutex> lk(mu_); return size_; }
    size_t Bytes() const { std::lock_guard<std::mutex> lk(mu_); return bytes_; }
    size_t Hits() const { std::lock_guard<std::mutex> lk(mu_); return hits_; }
    size_t Misses() const { std::lock_guard<std::mutex> lk(mu_); return misses_; }
    size_t Twins() const { std::lock_guard<std::mutex> lk(mu_); return twins_; }

private:
    mutable std::mutex mu_;
    std::unordered_map<uint64_t, std::vector<Job*>> m_;
    size_t size_ = 0, bytes_ = 0, hits_ = 0, misses_ = 0, twins_ = 0;
};

} // namespace ps4gnm_tess_ready
