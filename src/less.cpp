/*
 * less.cpp - less for Windows
 *
 * A native Win32 console port of the Unix "less" pager: full-screen,
 * forward and backward movement, regex search with highlighting, line
 * filtering (&), follow mode (F), marks, multiple files, ANSI colors (-R),
 * UTF-8 / UTF-16 text, and live viewing of piped input.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#include "util.h"
#include "console.h"
#include "textsource.h"
#include "render.h"

#include <map>
#include <memory>
#include <unordered_map>
#include <process.h>

using namespace lw;

static const char *PROG = "less";
static const char *DESC = "opposite of more (full-screen pager)";

/* ------------------------------------------------------------------------ */
/* options                                                                   */

struct Options {
    bool lineNumbers = false;   /* -N */
    bool chop = false;          /* -S */
    bool raw = false;           /* -R / -r */
    bool quitIfOne = false;     /* -F */
    bool noInit = false;        /* -X */
    bool longPrompt = false;    /* -M */
    bool mediumPrompt = false;  /* -m */
    bool squeeze = false;       /* -s */
    bool quitAtEof = false;     /* -e : quit at second EOF */
    bool quitAtFirstEof = false;/* -E */
    bool hilite = true;         /* -G turns it off */
    bool tildes = true;         /* -~ turns them off */
    bool mouse = false;         /* --mouse */
    int icase = 0;              /* 0 none, 1 smart (-i), 2 always (-I) */
    int tabw = 8;               /* -x */
    int window = 0;             /* -z */
    std::vector<std::string> startCmds;
};

static Options opt;

/* ------------------------------------------------------------------------ */
/* state                                                                      */

struct Pos { size_t k = 0, sub = 0; };
static bool pos_less(const Pos &a, const Pos &b) { return a.k < b.k || (a.k == b.k && a.sub < b.sub); }

struct View {
    std::unique_ptr<TextSource> src;
    Pos top;
    int hoff = 0;
    bool visActive = false;
    std::vector<size_t> vis;
    size_t visScanned = 0;
    bool visHasPartial = false;
    Searcher filter;
    bool filterNeg = false;
    bool shownOnce = false;
    int eofHits = 0;
};

static Console con;
static int g_cols = 80, g_rows = 25;
static std::vector<std::wstring> g_names;
static std::vector<std::unique_ptr<View>> g_views;
static size_t g_cur = 0;
static View *v = nullptr;               /* current view */
static std::unique_ptr<View> g_help;    /* help screen view */
static View *g_beforeHelp = nullptr;
static Searcher g_search;
static bool g_searchNeg = false;
static bool g_searchFwd = true;
static bool g_hl = true;
static std::string g_message;
static std::string g_numBuf;
static std::vector<std::string> g_searchHist, g_cmdHist;
static std::map<unsigned, std::pair<size_t, size_t>> g_marks;
static std::pair<size_t, size_t> g_prevPos{(size_t)-1, 0};
static bool g_following = false;
static int g_halfSize = 0;
static size_t g_bottomK = 0;            /* last visible index on screen */
static bool g_quit = false;

static RenderOpts ro() { RenderOpts r; r.tabw = opt.tabw; r.rawColor = opt.raw; return r; }
static int text_rows() { return std::max(1, g_rows - 1); }
static int page_rows() { return opt.window > 0 ? std::min(opt.window, text_rows()) : text_rows(); }

/* ---- layout cache --------------------------------------------------------- */

static std::unordered_map<size_t, Layout> g_cache;
static const View *g_cacheView = nullptr;

static void invalidate() { g_cache.clear(); }

static const Layout &get_layout(View &vw, size_t srcLine)
{
    if (g_cacheView != &vw) { g_cache.clear(); g_cacheView = &vw; }
    auto it = g_cache.find(srcLine);
    bool partial = srcLine >= vw.src->complete_lines();   /* may still grow */
    if (it != g_cache.end() && !partial) return it->second;
    if (g_cache.size() > 4000) g_cache.clear();
    Layout L = layout_line(vw.src->line(srcLine), ro());
    return g_cache[srcLine] = std::move(L);
}

/* ---- visible line mapping (filter / squeeze) ------------------------------ */

static size_t total(View &vw) { return vw.visActive ? vw.vis.size() : vw.src->line_count(); }
static size_t src_line(View &vw, size_t k) { return vw.visActive ? (k < vw.vis.size() ? vw.vis[k] : vw.src->line_count()) : k; }

static size_t vis_index(View &vw, size_t srcLine)
{
    if (!vw.visActive) return std::min(srcLine, vw.src->line_count() ? vw.src->line_count() - 1 : 0);
    auto it = std::lower_bound(vw.vis.begin(), vw.vis.end(), srcLine);
    size_t k = (size_t)(it - vw.vis.begin());
    if (k >= vw.vis.size() && k > 0) k = vw.vis.size() - 1;
    return k;
}

static bool line_visible(View &vw, size_t i)
{
    if (vw.filter.active) {
        bool m = vw.filter.matches(plain_text(vw.src->line(i), opt.raw));
        if (m == vw.filterNeg) return false;
    }
    if (opt.squeeze && i > 0 && vw.src->line(i).empty() && vw.src->line(i - 1).empty()) return false;
    return true;
}

static void update_vis(View &vw)
{
    if (!vw.filter.active && !opt.squeeze) {
        vw.visActive = false; vw.vis.clear(); vw.visScanned = 0; vw.visHasPartial = false;
        return;
    }
    vw.visActive = true;
    if (vw.visHasPartial) {
        if (!vw.vis.empty() && vw.vis.back() == vw.visScanned) vw.vis.pop_back();
        vw.visHasPartial = false;
    }
    size_t complete = vw.src->complete_lines();
    for (size_t i = vw.visScanned; i < complete; ++i)
        if (line_visible(vw, i)) vw.vis.push_back(i);
    vw.visScanned = complete;
    if (vw.src->line_count() > complete && line_visible(vw, complete)) {
        vw.vis.push_back(complete);
        vw.visHasPartial = true;
    }
}

static void rebuild_vis(View &vw)
{
    size_t topSrc = total(vw) ? src_line(vw, vw.top.k) : 0;
    vw.vis.clear(); vw.visScanned = 0; vw.visHasPartial = false;
    update_vis(vw);
    vw.top.k = total(vw) ? vis_index(vw, topSrc) : 0;
    vw.top.sub = 0;
    invalidate();
}

