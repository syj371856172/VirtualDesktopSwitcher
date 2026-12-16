#pragma once
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <string>

#include "util/ConfigIni.h"

inline HANDLE InitLogFile() {
    std::wstring p = GetAppDataDir();
    if (p.empty()) { return INVALID_HANDLE_VALUE; }
    p += L"\\log.txt";

    bool   needsTruncate = false;
    HANDLE f             = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size;
        needsTruncate = (GetFileSizeEx(f, &size) != 0) && size.QuadPart > static_cast<LONGLONG>(32 * 1024);
        CloseHandle(f);
    }

    return CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                       nullptr, needsTruncate ? CREATE_ALWAYS : OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}

inline void Log(const std::wstring &msg) {
    static HANDLE            h    = InitLogFile();
    static std::atomic_flag  lock = ATOMIC_FLAG_INIT;

    if (h == INVALID_HANDLE_VALUE) { return; }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t prefix[64]{};
    std::swprintf(prefix, 64, L"[%02u:%02u:%02u.%03u][T%05lu] ",
                  static_cast<unsigned>(st.wHour),
                  static_cast<unsigned>(st.wMinute),
                  static_cast<unsigned>(st.wSecond),
                  static_cast<unsigned>(st.wMilliseconds),
                  static_cast<unsigned long>(GetCurrentThreadId()));

    auto wide = std::wstring(prefix) + msg + L"\r\n";
    int  len  = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len > 0) {
        std::string utf8(static_cast<size_t>(len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), len, nullptr, nullptr);

        while (lock.test_and_set(std::memory_order_acquire)) { Sleep(0); }
        WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), nullptr, nullptr);
        lock.clear(std::memory_order_release);
    }
}