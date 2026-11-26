/*
 * more.cpp - more for Windows
 *
 * A native Win32 console port of the Unix (util-linux) "more" pager:
 * pages forward through text one screen at a time, with search, skipping,
 * going back, multiple files and shell escapes.  Unlike the built-in
 * MORE.COM it handles UTF-8, long lines, ANSI colors and big files.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#include "util.h"
#include "console.h"
#include "textsource.h"
#include "render.h"

#include <memory>
#include <process.h>

using namespace lw;

static const char *PROG = "more";
static const char *DESC = "file perusal filter for console viewing";

struct Options {
    bool dashboard = false;     /* -d : friendly prompts           */
    bool logical = false;       /* -f : count logical lines        */
    bool noFormFeed = false;    /* -l : don't pause at ^L          */
    bool clean = false;         /* -p : clear screen, then display */
    bool paintTop = false;      /* -c : paint from the top         */
    bool squeeze = false;       /* -s : squeeze blank lines        */
    bool plainCtl = false;      /* -u : show color codes as ^[     */
    int lines = 0;              /* -n NUM / -NUM                   */
    long long startLine = 0;    /* +NUM                            */
    std::string startPat;       /* +/STRING                        */
};

static Options opt;
static Console con;
static int g_cols = 80, g_rows = 25;
static std::vector<std::wstring> g_names;
static size_t g_fileIdx = 0;
static std::unique_ptr<TextSource> g_src;
static size_t g_cur = 0;            /* next source line to display */
static size_t g_pageStart = 0;      /* first line of the current screen */
static size_t g_searchStart = 0;    /* where the last search started ('): */
static bool g_lastBlank = false;
static Searcher g_search;
static int g_page = 0;              /* lines per screen */
static int g_lineStep = 1;          /* default for RETURN */
static int g_scroll = 0;            /* default for d / ^D */
static bool g_quit = false;

static RenderOpts ro()
{
    RenderOpts r;
    r.rawColor = con.vt && !opt.plainCtl;
    return r;
}

static void w(const std::string &s) { con.write(s); }

/* Wait until line i exists (and is complete), or the input ends.
 * Returns false if line i does not exist. */
static bool ensure_line(size_t i)
{
    for (;;) {
        bool done = g_src->complete();
        if (i + 1 < g_src->line_count()) return true;
        if (i + 1 == g_src->line_count() && (i < g_src->complete_lines() || done)) return true;
        if (done && i >= g_src->line_count()) return false;
        if (!g_src->poll()) {
            /* let the user quit while waiting on a slow pipe */
            Key k;
            if (con.read_key(k, 20) && k.code == K_CHAR && (k.ch == 'q' || k.ch == 3)) { g_quit = true; return false; }
        }
    }
}

static bool at_eof()
{
    return !ensure_line(g_cur);
}

/* Print one source line; returns the number of screen rows used. */
static int print_line(size_t i)
{
    std::string line = g_src->line(i);
    Layout L = layout_line(line, ro());
    Ranges hl;
    if (g_search.active && con.vt) hl = g_search.find_all(L.plain);
    std::vector<size_t> rs = wrap_rows(L, g_cols);
    std::string o;
    for (size_t r = 0; r < rs.size(); ++r) {
        size_t to = r + 1 < rs.size() ? rs[r + 1] : L.cells.size();
        int width = 0;
        for (size_t k = rs[r]; k < to; ++k) width += L.cells[k].w;
        emit_cells(o, L, rs[r], to, hl, ro(), con.vt);
        if (width < g_cols) o += "\r\n";      /* a full row wraps by itself */
    }
    w(o);
    return opt.logical ? 1 : (int)rs.size();
}

/* Display up to n screen rows (or logical lines with -f).  Returns false at
 * end of file. */
static bool display(int n)
{
    int used = 0;
    while (used < n) {
        if (at_eof() || g_quit) return false;
        std::string line = g_src->line(g_cur);
        bool blank = plain_text(line, true).find_first_not_of(" \t") == std::string::npos;
        if (opt.squeeze && blank && g_lastBlank) { ++g_cur; continue; }
        g_lastBlank = blank;
        used += print_line(g_cur);
        bool ff = !opt.noFormFeed && line.find('\f') != std::string::npos;
        ++g_cur;
        if (ff) break;                  /* pause after a form feed */
    }
    return !at_eof();
}

static void clear_screen() { if (con.vt) w("\x1b[H\x1b[2J"); }

static void show_page(int n)
{
    if (opt.clean || opt.paintTop) clear_screen();
    g_pageStart = g_cur;
    display(n);
}