/* ---- geometry --------------------------------------------------------------- */

static int ln_width(View &vw)
{
    if (!opt.lineNumbers || &vw == g_help.get()) return 0;
    size_t n = vw.src->line_count();
    int d = 1;
    while (n >= 10) { n /= 10; ++d; }
    return std::max(7, d) + 1;
}
static int avail_cols(View &vw) { return std::max(1, g_cols - ln_width(vw)); }
static bool chopping(View &vw) { return opt.chop || vw.hoff > 0; }

static size_t rows_of(View &vw, size_t k)
{
    if (chopping(vw)) return 1;
    return wrap_rows(get_layout(vw, src_line(vw, k)), avail_cols(vw)).size();
}

static Pos max_top(View &vw)
{
    Pos p;
    size_t tot = total(vw);
    if (tot == 0) return p;
    size_t need = (size_t)text_rows();
    size_t k = tot - 1;
    size_t r = rows_of(vw, k);
    while (need > r && k > 0) { need -= r; --k; r = rows_of(vw, k); }
    if (need >= r) { p.k = k; p.sub = 0; }
    else { p.k = k; p.sub = r - need; }
    return p;
}

static void clamp(View &vw)
{
    size_t tot = total(vw);
    if (tot == 0) { vw.top = Pos(); return; }
    if (vw.top.k >= tot) vw.top.k = tot - 1;
    Pos mt = max_top(vw);
    if (pos_less(mt, vw.top)) vw.top = mt;
    size_t r = rows_of(vw, vw.top.k);
    if (vw.top.sub >= r) vw.top.sub = r - 1;
}

static bool at_end(View &vw)
{
    Pos mt = max_top(vw);
    return !pos_less(vw.top, mt);
}

static void scroll_down(View &vw, size_t n)
{
    Pos mt = max_top(vw);
    while (n-- > 0 && pos_less(vw.top, mt)) {
        if (vw.top.sub + 1 < rows_of(vw, vw.top.k)) vw.top.sub++;
        else { vw.top.k++; vw.top.sub = 0; }
    }
}

static void scroll_up(View &vw, size_t n)
{
    while (n-- > 0) {
        if (vw.top.sub > 0) vw.top.sub--;
        else if (vw.top.k > 0) { vw.top.k--; vw.top.sub = rows_of(vw, vw.top.k) - 1; }
        else break;
    }
}

static void save_prev()
{
    if (v && v != g_help.get() && total(*v)) g_prevPos = {g_cur, src_line(*v, v->top.k)};
}

static void goto_k(View &vw, size_t k)
{
    vw.top.k = k;
    vw.top.sub = 0;
    clamp(vw);
}

static void goto_end(View &vw)
{
    vw.top = max_top(vw);
}

/* ------------------------------------------------------------------------ */
/* drawing                                                                     */

static std::string reverse(const std::string &s) { return "\x1b[7m" + s + "\x1b[27m"; }

static std::string trunc_cols(const std::string &s, int cols)
{
    /* status texts are mostly ASCII; cut on code point boundaries */
    std::string o;
    int w = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned cp;
        size_t n = Console::decode_utf8(s, i, cp);
        int cw = cp < 0x20 ? 0 : cp_width(cp);
        if (w + cw > cols) break;
        o.append(s, i, n);
        w += cw;
        i += n;
    }
    return o;
}

static std::string position_info(View &vw)
{
    size_t tot = vw.src->line_count();
    std::string s = vw.src->name;
    if (g_names.size() > 1 && &vw != g_help.get())
        s += format(" (file %llu of %llu)", (unsigned long long)g_cur + 1, (unsigned long long)g_names.size());
    if (tot == 0) return s + " (empty)";
    size_t a = src_line(vw, vw.top.k) + 1, b = src_line(vw, g_bottomK) + 1;
    s += format(" lines %llu-%llu/%llu", (unsigned long long)a, (unsigned long long)b,
                (unsigned long long)tot);
    if (vw.src->complete()) {
        size_t bytesAt = vw.src->line_offset(src_line(vw, g_bottomK) + 1);
        s += format(" byte %llu/%llu %llu%%", (unsigned long long)bytesAt,
                    (unsigned long long)vw.src->bytes(),
                    (unsigned long long)(vw.src->bytes() ? bytesAt * 100 / vw.src->bytes() : 100));
    }
    if (vw.filter.active) s += " [filter" + std::string(vw.filterNeg ? " !" : " ") + vw.filter.src + "]";
    return s;
}

static std::string status_text(View &vw)
{
    if (!g_message.empty()) return reverse(trunc_cols(g_message, g_cols - 1));
    if (g_following) return reverse("Waiting for data... (interrupt to abort)");
    bool end = at_end(vw) && vw.src->complete();
    if (&vw == g_help.get())
        return reverse(std::string("HELP -- ") + (end ? "END -- Press g to see it again" : "Press RETURN for more") +
                       ", or q when done");
    if (!g_numBuf.empty()) return ":" + g_numBuf;
    if (opt.longPrompt || opt.mediumPrompt) {
        std::string s = opt.longPrompt ? position_info(vw) : vw.src->name;
        if (end) s += " (END)";
        if (!opt.longPrompt && !end && total(vw)) {
            size_t b = src_line(vw, g_bottomK) + 1, tot = vw.src->line_count();
            if (vw.src->complete()) s += format(" %llu%%", (unsigned long long)(b * 100 / std::max<size_t>(tot, 1)));
        }
        if (end && g_cur + 1 < g_names.size()) s += " - Next: " + to_utf8(g_names[g_cur + 1]);
        return reverse(trunc_cols(s, g_cols - 1));
    }
    if (end) {
        std::string s = "(END)";
        if (g_cur + 1 < g_names.size()) s += " - Next: " + to_utf8(g_names[g_cur + 1]);
        return reverse(trunc_cols(s, g_cols - 1));
    }
    if (!vw.shownOnce && !vw.src->isStdin) return reverse(trunc_cols(vw.src->name, g_cols - 1));
    return ":";
}

