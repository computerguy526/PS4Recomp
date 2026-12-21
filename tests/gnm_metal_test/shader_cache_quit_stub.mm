// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-ins for the GCN translation cache's quit flush (ps4_gnm_shader_cache.mm), for the Metal regressions that link
// ps4_gnm_pipeline_archive.mm without the translation cache: nothing is queued, a flush is done at once.
#include <cstddef>

namespace ps4gnm_shader_cache {
size_t Queued() { return 0; }
bool Flush(double) { return true; }
} // namespace ps4gnm_shader_cache
