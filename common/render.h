/*
 * render.h - turns a line of text into screen cells for the pagers:
 * tab expansion, ^X control characters, UTF-8 display width, optional
 * ANSI color pass-through (-R), wrapping, chopping and search highlights.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#ifndef LW_RENDER_H
#define LW_RENDER_H

#include "util.h"
#include "console.h"

#include <regex>
#include <utility>

namespace lw {

/* Display width of a code point: 0 for combining marks, 2 for East Asian
 * wide / emoji, 1 otherwise. */
inline int cp_width(unsigned c)
{
    if (c == 0) return 0;
    if ((c >= 0x0300 && c <= 0x036F) || (c >= 0x0483 && c <= 0x0489) || (c >= 0x0591 && c <= 0x05BD) ||
        (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || (c >= 0x0E31 && c <= 0x0E3A && c != 0x0E32 && c != 0x0E33) ||
        (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x200B && c <= 0x200F) ||
        (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xFE20 && c <= 0xFE2F) ||
        c == 0xFEFF || (c >= 0xE0100 && c <= 0xE01EF))
        return 0;
    if ((c >= 0x1100 && c <= 0x115F) || c == 0x2329 || c == 0x232A ||
        (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) || (c >= 0xAC00 && c <= 0xD7A3) ||
        (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
        (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) || (c >= 0x1F900 && c <= 0x1F9FF) ||
        (c >= 0x1F680 && c <= 0x1F6FF) || (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    return 1;
}

struct RenderOpts {
    int tabw = 8;
    bool rawColor = false;      /* pass ANSI SGR color sequences through */
};

struct Cell {
    std::string txt;            /* bytes to print                       */
    std::string esc;            /* SGR sequences to emit before it (-R) */
    int w = 1;                  /* display columns                      */
    int col = 0;                /* starting column within the line      */
    bool special = false;       /* control/invalid: shown in reverse    */
    size_t plain = 0, plainEnd = 0;   /* range in the plain text        */
};

struct Layout {
    std::vector<Cell> cells;
    std::string plain;          /* text without color sequences (search) */
    int width = 0;
};

/* Length of an ANSI escape sequence at p (ESC already at p[0]); 0 if it is
 * not a recognised sequence.  isSgr tells whether it is a color (m). */
inline size_t ansi_len(const char *p, size_t n, bool &isSgr)
{
    isSgr = false;
    if (n < 2) return 0;
    if (p[1] == '[') {
        size_t i = 2;
        while (i < n && ((p[i] >= 0x30 && p[i] <= 0x3F) || (p[i] >= 0x20 && p[i] <= 0x2F))) ++i;
        if (i < n && p[i] >= 0x40 && p[i] <= 0x7E) { isSgr = p[i] == 'm'; return i + 1; }
        return 0;
    }
    if (p[1] == ']') {          /* OSC ... BEL or ST */
        for (size_t i = 2; i < n; ++i) {
            if (p[i] == '\a') return i + 1;
            if (p[i] == 0x1b && i + 1 < n && p[i + 1] == '\\') return i + 2;
        }
        return 0;
    }
    return 0;
}

/* Text with color sequences removed (for searching). */
inline std::string plain_text(const std::string &line, bool rawColor)
{
    if (!rawColor || line.find('\x1b') == std::string::npos) return line;
    std::string o;
    o.reserve(line.size());
    for (size_t i = 0; i < line.size();) {
        if (line[i] == 0x1b) {
            bool sgr;
            size_t l = ansi_len(line.data() + i, line.size() - i, sgr);
            if (l) { i += l; continue; }
        }
        o += line[i++];
    }
    return o;
}

inline Layout layout_line(const std::string &line, const RenderOpts &ro)
{
    Layout L;
    L.cells.reserve(line.size());
    std::string pendingEsc;
    int col = 0;
    const char *p = line.data();
    size_t n = line.size();
    auto add = [&](std::string txt, int w, bool special, size_t pl, size_t ple) {
        Cell c;
        c.txt = std::move(txt);
        c.w = w; c.col = col; c.special = special; c.plain = pl; c.plainEnd = ple;
        c.esc.swap(pendingEsc);
        L.cells.push_back(std::move(c));
        col += w;
    };
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)p[i];
        if (c == 0x1b && ro.rawColor) {
            bool sgr;
            size_t l = ansi_len(p + i, n - i, sgr);
            if (l) {
                if (sgr) pendingEsc.append(p + i, l);
                i += l;
                continue;
            }
        }
        size_t pl = L.plain.size();
        if (c == '\t') {
            L.plain += '\t';
            int spaces = ro.tabw - (col % ro.tabw);
            for (int s = 0; s < spaces; ++s) add(" ", 1, false, pl, pl + 1);
            ++i;
            continue;
        }
        if (c < 0x20 || c == 0x7F) {
            L.plain += (char)c;
            std::string t = "^";
            t += (char)(c == 0x7F ? '?' : c + '@');
            add(t, 2, true, pl, pl + 1);
            ++i;
            continue;
        }
        if (c < 0x80) {
            L.plain += (char)c;
            add(std::string(1, (char)c), 1, false, pl, pl + 1);
            ++i;
            continue;
        }
        unsigned cp;
        size_t len = Console::decode_utf8(p + i, n - i, cp);
        if (len == 1) {             /* invalid byte */
            L.plain += (char)c;
            add(format("<%02X>", c), 4, true, pl, pl + 1);
            ++i;
            continue;
        }
        L.plain.append(p + i, len);
        int w = cp_width(cp);
        if (w == 0 && !L.cells.empty() && pendingEsc.empty()) {
            Cell &last = L.cells.back();        /* combining mark joins previous */
            last.txt.append(p + i, len);
            last.plainEnd = L.plain.size();
        } else {
            add(std::string(p + i, len), w == 0 ? 1 : w, false, pl, pl + len);
            if (w == 0) L.cells.back().txt = " " + L.cells.back().txt;
        }
        i += len;
    }
    if (!pendingEsc.empty()) {      /* trailing colors: attach to an empty cell */
        Cell c;
        c.w = 0; c.col = col; c.plain = c.plainEnd = L.plain.size();
        c.esc.swap(pendingEsc);
        L.cells.push_back(std::move(c));
    }
    L.width = col;
    return L;
}

/* Cell index where each wrapped row starts. */
inline std::vector<size_t> wrap_rows(const Layout &L, int cols)
{
    std::vector<size_t> rows{0};
    int w = 0;
    for (size_t i = 0; i < L.cells.size(); ++i) {
        int cw = L.cells[i].w;
        if (w + cw > cols && w > 0) { rows.push_back(i); w = 0; }
        w += cw;
    }
    return rows;
}

typedef std::vector<std::pair<size_t, size_t>> Ranges;    /* plain-text match ranges */

/* Emit cells [from, to) to o.  Colors before 'from' are replayed so that a
 * wrapped or horizontally scrolled row keeps its color (rawColor mode). */
inline void emit_cells(std::string &o, const Layout &L, size_t from, size_t to,
                       const Ranges &hl, const RenderOpts &ro, bool vt)
{
    if (ro.rawColor && vt)
        for (size_t k = 0; k < from && k < L.cells.size(); ++k) o += L.cells[k].esc;
    size_t r = 0;
    bool inHL = false;
    for (size_t k = from; k < to && k < L.cells.size(); ++k) {
        const Cell &c = L.cells[k];
        if (ro.rawColor && vt && !c.esc.empty()) {
            o += c.esc;
            if (inHL) o += "\x1b[7m";
        }
        bool h = false;
        while (r < hl.size() && hl[r].second <= c.plain) ++r;
        if (r < hl.size() && hl[r].first < c.plainEnd && hl[r].second > c.plain) h = true;
        if (vt && h != inHL) { o += h ? "\x1b[7m" : "\x1b[27m"; inHL = h; }
        if (c.special && vt && !inHL) { o += "\x1b[7m"; o += c.txt; o += "\x1b[27m"; }
        else o += c.txt;
    }
    if (vt && inHL) o += "\x1b[27m";
    if (vt && ro.rawColor) o += "\x1b[0m";
}

/* Cell range [from, to) visible when the line is shifted left by hoff
 * columns and the screen is cols wide (chop mode). */
inline void chop_range(const Layout &L, int hoff, int cols, size_t &from, size_t &to)
{
    from = 0;
    while (from < L.cells.size() && L.cells[from].col < hoff) ++from;
    to = from;
    while (to < L.cells.size() && L.cells[to].col + L.cells[to].w <= hoff + cols) ++to;
    /* include zero-width color carriers at the end */
    while (to < L.cells.size() && L.cells[to].w == 0) ++to;
}

/* ---- searching ----------------------------------------------------------- */

class Searcher {
public:
    std::string src;
    bool active = false;

    /* icaseMode: 0 = case sensitive, 1 = smart (ignore unless pattern has
     * uppercase, like less -i), 2 = always ignore (less -I). */
    bool compile(const std::string &pattern, int icaseMode, std::string &errmsg)
    {
        src = pattern;
        bool icase = icaseMode == 2 || (icaseMode == 1 && !has_upper(pattern));
        auto flags = std::regex::ECMAScript;
        if (icase) flags |= std::regex::icase;
        try {
            re_ = std::regex(pattern, flags);
            errmsg.clear();
        } catch (const std::regex_error &) {
            /* fall back to a literal search */
            re_ = std::regex(escape(pattern), flags);
            errmsg = "Invalid regular expression - searching for literal text";
        }
        active = true;
        return true;
    }

    bool matches(const std::string &plain) const
    {
        return active && std::regex_search(plain, re_);
    }

    Ranges find_all(const std::string &plain) const
    {
        Ranges r;
        if (!active) return r;
        auto b = std::sregex_iterator(plain.begin(), plain.end(), re_);
        for (auto it = b; it != std::sregex_iterator(); ++it) {
            size_t pos = (size_t)it->position(0), len = (size_t)it->length(0);
            if (len) r.push_back({pos, pos + len});
            if (r.size() > 1000) break;
        }
        return r;
    }

private:
    std::regex re_;
    static bool has_upper(const std::string &s)
    {
        for (char c : s) if (c >= 'A' && c <= 'Z') return true;
        return false;
    }
    static std::string escape(const std::string &s)
    {
        std::string o;
        for (char c : s) {
            if (strchr("\\^$.|?*+()[]{}", c)) o += '\\';
            o += c;
        }
        return o;
    }
};

} /* namespace lw */

#endif
