/* Minimal Win32 API shim so the tools' logic can be unit-tested natively on
 * Linux.  Test-only; not part of the shipped programs. */
#pragma once
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <glob.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <wchar.h>
#include <wctype.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <string>
#include <vector>

typedef void *HANDLE;
typedef unsigned long DWORD;
typedef int BOOL;
typedef unsigned int UINT;
typedef wchar_t *LPWSTR;
typedef const wchar_t *LPCWSTR;
typedef unsigned short WORD;
typedef long long LONGLONG;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define WINAPI
#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(long)-1)
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#define CP_UTF8 65001
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_OUTOFMEMORY 14
#define ERROR_SHARING_VIOLATION 32
#define ERROR_BAD_NETPATH 53
#define ERROR_INVALID_NAME 123
#define ERROR_BROKEN_PIPE 109
#define ERROR_DIRECTORY 267
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_FLAG_SEQUENTIAL_SCAN 0
#define GENERIC_READ 0x80000000
#define GENERIC_WRITE 0x40000000
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SHARE_DELETE 4
#define OPEN_EXISTING 3
#define FILE_BEGIN 0
#define FILE_TYPE_DISK 1
#define FILE_TYPE_CHAR 2
#define FILE_TYPE_PIPE 3
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define MAXIMUM_WAIT_OBJECTS 64
#define SYNCHRONIZE 0x100000
#define MAX_PATH 260
#define FILE_NOTIFY_CHANGE_SIZE 8
#define FILE_NOTIFY_CHANGE_LAST_WRITE 16
#define FILE_NOTIFY_CHANGE_FILE_NAME 1
#define ENABLE_PROCESSED_OUTPUT 1
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 4
#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x100
#define FORMAT_MESSAGE_FROM_SYSTEM 0x1000
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200

static thread_local DWORD shim_err = 0;
inline DWORD GetLastError() { return shim_err; }
inline DWORD map_errno(int e) { return e == ENOENT ? ERROR_FILE_NOT_FOUND : e == EACCES ? ERROR_ACCESS_DENIED : e == EPIPE ? ERROR_BROKEN_PIPE : 1000 + e; }

inline HANDLE fd2h(int fd) { return (HANDLE)(long)(fd + 1); }
inline int h2fd(HANDLE h) { return (int)(long)h - 1; }

inline HANDLE GetStdHandle(DWORD n) { return fd2h(n == STD_INPUT_HANDLE ? 0 : n == STD_OUTPUT_HANDLE ? 1 : 2); }
#define SHIM_CONIN ((HANDLE)(long)0x7777)
inline BOOL GetConsoleMode(HANDLE h, DWORD *m) { *m = 0; if (h == SHIM_CONIN) return TRUE; if (getenv("SHIM_CONSOLE_OUT") && h2fd(h) == 1) return TRUE; return getenv("SHIM_TTY") && isatty(h2fd(h)); }
inline BOOL SetConsoleMode(HANDLE, DWORD) { return TRUE; }
inline UINT GetConsoleOutputCP() { return 437; }
inline BOOL SetConsoleOutputCP(UINT) { return TRUE; }
inline BOOL SetConsoleCtrlHandler(BOOL (*)(DWORD), BOOL) { return TRUE; }
inline void ExitProcess(UINT c) { fflush(stdout); _exit((int)c); }

