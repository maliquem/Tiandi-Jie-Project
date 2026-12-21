#pragma once

#include "../config.h"
#include "../hd_texture_pack.h"
#include "vfs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace hsj {

struct Sf2DecodedFrame {
    int pixelW = 0;
    int pixelH = 0;
    int gridW = 0;
    int gridH = 0;
    int refId = 0;
    std::vector<uint16_t> rgb16; // gridW * gridH (RGB555 or RGB565 matching target format)
    std::vector<uint8_t> opaque; // gridW * gridH (0 or 1)
    std::shared_ptr<const HdPictureData> hdPic;
};

struct Sf2AnimSubframe {
    uint16_t frameIdx = 0;
    int16_t dx = 0;
    int16_t dy = 0;
    uint8_t blendMode = 0;  // 0=opaque, 1=alpha(shadow), 2=additive(glow/VFX)
    uint8_t blendAlpha = 16;
};

struct Sf2AnimRecord {
    int32_t bboxX = 0;
    int32_t bboxY = 0;
    int32_t bboxW = 0;
    int32_t bboxH = 0;
    uint16_t durationTicks = 1;
    std::vector<Sf2AnimSubframe> subframes;
};

// Decodes Han-Tang SF2\x05 (0x00 raw or 0x6F zlib) into 1x RGB555/RGB565 buffers
// and optionally binds Bucket-B 4x HD textures (strictly 0% on Bucket C).
class Sf2Sprite {
public:
    bool load_from_bytes(
        const std::vector<uint8_t>& rawSf2,
        const std::string& containerName,
        const std::string& entryPath,
        SurfacePixelFormat fmt,
        const BucketBManifest* hdManifest = nullptr,
        const std::string& gameRootDir = "");

    bool load_from_vfs(
        const Vfs& vfs,
        const std::string& relPath,
        const std::string& fallbackDatRel,
        SurfacePixelFormat fmt,
        const BucketBManifest* hdManifest = nullptr);

    uint32_t frame_count() const { return m_frameCount; }
    uint32_t anim_count() const { return m_animCount; }
    int canvas_width() const { return m_canvasW; }
    int canvas_height() const { return m_canvasH; }
    bool is_bucket_b_hd_eligible() const { return m_bucketBEligible; }
    const std::string& container_name() const { return m_containerName; }
    const std::string& entry_path() const { return m_entryPath; }

    const Sf2DecodedFrame* get_frame(uint32_t frameIdx);
    const Sf2AnimRecord* get_anim(uint32_t animIdx) const;

    // Blits 1x frame onto a 16-bit top-down framebuffer (`fbW * fbH`).
    // If fade32 == 32, writes exact 1x pixels; if 0..31, scales each RGB component by fade32/32.
    // When hdEnabled && frame->hdPic is present, also pushes an HdQuadDraw for D3D11 4x composition.
    bool blit_to_fb(
        uint32_t frameIdx,
        int dstX,
        int dstY,
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        int fade32 = 32,
        bool hdEnabled = true,
        std::vector<HdQuadDraw>* outHdQuads = nullptr,
        bool flipX = false,
        uint8_t blendMode = 0,
        uint8_t blendAlpha = 16);

    // Blits all subframes of an animation record offset by (offsetX, offsetY).
    bool blit_anim(
        uint32_t animIdx,
        int offsetX,
        int offsetY,
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        int fade32 = 32,
        bool hdEnabled = true,
        std::vector<HdQuadDraw>* outHdQuads = nullptr,
        bool flipX = false);

    // Pre-rasterizes opaque pixels across all anims & subframes (with exact dx/dy offsets)
    // directly from SF2 RLE tiles into a compact dstW*dstH 0/1 mask without allocating RGB buffers.
    bool rasterize_opaque_mask(
        int dstW,
        int dstH,
        std::vector<uint8_t>& outMask,
        bool markOutsideBlocked = false) const;

private:
    std::vector<uint8_t> m_uncompressed;
    std::string m_containerName;
    std::string m_entryPath;
    std::string m_gameRootDir;
    SurfacePixelFormat m_fmt = SurfacePixelFormat::Rgb555;
    const BucketBManifest* m_hdManifest = nullptr;
    uint32_t m_hdAssetId = UINT32_MAX;
    bool m_bucketBEligible = false;

    uint32_t m_animCount = 0;
    uint32_t m_frameCount = 0;
    int m_canvasW = 0;
    int m_canvasH = 0;
    uint32_t m_frameTableOff = 0;

    std::vector<Sf2AnimRecord> m_anims;
    std::unordered_map<uint32_t, Sf2DecodedFrame> m_frames;
};

} // namespace hsj
