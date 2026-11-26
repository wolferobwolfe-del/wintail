/*
 * tail.cpp - tail for Windows
 *
 * A native Win32 console port of the Unix/GNU "tail" command, built as a
 * log streamer: output the last part of files and optionally follow them
 * as they grow, survive log rotation (-F), filter and highlight lines.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#include "util.h"

#include <deque>
#include <regex>
#include <ctime>
#include <cmath>
#include <cstdint>

using namespace lw;

static const char *PROG = "tail";
static const char *DESC = "output the last part of files";

/* ------------------------------------------------------------------------ */
/* options                                                                   */

enum FollowMode { FOLLOW_NONE = 0, FOLLOW_DESCRIPTOR = 1, FOLLOW_NAME = 2 };
enum HeaderMode { HDR_AUTO = 0, HDR_NEVER = 1, HDR_ALWAYS = 2 };
enum ColorMode  { COLOR_AUTO = 0, COLOR_ALWAYS = 1, COLOR_NEVER = 2 };

struct Options {
    bool bytes = false;                 /* -c : count bytes, not lines       */
    bool fromStart = false;             /* +NUM : start at NUM               */
    unsigned long long count = 10;
    int follow = FOLLOW_NONE;
    bool retry = false;
    double sleepSec = 1.0;
    DWORD pid = 0;
    int headers = HDR_AUTO;
    char delim = '\n';
    /* extensions for log streaming */
    std::vector<std::regex> grep;       /* only lines matching any of these  */
    std::vector<std::regex> exclude;    /* drop lines matching any of these  */
    std::vector<std::string> grepSrc, excludeSrc;
    std::string highlightSrc;
    std::regex highlight;
    bool icase = false;
    bool timestamps = false;
    int color = COLOR_AUTO;
};

static Options opt;

/* ------------------------------------------------------------------------ */
/* output                                                                    */

static HANDLE g_out = INVALID_HANDLE_VALUE;
static bool   g_outConsole = false;
static UINT   g_oldOutCP = 0;
static bool   g_useColor = false;
static bool   g_lineMode = false;       /* need per-line processing          */
static bool   g_printHeaders = false;
static int    g_lastHeader = -1;
static bool   g_anyHeader = false;
static int    g_exitCode = 0;

static void restore_console()
{
    if (g_oldOutCP) { SetConsoleOutputCP(g_oldOutCP); g_oldOutCP = 0; }
}

static BOOL WINAPI ctrl_handler(DWORD type)
{
    (void)type;
    restore_console();
    return FALSE;   /* let the default handler terminate the process */
}

static void die_output()
{
    /* Output went away (broken pipe, closed console).  Leave quietly. */
    restore_console();
    ExitProcess(1);
}

static void put(const char *p, size_t n)
{
    if (n && !write_all(g_out, p, n)) die_output();
}
static void put(const std::string &s) { put(s.data(), s.size()); }

static void error(const std::string &msg)
{
    err(std::string(PROG) + ": " + msg + "\n");
}

/* ------------------------------------------------------------------------ */
/* files                                                                     */

struct FileId {
    DWORD vol = 0, hi = 0, lo = 0;
    bool operator!=(const FileId &o) const { return vol != o.vol || hi != o.hi || lo != o.lo; }
};

struct FileState {
    int idx = 0;
    std::wstring wname;         /* name as given (empty for stdin)            */
    std::string name;           /* display name (UTF-8)                       */
    HANDLE h = nullptr;
    bool isStdin = false;
    bool ownsHandle = true;
    bool seekable = false;
    bool followed = false;      /* part of the follow loop                    */
    bool gone = false;          /* reported inaccessible                      */
    unsigned long long pos = 0;
    FileId id;
    std::string partial;        /* incomplete trailing line (line mode)       */
};

static std::vector<FileState> g_files;

static HANDLE open_file(const std::wstring &name, DWORD &errcode)
{
    DWORD attr = GetFileAttributesW(name.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        errcode = ERROR_DIRECTORY;
        return nullptr;
    }
    /* Share everything so log writers and rotators are never blocked by us. */
    HANDLE h = CreateFileW(name.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) { errcode = GetLastError(); return nullptr; }
    errcode = 0;
    return h;
}

static FileId get_id(HANDLE h)
{
    FileId id;
    BY_HANDLE_FILE_INFORMATION bi;
    if (GetFileInformationByHandle(h, &bi)) {
        id.vol = bi.dwVolumeSerialNumber;
        id.hi = bi.nFileIndexHigh;
        id.lo = bi.nFileIndexLow;
    }
    return id;
}

static bool get_size(HANDLE h, unsigned long long &size)
{
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li)) return false;
    size = (unsigned long long)li.QuadPart;
    return true;
}

