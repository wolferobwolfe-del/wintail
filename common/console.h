/*
 * console.h - Win32 console handling for the pagers (more, less):
 * raw keyboard input from CONIN$, screen size, VT output, line editing.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#ifndef LW_CONSOLE_H
#define LW_CONSOLE_H

#include "util.h"

namespace lw {

enum KeyCode {
    K_NONE = 0, K_CHAR = 1,
    K_UP = 0x100, K_DOWN, K_LEFT, K_RIGHT, K_PGUP, K_PGDN, K_HOME, K_END,
    K_ENTER, K_ESC, K_BACKSPACE, K_TAB, K_DEL, K_INS, K_F1,
    K_WHEEL_UP, K_WHEEL_DOWN, K_RESIZE, K_TIMEOUT
};

struct Key {
    int code = K_NONE;      /* K_CHAR for printable/control characters    */
    unsigned ch = 0;        /* character (code point) when code == K_CHAR */
    bool ctrl = false, alt = false, shift = false;
};

class Console;
static Console *g_console_for_handler = nullptr;

class Console {
public:
    HANDLE in = nullptr, out = nullptr;
    DWORD inMode = 0, outMode = 0;
    UINT oldOutCP = 0;
    bool vt = false;
    bool active = false;
    bool alt = false;
    bool mouse = false;
    unsigned pendingHigh = 0;   /* high surrogate waiting for its partner */

    ~Console() { restore(); }