static void print_file_header()
{
    if (g_names.size() < 2) return;
    std::string bar = "::::::::::::::";
    w(bar + "\r\n" + g_src->name + "\r\n" + bar + "\r\n");
}

static bool open_file(size_t idx)
{
    std::unique_ptr<TextSource> s(new TextSource);
    std::string e;
    if (g_names[idx] == L"-") s->open_stdin();
    else if (!s->open_file(g_names[idx], e)) {
        w(std::string(PROG) + ": " + e + "\r\n");
        return false;
    }
    g_src = std::move(s);
    g_fileIdx = idx;
    g_cur = g_pageStart = g_searchStart = 0;
    g_lastBlank = false;
    return true;
}

static std::string prompt_text(const std::string &extra)
{
    std::string p = "--More--";
    bool eof = at_eof();
    if (eof && g_fileIdx + 1 < g_names.size()) p += "(Next file: " + to_utf8(g_names[g_fileIdx + 1]) + ")";
    else if (!g_src->is_stream() && g_src->bytes() > 0) {
        unsigned long long pct = (unsigned long long)g_src->line_offset(g_cur) * 100 / g_src->bytes();
        p += format("(%llu%%)", pct);
    }
    if (!extra.empty()) p += extra;
    else if (opt.dashboard) p += "[Press space to continue, 'q' to quit.]";
    return p;
}

static void draw_prompt(const std::string &extra)
{
    std::string p = prompt_text(extra);
    if ((int)p.size() >= g_cols) p.resize((size_t)g_cols - 1);
    w(con.vt ? "\x1b[7m" + p + "\x1b[27m" : p);
}

static void erase_prompt()
{
    if (con.vt) w("\r\x1b[0m\x1b[2K");
    else w("\r" + std::string((size_t)g_cols - 1, ' ') + "\r");
}

static const char *HELP_TEXT =
"Most commands optionally preceded by integer argument k.  Defaults in brackets.\r\n"
"Star (*) indicates argument becomes new default.\r\n"
"-------------------------------------------------------------------------------\r\n"
"<space>                 Display next k lines of text [current screen size]\r\n"
"z                       Display next k lines of text [current screen size]*\r\n"
"<return>                Display next k lines of text [1]*\r\n"
"d or ctrl-D             Scroll k lines [current scroll size, initially 11]*\r\n"
"q or Q or ctrl-C        Exit from more\r\n"
"s                       Skip forward k lines of text [1]\r\n"
"f                       Skip forward k screenfuls of text [1]\r\n"
"b or ctrl-B             Skip backwards k screenfuls of text [1]\r\n"
"'                       Go to place where previous search started\r\n"
"=                       Display current line number\r\n"
"/<regular expression>   Search for kth occurrence of regular expression [1]\r\n"
"n                       Search for kth occurrence of last r.e [1]\r\n"
"!<cmd>                  Execute <cmd> in the Windows command shell\r\n"
"v                       Start up %VISUAL% / %EDITOR% / Notepad on this file\r\n"
"ctrl-L                  Redraw screen\r\n"
":n                      Go to kth next file [1]\r\n"
":p                      Go to kth previous file [1]\r\n"
":f                      Display current file name and line number\r\n"
".                       Repeat previous command\r\n"
"-------------------------------------------------------------------------------\r\n"
LW_COPYRIGHT "\r\n" LW_WRITTEN_BY "\r\n" LW_SUPPORT "\r\n";

static void run_shell(const std::string &cmd)
{
    DWORD m = 0;
    GetConsoleMode(con.in, &m);
    SetConsoleMode(con.in, con.inMode);
    w("\r\n");
    std::wstring wc = from_utf8(cmd);
    _wsystem(wc.empty() ? L"cmd.exe" : wc.c_str());
    w("------------------------\r\n");
    SetConsoleMode(con.in, m);
}

static void edit_current()
{
    if (g_src->isStdin) { w("Cannot edit standard input\r\n"); return; }
    const wchar_t *e = _wgetenv(L"VISUAL");
    if (!e || !*e) e = _wgetenv(L"EDITOR");
    std::wstring cmdline = std::wstring((e && *e) ? e : L"notepad.exe") + L" \"" + g_src->wname + L"\"";
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    DWORD m = 0;
    GetConsoleMode(con.in, &m);
    SetConsoleMode(con.in, con.inMode);
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    SetConsoleMode(con.in, m);
}

/* Search for the k-th line matching the current pattern, starting at the
 * line after the current screen.  Returns true and repositions if found. */
