#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

namespace hsj {

inline bool range_within(uint64_t off, uint64_t len, size_t maxBytes) {
    const uint64_t limit = static_cast<uint64_t>(maxBytes);
    return off <= limit && len <= (limit - off);
}

inline std::wstring utf8_to_wstring(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return std::wstring(utf8.begin(), utf8.end());
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::string lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string normalize_slashes(std::string s) {
    for (char& c : s) {
        if (c == '/') c = '\\';
    }
    return s;
}

constexpr std::array<uint32_t, 256> make_crc32_table() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    return table;
}

inline uint32_t crc32_bytes(const uint8_t* data, size_t len) {
    static constexpr std::array<uint32_t, 256> kTable = make_crc32_table();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = kTable[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

inline bool validate_pe32_header(
    const uint8_t* imageBase,
    size_t imageSize,
    const IMAGE_NT_HEADERS32*& outNt,
    std::string* outReason = nullptr) {
    if (!imageBase || imageSize < sizeof(IMAGE_DOS_HEADER)) {
        if (outReason) *outReason = "Invalid PE image buffer";
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        !range_within(static_cast<uint64_t>(dos->e_lfanew), sizeof(IMAGE_NT_HEADERS32), imageSize)) {
        if (outReason) *outReason = "Invalid DOS/PE header";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(imageBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        if (outReason) *outReason = "Binary is not PE32 x86";
        return false;
    }
    outNt = nt;
    return true;
}

inline bool map_rva_to_offset(
    const IMAGE_NT_HEADERS32* nt,
    size_t imageSize,
    uint32_t rva,
    size_t len,
    bool isDiskLayout,
    size_t& outOffset) {
    if (!isDiskLayout) {
        if (!range_within(rva, len, imageSize)) return false;
        outOffset = rva;
        return true;
    }
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const uint32_t secStart = sec[i].VirtualAddress;
        const uint32_t secSpan = std::max(sec[i].Misc.VirtualSize, sec[i].SizeOfRawData);
        if (rva >= secStart) {
            const uint64_t delta = static_cast<uint64_t>(rva - secStart);
            if (delta + static_cast<uint64_t>(len) <= static_cast<uint64_t>(secSpan)) {
                if (delta + static_cast<uint64_t>(len) > static_cast<uint64_t>(sec[i].SizeOfRawData)) return false;
                const uint64_t fileOff = static_cast<uint64_t>(sec[i].PointerToRawData) + delta;
                if (!range_within(fileOff, len, imageSize)) return false;
                outOffset = static_cast<size_t>(fileOff);
                return true;
            }
        }
    }
    return false;
}

struct JsonCursor {
    const std::string& src;
    size_t pos = 0;

    void skip_ws() {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) {
            ++pos;
        }
    }

    bool consume(char ch) {
        skip_ws();
        if (pos < src.size() && src[pos] == ch) {
            ++pos;
            return true;
        }
        return false;
    }

    bool parse_string(std::string& out) {
        skip_ws();
        if (pos >= src.size() || src[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < src.size()) {
            const char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= src.size()) return false;
                const char esc = src[pos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > src.size()) return false;
                        unsigned int cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            const char h = src[pos++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
                            else return false;
                        }
                        if (cp < 0x80u) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        }
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool skip_value() {
        skip_ws();
        if (pos >= src.size()) return false;
        const char c = src[pos];
        if (c == '"') {
            std::string dummy;
            return parse_string(dummy);
        }
        if (c == '{') {
            ++pos;
            if (consume('}')) return true;
            while (true) {
                std::string k;
                if (!parse_string(k) || !consume(':') || !skip_value()) return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos;
            if (consume(']')) return true;
            while (true) {
                if (!skip_value()) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        const size_t start = pos;
        while (pos < src.size() && !std::isspace(static_cast<unsigned char>(src[pos])) &&
               src[pos] != ',' && src[pos] != '}' && src[pos] != ']') {
            ++pos;
        }
        return pos > start;
    }

    bool parse_int(int& out) {
        skip_ws();
        if (pos >= src.size()) return false;
        const size_t start = pos;
        if (src[pos] == '-' || src[pos] == '+') ++pos;
        const size_t digitsStart = pos;
        while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
            ++pos;
        }
        if (pos == digitsStart) {
            pos = start;
            return false;
        }
        char* end = nullptr;
        errno = 0;
        const std::string token = src.substr(start, pos - start);
        const long val = std::strtol(token.c_str(), &end, 10);
        if (errno == ERANGE || end == token.c_str() || *end != '\0' || val < INT_MIN || val > INT_MAX) {
            return false;
        }
        out = static_cast<int>(val);
        return true;
    }

    bool parse_uint32(uint32_t& out) {
        skip_ws();
        if (pos >= src.size()) return false;
        const size_t start = pos;
        while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
            ++pos;
        }
        if (pos == start) return false;
        char* end = nullptr;
        errno = 0;
        const std::string token = src.substr(start, pos - start);
        const unsigned long val = std::strtoul(token.c_str(), &end, 10);
        if (errno == ERANGE || end == token.c_str() || *end != '\0') {
            return false;
        }
        out = static_cast<uint32_t>(val);
        return true;
    }

    bool parse_bool(bool& out) {
        skip_ws();
        if (src.compare(pos, 4, "true") == 0) {
            pos += 4;
            out = true;
            return true;
        }
        if (src.compare(pos, 5, "false") == 0) {
            pos += 5;
            out = false;
            return true;
        }
        return false;
    }
};

inline bool parse_hex_u32(const std::string& s, uint32_t& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, 0);
    if (end == s.c_str() || *end != '\0') return false;
    out = static_cast<uint32_t>(val);
    return true;
}

inline bool parse_hex_byte_pair(const char* p, uint8_t& out) {
    if (!p) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    const int hi = nib(p[0]);
    const int lo = nib(p[1]);
    if (hi < 0 || lo < 0) return false;
    out = static_cast<uint8_t>((hi << 4) | lo);
    return true;
}

inline bool is_readable_memory_range(const void* ptr, size_t bytes) {
    if (!ptr || bytes == 0u) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    size_t pos = 0;
    while (pos < bytes) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(start + pos), &mbi, sizeof(mbi)) == 0 ||
            mbi.State != MEM_COMMIT) {
            return false;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        const bool readable = (prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
                               prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
        if (!readable || (mbi.Protect & PAGE_GUARD) != 0) {
            return false;
        }
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const size_t avail = static_cast<size_t>(regionEnd - (start + pos));
        pos += std::min(bytes - pos, avail);
    }
    return true;
}

inline HMODULE load_game_dll(const std::string& exeDirUtf8, const wchar_t* dllName) {
    if (!dllName) return nullptr;
    if (!exeDirUtf8.empty()) {
        const std::wstring full = utf8_to_wstring(exeDirUtf8) + L"\\" + dllName;
        if (HMODULE mod = LoadLibraryW(full.c_str())) {
            return mod;
        }
    }
    return LoadLibraryW(dllName);
}

class RuntimeLogger {
public:
    static RuntimeLogger& instance() {
        static auto* inst = new RuntimeLogger();
        return *inst;
    }

    void set_log_path(const std::wstring& path) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_path = path;
        if (!m_path.empty()) {
            std::ofstream ofs(m_path.c_str(), std::ios::binary | std::ios::trunc);
        }
    }

    void logf(const char* fmt, ...) {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);

        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_path.empty()) return;
        std::ofstream ofs(m_path.c_str(), std::ios::binary | std::ios::app);
        if (ofs) {
            ofs << "[hsj] " << buf << "\n";
        }
    }

private:
    std::mutex m_mutex;
    std::wstring m_path;
};

} // namespace hsj