static void render()
{
    View &vw = *v;
    int lnw = ln_width(vw);
    int avail = avail_cols(vw);
    RenderOpts r = ro();
    std::string f = "\x1b[?25l";
    size_t tot = total(vw);
    size_t k = vw.top.k, sub = vw.top.sub;
    int row = 0;
    const int trows = text_rows();
    g_bottomK = k;
    bool chop = chopping(vw);
    bool doHl = g_hl && opt.hilite && g_search.active && !g_searchNeg;
    while (row < trows) {
        if (k >= tot) {
            f += format("\x1b[%d;1H\x1b[0m\x1b[2K", row + 1);
            if (opt.tildes) f += "\x1b[1m~\x1b[22m";
            ++row;
            continue;
        }
        size_t sl = src_line(vw, k);
        const Layout &L = get_layout(vw, sl);
        Ranges hl;
        if (doHl) hl = g_search.find_all(L.plain);
        g_bottomK = k;
        std::string num;
        if (lnw) num = format("\x1b[2m%*llu\x1b[22m ", lnw - 1, (unsigned long long)sl + 1);
        if (chop) {
            size_t from, to;
            chop_range(L, vw.hoff, avail, from, to);
            f += format("\x1b[%d;1H\x1b[0m\x1b[2K", row + 1) + num;
            emit_cells(f, L, from, to, hl, r, true);
            ++row; ++k; sub = 0;
            continue;
        }
        std::vector<size_t> rs = wrap_rows(L, avail);
        for (size_t s = sub; s < rs.size() && row < trows; ++s) {
            f += format("\x1b[%d;1H\x1b[0m\x1b[2K", row + 1);
            f += s == 0 ? num : std::string((size_t)lnw, ' ');
            size_t to = s + 1 < rs.size() ? rs[s + 1] : L.cells.size();
            emit_cells(f, L, rs[s], to, hl, r, true);
            ++row;
        }
        sub = 0;
        ++k;
    }
    f += format("\x1b[%d;1H\x1b[0m\x1b[2K", g_rows);
    f += status_text(vw);
    f += "\x1b[?25h";
    con.write(f);
    vw.shownOnce = true;
}

/* ------------------------------------------------------------------------ */
/* files                                                                       */

static bool open_view(size_t i, std::string &err)
{
    if (g_views[i]) return true;
    std::unique_ptr<View> nv(new View);
    nv->src.reset(new TextSource);
    if (g_names[i] == L"-") nv->src->open_stdin();
    else if (!nv->src->open_file(g_names[i], err)) return false;
    update_vis(*nv);
    g_views[i] = std::move(nv);
    return true;
}

/* Switch to file i.  If it cannot be opened it is dropped from the list
 * (so later :n / :p skip it) and false is returned. */
static bool switch_file(size_t i)
{
    if (i >= g_names.size()) return false;
    std::string err;
    if (!open_view(i, err)) {
        g_message = err;
        if (i == g_cur) return false;
        g_names.erase(g_names.begin() + (long)i);
        g_views.erase(g_views.begin() + (long)i);
        for (auto it = g_marks.begin(); it != g_marks.end();) {
            if (it->second.first == i) { it = g_marks.erase(it); continue; }
            if (it->second.first > i) it->second.first--;
            ++it;
        }
        if (g_prevPos.first != (size_t)-1) {
            if (g_prevPos.first == i) g_prevPos.first = (size_t)-1;
            else if (g_prevPos.first > i) g_prevPos.first--;
        }
        if (g_cur > i) g_cur--;
        return false;
    }
    g_cur = i;
    v = g_views[i].get();
    invalidate();
    clamp(*v);
    return true;
}

/* ------------------------------------------------------------------------ */
/* commands                                                                    */

static const char *HELP_TEXT =
"\n"
"                   SUMMARY OF LESS COMMANDS\n"
"\n"
"      Commands marked with * may be preceded by a number, N.\n"
"      Notes in parentheses indicate the behavior if N is given.\n"
"\n"
"  h  H  F1             Display this help.\n"
"  q  :q  Q  :Q  ZZ     Exit.\n"
" ---------------------------------------------------------------------------\n"
"\n"
"                           MOVING\n"
"\n"
"  e  ^E  j  ^N  CR  Down *  Forward  one line   (or N lines).\n"
"  y  ^Y  k  ^K  ^P  Up   *  Backward one line   (or N lines).\n"
"  f  ^F  ^V  SPACE  PgDn *  Forward  one window (or N lines).\n"
"  b  ^B  ESC-v  w   PgUp *  Backward one window (or N lines).\n"
"  z                      *  Forward  one window (and set window to N).\n"
"  d  ^D                  *  Forward  one half-window (and set half-window to N).\n"
"  u  ^U                  *  Backward one half-window (and set half-window to N).\n"
"  ESC-)  RightArrow      *  Right one half screen width (or N positions).\n"
"  ESC-(  LeftArrow       *  Left  one half screen width (or N positions).\n"
"  F                         Forward forever; like \"tail -f\".  Any key stops.\n"
"  r  ^R  ^L                 Repaint screen.\n"
"  R                         Repaint screen, discarding buffered input (reload).\n"
"  Mouse wheel               Scroll three lines (run with --mouse).\n"
" ---------------------------------------------------------------------------\n"
"\n"
"                          SEARCHING\n"
"\n"
"  /pattern          *  Search forward for (N-th) matching line.\n"
"  ?pattern          *  Search backward for (N-th) matching line.\n"
"  n                 *  Repeat previous search (for N-th occurrence).\n"
"  N                 *  Repeat previous search in reverse direction.\n"
"  ESC-u                Undo (toggle) search highlighting.\n"
"  &pattern          *  Display only matching lines.  & alone clears the filter.\n"
"        Patterns are regular expressions (ECMAScript syntax).\n"
"        Start a pattern with ! to match lines that do NOT match.\n"
"        Up/Down arrows recall earlier patterns.\n"
" ---------------------------------------------------------------------------\n"
"\n"
"                           JUMPING\n"
"\n"
"  g  <  ESC-<  Home  *  Go to first line in file (or line N).\n"
"  G  >  ESC->  End   *  Go to last line in file (or line N).\n"
"  p  %               *  Go to beginning of file (or N percent into file).\n"
"  m<letter>             Mark the current top line with <letter>.\n"
"  '<letter>             Go to a previously marked position.\n"
"  ''                    Go to the previous position.\n"
"  '^  '$                Go to the beginning / end of the file.\n"
" ---------------------------------------------------------------------------\n"
"\n"
"                        CHANGING FILES\n"
"\n"
"  :e [file]            Examine a new file.\n"
"  :n                *  Examine the (N-th) next file from the command line.\n"
"  :p                *  Examine the (N-th) previous file from the command line.\n"
"  :x                *  Examine the first (or N-th) file from the command line.\n"
"  =  ^G  :f            Print current file name and position.\n"
" ---------------------------------------------------------------------------\n"
"\n"
"                    MISCELLANEOUS COMMANDS\n"
"\n"
"  -<flag>              Toggle an option: -N line numbers, -S chop long lines,\n"
"                       -i / -I ignore case, -R colors, -s squeeze, -M prompt.\n"
"  v                    Edit the current file with %VISUAL% / %EDITOR% / Notepad.\n"
"  !command             Execute a command with the Windows command shell.\n"
"  V                    Print version number of \"less\".\n"
" ---------------------------------------------------------------------------\n"
"\n"
"  " LW_COPYRIGHT "\n"
"  " LW_WRITTEN_BY "\n"
"  " LW_SUPPORT "\n";

