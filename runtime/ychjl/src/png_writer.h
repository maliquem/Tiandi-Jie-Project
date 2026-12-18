#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ychjl {

// Exact agy-vision RQABUF01 constants (mirrors agy-vision/include/rqa_dump.h).
enum class RqaPixelFormat : uint16_t {
    Rgba8Unorm = 1,
    Bgra8Unorm = 2,
};

enum class RqaSemantic : uint16_t {
    SceneRaw = 1,
    Depth = 2,
    FogTrans = 3,
    AoRaw = 4,
    ScenePostFx = 5,
    UiPlane = 6,
    Final = 7,
    Native1x = 8,
};

constexpr uint32_t kRqaFlagTopLeftOrigin = 1u << 2;
constexpr uint32_t kRqaFlagSrgb = 1u << 3;

struct QaDumpFrameEntry {
    int frameIndex = 0;
    std::string finalRqabufRel;
    std::string nativeRqabufRel;
};

// Dependency-free RGBA8 PNG writer (uncompressed DEFLATE stored blocks).
bool write_rgba8_png(const std::string& path, int width, int height, const uint8_t* rgba8);

// Convenience wrapper that swaps B/R channels from BGRA8 and writes an RGBA8 PNG.
bool write_bgra8_png(const std::string& path, int width, int height, const uint8_t* bgra8);

// Writes a 64-byte RQABUF01 header + raw pixel payload for agy-vision deterministic QA.
bool write_rqabuf(
    const std::string& path,
    uint32_t width,
    uint32_t height,
    uint32_t rowPitchBytes,
    RqaPixelFormat format,
    RqaSemantic semantic,
    uint32_t frameIndex,
    float scaleFactor,
    uint32_t flags,
    const uint8_t* pixels,
    size_t payloadBytes);

// Writes agy-vision schema_version=1 manifest.json listing dumped frames.
bool write_qa_manifest_json(
    const std::string& manifestPath,
    const std::string& sceneId,
    const std::string& binaryPathUtf8,
    const std::vector<QaDumpFrameEntry>& frames);

} // namespace ychjl