/* UTF-8 <-> UTF-32 (wchar_t is 32-bit here) */
inline int WideCharToMultiByte(UINT, DWORD, const wchar_t *w, int len, char *out, int outn, const char *, BOOL *)
{
    std::string s;
    if (len < 0) len = (int)wcslen(w) + 1;
    for (int i = 0; i < len; ++i) {
        unsigned c = (unsigned)w[i];
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
        else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 63)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    }
    if (out) memcpy(out, s.data(), std::min<size_t>(s.size(), (size_t)outn));
    return (int)s.size();
}
inline int MultiByteToWideChar(UINT, DWORD, const char *s, int len, wchar_t *out, int outn)
{
    if (len < 0) len = (int)strlen(s) + 1;
    std::vector<wchar_t> w;
    for (int i = 0; i < len;) {
        unsigned char c = (unsigned char)s[i];
        unsigned cp; int extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 31; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 15; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 7; extra = 3; }
        else { cp = 0xFFFD; extra = 0; }
        ++i;
        for (int k = 0; k < extra && i < len; ++k, ++i) cp = (cp << 6) | ((unsigned char)s[i] & 63);
        w.push_back((wchar_t)cp);
    }
    if (out) memcpy(out, w.data(), std::min<size_t>(w.size(), (size_t)outn) * sizeof(wchar_t));
    return (int)w.size();
}
inline std::string shim_nar(const wchar_t *w) { int n = WideCharToMultiByte(0, 0, w, -1, nullptr, 0, nullptr, nullptr); std::string s(n, 0); WideCharToMultiByte(0, 0, w, -1, &s[0], n, nullptr, nullptr); if (!s.empty() && s.back() == 0) s.pop_back(); return s; }

inline BOOL WriteFile(HANDLE h, const void *p, DWORD n, DWORD *w, void *)
{
    ssize_t r = write(h2fd(h), p, n);
    if (r < 0) { shim_err = map_errno(errno); return FALSE; }
    *w = (DWORD)r; return TRUE;
}
inline BOOL WriteConsoleW(HANDLE h, const wchar_t *p, DWORD n, DWORD *w, void *)
{
    std::wstring ws(p, n);
    std::string s = shim_nar(ws.c_str());
    DWORD d; WriteFile(h, s.data(), (DWORD)s.size(), &d, nullptr);
    *w = n; return TRUE;
}
inline BOOL ReadFile(HANDLE h, void *p, DWORD n, DWORD *got, void *)
{
    ssize_t r = read(h2fd(h), p, n);
    if (r < 0) { shim_err = map_errno(errno); *got = 0; return FALSE; }
    *got = (DWORD)r; return TRUE;
}
inline DWORD FormatMessageW(DWORD, const void *, DWORD code, DWORD, LPWSTR buf, DWORD, void *)
{
    static wchar_t msg[64];
    swprintf(msg, 64, L"error %lu", code);
    *(wchar_t **)buf = msg; return (DWORD)wcslen(msg);
}
inline void *LocalFree(void *) { return nullptr; }
inline int _wcsicmp(const wchar_t *a, const wchar_t *b) { return wcscasecmp(a, b); }

inline DWORD GetFileAttributesW(LPCWSTR n)
{
    struct stat st;
    if (stat(shim_nar(n).c_str(), &st) != 0) { shim_err = map_errno(errno); return INVALID_FILE_ATTRIBUTES; }
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
inline HANDLE CreateFileW(LPCWSTR n, DWORD, DWORD, void *, DWORD, DWORD, HANDLE)
{
    if (wcscmp(n, L"CONIN$") == 0) return SHIM_CONIN;
    int fd = open(shim_nar(n).c_str(), O_RDONLY);
    if (fd < 0) { shim_err = map_errno(errno); return INVALID_HANDLE_VALUE; }
    return fd2h(fd);
}
inline BOOL CloseHandle(HANDLE h) { if (h == SHIM_CONIN) return TRUE; return close(h2fd(h)) == 0; }
inline DWORD GetFileType(HANDLE h) { struct stat st; if (fstat(h2fd(h), &st)) return 0; return S_ISREG(st.st_mode) ? FILE_TYPE_DISK : S_ISCHR(st.st_mode) ? FILE_TYPE_CHAR : FILE_TYPE_PIPE; }
typedef struct { DWORD dwVolumeSerialNumber, nFileIndexHigh, nFileIndexLow; } BY_HANDLE_FILE_INFORMATION;
inline BOOL GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION *bi)
{
    struct stat st; if (fstat(h2fd(h), &st)) return FALSE;
    bi->dwVolumeSerialNumber = (DWORD)st.st_dev; bi->nFileIndexHigh = (DWORD)(st.st_ino >> 32); bi->nFileIndexLow = (DWORD)st.st_ino; return TRUE;
}
inline BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER *li) { struct stat st; if (fstat(h2fd(h), &st)) return FALSE; li->QuadPart = st.st_size; return TRUE; }
inline BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER li, LARGE_INTEGER *, DWORD) { return lseek(h2fd(h), li.QuadPart, SEEK_SET) >= 0; }