static bool seek_to(HANDLE h, unsigned long long off)
{
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) != 0;
}

/* Read up to n bytes; returns bytes read, 0 at EOF / broken pipe. */
static DWORD read_some(HANDLE h, char *buf, DWORD n)
{
    DWORD got = 0;
    if (!ReadFile(h, buf, n, &got, nullptr)) return 0;
    return got;
}

static bool read_at(HANDLE h, unsigned long long off, char *buf, DWORD n)
{
    if (!seek_to(h, off)) return false;
    DWORD total = 0;
    while (total < n) {
        DWORD got = read_some(h, buf + total, n - total);
        if (got == 0) return false;
        total += got;
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* line processing                                                            */

static void print_header(FileState &f)
{
    std::string s;
    if (g_anyHeader) s += "\n";
    s += "==> " + f.name + " <==\n";
    put(s);
    g_anyHeader = true;
    g_lastHeader = f.idx;
}

static void ensure_header(FileState &f)
{
    if (g_printHeaders && g_lastHeader != f.idx) print_header(f);
}

static void strip_eol(const char *p, size_t &n)
{
    if (n && p[n - 1] == opt.delim) --n;
    if (opt.delim == '\n' && n && p[n - 1] == '\r') --n;
}

static bool passes_filter(const char *p, size_t n)
{
    strip_eol(p, n);
    if (!opt.grep.empty()) {
        bool hit = false;
        for (const auto &re : opt.grep)
            if (std::regex_search(p, p + n, re)) { hit = true; break; }
        if (!hit) return false;
    }
    for (const auto &re : opt.exclude)
        if (std::regex_search(p, p + n, re)) return false;
    return true;
}

static std::string timestamp_prefix()
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    return format("[%04u-%02u-%02u %02u:%02u:%02u.%03u] ", st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

/* Output one line (possibly including its delimiter) in line mode. */
static void process_line(FileState &f, const char *p, size_t n)
{
    if (!passes_filter(p, n)) return;
    ensure_header(f);
    std::string o;
    if (opt.timestamps) {
        if (g_useColor) o += "\x1b[2m";
        o += timestamp_prefix();
        if (g_useColor) o += "\x1b[0m";
    }
    if (!opt.highlightSrc.empty() && g_useColor) {
        size_t body = n;
        strip_eol(p, body);
        const char *cur = p, *end = p + body;
        std::cmatch m;
        while (cur < end && std::regex_search(cur, end, m, opt.highlight)) {
            size_t pre = (size_t)m.position(0), len = (size_t)m.length(0);
            o.append(cur, pre);
            if (len == 0) {                     /* empty match: step one byte */
                if (cur + pre < end) o.push_back(cur[pre]);
                cur += pre + 1;
                continue;
            }
            o += "\x1b[1;31m";
            o.append(cur + pre, len);
            o += "\x1b[0m";
            cur += pre + len;
        }
        if (cur < end) o.append(cur, (size_t)(end - cur));
        o.append(p + body, n - body);          /* the line terminator */
    } else {
        o.append(p, n);
    }
    put(o);
}

/* Feed data read from a file.  In raw mode it goes straight out; in line
 * mode it is split into lines, and an incomplete last line is held back
 * until the rest arrives (or final is set). */
static void emit(FileState &f, const char *p, size_t n, bool final)
{
    if (!g_lineMode) {
        if (n) { ensure_header(f); put(p, n); }
        return;
    }
    f.partial.append(p, n);
    size_t start = 0;
    for (;;) {
        size_t e = f.partial.find(opt.delim, start);
        if (e == std::string::npos) break;
        process_line(f, f.partial.data() + start, e - start + 1);
        start = e + 1;
    }
    f.partial.erase(0, start);
    if (final && !f.partial.empty()) {
        process_line(f, f.partial.data(), f.partial.size());
        f.partial.clear();
    }
}

/* ------------------------------------------------------------------------ */
/* initial output                                                            */

static const DWORD BUFSZ = 64 * 1024;

/* Stream from 'start' to EOF, optionally skipping the first skipLines
 * lines.  Returns the offset reached. */
static unsigned long long forward_stream(FileState &f, unsigned long long start,
                                         unsigned long long skipLines, bool final)
{
    std::vector<char> buf(BUFSZ);
    unsigned long long pos = start;
    if (f.seekable) seek_to(f.h, start);
    for (;;) {
        DWORD got = read_some(f.h, buf.data(), BUFSZ);
        if (got == 0) break;
        pos += got;
        const char *p = buf.data();
        size_t n = got;
        while (skipLines > 0 && n > 0) {
            const char *d = (const char *)memchr(p, opt.delim, n);
            if (!d) { n = 0; break; }
            size_t used = (size_t)(d - p) + 1;
            p += used; n -= used;
            --skipLines;
        }
        if (n) emit(f, p, n, false);
    }
    if (final) emit(f, "", 0, true);
    return pos;
}

/* Offset where the last n lines of a seekable file begin. */
static unsigned long long last_lines_start(HANDLE h, unsigned long long size, unsigned long long n)
{
    if (n == 0) return size;
    if (size == 0) return 0;
    std::vector<char> buf(BUFSZ);
    unsigned long long end = size;
    /* A delimiter at the very end terminates the last line; it does not
     * start a new one. */
    char last;
    if (read_at(h, size - 1, &last, 1) && last == opt.delim) end = size - 1;
    unsigned long long found = 0;
    while (end > 0) {
        DWORD chunk = (DWORD)std::min<unsigned long long>(BUFSZ, end);
        unsigned long long cstart = end - chunk;
        if (!read_at(h, cstart, buf.data(), chunk)) return 0;
        for (DWORD i = chunk; i-- > 0;) {
            if (buf[i] == opt.delim) {
                if (++found == n) return cstart + i + 1;
            }
        }
        end = cstart;
    }
    return 0;
}

struct LineSpan { unsigned long long start, end; bool hasDelim; };

/* Walk a seekable file backwards collecting the last n lines that pass the
 * filters.  Spans are returned in file order. */
static std::vector<LineSpan> last_matching_lines(HANDLE h, unsigned long long size, unsigned long long n)
{
    std::vector<LineSpan> res;
    if (n == 0 || size == 0) return res;
    std::vector<char> buf(BUFSZ);
    char last;
    bool trailing = read_at(h, size - 1, &last, 1) && last == opt.delim;
    unsigned long long lineEnd = trailing ? size - 1 : size;   /* exclusive, before delim */
    bool lineHasDelim = trailing;
    unsigned long long scan = lineEnd;                       /* scanning position */
    std::string content;
    while (res.size() < n) {
        /* find start of the line ending at lineEnd */
        unsigned long long start = 0;
        bool foundDelim = false;
        while (scan > 0 && !foundDelim) {
            DWORD chunk = (DWORD)std::min<unsigned long long>(BUFSZ, scan);
            unsigned long long cstart = scan - chunk;
            if (!read_at(h, cstart, buf.data(), chunk)) { scan = 0; break; }
            for (DWORD i = chunk; i-- > 0;) {
                if (buf[i] == opt.delim) { start = cstart + i + 1; foundDelim = true; break; }
            }
            if (!foundDelim) scan = cstart;
        }
        if (!foundDelim) start = 0;
        size_t len = (size_t)(lineEnd - start);
        content.resize(len);
        if (len && !read_at(h, start, &content[0], (DWORD)len)) break;
        if (passes_filter(content.data(), content.size()))
            res.push_back({start, lineEnd, lineHasDelim});
        if (start == 0) break;
        lineEnd = start - 1;
        scan = lineEnd;
        lineHasDelim = true;
    }
    std::reverse(res.begin(), res.end());
    return res;
}

static void initial_seekable(FileState &f, bool following)
{
    unsigned long long size = 0;
    if (!get_size(f.h, size)) size = 0;
    if (opt.bytes) {
        unsigned long long start;
        if (opt.fromStart) start = opt.count ? opt.count - 1 : 0;
        else start = size > opt.count ? size - opt.count : 0;
        if (start > size) start = size;
        f.pos = forward_stream(f, start, 0, !following);
        return;
    }
    if (opt.fromStart) {
        unsigned long long skip = opt.count ? opt.count - 1 : 0;
        f.pos = forward_stream(f, 0, skip, !following);
        return;
    }
    if (!g_lineMode || (opt.grep.empty() && opt.exclude.empty())) {
        unsigned long long start = last_lines_start(f.h, size, opt.count);
        f.pos = forward_stream(f, start, 0, !following);
        return;
    }
    /* filtered: last N matching lines */
    std::vector<LineSpan> spans = last_matching_lines(f.h, size, opt.count);
    std::string line;
    for (const auto &s : spans) {
        size_t len = (size_t)(s.end - s.start);
        line.resize(len);
        if (len && !read_at(f.h, s.start, &line[0], (DWORD)len)) break;
        if (s.hasDelim) {
            line.push_back(opt.delim);
            process_line(f, line.data(), line.size());
        } else if (following) {
            f.partial = line;       /* may be completed later */
        } else {
            process_line(f, line.data(), line.size());
        }
    }
    f.pos = size;
    seek_to(f.h, size);
}

static void initial_stream(FileState &f)
{
    std::vector<char> buf(BUFSZ);
    if (opt.fromStart) {
        if (opt.bytes) {
            unsigned long long skip = opt.count ? opt.count - 1 : 0;
            for (;;) {
                DWORD got = read_some(f.h, buf.data(), BUFSZ);
                if (got == 0) break;
                size_t n = got, off = 0;
                if (skip) {
                    size_t s = (size_t)std::min<unsigned long long>(skip, n);
                    skip -= s; off = s;
                }
                if (off < n) emit(f, buf.data() + off, n - off, false);
            }
            emit(f, "", 0, true);
        } else {
            forward_stream(f, 0, opt.count ? opt.count - 1 : 0, true);
        }
        return;
    }
    if (opt.bytes) {
        std::string keep;
        size_t want = (size_t)std::min<unsigned long long>(opt.count, (unsigned long long)SIZE_MAX / 4);
        for (;;) {
            DWORD got = read_some(f.h, buf.data(), BUFSZ);
            if (got == 0) break;
            keep.append(buf.data(), got);
            if (keep.size() > want * 2 + BUFSZ) keep.erase(0, keep.size() - want);
        }
        if (keep.size() > want) keep.erase(0, keep.size() - want);
        emit(f, keep.data(), keep.size(), true);
        return;
    }
    /* last N lines of a stream: ring of complete lines */
    std::deque<std::string> ring;
    std::string part;
    auto add = [&](std::string &&ln) {
        if (opt.count == 0) return;
        if (!passes_filter(ln.data(), ln.size())) return;
        ring.push_back(std::move(ln));
        if (ring.size() > opt.count) ring.pop_front();
    };
    for (;;) {
        DWORD got = read_some(f.h, buf.data(), BUFSZ);
        if (got == 0) break;
        const char *p = buf.data(), *e = p + got;
        while (p < e) {
            const char *d = (const char *)memchr(p, opt.delim, (size_t)(e - p));
            if (!d) { part.append(p, (size_t)(e - p)); break; }
            part.append(p, (size_t)(d - p) + 1);
            add(std::move(part));
            part.clear();
            p = d + 1;
        }
    }
    if (!part.empty()) add(std::move(part));
    for (const auto &ln : ring) {
        if (g_lineMode) process_line(f, ln.data(), ln.size());
        else { ensure_header(f); put(ln); }
    }
}

/* ------------------------------------------------------------------------ */
/* follow mode                                                                */

static void drain(FileState &f)
{
    if (!f.h) return;
    unsigned long long size;
    if (!get_size(f.h, size)) return;
    if (size < f.pos) {
        error(f.name + ": file truncated");
        f.pos = 0;
        f.partial.clear();
    }
    if (size == f.pos) return;
    f.pos = forward_stream(f, f.pos, 0, false);
}

static void close_file(FileState &f)
{
    if (f.h && f.ownsHandle) CloseHandle(f.h);
    f.h = nullptr;
}

/* -F / --retry: notice files that were rotated, removed, or (re)appeared. */
static void check_name(FileState &f)
{
    DWORD ec;
    HANDLE nh = open_file(f.wname, ec);
    if (!nh) {
        if (f.h && opt.follow == FOLLOW_NAME) {
            drain(f);
            close_file(f);
            error("'" + f.name + "' has become inaccessible: " + win_error(ec));
            f.gone = true;
        }
        return;
    }
    FileId id = get_id(nh);
    if (!f.h) {
        if (f.gone || opt.retry)
            error("'" + f.name + "' has " + (f.gone ? "appeared" : "become accessible") + ";  following new file");
        f.h = nh; f.id = id; f.pos = 0; f.gone = false; f.partial.clear();
        f.seekable = true;
        return;
    }
    if (opt.follow == FOLLOW_NAME && id != f.id) {
        drain(f);
        if (!f.partial.empty()) emit(f, "", 0, true);
        close_file(f);
        error("'" + f.name + "' has been replaced;  following new file");
        f.h = nh; f.id = id; f.pos = 0; f.partial.clear();
        return;
    }
    CloseHandle(nh);
}

static bool process_alive(HANDLE ph)
{
    if (!ph) return false;
    return WaitForSingleObject(ph, 0) == WAIT_TIMEOUT;
}

static void follow_loop()
{
    std::vector<FileState *> fl;
    for (auto &f : g_files) if (f.followed) fl.push_back(&f);
    if (fl.empty()) return;

    /* Directory change notifications wake us up early; polling at the sleep
     * interval remains as the fallback (NTFS may defer size updates). */
    std::vector<HANDLE> notes;
    std::vector<std::wstring> dirs;
    for (auto *f : fl) {
        if (f->isStdin) continue;
        wchar_t full[MAX_PATH * 4];
        wchar_t *fname = nullptr;
        DWORD n = GetFullPathNameW(f->wname.c_str(), (DWORD)(sizeof full / sizeof full[0]), full, &fname);
        if (n == 0 || n >= sizeof full / sizeof full[0] || !fname) continue;
        std::wstring dir(full, (size_t)(fname - full));
        bool dup = false;
        for (auto &d : dirs) if (_wcsicmp(d.c_str(), dir.c_str()) == 0) { dup = true; break; }
        if (dup || notes.size() >= MAXIMUM_WAIT_OBJECTS - 1) continue;
        HANDLE nh = FindFirstChangeNotificationW(dir.c_str(), FALSE,
                        FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
        if (nh != INVALID_HANDLE_VALUE) { notes.push_back(nh); dirs.push_back(dir); }
    }

    HANDLE ph = nullptr;
    bool watchPid = opt.pid != 0;
    if (watchPid) ph = OpenProcess(SYNCHRONIZE, FALSE, opt.pid);
    DWORD sleepMs = (DWORD)std::lround(opt.sleepSec * 1000.0);
    bool lastPass = false;

    for (;;) {
        bool pidDead = watchPid && !process_alive(ph);
        int open = 0;
        for (auto *f : fl) {
            if (!f->isStdin && (opt.follow == FOLLOW_NAME || (!f->h && opt.retry)))
                check_name(*f);
            if (f->h) { drain(*f); ++open; }
        }
        if (lastPass) break;
        if (pidDead) { lastPass = true; continue; }   /* one final read, then exit */
        if (open == 0 && !opt.retry && opt.follow != FOLLOW_NAME) {
            error("no files remaining");
            g_exitCode = 1;
            break;
        }
        if (!notes.empty()) {
            DWORD r = WaitForMultipleObjects((DWORD)notes.size(), notes.data(), FALSE, sleepMs);
            if (r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + notes.size()) {
                FindNextChangeNotification(notes[r - WAIT_OBJECT_0]);
                /* coalesce bursts of changes */
                for (size_t i = 0; i < notes.size(); ++i)
                    if (WaitForSingleObject(notes[i], 0) == WAIT_OBJECT_0) FindNextChangeNotification(notes[i]);
            }
        } else {
            Sleep(sleepMs);
        }
    }
    for (HANDLE n : notes) FindCloseChangeNotification(n);
    if (ph) CloseHandle(ph);
}

/* ------------------------------------------------------------------------ */
/* command line                                                               */

static void usage()
{
    std::string s;
    s += "Usage: tail [OPTION]... [FILE]...\n";
    s += "Print the last 10 lines of each FILE to standard output.\n";
    s += "With more than one FILE, precede each with a header giving the file name.\n";
    s += "With no FILE, or when FILE is -, read standard input.  Wildcards (*.log) are expanded.\n\n";
    s += "  -c, --bytes=[+]NUM       output the last NUM bytes; or use -c +NUM to output\n"
         "                             starting with byte NUM of each file\n";
    s += "  -f, --follow[={name|descriptor}]\n"
         "                           output appended data as the file grows;\n"
         "                             an absent option argument means 'descriptor'\n";
    s += "  -F                       same as --follow=name --retry (survives log rotation)\n";
    s += "  -n, --lines=[+]NUM       output the last NUM lines, instead of the last 10;\n"
         "                             or use -n +NUM to skip NUM-1 lines at the start\n";
    s += "      --pid=PID            with -f, terminate after process ID PID dies\n";
    s += "  -q, --quiet, --silent    never output headers giving file names\n";
    s += "      --retry              keep trying to open a file if it is inaccessible\n";
    s += "  -s, --sleep-interval=N   with -f, check at most every N seconds (default 1.0);\n"
         "                             changes are usually picked up immediately anyway\n";
    s += "  -v, --verbose            always output headers giving file names\n";
    s += "  -z, --zero-terminated    line delimiter is NUL, not newline\n\n";
    s += "Log streaming extensions:\n";
    s += "  -g, --grep=REGEX         only output lines matching REGEX (may be repeated)\n";
    s += "  -x, --exclude=REGEX      do not output lines matching REGEX (may be repeated)\n";
    s += "  -i, --ignore-case        make --grep/--exclude/--highlight case-insensitive\n";
    s += "  -H, --highlight=REGEX    highlight text matching REGEX in color\n";
    s += "  -t, --timestamps         prefix each line with the local time it was output\n";
    s += "      --color[=WHEN]       colorize output: auto (default), always, never\n\n";
    s += "      --help               display this help and exit\n";
    s += "      --version            output version information and exit\n\n";
    s += "NUM may have a multiplier suffix: b 512, kB 1000, K 1024, MB 1000*1000,\n";
    s += "M 1024*1024, GB 1000*1000*1000, G 1024*1024*1024, and so on for T, P, E.\n\n";
    s += "Examples:\n";
    s += "  tail -n 50 app.log            last 50 lines\n";
    s += "  tail -F C:\\logs\\server.log    follow a log, even across rotation\n";
    s += "  tail -f -g ERROR -H ERROR *.log   follow all logs, show only ERROR lines\n\n";
    s += LW_COPYRIGHT "\n" LW_WRITTEN_BY "\n" LW_SUPPORT "\n";
    out(s);
}

static void try_help()
{
    err("Try 'tail --help' for more information.\n");
    ExitProcess(1);
}

static void bad_option(const std::string &msg)
{
    error(msg);
    try_help();
}

static void set_count(const std::string &v, bool bytes)
{
    std::string s = v;
    opt.bytes = bytes;
    opt.fromStart = false;
    if (!s.empty() && s[0] == '+') { opt.fromStart = true; s.erase(0, 1); }
    else if (!s.empty() && s[0] == '-') s.erase(0, 1);
    unsigned long long n;
    if (!parse_size(s, n))
        bad_option(std::string("invalid number of ") + (bytes ? "bytes" : "lines") + ": '" + v + "'");
    opt.count = n;
}

struct LongOpt { const char *name; int arg; int id; };   /* arg: 0 none, 1 required, 2 optional */

enum {
    O_BYTES = 1, O_FOLLOW, O_LINES, O_PID, O_QUIET, O_SILENT, O_RETRY, O_SLEEP, O_VERBOSE,
    O_ZERO, O_HELP, O_VERSION, O_MAXSTATS, O_GREP, O_EXCLUDE, O_ICASE, O_HIGHLIGHT,
    O_TIMESTAMPS, O_COLOR
};

static const LongOpt longopts[] = {
    {"bytes", 1, O_BYTES}, {"follow", 2, O_FOLLOW}, {"lines", 1, O_LINES}, {"pid", 1, O_PID},
    {"quiet", 0, O_QUIET}, {"silent", 0, O_SILENT}, {"retry", 0, O_RETRY},
    {"sleep-interval", 1, O_SLEEP}, {"verbose", 0, O_VERBOSE}, {"zero-terminated", 0, O_ZERO},
    {"help", 0, O_HELP}, {"version", 0, O_VERSION}, {"max-unchanged-stats", 1, O_MAXSTATS},
    {"grep", 1, O_GREP}, {"exclude", 1, O_EXCLUDE}, {"ignore-case", 0, O_ICASE},
    {"highlight", 1, O_HIGHLIGHT}, {"timestamps", 0, O_TIMESTAMPS}, {"color", 2, O_COLOR},
    {"colour", 2, O_COLOR},
};

static void apply(int id, const std::string &val, bool hasVal)
{
    switch (id) {
    case O_BYTES: set_count(val, true); break;
    case O_LINES: set_count(val, false); break;
    case O_FOLLOW:
        if (!hasVal || val == "descriptor") opt.follow = FOLLOW_DESCRIPTOR;
        else if (val == "name") opt.follow = FOLLOW_NAME;
        else bad_option("invalid argument '" + val + "' for '--follow'");
        break;
    case O_PID: {
        char *end = nullptr;
        unsigned long p = strtoul(val.c_str(), &end, 10);
        if (val.empty() || *end) bad_option("invalid PID: '" + val + "'");
        opt.pid = (DWORD)p;
        break;
    }
    case O_QUIET: case O_SILENT: opt.headers = HDR_NEVER; break;
    case O_VERBOSE: opt.headers = HDR_ALWAYS; break;
    case O_RETRY: opt.retry = true; break;
    case O_SLEEP: {
        char *end = nullptr;
        double d = strtod(val.c_str(), &end);
        if (val.empty() || *end || d < 0 || !std::isfinite(d))
            bad_option("invalid number of seconds: '" + val + "'");
        opt.sleepSec = d;
        break;
    }
    case O_ZERO: opt.delim = '\0'; break;
    case O_HELP: usage(); ExitProcess(0); break;
    case O_VERSION: out(version_text(PROG, DESC)); ExitProcess(0); break;
    case O_MAXSTATS: break;   /* accepted for compatibility */
    case O_GREP: opt.grepSrc.push_back(val); break;
    case O_EXCLUDE: opt.excludeSrc.push_back(val); break;
    case O_ICASE: opt.icase = true; break;
    case O_HIGHLIGHT: opt.highlightSrc = val; break;
    case O_TIMESTAMPS: opt.timestamps = true; break;
    case O_COLOR:
        if (!hasVal || val == "always" || val == "yes" || val == "force") opt.color = COLOR_ALWAYS;
        else if (val == "never" || val == "no" || val == "none") opt.color = COLOR_NEVER;
        else if (val == "auto" || val == "tty" || val == "if-tty") opt.color = COLOR_AUTO;
        else bad_option("invalid argument '" + val + "' for '--color'");
        break;
    }
}

static void parse_args(const std::vector<std::string> &args, std::vector<std::wstring> &files,
                       const std::vector<std::wstring> &wargs)
{
    bool onlyFiles = false;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string &a = args[i];
        if (onlyFiles || a == "-" || a.empty() || (a[0] != '-' && !(a[0] == '+' && i == 1 && a.size() > 1 && isdigit((unsigned char)a[1])) && a != "/?")) {
            files.push_back(wargs[i]);
            continue;
        }
        if (a == "/?") { usage(); ExitProcess(0); }
        if (a == "--") { onlyFiles = true; continue; }
        if (a[0] == '+') {             /* obsolete: tail +NUM[bcl][f] */
            size_t j = 1;
            while (j < a.size() && isdigit((unsigned char)a[j])) ++j;
            std::string num = a.substr(1, j - 1);
            bool bytes = false;
            unsigned long long mul = 1;
            for (; j < a.size(); ++j) {
                char c = a[j];
                if (c == 'c') bytes = true;
                else if (c == 'b') { bytes = true; mul = 512; }
                else if (c == 'l') bytes = false;
                else if (c == 'f') opt.follow = FOLLOW_DESCRIPTOR;
                else { files.push_back(wargs[i]); num.clear(); break; }
            }
            if (num.empty()) continue;
            set_count("+" + num, bytes);
            opt.count *= mul;
            continue;
        }
        if (a.compare(0, 2, "--") == 0) {
            std::string body = a.substr(2), name = body, val;
            bool hasVal = false;
            size_t eq = body.find('=');
            if (eq != std::string::npos) { name = body.substr(0, eq); val = body.substr(eq + 1); hasVal = true; }
            const LongOpt *match = nullptr;
            int nmatch = 0;
            for (const auto &lo : longopts) {
                if (name == lo.name) { match = &lo; nmatch = 1; break; }
                if (strncmp(lo.name, name.c_str(), name.size()) == 0) {
                    if (!match || match->id != lo.id) ++nmatch;
                    match = &lo;
                }
            }
            if (!match) bad_option("unrecognized option '" + a + "'");
            if (nmatch > 1) bad_option("option '" + a + "' is ambiguous");
            if (match->arg == 0 && hasVal) bad_option("option '--" + std::string(match->name) + "' doesn't allow an argument");
            if (match->arg == 1 && !hasVal) {
                if (i + 1 >= args.size()) bad_option("option '--" + std::string(match->name) + "' requires an argument");
                val = args[++i];
                hasVal = true;
            }
            apply(match->id, val, hasVal);
            continue;
        }
        /* short options */
        if (isdigit((unsigned char)a[1])) {     /* obsolete: -NUM[bcl][f] */
            size_t j = 1;
            while (j < a.size() && isdigit((unsigned char)a[j])) ++j;
            std::string num = a.substr(1, j - 1);
            bool bytes = false;
            unsigned long long mul = 1;
            for (; j < a.size(); ++j) {
                char c = a[j];
                if (c == 'c') bytes = true;
                else if (c == 'b') { bytes = true; mul = 512; }
                else if (c == 'l') bytes = false;
                else if (c == 'f') opt.follow = FOLLOW_DESCRIPTOR;
                else if (c == 'q') opt.headers = HDR_NEVER;
                else if (c == 'v') opt.headers = HDR_ALWAYS;
                else bad_option(std::string("invalid option -- '") + c + "'");
            }
            set_count(num, bytes);
            opt.count *= mul;
            continue;
        }
        for (size_t j = 1; j < a.size(); ++j) {
            char c = a[j];
            auto value = [&]() -> std::string {
                if (j + 1 < a.size()) { std::string v = a.substr(j + 1); j = a.size(); return v; }
                if (i + 1 >= args.size()) bad_option(std::string("option requires an argument -- '") + c + "'");
                j = a.size();
                return args[++i];
            };
            switch (c) {
            case 'c': apply(O_BYTES, value(), true); break;
            case 'n': apply(O_LINES, value(), true); break;
            case 's': apply(O_SLEEP, value(), true); break;
            case 'g': apply(O_GREP, value(), true); break;
            case 'x': apply(O_EXCLUDE, value(), true); break;
            case 'H': apply(O_HIGHLIGHT, value(), true); break;
            case 'f': opt.follow = FOLLOW_DESCRIPTOR; break;
            case 'F': opt.follow = FOLLOW_NAME; opt.retry = true; break;
            case 'q': opt.headers = HDR_NEVER; break;
            case 'v': opt.headers = HDR_ALWAYS; break;
            case 'z': opt.delim = '\0'; break;
            case 'i': opt.icase = true; break;
            case 't': opt.timestamps = true; break;
            case 'h': case '?': usage(); ExitProcess(0); break;
            case 'V': out(version_text(PROG, DESC)); ExitProcess(0); break;
            default: bad_option(std::string("invalid option -- '") + c + "'");
            }
        }
    }
}

static std::regex make_regex(const std::string &src, const char *what)
{
    try {
        auto flags = std::regex::ECMAScript | std::regex::optimize;
        if (opt.icase) flags |= std::regex::icase;
        return std::regex(src, flags);
    } catch (const std::regex_error &) {
        error(std::string("invalid ") + what + " expression: '" + src + "'");
        ExitProcess(1);
    }
    return std::regex();
}

/* ------------------------------------------------------------------------ */

int wmain(int argc, wchar_t **argv)
{
    std::vector<std::wstring> wargs;
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) { wargs.push_back(argv[i]); args.push_back(to_utf8(argv[i])); }

    std::vector<std::wstring> names;
    parse_args(args, names, wargs);
    names = expand_wildcards(names);
    if (names.empty()) names.push_back(L"-");

    for (const auto &s : opt.grepSrc) opt.grep.push_back(make_regex(s, "--grep"));
    for (const auto &s : opt.excludeSrc) opt.exclude.push_back(make_regex(s, "--exclude"));
    if (!opt.highlightSrc.empty()) opt.highlight = make_regex(opt.highlightSrc, "--highlight");

    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_outConsole = is_console(g_out);
    if (g_outConsole) {
        g_oldOutCP = GetConsoleOutputCP();
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
    }
    if (opt.color == COLOR_ALWAYS) g_useColor = true;
    else if (opt.color == COLOR_AUTO) g_useColor = g_outConsole;
    if (g_useColor && g_outConsole) {
        DWORD mode = 0;
        GetConsoleMode(g_out, &mode);
        if (!SetConsoleMode(g_out, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING))
            g_useColor = false;   /* very old console without ANSI support */
    }
    g_lineMode = !opt.grep.empty() || !opt.exclude.empty() || opt.timestamps ||
                 (!opt.highlightSrc.empty() && g_useColor);
    g_printHeaders = opt.headers == HDR_ALWAYS || (opt.headers == HDR_AUTO && names.size() > 1);

    if (opt.follow == FOLLOW_NONE && opt.pid) { /* --pid without -f is ignored */ }

    g_files.resize(names.size());
    bool stdinSeen = false;
    for (size_t i = 0; i < names.size(); ++i) {
        FileState &f = g_files[i];
        f.idx = (int)i;
        if (names[i] == L"-") {
            f.isStdin = true;
            f.name = "standard input";
            if (stdinSeen) { f.h = nullptr; continue; }   /* stdin can only be read once */
            stdinSeen = true;
            f.h = GetStdHandle(STD_INPUT_HANDLE);
            f.ownsHandle = false;
            if (!f.h || f.h == INVALID_HANDLE_VALUE) {
                error("cannot read standard input");
                g_exitCode = 1; f.h = nullptr; continue;
            }
            f.seekable = GetFileType(f.h) == FILE_TYPE_DISK;
            if (f.seekable) f.id = get_id(f.h);
        } else {
            f.wname = names[i];
            f.name = to_utf8(names[i]);
            DWORD ec;
            f.h = open_file(f.wname, ec);
            if (!f.h) {
                if (ec == ERROR_DIRECTORY) error("error reading '" + f.name + "': Is a directory");
                else error("cannot open '" + f.name + "' for reading: " + win_error(ec));
                g_exitCode = 1;
                if (opt.follow != FOLLOW_NONE && opt.retry) { f.followed = true; f.gone = false; }
                continue;
            }
            f.seekable = GetFileType(f.h) == FILE_TYPE_DISK;
            f.id = get_id(f.h);
        }

        bool following = opt.follow != FOLLOW_NONE && f.seekable;
        if (g_printHeaders) print_header(f);
        if (f.seekable) initial_seekable(f, following);
        else initial_stream(f);
        f.followed = following;
        if (!following && !f.isStdin) close_file(f);
    }

    if (opt.follow != FOLLOW_NONE) {
        bool anyFollow = false;
        for (auto &f : g_files) anyFollow |= f.followed;
        if (anyFollow) follow_loop();
        else if (opt.follow != FOLLOW_NONE) {
            bool onlyStdinPipe = g_files.size() == 1 && g_files[0].isStdin;
            if (!onlyStdinPipe && g_exitCode == 0) error("no files remaining");
        }
    }
    for (auto &f : g_files) {
        if (!f.partial.empty()) emit(f, "", 0, true);
        close_file(f);
    }
    restore_console();
    return g_exitCode;
}