static void show_help()
{
    if (v == g_help.get()) return;
    if (!g_help) {
        g_help.reset(new View);
        g_help->src.reset(new TextSource);
        g_help->src->open_memory("HELP", HELP_TEXT);
    }
    g_help->top = Pos();
    g_beforeHelp = v;
    v = g_help.get();
    invalidate();
}

static void leave_help()
{
    v = g_beforeHelp ? g_beforeHelp : g_views[g_cur].get();
    g_beforeHelp = nullptr;
    invalidate();
    clamp(*v);
}

static bool k_matches(View &vw, size_t k)
{
    bool m = g_search.matches(plain_text(vw.src->line(src_line(vw, k)), opt.raw));
    return g_searchNeg ? !m : m;
}

static void do_search(bool forward, bool inclusive, long count)
{
    View &vw = *v;
    if (!g_search.active) { g_message = "No previous regular expression"; return; }
    size_t tot = total(vw);
    if (count < 1) count = 1;
    if (tot > 20000) {
        con.write(format("\x1b[%d;1H\x1b[2K", g_rows) + "Searching...");
    }
    size_t found = (size_t)-1;
    if (forward) {
        for (size_t i = inclusive ? vw.top.k : vw.top.k + 1; i < tot; ++i)
            if (k_matches(vw, i) && --count == 0) { found = i; break; }
    } else {
        for (size_t i = vw.top.k; i-- > 0;)
            if (k_matches(vw, i) && --count == 0) { found = i; break; }
    }
    if (found == (size_t)-1) { g_message = "Pattern not found"; return; }
    save_prev();
    goto_k(vw, found);
}

static bool prompt_line(const std::string &prompt, std::string &result, std::vector<std::string> *hist)
{
    bool ok = con.read_line(g_rows, g_cols, prompt, result, hist);
    if (ok && hist && !result.empty() && (hist->empty() || hist->back() != result)) hist->push_back(result);
    return ok;
}

static void start_search(bool forward, const std::string &patIn, bool interactive)
{
    std::string pat = patIn;
    if (interactive && !prompt_line(forward ? "/" : "?", pat, &g_searchHist)) return;
    bool neg = false;
    if (!pat.empty() && pat[0] == '!') { neg = true; pat.erase(0, 1); }
    if (!pat.empty()) {
        std::string err;
        g_search.compile(pat, opt.icase, err);
        g_searchNeg = neg;
        if (!err.empty()) g_message = err;
    } else if (neg) {
        g_searchNeg = !g_searchNeg;
    }
    g_searchFwd = forward;
    g_hl = true;
    std::string keep = g_message;
    do_search(forward, forward, 1);
    if (g_message.empty()) g_message = keep;
}

static void set_filter(const std::string &patIn)
{
    View &vw = *v;
    std::string pat = patIn;
    bool neg = false;
    if (!pat.empty() && pat[0] == '!') { neg = true; pat.erase(0, 1); }
    if (pat.empty()) { vw.filter.active = false; vw.filterNeg = false; }
    else {
        std::string err;
        vw.filter.compile(pat, opt.icase, err);
        vw.filterNeg = neg;
        if (!err.empty()) g_message = err;
    }
    rebuild_vis(vw);
    clamp(vw);
    if (vw.filter.active && total(vw) == 0) g_message = "No matching lines";
}

static void follow_mode()
{
    g_following = true;
    for (;;) {
        if (v->src->poll()) { update_vis(*v); invalidate(); }
        goto_end(*v);
        render();
        Key k;
        if (con.read_key(k, 250)) {
            if (k.code == K_RESIZE) { con.size(g_cols, g_rows); invalidate(); continue; }
            break;              /* any key (including Ctrl+C) stops following */
        }
    }
    g_following = false;
}

static void suspend_console()
{
    con.leave_alt();
    SetConsoleMode(con.in, con.inMode);
    con.write("\x1b[0m\x1b[?25h\r\n");
}

static void resume_console()
{
    DWORD m = ENABLE_WINDOW_INPUT;
    if (con.mouse) m |= ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS;
    else m |= (con.inMode & (ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE | ENABLE_INSERT_MODE));
    SetConsoleMode(con.in, m);
    if (!opt.noInit) con.enter_alt();
    con.size(g_cols, g_rows);
    invalidate();
}

static void shell_command()
{
    std::string cmd;
    if (!prompt_line("!", cmd, &g_cmdHist)) return;
    suspend_console();
    std::wstring w = from_utf8(cmd);
    if (w.empty()) w = L"cmd.exe";
    _wsystem(w.c_str());
    con.write("\r\n\x1b[7m!done  (press RETURN)\x1b[27m");
    SetConsoleMode(con.in, ENABLE_WINDOW_INPUT);
    Key k;
    do { con.read_key(k); } while (k.code == K_RESIZE);
    resume_console();
}

