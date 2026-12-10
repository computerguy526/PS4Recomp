// SPDX-License-Identifier: GPL-2.0-or-later
// gnm-extract: reading a game folder's archives (PSARC, zlib blocks; nothing is encrypted or decrypted here).
#pragma once

#include <CommonCrypto/CommonDigest.h>
#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace gnm_extract {

inline uint64_t BigEndian(const uint8_t* p, int n) {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

// A PSARC 1.4 archive: a big-endian header, a table of contents whose first entry is the list of
// paths, and blocks (64 KiB of data each, zlib when that is smaller). The other entries are sorted by
// the md5 of the lower-case path, not in the list's order: names are found by that hash.
class Psarc {
public:
    struct Entry {
        std::string path;
        uint64_t bytes;
        uint32_t block;
        uint64_t offset;
    };
    ~Psarc() {
        if (f_) fclose(f_);
    }
    bool Open(const std::string& file) {
        f_ = fopen(file.c_str(), "rb");
        uint8_t h[32];
        if (!f_ || fread(h, 1, 32, f_) != 32 || memcmp(h, "PSAR", 4) || memcmp(h + 8, "zlib", 4)) return false;
        const uint64_t toc = BigEndian(h + 12, 4), entry = BigEndian(h + 16, 4), count = BigEndian(h + 20, 4);
        block_ = BigEndian(h + 24, 4);
        if (entry != 30 || !block_ || toc < 32 || toc > (64u << 20) || count * 30 > toc - 32 || !count) return false;
        std::vector<uint8_t> t(toc - 32);
        if (fread(t.data(), 1, t.size(), f_) != t.size()) return false;
        const size_t width = block_ <= 0x10000 ? 2 : block_ <= 0x1000000 ? 3 : 4;
        for (size_t p = count * 30; p + width <= t.size(); p += width) sizes_.push_back((uint32_t)BigEndian(&t[p], (int)width));
        std::map<std::string, size_t> by_md5;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* e = &t[i * 30];
            entries_.push_back({"", BigEndian(e + 20, 5), (uint32_t)BigEndian(e + 16, 4), BigEndian(e + 25, 5)});
            if (i) by_md5[std::string((const char*)e, 16)] = i;
        }
        std::vector<uint8_t> list;
        if (!Read(entries_[0], &list)) return false;
        const char sep = std::find(list.begin(), list.end(), '\n') != list.end() ? '\n' : '\0';
        for (size_t at = 0; at < list.size();) {
            size_t end = at;
            while (end < list.size() && list[end] != (uint8_t)sep) ++end;
            std::string path((const char*)&list[at], end - at), low = path;
            for (char& c : low) c = (char)tolower(c);
            uint8_t d[16];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            CC_MD5(low.data(), (CC_LONG)low.size(), d); // the archive's own hash, not for security
#pragma clang diagnostic pop
            if (auto it = by_md5.find(std::string((const char*)d, 16)); it != by_md5.end()) entries_[it->second].path = path;
            at = end + 1;
        }
        entries_.erase(entries_.begin());
        return true;
    }
    const std::vector<Entry>& Entries() const { return entries_; }
    bool Read(const Entry& e, std::vector<uint8_t>* out) {
        if (e.bytes > (256u << 20) || fseeko(f_, (off_t)e.offset, SEEK_SET) != 0) return false;
        out->resize(e.bytes);
        std::vector<uint8_t> z;
        uint32_t b = e.block;
        for (uint64_t got = 0; got < e.bytes; ++b) {
            if (b >= sizes_.size()) return false;
            const uint64_t want = std::min<uint64_t>(block_, e.bytes - got), stored = sizes_[b] ? sizes_[b] : want;
            z.resize(stored);
            if (fread(z.data(), 1, stored, f_) != stored) return false;
            if (stored == want) {
                memcpy(out->data() + got, z.data(), want);
            } else {
                uLongf n = want;
                if (uncompress(out->data() + got, &n, z.data(), stored) != Z_OK || n != want) return false;
            }
            got += want;
        }
        return true;
    }

private:
    FILE* f_ = nullptr;
    uint64_t block_ = 0;
    std::vector<uint32_t> sizes_;
    std::vector<Entry> entries_;
};

} // namespace gnm_extract
