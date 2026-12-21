// SPDX-License-Identifier: GPL-2.0-or-later
// gnm-extract: reading an Insomniac-style asset_archive (nothing is encrypted or decrypted here).
//
//   asset_archive/toc   an 8-byte header, then one zlib stream: a "DAT1" container (u32 magic, u32 id, u32 size, u32 count,
//                       then count x {u32 section id, u32 offset, u32 size}). Sections, by their size: the archive table
//                       (24 bytes each: u32 0, u32 id, char[8] name, u64 hash), the asset ids (u64 each), one record per
//                       asset {u32 span count, u32 size, u32 first span} and the spans {u32 archive index, u32 offset}.
//   archive file        at a span's offset: a 36-byte header {u32 kind, u32 raw bytes, ...}, then an LZ4 block of the
//                       asset's "DAT1" container (raw bytes long).
// Everything is found by shape (sizes that divide, magics that match), not by the section ids.
#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace gnm_extract {

// An LZ4 block (the public format) of exactly `raw` bytes out. False if it does not decode to that.
inline bool Lz4Block(const uint8_t* in, size_t n, uint8_t* out, size_t raw) {
    size_t p = 0, o = 0;
    while (p < n) {
        const uint8_t token = in[p++];
        size_t lit = token >> 4;
        if (lit == 15)
            for (uint8_t x = 255; x == 255;) {
                if (p >= n) return false;
                lit += (x = in[p++]);
            }
        if (lit > n - p || lit > raw - o) return false;
        memcpy(out + o, in + p, lit);
        p += lit, o += lit;
        if (o == raw) return true; // the last sequence has literals only
        if (p + 2 > n) return false;
        const size_t off = in[p] | in[p + 1] << 8;
        p += 2;
        size_t m = token & 15;
        if (m == 15)
            for (uint8_t x = 255; x == 255;) {
                if (p >= n) return false;
                m += (x = in[p++]);
            }
        m += 4;
        if (!off || off > o || m > raw - o) return false;
        for (size_t i = 0; i < m; ++i) out[o + i] = out[o - off + i]; // may overlap
        o += m;
    }
    return o == raw;
}