static void edit_file()
{
    View &vw = *v;
    if (vw.src->isStdin || vw.src->isMemory) { g_message = "Cannot edit standard input"; return; }
    std::wstring editor;
    const wchar_t *e = _wgetenv(L"VISUAL");
    if (!e || !*e) e = _wgetenv(L"EDITOR");
    editor = (e && *e) ? e : L"notepad.exe";
    std::wstring cmdline = editor + L" \"" + vw.src->wname + L"\"";
    suspend_console();
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    } else {
        g_message = "Cannot run editor: " + win_error(GetLastError());
    }
    resume_console();
    size_t topSrc = total(vw) ? src_line(vw, vw.top.k) : 0;
    vw.src->reload();
    rebuild_vis(vw);
    vw.top.k = total(vw) ? vis_index(vw, topSrc) : 0;
    clamp(vw);
}

static void toggle_option(unsigned c)
{
    switch (c) {
    case 'N': opt.lineNumbers = !opt.lineNumbers; g_message = opt.lineNumbers ? "Line numbers on" : "Line numbers off"; break;
    case 'S': opt.chop = !opt.chop; v->hoff = 0; g_message = opt.chop ? "Chop long lines" : "Fold long lines"; break;
    case 'i': opt.icase = opt.icase == 1 ? 0 : 1; g_message = opt.icase ? "Ignore case in searches" : "Case is significant in searches"; break;
    case 'I': opt.icase = opt.icase == 2 ? 0 : 2; g_message = opt.icase ? "Ignore case in searches and in patterns" : "Case is significant in searches"; break;
    case 'R': case 'r': opt.raw = !opt.raw; g_message = opt.raw ? "Output raw ANSI color escape sequences" : "Display control characters as ^X"; break;
    case 's': opt.squeeze = !opt.squeeze; rebuild_vis(*v); g_message = opt.squeeze ? "Squeeze multiple blank lines" : "Display all blank lines"; break;
    case 'M': opt.longPrompt = !opt.longPrompt; g_message = opt.longPrompt ? "Long prompt" : "Short prompt"; break;
    case 'm': opt.mediumPrompt = !opt.mediumPrompt; g_message = opt.mediumPrompt ? "Medium prompt" : "Short prompt"; break;
    case 'G': opt.hilite = !opt.hilite; g_message = opt.hilite ? "Highlight searches" : "Don't highlight searches"; break;
    case '~': opt.tildes = !opt.tildes; break;
    default: g_message = format("There is no -%c option", c < 128 ? (char)c : '?'); return;
    }
    invalidate();
    clamp(*v);
}

static void goto_mark(unsigned c)
{
    if (c == '\'') {
        if (g_prevPos.first == (size_t)-1) return;
        auto p = g_prevPos;
        save_prev();
        if (p.first != g_cur && !switch_file(p.first)) return;
        goto_k(*v, vis_index(*v, p.second));
        return;
    }
    if (c == '^') { save_prev(); goto_k(*v, 0); return; }
    if (c == '$') { save_prev(); goto_end(*v); return; }
    auto it = g_marks.find(c);
    if (it == g_marks.end()) { g_message = "Mark not set"; return; }
    save_prev();
    if (it->second.first != g_cur && !switch_file(it->second.first)) return;
    goto_k(*v, vis_index(*v, it->second.second));
}

static Key next_key()
{
    Key k;
    for (;;) {
        con.read_key(k);
        if (k.code != K_RESIZE) return k;
        con.size(g_cols, g_rows);
        invalidate();
    }
}

static void check_eof_quit(bool wasForward)
{
    if (!wasForward || v == g_help.get()) return;
    if (at_end(*v) && v->src->complete()) {
        if (opt.quitAtFirstEof) { g_quit = true; return; }
        if (opt.quitAtEof && ++v->eofHits >= 2) g_quit = true;
    } else {
        v->eofHits = 0;
    }
}

