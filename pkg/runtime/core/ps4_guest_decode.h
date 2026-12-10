// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - the title's own data decoder as a service (PS4_GUEST_DECODE=1).
 *
 * Titles ship data compressed with the Oodle library, which is linked into the executable. Its
 * decoder is therefore in the translated program already: in this mode the program starts no game, no
 * window and no GPU, finds the decoder by the name it passes to its own diagnostics, and decodes what
 * it is sent on stdin. Used before play to read a title's shader files (tools/gnm_extract).
 *
 * Protocol, little-endian. Greeting: "GDEC", u32 1 (ready) or 0 (no decoder found: the process
 * ends). Then per block: in u32 compressed bytes, u32 raw bytes, the data; out i32 result, and if that
 * is the raw size, the decoded data. The end of stdin ends it. Everything else goes to stderr.
 */
#pragma once

#include <stdbool.h>

bool ps4_guest_decode_requested(void);
int ps4_guest_decode_main(const char *image_file);
