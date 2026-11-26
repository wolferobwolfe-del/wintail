/*
 * util.h - small Win32 helpers shared by tail, more and less.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#ifndef LW_UTIL_H
#define LW_UTIL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <algorithm>

#include "version.h"

namespace lw {

/* ---- string conversion ------------------------------------------------ */

inline std::string to_utf8(const wchar_t *w, int len = -1)
{
    if (!w) return std::string();
    if (len == 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, len, &s[0], n, nullptr, nullptr);
    if (len == -1 && !s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
inline std::string to_utf8(const std::wstring &w) { return to_utf8(w.c_str(), (int)w.size()); }

inline std::wstring from_utf8(const char *s, int len = -1)
{
    if (!s) return std::wstring();
    if (len == 0) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, &w[0], n);
    if (len == -1 && !w.empty() && w.back() == L'\0') w.pop_back();
    return w;
}
inline std::wstring from_utf8(const std::string &s) { return from_utf8(s.data(), (int)s.size()); }

/* ---- handles & output ------------------------------------------------- */

inline bool is_console(HANDLE h)
{
    DWORD mode;
    return h != INVALID_HANDLE_VALUE && h != nullptr && GetConsoleMode(h, &mode) != 0;
}

/* Write raw bytes to a handle.  Returns false on failure (e.g. broken pipe). */
inline bool write_all(HANDLE h, const char *p, size_t n)
{
    while (n > 0) {
        DWORD chunk = (DWORD)(n > 0x10000000 ? 0x10000000 : n), wrote = 0;
        if (!WriteFile(h, p, chunk, &wrote, nullptr) || wrote == 0) return false;
        p += wrote; n -= wrote;
    }
    return true;
}

/* Write UTF-8 text to a handle, using WriteConsoleW when it is a console
 * so that non-ASCII text shows correctly regardless of the code page. */
inline bool write_text(HANDLE h, const std::string &s)
{
    if (s.empty()) return true;
    if (is_console(h)) {
        std::wstring w = from_utf8(s);
        const wchar_t *p = w.c_str();
        size_t n = w.size();
        while (n > 0) {
            DWORD chunk = (DWORD)(n > 8192 ? 8192 : n), wrote = 0;
            if (!WriteConsoleW(h, p, chunk, &wrote, nullptr) || wrote == 0) return false;
            p += wrote; n -= wrote;
        }
        return true;
    }
    return write_all(h, s.data(), s.size());
}

inline void out(const std::string &s) { write_text(GetStdHandle(STD_OUTPUT_HANDLE), s); }
inline void err(const std::string &s) { write_text(GetStdHandle(STD_ERROR_HANDLE), s); }

inline std::string format(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return std::string();
    if ((size_t)n < sizeof buf) return std::string(buf, (size_t)n);
    std::string s((size_t)n + 1, '\0');
    va_start(ap, fmt);
    vsnprintf(&s[0], s.size(), fmt, ap);
    va_end(ap);
    s.resize((size_t)n);
    return s;
}

/* Human readable message for a Win32 error code, mapped to the familiar
 * Unix wording for the common cases. */
inline std::string win_error(DWORD code)
{
    switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_NETPATH:      return "No such file or directory";
    case ERROR_ACCESS_DENIED:    return "Permission denied";
    case ERROR_SHARING_VIOLATION:return "File is in use by another process";
    case ERROR_DIRECTORY:        return "Is a directory";
    case ERROR_BROKEN_PIPE:      return "Broken pipe";
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:      return "Cannot allocate memory";
    default: break;
    }
    wchar_t *msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                             FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, 0, (LPWSTR)&msg, 0, nullptr);
    std::string s;
    if (n && msg) {
        s = to_utf8(msg);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.'))
            s.pop_back();
    } else {
        s = format("Windows error %lu", (unsigned long)code);
    }
    if (msg) LocalFree(msg);
    return s;
}

/* ---- program information ---------------------------------------------- */

inline const char *arch_name() { return sizeof(void *) == 8 ? "64-bit" : "32-bit"; }

inline std::string version_text(const char *prog, const char *desc)
{
    std::string s;
    s += format("%s %s (%s) - %s\n", prog, LW_FILEVER_STR, arch_name(), desc);
    s += LW_COPYRIGHT "\n";
    s += LW_WRITTEN_BY "\n";
    s += LW_SUPPORT "\n";
    s += "Built " LW_BUILD_STAMP "\n";
    return s;
}

/* ---- command line ------------------------------------------------------- */

/* Expand Unix-style wildcards (* and ?) in file arguments, because the
 * Windows command shell does not do it for us.  Arguments without a match
 * are kept as-is so the program can report a sensible error. */
inline std::vector<std::wstring> expand_wildcards(const std::vector<std::wstring> &in)
{
    std::vector<std::wstring> outv;
    for (const auto &a : in) {
        if (a.find_first_of(L"*?") == std::wstring::npos) { outv.push_back(a); continue; }
        size_t slash = a.find_last_of(L"\\/:");
        std::wstring dir = slash == std::wstring::npos ? L"" : a.substr(0, slash + 1);
        std::vector<std::wstring> matches;
        WIN32_FIND_DATAW fd;
        HANDLE fh = FindFirstFileW(a.c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                matches.push_back(dir + fd.cFileName);
            } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
        if (matches.empty()) outv.push_back(a);
        else {
            std::sort(matches.begin(), matches.end(), [](const std::wstring &x, const std::wstring &y) {
                return _wcsicmp(x.c_str(), y.c_str()) < 0;
            });
            outv.insert(outv.end(), matches.begin(), matches.end());
        }
    }
    return outv;
}

/* Parse a decimal number with an optional size suffix, GNU style:
 * b=512, kB=1000, K/KiB=1024, MB=1000^2, M/MiB=1024^2, GB, G/GiB ...
 * Returns false on syntax error. */
inline bool parse_size(const std::string &s, unsigned long long &val)
{
    if (s.empty()) return false;
    size_t i = 0;
    unsigned long long v = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        unsigned long long nv = v * 10 + (unsigned)(s[i] - '0');
        if (nv / 10 != v) { v = ~0ULL; } else v = nv;
        ++i;
    }
    if (i == 0) return false;
    std::string suf = s.substr(i);
    unsigned long long mul = 1;
    if (suf.empty()) mul = 1;
    else if (suf == "b") mul = 512;
    else {
        char c = (char)toupper((unsigned char)suf[0]);
        const char *units = "KMGTPE";
        const char *u = strchr(units, c);
        if (!u || c == 0) return false;
        int power = (int)(u - units) + 1;
        std::string rest = suf.substr(1);
        unsigned long long base;
        if (rest.empty() || rest == "iB") base = 1024;
        else if (rest == "B") base = 1000;
        else return false;
        if (c == 'K' && suf[0] == 'k' && rest.empty()) base = 1024; /* "k" == K */
        for (int p = 0; p < power; ++p) mul *= base;
    }
    if (v != 0 && mul > (~0ULL) / v) val = ~0ULL;
    else val = v * mul;
    return true;
}

} /* namespace lw */

#endif
