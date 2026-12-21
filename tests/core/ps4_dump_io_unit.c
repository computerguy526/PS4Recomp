// Unit test of pkg/runtime/core/ps4_dump_io.h: a dump into a folder that does not exist makes it (nested, 0755) and writes the file; a path that
// can not be written is reported ("[ps4-dump] FAILED to write ...") and gives NULL, so no "saved" line follows. No game, no GPU.
//   cc -std=c11 -Wall -I pkg/runtime/core tests/core/ps4_dump_io_unit.c -o /tmp/ps4_dump_io_unit && /tmp/ps4_dump_io_unit
#include "ps4_dump_io.h"
#include <stdlib.h>
#include <unistd.h>

static int fails;
#define CHECK(c, what) do { if (c) printf("PASS %s\n", what); else { printf("FAIL %s\n", what); fails++; } } while (0)

static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

int main(void) {
    char root[256], path[512], cmd[600];
    const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof(root), "%s/ps4_dump_io_unit_%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    system(cmd);

    snprintf(path, sizeof(path), "%s/a/b/c/frame_000600.png", root);
    CHECK(!exists(root), "the folder does not exist yet");
    FILE *f = ps4_dump_fopen(path, "wb");
    CHECK(f != NULL, "a missing nested folder is made and the file opens");
    if (f) { fputs("x", f); fclose(f); }
    CHECK(exists(path), "the file is written");
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/a/b/c", root);
    struct stat st;
    CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0755, "the folder is 0755");
    CHECK(ps4_dump_failures() == 0, "no failure counted for a good write");

    CHECK(ps4_mkdir_p(dir) && ps4_mkdir_p("") && ps4_mkdir_p("/"),
          "mkdir -p twice, empty and root are fine");
    snprintf(path, sizeof(path), "%s/d/", root);
    CHECK(ps4_mkdir_p(path) && exists(path), "a trailing slash is fine");

    // a plain file where a folder should be: neither mkdir nor fopen can work
    snprintf(path, sizeof(path), "%s/a/blocker", root);
    f = fopen(path, "wb");
    if (f) fclose(f);
    snprintf(path, sizeof(path), "%s/a/blocker/sub/frame_000600.png", root);
    const unsigned long long before = ps4_dump_failures();
    fflush(stderr);
    f = ps4_dump_fopen(path, "wb");
    CHECK(f == NULL, "an unwritable path gives NULL (the caller prints no saved line)");
    CHECK(ps4_dump_failures() == before + 1, "and counts one failure (the line was printed to stderr)");
    CHECK(!exists(path), "nothing was created");

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    system(cmd);
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