typedef struct { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
inline void GetLocalTime(SYSTEMTIME *s) { struct timeval tv; gettimeofday(&tv, nullptr); struct tm t; localtime_r(&tv.tv_sec, &t); s->wYear = t.tm_year + 1900; s->wMonth = t.tm_mon + 1; s->wDay = t.tm_mday; s->wHour = t.tm_hour; s->wMinute = t.tm_min; s->wSecond = t.tm_sec; s->wMilliseconds = tv.tv_usec / 1000; }
inline DWORD GetFullPathNameW(LPCWSTR, DWORD, LPWSTR, LPWSTR *) { return 0; }  /* disables notifications -> polling */
inline HANDLE FindFirstChangeNotificationW(LPCWSTR, BOOL, DWORD) { return INVALID_HANDLE_VALUE; }
inline BOOL FindNextChangeNotification(HANDLE) { return TRUE; }
inline BOOL FindCloseChangeNotification(HANDLE) { return TRUE; }
inline DWORD WaitForMultipleObjects(DWORD, const HANDLE *, BOOL, DWORD ms) { usleep(ms * 1000); return WAIT_TIMEOUT; }
inline HANDLE OpenProcess(DWORD, BOOL, DWORD pid) { return (HANDLE)(long)(pid ? pid : 0); }

inline void Sleep(DWORD ms) { usleep(ms * 1000); }

typedef struct { DWORD dwFileAttributes; wchar_t cFileName[MAX_PATH]; } WIN32_FIND_DATAW;
struct ShimFind { glob_t g; size_t i; };
inline HANDLE FindFirstFileW(LPCWSTR pat, WIN32_FIND_DATAW *fd)
{
    ShimFind *f = new ShimFind(); f->i = 0;
    if (glob(shim_nar(pat).c_str(), 0, nullptr, &f->g) != 0 || f->g.gl_pathc == 0) { delete f; return INVALID_HANDLE_VALUE; }
    const char *p = f->g.gl_pathv[0]; const char *b = strrchr(p, '/'); b = b ? b + 1 : p;
    MultiByteToWideChar(0, 0, b, -1, fd->cFileName, MAX_PATH); fd->dwFileAttributes = GetFileAttributesW(fd->cFileName) == FILE_ATTRIBUTE_DIRECTORY ? FILE_ATTRIBUTE_DIRECTORY : 0;
    fd->dwFileAttributes = 0;
    return (HANDLE)f;
}
inline BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW *fd)
{
    ShimFind *f = (ShimFind *)h; if (++f->i >= f->g.gl_pathc) return FALSE;
    const char *p = f->g.gl_pathv[f->i]; const char *b = strrchr(p, '/'); b = b ? b + 1 : p;
    MultiByteToWideChar(0, 0, b, -1, fd->cFileName, MAX_PATH); fd->dwFileAttributes = 0; return TRUE;
}
inline BOOL FindClose(HANDLE h) { ShimFind *f = (ShimFind *)h; globfree(&f->g); delete f; return TRUE; }

int wmain(int, wchar_t **);
#include "shim_console.h"
#ifndef SHIM_NO_MAIN
int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    std::vector<std::wstring> ws; std::vector<wchar_t *> pv;
    for (int i = 0; i < argc; ++i) { int n = MultiByteToWideChar(0, 0, argv[i], -1, nullptr, 0); std::wstring w(n, 0); MultiByteToWideChar(0, 0, argv[i], -1, &w[0], n); w.pop_back(); ws.push_back(w); }
    for (auto &w : ws) pv.push_back(&w[0]);
    return wmain(argc, pv.data());
}
#endif
