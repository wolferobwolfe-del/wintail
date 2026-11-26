#!/usr/bin/env python3
"""Run a pager under the scripted-console shim and print screen snapshots.
usage: screen.py COLS ROWS KEYS -- prog args...   (stdin passed through)"""
import os, sys, subprocess, pyte
cols, rows, keys = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
cmd = sys.argv[sys.argv.index('--') + 1:]
env = dict(os.environ, SHIM_COLS=str(cols), SHIM_ROWS=str(rows), SHIM_KEYS=keys, SHIM_CONSOLE_OUT='1',
           ASAN_OPTIONS='detect_leaks=0')
p = subprocess.run(cmd, env=env, stdin=sys.stdin if not sys.stdin.isatty() else subprocess.DEVNULL,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
scr = pyte.Screen(cols, rows); st = pyte.ByteStream(scr)
parts = p.stdout.split(b'\x01SNAP\x01')
for n, part in enumerate(parts):
    st.feed(part)
    if n < len(parts) - 1:
        print(f'----- snap {n+1} (cursor row {scr.cursor.y+1}) ' + '-' * 20)
        for i, line in enumerate(scr.display):
            print(f'{i+1:2}|{line.rstrip()}')
print(f'===== exit {p.returncode}')
if p.stderr: print('STDERR:', p.stderr.decode(errors="replace")[:3000])
