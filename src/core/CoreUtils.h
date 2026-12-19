#pragma once

#include <Windows.h>
#include <cstdio>
#include <string>

namespace brink
{

inline std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline std::string FormatWin32Error(DWORD err)
{
    char buf[256]{};
    const DWORD len = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, 0, buf, static_cast<DWORD>(sizeof(buf) - 1), nullptr);
    if (len == 0) { std::snprintf(buf, sizeof(buf), "Win32 error %lu", static_cast<unsigned long>(err)); return buf; }
    std::string msg(buf, len);
    while (!msg.empty() && (msg.back() == '\r' || msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
    return msg;
}

inline bool FlushFileToDisk(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const BOOL ok = FlushFileBuffers(h);
    CloseHandle(h);
    return ok != FALSE;
}

inline bool AtomicReplaceFile(const std::wstring& tmpPath, const std::wstring& targetPath, std::string* outError = nullptr)
{
    FlushFileToDisk(tmpPath);
    const bool exists = (GetFileAttributesW(targetPath.c_str()) != INVALID_FILE_ATTRIBUTES);
    const BOOL ok = exists
        ? ReplaceFileW(targetPath.c_str(), tmpPath.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)
        : MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok)
    {
        if (outError) *outError = "Atomic replace failed: " + FormatWin32Error(GetLastError());
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

} // namespace brink
