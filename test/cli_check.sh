#!/bin/sh
# End-to-end checks for the uflzma2 test CLI. Usage: cli_check.sh ./uflzma2
set -eu

B=${1:?usage: cli_check.sh ./uflzma2}
B=$(cd "$(dirname "$B")" && pwd)/$(basename "$B")
# RUN, when set, runs the CLI through a wrapper, for example
# RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu" after a cross build.
RUN=${RUN:-}
cli() { ${RUN:+$RUN} "$B" "$@"; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
cd "$T"

fail=0
ok()   { printf 'ok   %s\n' "$1"; }
bad()  { printf 'FAIL %s\n' "$1"; fail=1; }
run()  { if "$@" >/dev/null 2>&1; then return 0; else return 1; fi; }

printf 'the quick brown fox jumps over the lazy dog\n' > f.txt
printf 'another line, for the second file\n' > g.txt

run cli selftest && ok "selftest" || bad "selftest"

run cli a f.txt && [ -f f.txt.uf2 ] && ok "compress native" || bad "compress native"
run cli t f.txt.uf2 && ok "test native" || bad "test native"
cp f.txt orig.txt
run cli x -o out.txt f.txt.uf2 && cmp -s out.txt orig.txt && ok "decompress native" || bad "decompress native"

run cli a --xz -o f.xz f.txt && run cli t f.xz && ok "compress/test xz" || bad "compress/test xz"
run cli x -o out2.txt f.xz && cmp -s out2.txt orig.txt && ok "decompress xz" || bad "decompress xz"

run cli a -o f.txt f.txt && bad "output=input accepted" || ok "output=input refused"
ln f.txt hard.txt
run cli a -o hard.txt f.txt && bad "hardlink output=input accepted" || ok "hardlink output=input refused"
ln -s f.txt sym.txt
run cli a -o sym.txt f.txt && bad "symlink output=input accepted" || ok "symlink output=input refused"

run cli a f.txt && bad "overwrite without -f accepted" || ok "overwrite without -f refused"

cat f.txt | cli a - --stdout > pipe.uf2 && run cli t pipe.uf2 && ok "stdin/stdout" || bad "stdin/stdout"

run cli x --max-output=1K f.txt.uf2 && bad "--max-output ignored" || ok "--max-output refused"

run cli a -th4 f.txt && bad "-th4 accepted" || ok "-th4 refused"

cli a g.txt >/dev/null 2>&1 && cli t g.txt.uf2 >/dev/null 2>&1 || bad "second file"
cli a g.txt missing.txt >/dev/null 2>&1 && bad "missing input accepted" || ok "missing input exits 1"

printf 'not a stream' > junk
cli info junk >/dev/null 2>&1 && ok "info on a foreign file exits 0" || bad "info on a foreign file"
cli info missing.txt >/dev/null 2>err.txt && bad "info on a missing file exits 0" || ok "info on a missing file exits 1"
grep -q 'is a directory' err.txt && bad "info on a missing file reports a directory" || ok "info on a missing file reports the error"
cli list junk >/dev/null 2>&1 && bad "list on a foreign file exits 0" || ok "list on a foreign file exits 1"

cli a --threads 999999 f.txt >/dev/null 2>&1 && bad "--threads out of range accepted" || ok "--threads out of range refused"
cli a --level 0 f.txt >/dev/null 2>&1 && bad "--level 0 accepted" || ok "--level 0 refused"
cli a --level 12 f.txt >/dev/null 2>&1 && bad "--level 12 accepted" || ok "--level 12 refused"
cli a --output-dir=/no/such/dir f.txt >/dev/null 2>&1 && bad "missing --output-dir accepted" || ok "missing --output-dir refused"
cli a -o x -o y --output-dir=. f.txt >/dev/null 2>&1 && bad "-o with --output-dir accepted" || ok "-o with --output-dir refused"

cli --json list f.txt.uf2 2>/dev/null | grep -q '"format":"native"' && ok "json list native" || bad "json list native"
cli --json info f.txt.uf2 2>/dev/null | grep -q '"declared_size":' && ok "json info declared size" || bad "json info declared size"
cli --json list junk >/dev/null 2>&1 && bad "json list foreign exits 0" || ok "json list foreign exits 1"

if cli a -f f.txt 2>&1 | grep -q "$(printf '\r')"; then
    bad "control characters in a pipe"
else
    ok "no control characters in a pipe"
fi

[ "$fail" -eq 0 ] && { echo "all CLI checks passed"; exit 0; } || { echo "CLI checks FAILED"; exit 1; }
