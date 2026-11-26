# tail, more & less for Windows

Native Win32 console ports of the Unix `tail`, `more` and `less` commands,
written in C++. Each one is a single self-contained `.exe` with no runtime DLLs,
built in both 32-bit and 64-bit versions.

    (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
    Program Written by Robert Wolfe <rwolfe@twc.com>
    Support BBS - <http://brinkbbs.org>

Each program reports its version, author and build date and time with
`--version`. The same details are in the file's Windows version information
(Explorer > Properties > Details): Company, Copyright, Comments, Author,
Support BBS, Build Date, Build Time and Build Timestamp.

## Installation

Copy `tail.exe`, `more.exe` and `less.exe` into a folder on your `PATH`.
The 32-bit build runs on any Windows from 7 on. The 64-bit build needs 64-bit
Windows.

`less` needs ANSI escape sequence support in the console, which means
Windows 10 or later (or Windows Terminal). `tail` and `more` also work on
older consoles; `more` shows plain text there.

Windows already includes a `MORE.COM`. In the same folder `.COM` wins over
`.EXE`, but a folder that comes earlier on `PATH` wins over
`C:\Windows\System32`. To be certain you get this one, type `more.exe`.

## tail - output the last part of files / follow logs

    tail [OPTION]... [FILE]...

| Option | Meaning |
|---|---|
| `-n, --lines=[+]NUM` | last NUM lines (default 10); `+NUM` starts at line NUM |
| `-c, --bytes=[+]NUM` | last NUM bytes; `+NUM` starts at byte NUM |
| `-f, --follow[=name\|descriptor]` | keep printing data as the file grows |
| `-F` | `--follow=name --retry`: survives log rotation (rename/delete/recreate) and truncation |
| `--retry` | keep trying to open a file that is missing or inaccessible |
| `-s, --sleep-interval=N` | polling interval in seconds (default 1.0); directory change notifications usually wake tail sooner |
| `--pid=PID` | with `-f`, exit after process PID ends |
| `-q` / `-v` | never / always print `==> file <==` headers |
| `-z` | NUL-terminated lines |
| `-NUM`, `+NUM` | old-style forms, e.g. `tail -20 file` |

Log-streaming extensions:

| Option | Meaning |
|---|---|
| `-g, --grep=REGEX` | only lines matching REGEX (repeatable; any match) |
| `-x, --exclude=REGEX` | drop lines matching REGEX (repeatable) |
| `-i, --ignore-case` | case-insensitive `--grep` / `--exclude` / `--highlight` |
| `-H, --highlight=REGEX` | highlight matches in red |
| `-t, --timestamps` | prefix each line with the local time it was printed |
| `--color=auto\|always\|never` | color control (auto = only on a console) |

With `--grep`, `-n 20` shows the last 20 *matching* lines. NUM accepts
suffixes: `b` 512, `K` 1024, `kB` 1000, `M`, `MB`, `G`, `GB` and so on. The
`*` and `?` wildcards are expanded (`tail -f C:\logs\*.log`). Files are
opened with full sharing, so tail never blocks the program writing or
rotating the log.

Examples:

    tail -n 50 app.log
    tail -F C:\inetpub\logs\LogFiles\W3SVC1\u_ex261126.log
    tail -f -g "ERROR|FATAL" -H "ERROR|FATAL" -t *.log
    some-command | tail -n 5

## more - page through text one screen at a time

    more [options] FILE...      or      command | more

`SPACE` next page, `ENTER` next line, `d` half page, `b` back a page,
`s`/`f` skip lines/screens, `/regex` search, `n` repeat, `'` return to the
search start, `=` line number, `:n`/`:p` next/previous file, `:f` file name,
`!cmd` shell command, `v` edit, `.` repeat, `h` help, `q` quit. Commands take
a numeric prefix.

Options: `-d` friendly prompts, `-s` squeeze blank lines, `-c`/`-p` paint
over / clear screen, `-l` ignore form feeds, `-f` logical lines,
`-u` show color codes as `^[`, `-n NUM` / `-NUM` lines per screen,
`+NUM` start line, `+/pattern` start at a match.

## less - full-screen pager

    less [options] FILE...      or      command | less

Moving: `j`/`k`/arrows by line, `SPACE`/`b`/PgDn/PgUp by page, `d`/`u` half
page, `g`/`G` (or `Ng`) top/bottom/line N, `N%` percent, left/right arrows
to scroll horizontally.
Searching: `/regex`, `?regex`, `n`, `N`, `ESC u` to toggle highlighting,
`&regex` to show only matching lines (`&` alone clears it). Start a pattern
with `!` to match the lines that *don't* match.
Other: `F` follow the file (like `tail -f`; any key stops), `m`*x* /
`'`*x* marks, `''` previous position, `:n`/`:p`/`:e` files, `=` position
info, `-N`/`-S`/`-i`/`-R`... to toggle options, `R` reload, `v` edit,
`!cmd` shell, `h` help, `q` quit.

Options: `-N` line numbers, `-S` chop long lines, `-i`/`-I` ignore case,
`-R` ANSI colors, `-F` quit if the text fits on one screen, `-X` don't use
the alternate screen, `-M`/`-m` long/medium prompt, `-s` squeeze blank
lines, `-e`/`-E` quit at end of file, `-x N` tab width, `-p pattern`,
`+cmd` (for example `+G`, `+F`, `+/error`), `--mouse` mouse-wheel scrolling.
Default options can be set in the `LESS` environment variable.

Both pagers handle UTF-8 (including wide CJK characters) and UTF-16 files
with a BOM. Long lines and very large files are fine. Piped input is shown
while it is still arriving. When output is redirected instead of going to a
console, both copy their input straight through, as Unix `more` and `less` do.

## Building

On Linux, with the MinGW-w64 cross compilers:

    sudo apt install g++-mingw-w64-i686-posix g++-mingw-w64-x86-64-posix zip
    ./build.sh                  # bumps build.num, builds both, writes release/*.zip
    make ARCH=win64             # just one architecture -> bin/win64/
    make ARCH=win32

On Windows with MSYS2 / MinGW-w64: `mingw32-make ARCH=win64 CROSS=`.

`build_info.h` (version, build number, build date and time in US Eastern
time) is generated on every build. Shared version and author strings live in
`common/version.h`.

### Tests

`test/run_tests.sh` builds the three programs natively on Linux against a
small Win32 API shim (`test/shim`) with AddressSanitizer. It then checks tail's
output and follow and rotation behavior, and renders pager screens with the
`pyte` terminal emulator (`pip install pyte`).

## Layout

    src/tail.cpp  src/more.cpp  src/less.cpp    the programs
    common/        shared code: console, text source, rendering, utilities
    res/           Windows version resources
    test/          Linux test harness
    release/       release zips (32- and 64-bit)