static bool search_forward(long k)
{
    if (!g_search.active) { return false; }
    size_t from = g_cur;
    for (size_t i = from;; ++i) {
        if (!ensure_line(i)) return false;
        if (g_search.matches(plain_text(g_src->line(i), true)) && --k <= 0) {
            g_searchStart = g_pageStart;
            g_cur = i >= 2 && i - 2 >= from ? i - 2 : i;
            return true;
        }
    }
}

static int page_size() { return g_page; }

/* Advance to the next file (k files).  Returns false if there is none. */
static bool next_file(long k)
{
    size_t target = g_fileIdx + (size_t)(k > 0 ? k : 1);
    while (target < g_names.size()) {
        if (open_file(target)) {
            print_file_header();
            show_page(page_size() - (g_names.size() > 1 ? 3 : 0));
            return true;
        }
        ++target;
    }
    return false;
}

static void command_loop()
{
    std::string num;
    Key lastKey;
    long lastN = -1;
    std::string extra;
    for (;;) {
        if (g_quit) return;
        bool eof = at_eof();
        if (g_quit) return;
        if (eof && g_fileIdx + 1 >= g_names.size()) return;     /* end of the last file */
        draw_prompt(extra);
        extra.clear();
        Key k;
        con.read_key(k);
        if (k.code == K_RESIZE) {
            con.size(g_cols, g_rows);
            if (!opt.lines) g_page = g_rows - 1;
            erase_prompt();
            continue;
        }
        if (k.code == K_CHAR && k.ch >= '0' && k.ch <= '9') {
            num += (char)k.ch;
            erase_prompt();
            continue;
        }
        long N = num.empty() ? -1 : atol(num.c_str());
        num.clear();
        if (k.code == K_CHAR && k.ch == '.') { k = lastKey; N = lastN; }
        else { lastKey = k; lastN = N; }
        erase_prompt();

        unsigned c = k.code == K_CHAR ? k.ch : 0;
        int code = k.code;

        if (eof && g_fileIdx + 1 < g_names.size() &&
            (c == ' ' || code == K_ENTER || c == 'z' || c == 'd' || c == 4 || c == 'f' || c == 's' || code == K_PGDN || code == K_DOWN)) {
            if (!next_file(1)) return;
            continue;
        }
        if (c == ' ' || code == K_PGDN) {
            g_pageStart = g_cur;
            display(N > 0 ? (int)N : page_size());
        } else if (c == 'z') {
            if (N > 0) g_page = (int)N;
            g_pageStart = g_cur;
            display(page_size());
        } else if (code == K_ENTER || c == 'j' || code == K_DOWN) {
            if (N > 0) g_lineStep = (int)N;
            display(g_lineStep);
        } else if (c == 'd' || c == 4) {
            if (N > 0) g_scroll = (int)N;
            display(g_scroll);
        } else if (c == 'q' || c == 'Q' || c == 3 || code == K_ESC) {
            return;
        } else if (c == 's') {
            long n = N > 0 ? N : 1;
            w(format("\r\n...skipping %ld line%s\r\n\r\n", n, n == 1 ? "" : "s"));
            for (long i = 0; i < n && ensure_line(g_cur); ++i) ++g_cur;
            show_page(page_size() - 3);
        } else if (c == 'f') {
            long n = N > 0 ? N : 1;
            long skip = n * page_size();
            w(format("\r\n...skipping %ld line%s\r\n\r\n", skip, skip == 1 ? "" : "s"));
            for (long i = 0; i < skip && ensure_line(g_cur); ++i) ++g_cur;
            show_page(page_size() - 3);
        } else if (c == 'b' || c == 2 || code == K_PGUP) {
            long n = N > 0 ? N : 1;
            size_t back = (size_t)n * (size_t)page_size();
            size_t target = g_pageStart > back ? g_pageStart - back : 0;
            w(format("\r\n...back %ld page%s\r\n\r\n", n, n == 1 ? "" : "s"));
            g_cur = target;
            g_lastBlank = false;
            show_page(page_size() - 3);
        } else if (c == '\'') {
            if (g_searchStart < g_cur) {
                w("\r\n***Back***\r\n\r\n");
                g_cur = g_searchStart;
                show_page(page_size() - 3);
            }
        } else if (c == '=') {
            extra = format(" %llu", (unsigned long long)g_cur);
        } else if (c == '/' || c == 'n') {
            if (c == '/') {
                std::string pat, e;
                if (!con.read_line(g_rows, g_cols, "/", pat)) { erase_prompt(); continue; }
                erase_prompt();
                if (!pat.empty()) g_search.compile(pat, 0, e);
            }
            if (!g_search.active) { extra = " No previous regular expression"; continue; }
            w(con.vt ? "\r\n" : "\r\n");
            if (search_forward(N > 0 ? N : 1)) {
                w("...skipping\r\n");
                show_page(page_size() - 2);
            } else {
                if (g_quit) return;
                extra = " Pattern not found";
            }
        } else if (c == '!') {
            std::string cmd;
            if (con.read_line(g_rows, g_cols, "!", cmd)) run_shell(cmd);
            else erase_prompt();
        } else if (c == 'v') {
            edit_current();
        } else if (c == 12) {
            g_cur = g_pageStart;
            clear_screen();
            display(page_size());
        } else if (c == ':') {
            w(":");
            Key k2;
            do { con.read_key(k2); } while (k2.code == K_RESIZE);
            erase_prompt();
            unsigned c2 = k2.code == K_CHAR ? k2.ch : 0;
            if (c2 == 'n') { if (!next_file(N)) return; }
            else if (c2 == 'p') {
                long n = N > 0 ? N : 1;
                size_t target = g_fileIdx >= (size_t)n ? g_fileIdx - (size_t)n : 0;
                if (open_file(target)) { print_file_header(); show_page(page_size() - 3); }
            } else if (c2 == 'f') {
                extra = format(" \"%s\" line %llu", g_src->name.c_str(), (unsigned long long)g_cur);
            } else if (c2 == 'q' || c2 == 'Q') return;
        } else if (c == 'h' || c == '?') {
            w(std::string("\r\n") + HELP_TEXT);
        } else if (c == 'V') {
            extra = format(" more %s (%s)", LW_FILEVER_STR, arch_name());
        } else {
            if (opt.dashboard) extra = "[Press 'h' for instructions.]";
            else w("\a");
        }
    }
}

