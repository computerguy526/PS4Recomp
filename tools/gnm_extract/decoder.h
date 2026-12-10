// SPDX-License-Identifier: GPL-2.0-or-later
// gnm-extract: the title's own decoder, run by the translated title itself (core/ps4_guest_decode.h).
#pragma once

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern char** environ;

namespace gnm_extract {

class Decoder {
public:
    // app: the translated title's program. False (once and for all) if it has no decoder.
    bool Start(const std::string& app) {
        int in[2], out[2];
        // a program translated before the decode mode existed would start the game
        if (app.empty() || access(app.c_str(), X_OK) != 0 || !KnowsMode(app) || pipe(in) != 0) return false;
        if (pipe(out) != 0) return close(in[0]), close(in[1]), false;
        signal(SIGPIPE, SIG_IGN);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        posix_spawn_file_actions_adddup2(&fa, out[1], 1);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", 1, 0);
        for (int fd : {in[0], in[1], out[0], out[1]}) posix_spawn_file_actions_addclose(&fa, fd);
        std::vector<char*> env;
        for (char** e = environ; *e; ++e) env.push_back(*e);
        char mode[] = "PS4_GUEST_DECODE=1", quiet[] = "PS4_NO_DIALOGS=1", headless[] = "PS4_RECOMP_HEADLESS=1";
        for (char* e : {mode, quiet, headless}) env.push_back(e);
        env.push_back(nullptr);
        char* argv[] = {const_cast<char*>(app.c_str()), nullptr};
        const int err = posix_spawn(&pid_, app.c_str(), &fa, nullptr, argv, env.data());
        posix_spawn_file_actions_destroy(&fa);
        close(in[0]);
        close(out[1]);
        to_ = in[1];
        from_ = out[0];
        uint32_t hello[2] = {};
        if (err == 0 && Get(hello, 8) && hello[0] == 0x43454447u && hello[1] == 1) return true;
        Stop();
        return false;
    }
    bool Running() const { return to_ >= 0; }
    // Compressed data -> `raw` bytes; false if the title's decoder refuses them.
    bool Decode(const uint8_t* p, uint32_t n, uint32_t raw, std::vector<uint8_t>* out) {
        const uint32_t h[2] = {n, raw};
        int32_t r = -1;
        if (!Running()) return false;
        if (!Put(h, 8) || !Put(p, n) || !Get(&r, 4)) return Stop(), false;
        if (r < 0 || (uint32_t)r != raw) return false;
        out->resize(raw);
        if (!Get(out->data(), raw)) return Stop(), false;
        return true;
    }
    void Stop() {
        if (to_ >= 0) close(to_), close(from_); // the end of its input ends it
        to_ = from_ = -1;
        for (int i = 0; pid_ > 0; ++i) {
            if (waitpid(pid_, nullptr, WNOHANG) != 0) pid_ = 0;
            else if (i == 100) kill(pid_, SIGKILL); // 2 s
            else usleep(20000);
        }
    }
    ~Decoder() { Stop(); }

private:
    static constexpr int kPatienceMs = 60000;
    static bool KnowsMode(const std::string& app) {
        const int fd = open(app.c_str(), O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) return fd >= 0 && close(fd), false;
        void* m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (m == MAP_FAILED) return false;
        const bool has = memmem(m, (size_t)st.st_size, "PS4_GUEST_DECODE", 16) != nullptr;
        munmap(m, (size_t)st.st_size);
        return has;
    }
    bool Put(const void* p, size_t n) {
        for (const uint8_t* b = (const uint8_t*)p; n;) {
            const ssize_t k = write(to_, b, n);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) return false;
            b += k, n -= (size_t)k;
        }
        return true;
    }
    bool Get(void* p, size_t n) {
        for (uint8_t* b = (uint8_t*)p; n;) {
            pollfd p{from_, POLLIN, 0};
            if (poll(&p, 1, kPatienceMs) == 0) return false;
            const ssize_t k = read(from_, b, n);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) return false;
            b += k, n -= (size_t)k;
        }
        return true;
    }
    pid_t pid_ = 0;
    int to_ = -1, from_ = -1;
};

} // namespace gnm_extract