class Dat1Archives {
public:
    struct Span {
        uint32_t archive, offset;
    };
    ~Dat1Archives() {
        for (auto& [i, m] : maps_) munmap((void*)m.first, m.second);
    }
    // folder: the one with asset_archive/toc in it.
    bool Open(const std::string& folder) {
        dir_ = folder + "/asset_archive/";
        FILE* f = fopen((dir_ + "toc").c_str(), "rb");
        if (!f) return false;
        std::vector<uint8_t> z;
        uint8_t buf[1 << 16];
        for (size_t k; (k = fread(buf, 1, sizeof(buf), f)) > 0;) z.insert(z.end(), buf, buf + k);
        fclose(f);
        size_t at = 0;
        while (at + 2 < z.size() && at < 64 && !(z[at] == 0x78 && (z[at + 1] == 0xda || z[at + 1] == 0x9c || z[at + 1] == 0x01))) ++at;
        if (at >= 64) return false;
        z_stream s{};
        if (inflateInit(&s) != Z_OK) return false;
        s.next_in = z.data() + at;
        s.avail_in = (uInt)(z.size() - at);
        int r = Z_OK;
        while (r == Z_OK) {
            const size_t have = toc_.size();
            toc_.resize(have + (8u << 20));
            s.next_out = toc_.data() + have;
            s.avail_out = 8u << 20;
            r = inflate(&s, Z_NO_FLUSH);
            toc_.resize(have + (8u << 20) - s.avail_out);
        }
        inflateEnd(&s);
        // a stream whose end mark is missing still counts if the container is whole (its own size says)
        if ((r != Z_STREAM_END && r != Z_BUF_ERROR) || toc_.size() < 16 || memcmp(toc_.data(), "1TAD", 4) || U(8) != toc_.size()) return false;
        const uint32_t count = U(12);
        if (count > 64 || 16 + 12ull * count > toc_.size()) return false;
        struct Sec { uint32_t offset, size; };
        std::vector<Sec> secs;
        for (uint32_t i = 0; i < count; ++i) secs.push_back({U(20 + 12 * i), U(24 + 12 * i)});
        // the archive table: 24-byte rows whose second word is an id and whose third is a name
        const Sec* names = nullptr; const Sec* assets = nullptr; const Sec* spans = nullptr;
        for (const Sec& c : secs) {
            if (c.offset + (uint64_t)c.size > toc_.size()) return false;
            if (c.size % 24 == 0 && c.size >= 24 && c.size <= 24 * 4096 && U(c.offset) == 0 && toc_[c.offset + 8] >= 'a' && toc_[c.offset + 8] <= 'z') names = &c;
        }
        // records: the section of 12-byte rows whose count equals the id section's
        for (const Sec& a : secs)
            for (const Sec& b : secs)
                if (&a != &b && a.size % 8 == 0 && b.size % 12 == 0 && a.size / 8 == b.size / 12 && a.size > 8 * 1024) assets = &b;
        if (!assets) return false;
        const uint32_t n = assets->size / 12;
        for (const Sec& c : secs) {
            if (c.size % 8 != 0 || &c == assets || c.size < 8 * 1024) continue;
            // the span table: it is as long as the records' span counts add up to (or longer, with unused tails)
            uint64_t total = 0;
            for (uint32_t i = 0; i < n; ++i) total = std::max<uint64_t>(total, (uint64_t)U(assets->offset + 12 * i + 8) + U(assets->offset + 12 * i));
            if (total <= c.size / 8 && c.size / 8 - total < 4) spans = &c;
        }
        if (!names || !spans) return false;
        for (uint32_t i = 0; i < names->size / 24; ++i) {
            const char* nm = (const char*)&toc_[names->offset + 24 * i + 8];
            names_.push_back(std::string(nm, strnlen(nm, 16)));
        }
        assets_ = n;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t c = U(assets->offset + 12 * i), first = U(assets->offset + 12 * i + 8);
            for (uint32_t k = 0; k < c; ++k) {
                const uint32_t o = spans->offset + 8 * (first + k);
                spans_.push_back({U(o), U(o + 4)});
            }
        }
        return !spans_.empty();
    }
    size_t AssetCount() const { return assets_; }
    const std::vector<Span>& Spans() const { return spans_; }
    size_t Archives() const { return names_.size(); }
    // The span's DAT1 container. Raw stored ones are returned as they are.
    bool Read(const Span& s, std::vector<uint8_t>* out, uint32_t* kind = nullptr) {
        if (s.archive >= names_.size()) return false;
        auto& m = maps_[s.archive];
        if (!m.first) {
            const int fd = open((dir_ + names_[s.archive]).c_str(), O_RDONLY);
            struct stat st;
            if (fd < 0) return false;
            if (fstat(fd, &st) != 0 || st.st_size <= 0) return close(fd), false;
            void* p = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
            close(fd);
            if (p == MAP_FAILED) return false;
            m = {(const uint8_t*)p, (size_t)st.st_size};
        }
        if (s.offset + 36ull > m.second) return false;
        const uint8_t* h = m.first + s.offset;
        // header: {u32 kind, u32 container bytes, u32 bytes of data that follow the container (0 for most), ...}; the
        // block holds the container and then that data
        uint32_t raw, extra;
        memcpy(&raw, h + 4, 4);
        memcpy(&extra, h + 8, 4);
        if (kind) memcpy(kind, h, 4);
        if (!raw || raw > (256u << 20) || extra > (256u << 20)) return false;
        raw += extra;
        const size_t avail = m.second - s.offset - 36;
        out->resize(raw);
        if (avail >= raw && !memcmp(h + 36, "1TAD", 4)) return memcpy(out->data(), h + 36, raw), true;
        return Lz4Block(h + 36, std::min<size_t>(avail, raw + raw / 255 + 64), out->data(), raw);
    }
    const std::string& ArchiveName(uint32_t i) const { return names_[i]; }

private:
    uint32_t U(size_t at) const {
        uint32_t v = 0;
        if (at + 4 <= toc_.size()) memcpy(&v, &toc_[at], 4);
        return v;
    }
    std::string dir_;
    std::vector<uint8_t> toc_;
    std::vector<std::string> names_;
    std::vector<Span> spans_;
    std::map<uint32_t, std::pair<const uint8_t*, size_t>> maps_;
    size_t assets_ = 0;
};

} // namespace gnm_extract
