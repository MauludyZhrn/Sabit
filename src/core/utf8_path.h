#ifndef SABIT_CORE_UTF8_PATH_H
#define SABIT_CORE_UTF8_PATH_H

#include <filesystem>
#include <string>
#include <string_view>

namespace sabit::core {

// Convert a UTF-8 std::string_view into a native std::filesystem::path.
// On Windows (MinGW-w64 / MSVC), std::filesystem::path(std::string) interprets
// narrow bytes as the active ANSI code page (CP_ACP), corrupting non-ASCII paths.
// Using C++20 char8_t decodes UTF-8 directly into UTF-16 wchar_t paths so
// std::ifstream / std::ofstream / std::filesystem APIs handle Unicode cleanly.
inline std::filesystem::path utf8_to_path(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    try {
        std::u8string_view u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
        return std::filesystem::path(u8);
    } catch (...) {
        // Fallback if input contains legacy non-UTF-8 bytes
        return std::filesystem::path(std::string(utf8));
    }
}

// Convert a native std::filesystem::path back to a UTF-8 std::string.
inline std::string path_to_utf8(const std::filesystem::path& p) {
    if (p.empty()) {
        return {};
    }
    try {
        std::u8string u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    } catch (...) {
        return p.string();
    }
}

// Convert a UTF-8 std::string_view to native std::wstring (UTF-16 on Windows).
inline std::wstring utf8_to_wstring(std::string_view utf8) {
    return utf8_to_path(utf8).wstring();
}

} // namespace sabit::core

#endif // SABIT_CORE_UTF8_PATH_H
