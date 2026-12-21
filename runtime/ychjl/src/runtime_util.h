#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>

namespace ychjl {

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

class RuntimeLogger {
public:
    static RuntimeLogger& instance() {
        static auto* inst = new RuntimeLogger();
        return *inst;
    }

    void set_log_path(const std::wstring& path) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_path = path;
        const size_t copyLen = std::min(path.size(), std::size(s_crashLogPath) - 1u);
        std::wmemcpy(s_crashLogPath, path.data(), copyLen);
        s_crashLogPath[copyLen] = L'\0';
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
            ofs << "[ychjl] " << buf << "\n";
        }
    }

    const std::wstring& log_path() const { return m_path; }

    void install_crash_logger() {
        static std::atomic<bool> s_installed{false};
        if (s_installed.exchange(true, std::memory_order_acq_rel)) return;
        s_prevFilter = SetUnhandledExceptionFilter(&unhandled_filter);
    }

    static void write_crash_record(const wchar_t* path, EXCEPTION_POINTERS* ep) {
        if (!path || path[0] == L'\0' || !ep || !ep->ExceptionRecord) return;
        HANDLE h = CreateFileW(
            path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        char line[512] = {};
        void* faultAddr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE mod = nullptr;
        char modName[64] = "unknown";
        DWORD rva = 0;
        if (GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(faultAddr), &mod) && mod) {
            rva = static_cast<DWORD>(
                reinterpret_cast<uintptr_t>(faultAddr) - reinterpret_cast<uintptr_t>(mod));
            char fullMod[MAX_PATH] = {};
            const DWORD mlen = GetModuleFileNameA(mod, fullMod, static_cast<DWORD>(std::size(fullMod)));
            if (mlen > 0 && mlen < static_cast<DWORD>(std::size(fullMod))) {
                const char* base = fullMod;
                for (const char* p = fullMod; *p; ++p) {
                    if (*p == '\\' || *p == '/') base = p + 1;
                }
                std::snprintf(modName, sizeof(modName), "%s", base);
            }
        }
        int len = 0;
#if defined(_M_IX86)
        const CONTEXT* c = ep->ContextRecord;
        len = std::snprintf(
            line, sizeof(line),
            "[ychjl] UNHANDLED EXCEPTION code=0x%08lX addr=%p mod=%s+0x%08lX "
            "EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX ESI=%08lX EDI=%08lX EBP=%08lX ESP=%08lX EIP=%08lX\r\n",
            static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode), faultAddr, modName,
            static_cast<unsigned long>(rva),
            c ? static_cast<unsigned long>(c->Eax) : 0ul,
            c ? static_cast<unsigned long>(c->Ebx) : 0ul,
            c ? static_cast<unsigned long>(c->Ecx) : 0ul,
            c ? static_cast<unsigned long>(c->Edx) : 0ul,
            c ? static_cast<unsigned long>(c->Esi) : 0ul,
            c ? static_cast<unsigned long>(c->Edi) : 0ul,
            c ? static_cast<unsigned long>(c->Ebp) : 0ul,
            c ? static_cast<unsigned long>(c->Esp) : 0ul,
            c ? static_cast<unsigned long>(c->Eip) : 0ul);
#else
        len = std::snprintf(
            line, sizeof(line),
            "[ychjl] UNHANDLED EXCEPTION code=0x%08lX addr=%p mod=%s+0x%08lX\r\n",
            static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode), faultAddr, modName,
            static_cast<unsigned long>(rva));
#endif
        if (len > 0) {
            DWORD written = 0;
            WriteFile(h, line, static_cast<DWORD>(std::min<int>(len, static_cast<int>(sizeof(line) - 1))), &written, nullptr);
            FlushFileBuffers(h);
        }
        CloseHandle(h);
    }

private:
    static inline LPTOP_LEVEL_EXCEPTION_FILTER s_prevFilter = nullptr;
    static inline wchar_t s_crashLogPath[1024] = {};

    static LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep) {
        write_crash_record(s_crashLogPath, ep);
        return s_prevFilter ? s_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
    }

    std::mutex m_mutex;
    std::wstring m_path;
};

#if defined(_MSC_VER)
inline bool call_seh_thunk(void (*thunk)(void*), void* ctx) {
    __try {
        thunk(ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#else
struct SehFrame {
    void* buf[5];
};

inline SehFrame*& active_seh_frame_slot() {
    thread_local SehFrame* slot = nullptr;
    return slot;
}

inline LONG CALLBACK ychjl_veh_seh_handler(EXCEPTION_POINTERS* ep) {
    SehFrame* target = active_seh_frame_slot();
    if (!target || !ep || !ep->ExceptionRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_IN_PAGE_ERROR ||
        code == EXCEPTION_DATATYPE_MISALIGNMENT ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_PRIV_INSTRUCTION ||
        code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED) {
        __builtin_longjmp(target->buf, 1);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

inline bool ensure_veh_seh_installed() {
    static std::atomic<int> s_state{0};
    const int cur = s_state.load(std::memory_order_acquire);
    if (cur == 2) return true;
    int expected = 0;
    if (s_state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        const bool ok = (AddVectoredExceptionHandler(1, ychjl_veh_seh_handler) != nullptr);
        s_state.store(ok ? 2 : 0, std::memory_order_release);
        return ok;
    }
    int st = s_state.load(std::memory_order_acquire);
    while (st == 1) {
        YieldProcessor();
        st = s_state.load(std::memory_order_acquire);
    }
    return st == 2;
}

inline void* read_x86_seh_head() {
    void* head = nullptr;
    __asm__ volatile("movl %%fs:0, %0" : "=r"(head));
    return head;
}

inline void write_x86_seh_head(void* head) {
    __asm__ volatile("movl %0, %%fs:0" : : "r"(head) : "memory");
}

struct SehScopeGuard {
    SehFrame* prevSlot;
    void* savedFs0;
    ~SehScopeGuard() {
        active_seh_frame_slot() = prevSlot;
        write_x86_seh_head(savedFs0);
    }
};

inline bool call_seh_thunk(void (*thunk)(void*), void* ctx) {
    if (!ensure_veh_seh_installed()) return false;
    SehFrame frame{};
    SehFrame*& slot = active_seh_frame_slot();
    void* savedFs0 = read_x86_seh_head();
    SehScopeGuard guard{slot, savedFs0};
    slot = &frame;
    if (__builtin_setjmp(frame.buf) == 0) {
        thunk(ctx);
        return true;
    }
    return false;
}
#endif

template <typename Fn>
inline bool run_seh(Fn&& fn) {
    auto thunk = [](void* ctx) {
        (*static_cast<Fn*>(ctx))();
    };
    return call_seh_thunk(thunk, &fn);
}

} // namespace ychjl
