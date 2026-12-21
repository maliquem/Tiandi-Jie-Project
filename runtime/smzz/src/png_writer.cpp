#include "png_writer.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace smzz {
namespace {

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = kTable[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void write_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    push_be32(out, static_cast<uint32_t>(len));
    const size_t typePos = out.size();
    out.insert(out.end(), reinterpret_cast<const uint8_t*>(type), reinterpret_cast<const uint8_t*>(type) + 4);
    if (len > 0) {
        out.insert(out.end(), data, data + len);
    }
    const uint32_t crc = crc32_update(0, out.data() + typePos, 4 + len);
    push_be32(out, crc);
}

std::filesystem::path utf8_to_path(const std::string& utf8) {
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return std::filesystem::path(utf8);
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), needed);
    return std::filesystem::path(wide);
}

} // namespace

bool write_rgba8_png(const std::string& path, int width, int height, const uint8_t* rgba8) {
    if (path.empty() || width <= 0 || height <= 0 || !rgba8) return false;

    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    const size_t rawSize = (rowBytes + 1u) * static_cast<size_t>(height);

    // Build raw PNG scanlines (filter type 0 per row) + Adler-32 checksum.
    std::vector<uint8_t> raw;
    raw.reserve(rawSize);
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (int y = 0; y < height; ++y) {
        raw.push_back(0u);
        s1 = (s1 + 0u) % 65521u;
        s2 = (s2 + s1) % 65521u;
        const uint8_t* row = rgba8 + static_cast<size_t>(y) * rowBytes;
        raw.insert(raw.end(), row, row + rowBytes);
        for (size_t i = 0; i < rowBytes; ++i) {
            s1 += row[i];
            if (s1 >= 65521u) s1 -= 65521u;
            s2 += s1;
            if (s2 >= 65521u) s2 -= 65521u;
        }
    }

    // Wrap raw scanlines in zlib stored (uncompressed) DEFLATE blocks (max 65535 bytes/block).
    std::vector<uint8_t> zlib;
    zlib.reserve(raw.size() + (raw.size() / 65535u + 1u) * 5u + 6u);
    zlib.push_back(0x78u); // CMF: deflate, 32K window
    zlib.push_back(0x01u); // FLG: no preset dict, check bits valid (0x7801 % 31 == 0)

    size_t offset = 0;
    while (offset < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - offset);
        const bool isFinal = (offset + chunk) >= raw.size();
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlib.push_back(isFinal ? 0x01u : 0x00u);
        zlib.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zlib.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                    raw.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        offset += chunk;
    }
    push_be32(zlib, (s2 << 16) | s1);

    static constexpr uint8_t kSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> png;
    png.reserve(8 + 25 + 12 + zlib.size() + 12);
    png.insert(png.end(), std::begin(kSig), std::end(kSig));

    std::vector<uint8_t> ihdr;
    ihdr.reserve(13);
    push_be32(ihdr, static_cast<uint32_t>(width));
    push_be32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // RGBA
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    write_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    write_chunk(png, "IDAT", zlib.data(), zlib.size());
    write_chunk(png, "IEND", nullptr, 0);

    std::ofstream ofs(utf8_to_path(path), std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

namespace {

void put_u16_le(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void put_u32_le(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void put_u64_le(uint8_t* dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

void put_f32_le(uint8_t* dst, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    put_u32_le(dst, bits);
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (char c : s) {
        if (c == '\\') out.append("\\\\");
        else if (c == '"') out.append("\\\"");
        else if (c == '\n') out.append("\\n");
        else if (c == '\r') out.append("\\r");
        else if (c == '\t') out.append("\\t");
        else out.push_back(c);
    }
    return out;
}

} // namespace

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
    size_t payloadBytes) {
    if (path.empty() || width == 0u || height == 0u || !pixels) return false;
    const uint64_t minPitch = static_cast<uint64_t>(width) * 4u;
    const uint32_t pitch = (rowPitchBytes == 0u) ? static_cast<uint32_t>(minPitch) : rowPitchBytes;
    if (static_cast<uint64_t>(pitch) < minPitch) return false;
    const uint64_t expectedBytes = static_cast<uint64_t>(pitch) * static_cast<uint64_t>(height);
    if (static_cast<uint64_t>(payloadBytes) < expectedBytes) return false;

    uint8_t hdr[64] = {};
    std::memcpy(hdr + 0, "RQABUF01", 8u);
    put_u32_le(hdr + 8, width);
    put_u32_le(hdr + 12, height);
    put_u32_le(hdr + 16, pitch);
    put_u16_le(hdr + 20, static_cast<uint16_t>(format));
    put_u16_le(hdr + 22, static_cast<uint16_t>(semantic));
    put_u32_le(hdr + 24, frameIndex);
    put_f32_le(hdr + 28, scaleFactor);
    put_f32_le(hdr + 32, 0.0f);
    put_f32_le(hdr + 36, 0.0f);
    put_u32_le(hdr + 40, flags);
    put_u32_le(hdr + 44, 0u);
    put_u64_le(hdr + 48, expectedBytes);
    put_u64_le(hdr + 56, 0u);

    std::ofstream ofs(utf8_to_path(path), std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    ofs.write(reinterpret_cast<const char*>(pixels), static_cast<std::streamsize>(expectedBytes));
    return ofs.good();
}

bool write_qa_manifest_json(
    const std::string& manifestPath,
    const std::string& sceneId,
    const std::string& binaryPathUtf8,
    const std::vector<QaDumpFrameEntry>& frames) {
    if (manifestPath.empty()) return false;
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"schema_version\": 1,\n";
    oss << "  \"project_id\": \"smzz\",\n";
    if (!binaryPathUtf8.empty()) {
        oss << "  \"binary_path\": \"" << json_escape(binaryPathUtf8) << "\",\n";
    }
    oss << "  \"scene_id\": \"" << json_escape(sceneId) << "\",\n";
    oss << "  \"scene_static\": false,\n";
    oss << "  \"backend\": \"d3d11\",\n";
    oss << "  \"frames\": [\n";
    for (size_t i = 0; i < frames.size(); ++i) {
        const auto& f = frames[i];
        oss << "    {\n";
        oss << "      \"frame_index\": " << f.frameIndex << ",\n";
        oss << "      \"buffers\": {\n";
        if (!f.nativeRqabufRel.empty()) {
            oss << "        \"native_1x\": \"" << f.nativeRqabufRel << "\",\n";
        }
        oss << "        \"final\": \"" << f.finalRqabufRel << "\"\n";
        oss << "      }\n";
        oss << "    }" << (i + 1 < frames.size() ? "," : "") << "\n";
    }
    oss << "  ]\n";
    oss << "}\n";

    const std::filesystem::path dstPath = utf8_to_path(manifestPath);
    const std::filesystem::path tmpPath = utf8_to_path(manifestPath + ".tmp");
    const std::string body = oss.str();
    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }
    if (!MoveFileExW(tmpPath.c_str(), dstPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

} // namespace smzz
