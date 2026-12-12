// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - the title's own data decoder as a service (see ps4_guest_decode.h).
#include "ps4_guest_decode.h"

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ps4_guest_find.h"
#include "recomp_runtime.h"

void recomp_init_dispatch_table(void);
void recomp_register_guest_modules(void);

// Guest addresses far above the image, each region backed on demand.
enum { kMaxBlock = 64 << 20 };
static const uint64_t kIn = 0x1000000000ULL, kOut = 0x1010000000ULL, kScratch = 0x1020000000ULL, kStack = 0x1030000000ULL;
static const uint64_t kScratchBytes = 0x400000;
// The decoder's library is linked together: its constructors are within this distance of the decoder.
static const uint64_t kLibrarySpan = 0x80000;

static GuestContext *g_ctx;
static sigjmp_buf g_fault;

bool ps4_guest_decode_requested(void) {
  const char *e = getenv("PS4_GUEST_DECODE");
  return e && strcmp(e, "1") == 0;
}

static void on_fault(int sig) { siglongjmp(g_fault, sig); }

static uint64_t call_guest(uint64_t fn, const uint64_t *args, int n) {
  return recomp_shim_call_guest_n(g_ctx, fn, kStack - 0x1000, args, n);
}

// OodleLZ_Decompress(comp, compLen, raw, rawLen, fuzzSafe, checkCRC, verbosity, decBufBase,
// decBufSize, callback, callbackData, decoderMemory, decoderMemorySize, threadPhase). 0 on a fault.
static int64_t decode(uint64_t fn, uint32_t comp, uint32_t raw) {
  const uint64_t args[14] = {kIn, comp, kOut, raw, 1, 0, 0, 0, 0, 0, 0, kScratch, kScratchBytes, 3};
  if (sigsetjmp(g_fault, 1)) return 0;
  return (int64_t)call_guest(fn, args, 14);
}

// A block that is stored, not compressed (header bytes 0xCC 0x06), must come out as it is.
static bool is_decoder(uint64_t fn) {
  uint8_t *in = g_ctx->mem_base + kIn, *out = g_ctx->mem_base + kOut;
  const uint32_t n = 100;
  in[0] = 0xcc;
  in[1] = 0x06;
  for (uint32_t i = 0; i < n; i++) in[2 + i] = (uint8_t)(i * 37 + 5);
  memset(out, 0, n);
  return decode(fn, n + 2, n) == (int64_t)n && memcmp(out, in + 2, n) == 0;
}

static bool is_function(uint64_t a) { return recomp_dispatch_find(a) != NULL; }

// Static constructors near the decoder, nearest first. Some of its formats need tables that one of
// its library's constructors fills; the others in the range are the game's, and start things (its
// memory system, threads) that must not start here.
static uint64_t g_constructors[256];
static int g_constructor_count;

static void note_constructor(uint64_t a, void *decoder) {
  const uint64_t fn = *(const uint64_t *)decoder;
  const uint64_t d = a > fn ? a - fn : fn - a;
  int at = g_constructor_count;
  for (int i = 0; i < at; i++)
    if (g_constructors[i] == a) return;
  if (at == (int)(sizeof(g_constructors) / sizeof(g_constructors[0]))) return;
  for (g_constructor_count++; at > 0; at--) {
    const uint64_t b = g_constructors[at - 1];
    if ((b > fn ? b - fn : fn - b) <= d) break;
    g_constructors[at] = b;
  }
  g_constructors[at] = a;
}

static void run_constructor(uint64_t a) {
  const uint64_t none[1] = {0};
  if (!sigsetjmp(g_fault, 1)) call_guest(a, none, 1);
}

// A block the decoder refuses: finds the constructor after which it decodes, trying each in a copy of
// the process that ends with the try, and runs that one here. False if there is none.
static bool find_tables(uint64_t fn, uint32_t comp, uint32_t raw) {
  static int tries;
  if (!g_constructor_count) return false; // nothing to try: no try used up
  if (!guest_try_left(&tries, 3)) return false; // not the tables, then: no more forks
  for (int i = 0; i < g_constructor_count; i++) {
    const pid_t pid = fork();
    if (pid == 0) {
      signal(SIGALRM, SIG_DFL);
      ualarm(300000, 0); // a table takes microseconds
      dup2(open("/dev/null", O_WRONLY), 2);
      run_constructor(g_constructors[i]);
      _exit(decode(fn, comp, raw) == (int64_t)raw ? 0 : 1);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) continue;
    run_constructor(g_constructors[i]);
    fprintf(stderr, "[guest-decode] tables by the constructor at 0x%llx\n", (unsigned long long)g_constructors[i]);
    return decode(fn, comp, raw) == (int64_t)raw;
  }
  return false;
}