/* ------------------------------------------------------------------------ */

static void usage()
{
    std::string s;
    s += "Usage: more [options] <file>...\n\n";
    s += "A file perusal filter for console viewing.\n";
    s += "With no file, or when file is -, read standard input.\n\n";
    s += "Options:\n";
    s += " -d, --silent          display help instead of ringing bell\n";
    s += " -f, --logical         count logical rather than screen lines\n";
    s += " -l, --no-pause        suppress pause after form feed\n";
    s += " -c, --print-over      do not scroll, display text and clean line ends\n";
    s += " -p, --clean-print     do not scroll, clean screen and display text\n";
    s += " -e, --exit-on-eof     exit on end-of-file (always on)\n";
    s += " -s, --squeeze         squeeze multiple blank lines into one\n";
    s += " -u, --plain           show ANSI color codes as ^[ instead of colors\n";
    s += " -n, --lines <number>  the number of lines per screenful\n";
    s += " -<number>             same as --lines\n";
    s += " +<number>             display file beginning from line number\n";
    s += " +/<pattern>           display file beginning from pattern match\n\n";
    s += " -h, --help            display this help\n";
    s += " -V, --version         display version\n\n";
    s += "Press h while paging for the list of commands.\n\n";
    s += LW_COPYRIGHT "\n" LW_WRITTEN_BY "\n" LW_SUPPORT "\n";
    out(s);
}

static void fail(const std::string &msg)
{
    err(std::string(PROG) + ": " + msg + "\nTry 'more --help' for more information.\n");
    ExitProcess(1);
}

static int copy_through(const std::vector<std::wstring> &names)
{
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    int rc = 0;
    std::vector<char> buf(64 * 1024);
    for (const auto &n : names) {
        HANDLE h;
        bool own = true;
        if (n == L"-") { h = GetStdHandle(STD_INPUT_HANDLE); own = false; }
        else {
            h = CreateFileW(n.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err(std::string(PROG) + ": cannot open " + to_utf8(n) + ": " + win_error(GetLastError()) + "\n");
                rc = 1;
                continue;
            }
        }
        if (names.size() > 1) {
            std::string hdr = "::::::::::::::\n" + (n == L"-" ? std::string("(standard input)") : to_utf8(n)) + "\n::::::::::::::\n";
            write_all(o, hdr.data(), hdr.size());
        }
        DWORD got;
        while (ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr) && got > 0)
            if (!write_all(o, buf.data(), got)) { if (own) CloseHandle(h); return 1; }
        if (own) CloseHandle(h);
    }
    return rc;
}