static void handle(const Key &k)
{
    View &vw = *v;
    if (k.code == K_RESIZE) { con.size(g_cols, g_rows); invalidate(); clamp(vw); return; }
    if (k.code == K_CHAR && k.ch >= '0' && k.ch <= '9') { g_numBuf += (char)k.ch; return; }
    long N = g_numBuf.empty() ? -1 : atol(g_numBuf.c_str());
    g_numBuf.clear();
    size_t n1 = N > 0 ? (size_t)N : 1;
    bool fwd = false;

    unsigned c = k.code == K_CHAR ? k.ch : 0;
    int code = k.code;

    /* ESC prefix commands */
    if (code == K_ESC) {
        Key k2 = next_key();
        unsigned c2 = k2.code == K_CHAR ? k2.ch : 0;
        switch (c2) {
        case 'u': case 'U': g_hl = !g_hl; return;
        case 'v': scroll_up(vw, N > 0 ? n1 : (size_t)page_rows()); return;
        case '(': code = K_LEFT; break;
        case ')': code = K_RIGHT; break;
        case '<': save_prev(); goto_k(vw, 0); return;
        case '>': save_prev(); goto_end(vw); return;
        case 'n': do_search(g_searchFwd, false, (long)n1); return;
        case 'N': do_search(!g_searchFwd, false, (long)n1); return;
        default: return;
        }
        c = 0;
    }
    if (k.alt && c == 'v') { scroll_up(vw, N > 0 ? n1 : (size_t)page_rows()); return; }

    if (code == K_DOWN || code == K_ENTER || c == 'j' || c == 'e' || c == 14 || c == 5 || c == 10) {
        scroll_down(vw, n1); fwd = true;
    } else if (code == K_UP || c == 'k' || c == 'y' || c == 25 || c == 11 || c == 16) {
        scroll_up(vw, n1);
    } else if (code == K_PGDN || c == ' ' || c == 'f' || c == 6 || c == 22) {
        scroll_down(vw, N > 0 ? n1 : (size_t)page_rows()); fwd = true;
    } else if (c == 'z') {
        if (N > 0) opt.window = (int)N;
        scroll_down(vw, (size_t)page_rows()); fwd = true;
    } else if (code == K_PGUP || c == 'b' || c == 2 || c == 'w') {
        if (c == 'w' && N > 0) opt.window = (int)N;
        scroll_up(vw, (N > 0 && c != 'w') ? n1 : (size_t)page_rows());
    } else if (c == 'd' || c == 4) {
        if (N > 0) g_halfSize = (int)N;
        scroll_down(vw, g_halfSize > 0 ? (size_t)g_halfSize : (size_t)std::max(1, text_rows() / 2)); fwd = true;
    } else if (c == 'u' || c == 21) {
        if (N > 0) g_halfSize = (int)N;
        scroll_up(vw, g_halfSize > 0 ? (size_t)g_halfSize : (size_t)std::max(1, text_rows() / 2));
    } else if (code == K_WHEEL_DOWN) {
        scroll_down(vw, 3); fwd = true;
    } else if (code == K_WHEEL_UP) {
        scroll_up(vw, 3);
    } else if (code == K_RIGHT) {
        vw.hoff += N > 0 ? (int)N : std::max(1, avail_cols(vw) / 2);
        invalidate(); clamp(vw);
    } else if (code == K_LEFT) {
        vw.hoff = std::max(0, vw.hoff - (N > 0 ? (int)N : std::max(1, avail_cols(vw) / 2)));
        invalidate(); clamp(vw);
    } else if (code == K_HOME || c == 'g' || c == '<') {
        save_prev();
        if (N > 0) goto_k(vw, vis_index(vw, (size_t)N - 1)); else goto_k(vw, 0);
    } else if (code == K_END || c == 'G' || c == '>') {
        save_prev();
        if (N > 0) goto_k(vw, vis_index(vw, (size_t)N - 1));
        else {
            /* for a pipe, G waits for all data (any key interrupts) */
            while (!vw.src->complete()) {
                if (vw.src->poll()) update_vis(vw);
                Key kk;
                if (con.read_key(kk, 100)) break;
            }
            if (vw.src->poll()) update_vis(vw);
            goto_end(vw);
        }
        fwd = true;
    } else if (c == 'p' || c == '%') {
        save_prev();
        size_t tot = total(vw);
        size_t pct = N > 0 ? std::min<size_t>((size_t)N, 100) : 0;
        goto_k(vw, tot ? std::min(tot - 1, tot * pct / 100) : 0);
    } else if (c == '/') {
        start_search(true, std::string(), true);
    } else if (c == '?') {
        start_search(false, std::string(), true);
    } else if (c == 'n') {
        do_search(g_searchFwd, false, (long)n1);
    } else if (c == 'N') {
        do_search(!g_searchFwd, false, (long)n1);
    } else if (c == '&') {
        std::string pat;
        if (prompt_line("&/", pat, &g_searchHist)) set_filter(pat);
    } else if (c == 'F') {
        follow_mode();
    } else if (c == 'r' || c == 18 || c == 12) {
        con.write("\x1b[2J");
        invalidate();
    } else if (c == 'R') {
        size_t topSrc = total(vw) ? src_line(vw, vw.top.k) : 0;
        vw.src->reload();
        rebuild_vis(vw);
        vw.top.k = total(vw) ? vis_index(vw, topSrc) : 0;
        clamp(vw);
    } else if (c == '=' || c == 7) {
        g_message = position_info(vw);
    } else if (c == 'h' || c == 'H' || code == K_F1) {
        show_help();
    } else if (c == 'q' || c == 'Q') {
        if (v == g_help.get()) leave_help(); else g_quit = true;
    } else if (c == 'Z') {
        Key k2 = next_key();
        if (k2.code == K_CHAR && k2.ch == 'Z') g_quit = true;
    } else if (c == ':') {
        con.write(format("\x1b[%d;1H\x1b[2K:", g_rows));
        Key k2 = next_key();
        unsigned c2 = k2.code == K_CHAR ? k2.ch : 0;
        if (c2 == 'q' || c2 == 'Q') { if (v == g_help.get()) leave_help(); else g_quit = true; }
        else if (c2 == 'n') {
            if (v == g_help.get()) leave_help();
            bool ok = false;
            while (!ok && g_cur + n1 < g_names.size()) ok = switch_file(g_cur + n1);
            if (!ok && g_message.empty()) g_message = "No next file";
        } else if (c2 == 'p') {
            if (v == g_help.get()) leave_help();
            bool ok = false;
            while (!ok && g_cur >= n1) ok = switch_file(g_cur - n1);
            if (!ok && g_message.empty()) g_message = "No previous file";
        } else if (c2 == 'x') {
            if (v == g_help.get()) leave_help();
            size_t t = N > 0 ? (size_t)N - 1 : 0;
            while (t < g_names.size() && t != g_cur && !switch_file(t)) {}
        } else if (c2 == 'f') {
            g_message = position_info(vw);
        } else if (c2 == 'e') {
            std::string fn;
            if (prompt_line("Examine: ", fn, &g_cmdHist) && !fn.empty()) {
                if (v == g_help.get()) leave_help();
                g_names.insert(g_names.begin() + (long)g_cur + 1, from_utf8(fn));
                g_views.insert(g_views.begin() + (long)g_cur + 1, std::unique_ptr<View>());
                for (auto &m : g_marks) if (m.second.first > g_cur) m.second.first++;
                if (!switch_file(g_cur + 1)) {
                    g_names.erase(g_names.begin() + (long)g_cur + 1);
                    g_views.erase(g_views.begin() + (long)g_cur + 1);
                    for (auto &m : g_marks) if (m.second.first > g_cur) m.second.first--;
                }
            }
        }
    } else if (c == 'm') {
        Key k2 = next_key();
        if (k2.code == K_CHAR && v != g_help.get() && total(vw))
            g_marks[k2.ch] = {g_cur, src_line(vw, vw.top.k)};
    } else if (c == '\'') {
        Key k2 = next_key();
        if (k2.code == K_CHAR && v != g_help.get()) goto_mark(k2.ch);
    } else if (c == '-') {
        con.write(format("\x1b[%d;1H\x1b[2K-", g_rows));
        Key k2 = next_key();
        if (k2.code == K_CHAR) toggle_option(k2.ch);
    } else if (c == '!') {
        shell_command();
    } else if (c == 'v') {
        if (v != g_help.get()) edit_file();
    } else if (c == 'V') {
        g_message = format("less %s (%s) - ", LW_FILEVER_STR, arch_name()) + LW_COPYRIGHT;
    } else if (c == 3) {
        /* Ctrl+C: interrupt - nothing running */
    } else {
        if (code != K_TIMEOUT && code != K_NONE) g_message = "Press 'h' for help, 'q' to quit";
    }
    check_eof_quit(fwd);
}

