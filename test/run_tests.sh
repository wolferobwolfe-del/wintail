#!/usr/bin/env bash
# run_tests.sh - builds tail/more/less natively on Linux against the Win32
# test shim (test/shim) with AddressSanitizer, and checks their behavior.
# Pager screens are rendered with the Python "pyte" terminal emulator.
#
# (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
set -u
cd "$(dirname "$0")/.."
T=$(mktemp -d)
CXX=${CXX:-g++}
FLAGS="-std=c++17 -O1 -g -fsanitize=address,undefined -w -pthread -Itest/shim -Icommon -Itest/gen"
for p in tail more less; do $CXX $FLAGS src/$p.cpp -o $T/$p || exit 1; done
export ASAN_OPTIONS=detect_leaks=0
pass=0; fail=0
check() {   # name, expected, actual
    if [ "$2" == "$3" ]; then pass=$((pass+1)); else fail=$((fail+1)); printf 'FAIL %s\n  expected: %q\n  actual:   %q\n' "$1" "$2" "$3"; fi
}
cd $T
seq 1 30 > t.txt; printf 'a\nb\nc' > nonl.txt; : > empty.txt

check "default"      "$(seq 21 30)"           "$(./tail t.txt)"
check "-n3"          "$(seq 28 30)"           "$(./tail -n3 t.txt)"
check "-3"           "$(seq 28 30)"           "$(./tail -3 t.txt)"
check "-n +28"       "$(seq 28 30)"           "$(./tail -n +28 t.txt)"
check "+29"          "$(seq 29 30)"           "$(./tail +29 t.txt)"
check "-c 6"         "$(printf '29\n30')"     "$(./tail -c 6 t.txt)"
check "-c +80"       "0"                      "$(./tail -c +80 t.txt)"
check "no newline"   "$(printf 'b\nc')"       "$(./tail -n2 nonl.txt)"
check "empty"        ""                       "$(./tail empty.txt)"
check "-n0"          ""                       "$(./tail -n0 t.txt)"
check "headers"      "$(printf '==> t.txt <==\n30\n\n==> nonl.txt <==\nc')" "$(./tail -n1 t.txt nonl.txt)"
check "-q"           "$(printf '30\nc')"      "$(./tail -qn1 t.txt nonl.txt)"
check "pipe -n2"     "$(seq 99 100)"          "$(seq 1 100 | ./tail -n 2)"
check "pipe -c4"     "100"                    "$(seq 1 100 | ./tail -c 4)"
check "pipe +9"      "$(seq 9 10)"            "$(seq 1 10 | ./tail -n +9)"
check "grep"         "$(seq 27 29)"           "$(./tail -n 3 -g '^2' t.txt)"
check "exclude"      "$(printf '88\n100')"    "$(seq 1 100 | ./tail -n2 -x 9)"
check "ignore-case"  "$(printf 'a\nb')"       "$(./tail -n2 -i -g 'A|B' nonl.txt)"
seq 1 300000 > big.txt
check "big"          "$(seq 299998 300000)"   "$(./tail -n3 big.txt)"
check "big grep"     "$(printf '299998\n299999')" "$(./tail -n2 -g '^2999' big.txt)"
./tail nope.txt 2>/dev/null; check "missing rc" "1" "$?"
check "version"      "(C)opyright 2026 by Robert Wolfe & Lone Wolfe Software." "$(./tail --version | sed -n 2p)"

# follow with rotation
seq 1 3 > f.log
./tail -F -s 0.2 f.log > out.txt 2> err.txt & TP=$!
sleep 0.6; echo 4 >> f.log; sleep 0.5; printf 'part' >> f.log; sleep 0.5; echo 'ial' >> f.log; sleep 0.5
: > f.log; sleep 0.5; echo after-truncate >> f.log; sleep 0.5
mv f.log f.log.1; echo old-tail >> f.log.1; sleep 0.6; echo new-file > f.log; sleep 0.7
kill $TP; wait $TP 2>/dev/null
check "follow -F"    "$(printf '1\n2\n3\n4\npartial\nafter-truncate\nold-tail\nnew-file')" "$(cat out.txt)"
check "follow msgs"  "3" "$(wc -l < err.txt | tr -d ' ')"

# pagers (needs pyte)
if python3 -c 'import pyte' 2>/dev/null; then
    S=$OLDPWD/test/screen.py
    seq -f "line %g" 1 100 > h.txt
    scr() { python3 "$S" "$@" 2>&1 | grep -E '^ *[0-9]+\|' | sed 's/^ *[0-9]*|//'; }
    check "less G"   "$(seq -f 'line %g' 96 100; echo '(END)')"  "$(scr 30 6 'G{SNAP}' -- ./less h.txt)"
    check "less /"   "$(seq -f 'line %g' 70 74; echo ':')"       "$(scr 30 6 '50g/line 7{ENTER}{SNAP}' -- ./less h.txt)"
    check "less &"   "$(printf 'line 9\nline 19\nline 29\nline 39\nline 49\n:')" "$(scr 30 6 '&9${ENTER}{SNAP}' -- ./less h.txt)"
    check "more"     "$(seq -f 'line %g' 6 10; echo '--More--(8%)')" "$(scr 30 6 ' {SNAP}' -- ./more h.txt)"
fi

echo "passed: $pass  failed: $fail"
rm -rf "$T"
[ $fail -eq 0 ]