    /* Open the console for interactive use.  Output must be a console. */
    bool open(bool wantMouse)
    {
        out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!is_console(out)) return false;
        in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, 0, nullptr);
        if (in == INVALID_HANDLE_VALUE) { in = nullptr; return false; }
        GetConsoleMode(in, &inMode);
        GetConsoleMode(out, &outMode);
        oldOutCP = GetConsoleOutputCP();
        SetConsoleOutputCP(CP_UTF8);
        DWORD m = ENABLE_WINDOW_INPUT;              /* no line input, no echo, Ctrl+C as a key */
        if (wantMouse) { m |= ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS; mouse = true; }
        else m |= (inMode & (ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE | ENABLE_INSERT_MODE));
        SetConsoleMode(in, m);
        vt = SetConsoleMode(out, outMode | ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT |
                                 ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
        active = true;
        g_console_for_handler = this;
        SetConsoleCtrlHandler(&Console::handler, TRUE);
        return true;
    }

    void restore()
    {
        if (!active) return;
        if (alt) leave_alt();
        if (vt) write("\x1b[0m\x1b[?25h");
        SetConsoleMode(in, inMode);
        SetConsoleMode(out, outMode);
        if (oldOutCP) SetConsoleOutputCP(oldOutCP);
        if (in) CloseHandle(in);
        in = nullptr;
        active = false;
    }

    static BOOL WINAPI handler(DWORD)
    {
        if (g_console_for_handler) g_console_for_handler->restore();
        return FALSE;
    }

    void enter_alt() { if (vt && !alt) { write("\x1b[?1049h\x1b[H\x1b[2J"); alt = true; } }
    void leave_alt() { if (vt && alt) { write("\x1b[?1049l"); alt = false; } }

    void size(int &cols, int &rows) const
    {
        CONSOLE_SCREEN_BUFFER_INFO bi;
        if (GetConsoleScreenBufferInfo(out, &bi)) {
            cols = bi.srWindow.Right - bi.srWindow.Left + 1;
            rows = bi.srWindow.Bottom - bi.srWindow.Top + 1;
        } else { cols = 80; rows = 25; }
        if (cols < 10) cols = 10;
        if (rows < 3) rows = 3;
    }

    void write(const std::string &s) const { write_text(out, s); }

    /* Wait for a key.  timeoutMs = INFINITE to block.  Returns false on
     * timeout (key.code = K_TIMEOUT). */
    bool read_key(Key &k, DWORD timeoutMs = INFINITE)
    {
        k = Key();
        DWORD start = GetTickCount();
        for (;;) {
            DWORD wait = timeoutMs;
            if (timeoutMs != INFINITE) {
                DWORD el = GetTickCount() - start;
                wait = el >= timeoutMs ? 0 : timeoutMs - el;
            }
            if (WaitForSingleObject(in, wait) != WAIT_OBJECT_0) { k.code = K_TIMEOUT; return false; }
            INPUT_RECORD r;
            DWORD n = 0;
            if (!ReadConsoleInputW(in, &r, 1, &n) || n == 0) continue;
            if (r.EventType == WINDOW_BUFFER_SIZE_EVENT) { k.code = K_RESIZE; return true; }
            if (r.EventType == MOUSE_EVENT) {
                const MOUSE_EVENT_RECORD &me = r.Event.MouseEvent;
                if (me.dwEventFlags & MOUSE_WHEELED) {
                    short delta = (short)HIWORD(me.dwButtonState);
                    k.code = delta > 0 ? K_WHEEL_UP : K_WHEEL_DOWN;
                    return true;
                }
                continue;
            }
            if (r.EventType != KEY_EVENT) continue;
            const KEY_EVENT_RECORD &ke = r.Event.KeyEvent;
            if (!ke.bKeyDown) continue;
            DWORD st = ke.dwControlKeyState;
            k.ctrl = (st & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
            k.alt = (st & LEFT_ALT_PRESSED) != 0;      /* right alt = AltGr */
            k.shift = (st & SHIFT_PRESSED) != 0;
            switch (ke.wVirtualKeyCode) {
            case VK_UP: k.code = K_UP; return true;
            case VK_DOWN: k.code = K_DOWN; return true;
            case VK_LEFT: k.code = K_LEFT; return true;
            case VK_RIGHT: k.code = K_RIGHT; return true;
            case VK_PRIOR: k.code = K_PGUP; return true;
            case VK_NEXT: k.code = K_PGDN; return true;
            case VK_HOME: k.code = K_HOME; return true;
            case VK_END: k.code = K_END; return true;
            case VK_INSERT: k.code = K_INS; return true;
            case VK_DELETE: k.code = K_DEL; return true;
            case VK_F1: k.code = K_F1; return true;
            case VK_RETURN: k.code = K_ENTER; return true;
            case VK_ESCAPE: k.code = K_ESC; return true;
            case VK_BACK: k.code = K_BACKSPACE; return true;
            case VK_TAB: k.code = K_TAB; return true;
            case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_CAPITAL:
            case VK_LWIN: case VK_RWIN: case VK_NUMLOCK: case VK_SCROLL:
                continue;
            default: break;
            }
            unsigned c = ke.uChar.UnicodeChar;
            if (c == 0) continue;
            if (c >= 0xD800 && c <= 0xDBFF) { pendingHigh = c; continue; }
            if (c >= 0xDC00 && c <= 0xDFFF) {
                if (!pendingHigh) continue;
                c = 0x10000 + ((pendingHigh - 0xD800) << 10) + (c - 0xDC00);
                pendingHigh = 0;
            }
            k.code = K_CHAR;
            k.ch = c;
            return true;
        }
    }

    /* Simple line editor on the given screen row (1-based).  Returns false
     * if cancelled (ESC, Ctrl+C, or backspace on an empty line). */
    bool read_line(int row, int cols, const std::string &prompt, std::string &result,
                   std::vector<std::string> *history = nullptr)
    {
        std::u32string buf;
        size_t hidx = history ? history->size() : 0;
        auto to_u8 = [](const std::u32string &u) {
            std::string s;
            for (char32_t c : u) append_utf8(s, (unsigned)c);
            return s;
        };
        auto from_u8 = [](const std::string &s) {
            std::u32string u;
            for (size_t i = 0; i < s.size();) {
                unsigned cp; size_t n = decode_utf8(s, i, cp);
                u.push_back((char32_t)cp); i += n;
            }
            return u;
        };
        for (;;) {
            std::string shown = to_u8(buf);
            /* keep the tail visible if the input is too long */
            size_t maxw = (size_t)std::max(1, cols - (int)prompt.size() - 1);
            std::u32string tailv = buf.size() > maxw ? buf.substr(buf.size() - maxw) : buf;
            write(format("\x1b[%d;1H\x1b[0m\x1b[2K", row) + prompt + to_u8(tailv) + "\x1b[?25h");
            Key k;
            if (!read_key(k)) continue;
            if (k.code == K_ENTER) { result = shown; write("\x1b[?25l"); return true; }
            if (k.code == K_ESC || (k.code == K_CHAR && k.ch == 3)) { write("\x1b[?25l"); return false; }
            if (k.code == K_BACKSPACE || (k.code == K_CHAR && k.ch == 8)) {
                if (buf.empty()) { write("\x1b[?25l"); return false; }
                buf.pop_back();
                continue;
            }
            if (k.code == K_CHAR && k.ch == 21) { buf.clear(); continue; }   /* Ctrl+U */
            if (k.code == K_CHAR && k.ch == 23) {                           /* Ctrl+W */
                while (!buf.empty() && buf.back() == U' ') buf.pop_back();
                while (!buf.empty() && buf.back() != U' ') buf.pop_back();
                continue;
            }
            if (history && k.code == K_UP && hidx > 0) { buf = from_u8((*history)[--hidx]); continue; }
            if (history && k.code == K_DOWN) {
                if (hidx + 1 < history->size()) buf = from_u8((*history)[++hidx]);
                else { hidx = history->size(); buf.clear(); }
                continue;
            }
            if (k.code == K_CHAR && k.ch >= 0x20) buf.push_back((char32_t)k.ch);
        }
    }

    static void append_utf8(std::string &s, unsigned c)
    {
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
        else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 63)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    }

    /* Decode one UTF-8 sequence at s[i]; returns its length (>=1).  Invalid
     * bytes decode as U+FFFD with length 1. */
    static size_t decode_utf8(const std::string &s, size_t i, unsigned &cp)
    {
        return decode_utf8(s.data() + i, s.size() - i, cp);
    }
    static size_t decode_utf8(const char *p, size_t n, unsigned &cp)
    {
        unsigned char c = (unsigned char)p[0];
        size_t len; unsigned min;
        if (c < 0x80) { cp = c; return 1; }
        else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else { cp = 0xFFFD; return 1; }
        if (len > n) { cp = 0xFFFD; return 1; }
        for (size_t k = 1; k < len; ++k) {
            unsigned char cc = (unsigned char)p[k];
            if ((cc & 0xC0) != 0x80) { cp = 0xFFFD; return 1; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFD; return 1; }
        return len;
    }
};

} /* namespace lw */

#endif