/* Run commands given with +cmd or -p. */
static void run_start_cmd(const std::string &cmd)
{
    if (cmd.empty()) return;
    if (cmd[0] == '/' || cmd[0] == '?') { start_search(cmd[0] == '/', cmd.substr(1), false); return; }
    if (cmd[0] == '&') { set_filter(cmd.substr(1)); return; }
    for (char ch : cmd) {
        Key k;
        k.code = K_CHAR;
        k.ch = (unsigned char)ch;
        handle(k);
    }
}

/* ------------------------------------------------------------------------ */
/* command line                                                                */

static void usage()
{
    std::string s;
    s += "Usage: less [OPTION]... [FILE]...\n";
    s += "A full-screen pager for viewing text files and command output.\n";
    s += "With no FILE, or when FILE is -, read standard input.\n\n";
    s += "  -e, --quit-at-eof         exit the second time end-of-file is reached\n";
    s += "  -E, --QUIT-AT-EOF         exit the first time end-of-file is reached\n";
    s += "  -F, --quit-if-one-screen  exit at once if the text fits on one screen\n";
    s += "  -G, --HILITE-SEARCH       don't highlight search matches\n";
    s += "  -i, --ignore-case         searches ignore case unless pattern has uppercase\n";
    s += "  -I, --IGNORE-CASE         searches always ignore case\n";
    s += "  -m, --long-prompt         medium prompt (name and percent)\n";
    s += "  -M, --LONG-PROMPT         long prompt (name, lines, bytes, percent)\n";
    s += "  -N, --LINE-NUMBERS        show line numbers\n";
    s += "  -p, --pattern=PATTERN     start at the first occurrence of PATTERN\n";
    s += "  -R, --RAW-CONTROL-CHARS   show ANSI color escape sequences in color\n";
    s += "  -r, --raw-control-chars   same as -R\n";
    s += "  -s, --squeeze-blank-lines squeeze multiple blank lines into one\n";
    s += "  -S, --chop-long-lines     chop long lines instead of wrapping\n";
    s += "  -x, --tabs=N              set tab stops every N columns (default 8)\n";
    s += "  -X, --no-init             don't use the alternate screen\n";
    s += "  -z, --window=N            set the scrolling window size\n";
    s += "  -~, --tilde               don't show tildes after end of file\n";
    s += "      --mouse               scroll with the mouse wheel\n";
    s += "  +COMMAND                  run COMMAND at start (e.g. +G, +F, +/error, +100)\n";
    s += "      --help                display this help and exit\n";
    s += "  -V, --version             output version information and exit\n\n";
    s += "Options may also be put in the LESS environment variable.\n";
    s += "Press h inside less for the list of commands.\n\n";
    s += LW_COPYRIGHT "\n" LW_WRITTEN_BY "\n" LW_SUPPORT "\n";
    out(s);
}

static void fail_option(const std::string &msg)
{
    err(std::string(PROG) + ": " + msg + "\n");
    err("Try 'less --help' for more information.\n");
    ExitProcess(1);
}

static bool parse_int(const std::string &s, int &v)
{
    char *e = nullptr;
    long l = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e || l < 0 || l > 100000) return false;
    v = (int)l;
    return true;
}

static void apply_args(const std::vector<std::string> &args, const std::vector<std::wstring> *wargs,
                       std::vector<std::wstring> *files)
{
    bool onlyFiles = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        if (onlyFiles || a == "-" || a.empty() || (a[0] != '-' && a[0] != '+' && a != "/?")) {
            if (files) files->push_back(wargs ? (*wargs)[i] : from_utf8(a));
            continue;
        }
        if (a == "/?") { usage(); ExitProcess(0); }
        if (a == "--") { onlyFiles = true; continue; }
        if (a[0] == '+') {
            std::string c = a.substr(1);
            if (c.size() > 1 && c[0] == '+') c.erase(0, 1);   /* ++cmd: every file */
            opt.startCmds.push_back(c);
            continue;
        }
        if (a.compare(0, 2, "--") == 0) {
            std::string name = a.substr(2), val;
            bool hasVal = false;
            size_t eq = name.find('=');
            if (eq != std::string::npos) { val = name.substr(eq + 1); name = name.substr(0, eq); hasVal = true; }
            auto need = [&]() -> std::string {
                if (hasVal) return val;
                if (i + 1 >= args.size()) fail_option("option --" + name + " requires an argument");
                return args[++i];
            };
            if (name == "help") { usage(); ExitProcess(0); }
            else if (name == "version") { out(version_text(PROG, DESC)); ExitProcess(0); }
            else if (name == "LINE-NUMBERS") opt.lineNumbers = true;
            else if (name == "chop-long-lines") opt.chop = true;
            else if (name == "ignore-case") opt.icase = 1;
            else if (name == "IGNORE-CASE") opt.icase = 2;
            else if (name == "RAW-CONTROL-CHARS" || name == "raw-control-chars") opt.raw = true;
            else if (name == "quit-if-one-screen") opt.quitIfOne = true;
            else if (name == "no-init") opt.noInit = true;
            else if (name == "LONG-PROMPT") opt.longPrompt = true;
            else if (name == "long-prompt") opt.mediumPrompt = true;
            else if (name == "squeeze-blank-lines") opt.squeeze = true;
            else if (name == "quit-at-eof") opt.quitAtEof = true;
            else if (name == "QUIT-AT-EOF") opt.quitAtFirstEof = true;
            else if (name == "HILITE-SEARCH") opt.hilite = false;
            else if (name == "tilde") opt.tildes = false;
            else if (name == "mouse") opt.mouse = true;
            else if (name == "tabs") { if (!parse_int(need(), opt.tabw) || opt.tabw < 1) fail_option("invalid tab size"); }
            else if (name == "window") { if (!parse_int(need(), opt.window)) fail_option("invalid window size"); }
            else if (name == "pattern") opt.startCmds.push_back("/" + need());
            else fail_option("unrecognized option '" + a + "'");
            continue;
        }
        for (size_t j = 1; j < a.size(); ++j) {
            char c = a[j];
            auto value = [&]() -> std::string {
                if (j + 1 < a.size()) { std::string r = a.substr(j + 1); j = a.size(); return r; }
                if (i + 1 >= args.size()) fail_option(std::string("option -") + c + " requires an argument");
                j = a.size();
                return args[++i];
            };
            switch (c) {
            case 'N': opt.lineNumbers = true; break;
            case 'n': opt.lineNumbers = false; break;
            case 'S': opt.chop = true; break;
            case 'i': opt.icase = 1; break;
            case 'I': opt.icase = 2; break;
            case 'R': case 'r': opt.raw = true; break;
            case 'F': opt.quitIfOne = true; break;
            case 'X': opt.noInit = true; break;
            case 'M': opt.longPrompt = true; break;
            case 'm': opt.mediumPrompt = true; break;
            case 's': opt.squeeze = true; break;
            case 'e': opt.quitAtEof = true; break;
            case 'E': opt.quitAtFirstEof = true; break;
            case 'G': opt.hilite = false; break;
            case 'g': break;                    /* highlight only last match: default-ish */
            case '~': opt.tildes = false; break;
            case 'K': case 'q': case 'Q': case 'f': case 'L': case 'w': case 'c': case 'C': case 'd': break; /* accepted */
            case 'x': { int t; if (!parse_int(value(), t) || t < 1) fail_option("invalid tab size"); opt.tabw = t; break; }
            case 'z': { int t; if (!parse_int(value(), t)) fail_option("invalid window size"); opt.window = t; break; }
            case 'p': opt.startCmds.push_back("/" + value()); break;
            case 'V': out(version_text(PROG, DESC)); ExitProcess(0); break;
            case '?': case 'h': usage(); ExitProcess(0); break;
            default: fail_option(std::string("There is no -") + c + " option");
            }
        }
    }
}