// The decoder's address in the image; 0 if the title has none.
static uint64_t find_decoder(size_t image_bytes) {
  const uint8_t *img = g_ctx->mem_base;
  const uint64_t name = guest_find_string(img, image_bytes, "OodleLZ_Decompress");
  if (!name) return 0;
  for (uint64_t x = 0; (x = guest_find_lea(img, image_bytes, name, x)) != 0; x++) {
    uint64_t fn = x;
    while (fn > 0 && x - fn < 0x10000 && !is_function(fn)) fn--;
    if (!is_function(fn) || !is_decoder(fn)) continue;
    guest_each_constructor(img, image_bytes, fn > kLibrarySpan ? fn - kLibrarySpan : 0, fn + kLibrarySpan, is_function,
                           note_constructor, &fn);
    return fn;
  }
  return 0;
}

static bool read_all(void *p, size_t n) {
  for (uint8_t *b = (uint8_t *)p; n;) {
    const ssize_t k = read(0, b, n);
    if (k < 0 && errno == EINTR) continue;
    if (k <= 0) return false;
    b += k;
    n -= (size_t)k;
  }
  return true;
}

static bool write_all(int fd, const void *p, size_t n) {
  for (const uint8_t *b = (const uint8_t *)p; n;) {
    const ssize_t k = write(fd, b, n);
    if (k < 0 && errno == EINTR) continue;
    if (k <= 0) return false;
    b += k;
    n -= (size_t)k;
  }
  return true;
}

static int serve(const char *image_file) {
  // the runtime prints to stdout: the replies get their own descriptor
  const int out = dup(1);
  dup2(2, 1);
  recomp_init_dispatch_table();
  recomp_register_guest_modules();
  g_ctx = recomp_init_runtime_file(image_file, 0, "/app0/eboot.bin");
  uint64_t fn = 0;
  if (g_ctx) {
    struct sigaction a;
    memset(&a, 0, sizeof(a));
    a.sa_handler = on_fault;
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGABRT};
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) sigaction(sigs[i], &a, NULL);
    signal(SIGPIPE, SIG_IGN);
    fn = find_decoder((size_t)(g_ctx->fs_base - 0x10000)); // recomp_init_runtime: the TLS area follows the image
  }
  const uint32_t hello[2] = {0x43454447u, fn != 0};
  if (!write_all(out, hello, sizeof(hello)) || !fn) {
    fprintf(stderr, "[guest-decode] %s\n", fn ? "no reader" : "no decoder in this title");
    return fn ? 1 : 3;
  }
  fprintf(stderr, "[guest-decode] decoder at 0x%llx\n", (unsigned long long)fn);
  for (uint32_t h[2]; read_all(h, sizeof(h));) {
    int32_t r = -1;
    if (h[0] > kMaxBlock || h[1] > kMaxBlock || !read_all(g_ctx->mem_base + kIn, h[0])) return 1;
    memset(g_ctx->mem_base + kIn + h[0], 0, 64); // the decoder may look a little past the end
    if (decode(fn, h[0], h[1]) == (int64_t)h[1] || find_tables(fn, h[0], h[1])) r = (int32_t)h[1];
    if (!write_all(out, &r, 4) || (r >= 0 && !write_all(out, g_ctx->mem_base + kOut, h[1]))) return 1;
  }
  return 0;
}

int ps4_guest_decode_main(const char *image_file) {
  // The trial copies may run constructors of the game: whatever one starts shows no window, makes no
  // sound and leaves nothing in the player's folders.
  char home[] = "/tmp/ps4-guest-decode.XXXXXX";
  if (!mkdtemp(home)) return 1;
  setenv("HOME", home, 1);
  setenv("PS4RECOMP_DATA_DIR", home, 1);
  setenv("PS4RECOMP_CACHE_DIR", home, 1);
  setenv("PS4_NO_DIALOGS", "1", 1);
  setenv("PS4_RECOMP_HEADLESS", "1", 1);
  setenv("PS4_AUDIO_NULL", "1", 1);
  setenv("PS4_LANG", "en", 1);
  const int rc = serve(image_file);
  rmdir(home); // empty, or left for the system to clean
  return rc;
}
