// SPDX-License-Identifier: GPL-2.0-or-later
// <app root> [dispatch]: prints the game's identity; with "dispatch", jumps to an unknown target.
#include "recomp_context.h"
#include "ps4_vfs.h"

#include <stdio.h>
#include <string.h>

void ps4_current_game_ident(char *out, size_t out_size);

recomp_fn_t **g_dispatch_l1[DISPATCH_LEVEL_SIZE];
static const char *g_root;

const char *ps4_vfs_get_app_root(void) { return g_root; }
int ps4_vfs_resolve(const char *guest_path, char *host_path, size_t host_path_size) {
    (void)guest_path; (void)host_path; (void)host_path_size;
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    g_root = argv[1];
    ps4_current_game_ident(g_ps4_game_ident, sizeof(g_ps4_game_ident));
    printf("%s\n", g_ps4_game_ident);
    fflush(stdout);
    if (argc > 2) {
        static GuestContext ctx;
        recomp_dispatch(&ctx, 0x1234);
    }
    return 0;
}