static std::vector<std::string> split_env(const std::string &s)
{
    std::vector<std::string> r;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') { if (!cur.empty()) { r.push_back(cur); cur.clear(); } }
        else cur += c;
    }
    if (!cur.empty()) r.push_back(cur);
    return r;
}

/* Output is not a console: behave like cat. */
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
                err(std::string(PROG) + ": " + to_utf8(n) + ": " + win_error(GetLastError()) + "\n");
                rc = 1;
                continue;
            }
        }
        DWORD got;
        while (ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr) && got > 0)
            if (!write_all(o, buf.data(), got)) { if (own) CloseHandle(h); return 1; }
        if (own) CloseHandle(h);
    }
    return rc;
}

/* -F: print directly if everything fits on one screen. */
static bool fits_one_screen()
{
    if (g_names.size() != 1) return false;
    View &vw = *v;
    /* for a pipe, wait until we know */
    while (!vw.src->complete()) {
        vw.src->poll();
        update_vis(vw);
        if (total(vw) > (size_t)text_rows()) return false;
        Sleep(20);
    }
    size_t rows = 0;
    for (size_t k = 0; k < total(vw); ++k) {
        rows += rows_of(vw, k);
        if (rows > (size_t)text_rows()) return false;
    }
    std::string f;
    RenderOpts r = ro();
    int lnw = ln_width(vw);
    for (size_t k = 0; k < total(vw); ++k) {
        size_t sl = src_line(vw, k);
        const Layout &L = get_layout(vw, sl);
        if (lnw) f += format("%*llu ", lnw - 1, (unsigned long long)sl + 1);
        emit_cells(f, L, 0, L.cells.size(), Ranges(), r, con.vt);
        f += "\r\n";
    }
    con.write(f);
    return true;
}

int wmain(int argc, wchar_t **argv)
{
    std::vector<std::wstring> wargs;
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) { wargs.push_back(argv[i]); args.push_back(to_utf8(argv[i])); }

    const wchar_t *envLess = _wgetenv(L"LESS");
    if (envLess && *envLess) {
        std::vector<std::string> ea = split_env(to_utf8(envLess));
        for (auto &e : ea) if (e[0] != '-' && e[0] != '+') e = "-" + e;   /* LESS=SRi style */
        apply_args(ea, nullptr, nullptr);
    }
    std::vector<std::wstring> names;
    apply_args(args, &wargs, &names);
    names = expand_wildcards(names);

    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    bool stdinIsConsole = is_console(hin);
    if (names.empty()) {
        if (stdinIsConsole) {
            err("Missing filename (\"less --help\" for help)\n");
            return 1;
        }
        names.push_back(L"-");
    }

    if (!is_console(GetStdHandle(STD_OUTPUT_HANDLE))) return copy_through(names);

    /* open the first readable file; report the unreadable ones */
    g_names = names;
    g_views.resize(g_names.size());
    int rc = 0;
    size_t first = (size_t)-1;
    for (size_t i = 0; i < g_names.size(); ++i) {
        std::string e;
        if (open_view(i, e)) { first = i; break; }
        err(std::string(PROG) + ": " + e + "\n");
        rc = 1;
    }
    if (first == (size_t)-1) return rc ? rc : 1;
    /* drop the unreadable files before it */
    if (first > 0) {
        g_names.erase(g_names.begin(), g_names.begin() + (long)first);
        g_views.erase(g_views.begin(), g_views.begin() + (long)first);
    }

    if (!con.open(opt.mouse)) { err("less: cannot open the console\n"); return 1; }
    if (!con.vt) {
        con.restore();
        err("less: this console does not support ANSI escape sequences (Windows 10 or newer is required)\n");
        return 1;
    }
    con.size(g_cols, g_rows);
    g_cur = 0;
    v = g_views[0].get();

    if (opt.quitIfOne && opt.startCmds.empty() && fits_one_screen()) {
        con.restore();
        return rc;
    }

    if (!opt.noInit) con.enter_alt();
    for (const auto &c : opt.startCmds) run_start_cmd(c);
    clamp(*v);

    while (!g_quit) {
        render();
        Key k;
        bool streaming = !v->src->complete();
        if (streaming) {
            if (!con.read_key(k, 150)) {
                if (v->src->poll()) { update_vis(*v); invalidate(); }
                continue;
            }
        } else {
            con.read_key(k);
        }
        if (k.code != K_RESIZE) g_message.clear();
        if (v->src->is_stream() && v->src->poll()) { update_vis(*v); invalidate(); }
        handle(k);
    }

    if (opt.noInit) con.write(format("\x1b[%d;1H\x1b[0m\x1b[2K", g_rows));
    con.restore();
    for (auto &vw : g_views) if (vw) vw->src->close();
    /* a reader thread may still be blocked on a pipe: exit without joining */
    ExitProcess((UINT)rc);
    return rc;
}
