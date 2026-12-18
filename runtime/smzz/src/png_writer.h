#pragma once

#include <cstdint>
#include <string>

namespace smzz {

// Dependency-free RGBA8 PNG writer (uncompressed DEFLATE stored blocks) for --qa-dump.
bool write_rgba8_png(const std::string& path, int width, int height, const uint8_t* rgba8);

} // namespace smzz
