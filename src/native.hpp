#pragma once

#include <windows.h>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

namespace turbo {

inline std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int length = static_cast<int>(value.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, nullptr, 0, nullptr, nullptr);
    if (!size) throw std::runtime_error("Invalid UTF-16 text.");
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, result.data(), size, nullptr, nullptr);
    return result;
}

inline std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const int length = static_cast<int>(value.size());
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, nullptr, 0);
    if (!size) throw std::runtime_error("Invalid UTF-8 text.");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, result.data(), size);
    return result;
}

inline std::string failure_message(std::string_view action, HRESULT code) {
    wchar_t message[512]{};
    const DWORD count = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), 0, message, static_cast<DWORD>(std::size(message)), nullptr);
    std::string result(action);
    char hex[16];
    sprintf_s(hex, "0x%08lX", static_cast<unsigned long>(code));
    result += " (";
    result += hex;
    result += ')';
    if (count) {
        std::wstring_view detail(message, count);
        const auto last = detail.find_last_not_of(L"\r\n ");
        if (last != std::wstring_view::npos) result += " " + utf8(detail.substr(0, last + 1));
    }
    return result;
}

inline void check(HRESULT result, std::string_view action) {
    if (FAILED(result)) throw std::runtime_error(failure_message(action, result));
}

inline void check_win(BOOL result, std::string_view action) {
    if (result) return;
    const DWORD error = GetLastError();
    check(error ? HRESULT_FROM_WIN32(error) : E_FAIL, action);
}

} // namespace turbo
