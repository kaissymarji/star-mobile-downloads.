// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <string>

namespace v200p2 {

inline std::wstring utf8_to_wide(const std::string &value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                            value.data(), static_cast<int>(value.size()),
                                            nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), &result[0], length) != length)
        return {};
    return result;
}

inline std::string wide_to_utf8(const std::wstring &value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                            value.data(), static_cast<int>(value.size()),
                                            nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), &result[0], length,
                            nullptr, nullptr) != length) return {};
    return result;
}

} // namespace v200p2