int wmain(int argc, wchar_t **argv)
{
    std::vector<std::wstring> names;
    bool onlyFiles = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = to_utf8(argv[i]);
        if (onlyFiles || a == "-" || a.empty() || (a[0] != '-' && a[0] != '+' && a != "/?")) { names.push_back(argv[i]); continue; }
        if (a == "/?") { usage(); return 0; }
        if (a == "--") { onlyFiles = true; continue; }
        if (a[0] == '+') {
            if (a.size() > 1 && a[1] == '/') opt.startPat = a.substr(2);
            else {
                char *e = nullptr;
                long long n = strtoll(a.c_str() + 1, &e, 10);
                if (*e || n < 0) fail("invalid start line: '" + a + "'");
                opt.startLine = n;
            }
            continue;
        }
        if (a.compare(0, 2, "--") == 0) {
            std::string name = a.substr(2), val;
            size_t eq = name.find('=');
            bool hasVal = eq != std::string::npos;
            if (hasVal) { val = name.substr(eq + 1); name = name.substr(0, eq); }
            if (name == "help") { usage(); return 0; }
            else if (name == "version") { out(version_text(PROG, DESC)); return 0; }
            else if (name == "silent") opt.dashboard = true;
            else if (name == "logical") opt.logical = true;
            else if (name == "no-pause") opt.noFormFeed = true;
            else if (name == "print-over") opt.paintTop = true;
            else if (name == "clean-print") opt.clean = true;
            else if (name == "exit-on-eof") {}
            else if (name == "squeeze") opt.squeeze = true;
            else if (name == "plain") opt.plainCtl = true;
            else if (name == "lines") {
                if (!hasVal) { if (i + 1 >= argc) fail("option --lines requires an argument"); val = to_utf8(argv[++i]); }
                opt.lines = atoi(val.c_str());
                if (opt.lines <= 0) fail("invalid number of lines: '" + val + "'");
            }
            else fail("unrecognized option '" + a + "'");
            continue;
        }
        if (isdigit((unsigned char)a[1])) {
            opt.lines = atoi(a.c_str() + 1);
            if (opt.lines <= 0) fail("invalid number of lines: '" + a + "'");
            continue;
        }
        for (size_t j = 1; j < a.size(); ++j) {
            switch (a[j]) {
            case 'd': opt.dashboard = true; break;
            case 'f': opt.logical = true; break;
            case 'l': opt.noFormFeed = true; break;
            case 'c': opt.paintTop = true; break;
            case 'p': opt.clean = true; break;
            case 'e': break;
            case 's': opt.squeeze = true; break;
            case 'u': opt.plainCtl = true; break;
            case 'n': {
                std::string val;
                if (j + 1 < a.size()) val = a.substr(j + 1);
                else if (i + 1 < argc) val = to_utf8(argv[++i]);
                else fail("option requires an argument -- 'n'");
                opt.lines = atoi(val.c_str());
                if (opt.lines <= 0) fail("invalid number of lines: '" + val + "'");
                j = a.size();
                break;
            }
            case 'h': usage(); return 0;
            case 'V': out(version_text(PROG, DESC)); return 0;
            default: fail(std::string("invalid option -- '") + a[j] + "'");
            }
        }
    }
    names = expand_wildcards(names);
    if (names.empty()) {
        if (is_console(GetStdHandle(STD_INPUT_HANDLE))) {
            err("more: bad usage\nTry 'more --help' for more information.\n");
            return 1;
        }
        names.push_back(L"-");
    }
    if (!is_console(GetStdHandle(STD_OUTPUT_HANDLE))) return copy_through(names);

    if (!con.open(false)) { err("more: cannot open the console\n"); return 1; }
    con.size(g_cols, g_rows);
    g_page = opt.lines > 0 ? opt.lines : g_rows - 1;
    g_scroll = std::max(1, g_page / 2);
    if (g_scroll > 11 && opt.lines == 0) g_scroll = 11;
    g_names = names;

    int rc = 0;
    size_t first = 0;
    while (first < g_names.size() && !open_file(first)) { rc = 1; ++first; }
    if (first >= g_names.size()) { con.restore(); return rc; }

    if (opt.startLine > 0) {
        for (long long i = 1; i < opt.startLine && ensure_line(g_cur); ++i) ++g_cur;
    }
    if (!opt.startPat.empty()) {
        std::string e;
        g_search.compile(opt.startPat, 0, e);
        if (!search_forward(1)) {
            w("Pattern not found\r\n");
            g_cur = 0;
        }
    }
    if (opt.clean || opt.paintTop) clear_screen();
    print_file_header();
    g_pageStart = g_cur;
    display(page_size() - (g_names.size() > 1 ? 3 : 0));
    command_loop();
    erase_prompt();
    con.restore();
    if (g_src) g_src->close();
    ExitProcess((UINT)rc);
    return rc;
}
