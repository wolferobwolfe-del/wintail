/* scripted console for tests: keys from $SHIM_KEYS, size from $SHIM_COLS/$SHIM_ROWS */
#pragma once
#define INFINITE 0xFFFFFFFF
#define ENABLE_WINDOW_INPUT 8
#define ENABLE_MOUSE_INPUT 16
#define ENABLE_EXTENDED_FLAGS 0x80
#define ENABLE_QUICK_EDIT_MODE 0x40
#define ENABLE_INSERT_MODE 0x20
#define ENABLE_WRAP_AT_EOL_OUTPUT 2
#define KEY_EVENT 1
#define MOUSE_EVENT 2
#define WINDOW_BUFFER_SIZE_EVENT 4
#define MOUSE_WHEELED 4
#define LEFT_CTRL_PRESSED 8
#define RIGHT_CTRL_PRESSED 4
#define LEFT_ALT_PRESSED 2
#define SHIFT_PRESSED 16
#define VK_BACK 8
#define VK_TAB 9
#define VK_RETURN 13
#define VK_SHIFT 16
#define VK_CONTROL 17
#define VK_MENU 18
#define VK_CAPITAL 20
#define VK_ESCAPE 27
#define VK_PRIOR 33
#define VK_NEXT 34
#define VK_END 35
#define VK_HOME 36
#define VK_LEFT 37
#define VK_UP 38
#define VK_RIGHT 39
#define VK_DOWN 40
#define VK_INSERT 45
#define VK_DELETE 46
#define VK_LWIN 91
#define VK_RWIN 92
#define VK_F1 112
#define VK_NUMLOCK 144
#define VK_SCROLL 145
#define HIWORD(x) ((WORD)(((DWORD)(x) >> 16) & 0xFFFF))
#define ZeroMemory(p, n) memset((p), 0, (n))
typedef short SHORT;
typedef struct { SHORT X, Y; } COORD;
typedef struct { SHORT Left, Top, Right, Bottom; } SMALL_RECT;
typedef struct { COORD dwSize, dwCursorPosition; WORD wAttributes; SMALL_RECT srWindow; COORD dwMaximumWindowSize; } CONSOLE_SCREEN_BUFFER_INFO;
typedef struct { BOOL bKeyDown; WORD wRepeatCount, wVirtualKeyCode, wVirtualScanCode; union { wchar_t UnicodeChar; char AsciiChar; } uChar; DWORD dwControlKeyState; } KEY_EVENT_RECORD;
typedef struct { COORD dwMousePosition; DWORD dwButtonState, dwControlKeyState, dwEventFlags; } MOUSE_EVENT_RECORD;
typedef struct { WORD EventType; union { KEY_EVENT_RECORD KeyEvent; MOUSE_EVENT_RECORD MouseEvent; } Event; } INPUT_RECORD;
typedef struct { DWORD cb; } STARTUPINFOW;
typedef struct { HANDLE hProcess, hThread; } PROCESS_INFORMATION;

inline BOOL GetConsoleScreenBufferInfo(HANDLE, CONSOLE_SCREEN_BUFFER_INFO *bi)
{
    int c = getenv("SHIM_COLS") ? atoi(getenv("SHIM_COLS")) : 80, r = getenv("SHIM_ROWS") ? atoi(getenv("SHIM_ROWS")) : 24;
    memset(bi, 0, sizeof *bi); bi->srWindow.Right = c - 1; bi->srWindow.Bottom = r - 1; return TRUE;
}
inline DWORD GetTickCount() { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (DWORD)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000); }

/* key script: plain chars, {ENTER} {ESC} {UP} {DOWN} {LEFT} {RIGHT} {PGUP} {PGDN} {HOME} {END} {BS}
 * {C-x} ctrl, {WAIT} (one timeout), {SNAP} (screen marker), {SLEEP} (300ms) */
struct ShimKeys {
    std::vector<std::string> toks; size_t i = 0; int extraQ = 0;
    ShimKeys() {
        const char *s = getenv("SHIM_KEYS"); if (!s) s = "";
        for (const char *p = s; *p;) {
            if (*p == '{') { const char *e = strchr(p, '}'); toks.push_back(std::string(p, e - p + 1)); p = e + 1; }
            else { toks.push_back(std::string(1, *p)); ++p; }
        }
    }
};
inline ShimKeys &shim_keys() { static ShimKeys k; return k; }
inline void shim_marker() { fflush(stdout); write(1, "\x01SNAP\x01", 6); }

inline DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    if (h != SHIM_CONIN) return kill((pid_t)(long)h, 0) == 0 ? WAIT_TIMEOUT : WAIT_OBJECT_0;
    ShimKeys &k = shim_keys();
    while (k.i < k.toks.size()) {
        const std::string &t = k.toks[k.i];
        if (t == "{SNAP}") { shim_marker(); k.i++; continue; }
        if (t == "{SLEEP}") { usleep(300000); k.i++; continue; }
        if (t == "{WAIT}") { k.i++; if (ms != INFINITE) { usleep(ms * 1000); return WAIT_TIMEOUT; } continue; }
        return WAIT_OBJECT_0;
    }
    if (ms != INFINITE && ms < 1000) { usleep(ms * 1000); return WAIT_TIMEOUT; }
    if (++k.extraQ > 30) { shim_marker(); _exit(99); }
    return WAIT_OBJECT_0;
}
inline BOOL ReadConsoleInputW(HANDLE, INPUT_RECORD *r, DWORD, DWORD *n)
{
    ShimKeys &k = shim_keys();
    memset(r, 0, sizeof *r); r->EventType = KEY_EVENT; r->Event.KeyEvent.bKeyDown = TRUE; *n = 1;
    std::string t = k.i < k.toks.size() ? k.toks[k.i++] : "q";
    KEY_EVENT_RECORD &ke = r->Event.KeyEvent;
    static const struct { const char *n; WORD vk; } m[] = {{"{ENTER}",VK_RETURN},{"{ESC}",VK_ESCAPE},{"{UP}",VK_UP},{"{DOWN}",VK_DOWN},{"{LEFT}",VK_LEFT},{"{RIGHT}",VK_RIGHT},{"{PGUP}",VK_PRIOR},{"{PGDN}",VK_NEXT},{"{HOME}",VK_HOME},{"{END}",VK_END},{"{BS}",VK_BACK}};
    for (auto &e : m) if (t == e.n) { ke.wVirtualKeyCode = e.vk; ke.uChar.UnicodeChar = e.vk == VK_RETURN ? 13 : e.vk == VK_ESCAPE ? 27 : e.vk == VK_BACK ? 8 : 0; return TRUE; }
    if (t.size() == 5 && t.compare(0, 3, "{C-") == 0) { ke.uChar.UnicodeChar = (wchar_t)(t[3] & 31); ke.dwControlKeyState = LEFT_CTRL_PRESSED; ke.wVirtualKeyCode = (WORD)toupper(t[3]); return TRUE; }
    ke.uChar.UnicodeChar = (wchar_t)(unsigned char)t[0]; ke.wVirtualKeyCode = isalnum((unsigned char)t[0]) ? (WORD)toupper((unsigned char)t[0]) : (t[0] == ' ' ? 32 : 0xBA);
    return TRUE;
}
inline wchar_t *_wgetenv(const wchar_t *) { return nullptr; }
inline int _wsystem(const wchar_t *c) { return system(shim_nar(c).c_str()); }
inline BOOL CreateProcessW(const wchar_t *, wchar_t *, void *, void *, BOOL, DWORD, void *, void *, STARTUPINFOW *, PROCESS_INFORMATION *) { shim_err = 2; return FALSE; }
