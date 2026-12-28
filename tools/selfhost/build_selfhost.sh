#!/usr/bin/env bash
# B8-03: assemble the self-hosted compiler for one driver. The compiler source
# is the files of selfhost/src in name order, followed by selfhost/drivers/
# DRIVER.bag, concatenated into one program (done by this script; ADR-0023 D3
# keeps the compiler concatenated for now). With a BAGC argument the program is also built.
# Usage: tools/selfhost/build_selfhost.sh DRIVER OUT.bag [BAGC OUT_EXE]
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
driver="$1"
out="$2"
[ -f "$repo/selfhost/drivers/$driver.bag" ] || { echo "no driver: $driver" >&2; exit 2; }
# B9: the native driver also takes the native backend (selfhost/native), which
# the C-emitting drivers do not include, so their assembled source is unchanged.
extra=()
if [ "$driver" = native ]; then extra=("$repo"/selfhost/native/*.bag); fi
# A6 Phase II: the language server includes the authoritative module elaborator and project intelligence.
if [ "$driver" = lsp ]; then extra=("$repo"/selfhost/modules/*.bag "$repo"/selfhost/lsp/*.bag); fi
# The module elaborator (docs/spec/MODULES.md) is a program of its own: the lexer, the input
# reader and selfhost/modules, with the files service. It is built with --allow files.
if [ "$driver" = modules ]; then
    cat "$repo/selfhost/src/10-lex.bag" "$repo/selfhost/src/30-input.bag" "$repo"/selfhost/modules/*.bag \
        "$repo/selfhost/drivers/modules.bag" "$repo/lib/sys/00-sys.bag" "$repo/lib/sys/files.bag" > "$out"
    if [ $# -ge 4 ]; then
        "$3" build "$out" -o "$4" --allow files --profile general
    fi
    exit
fi
cat "$repo"/selfhost/src/*.bag "${extra[@]}" "$repo/selfhost/drivers/$driver.bag" > "$out"
if [ $# -ge 4 ]; then
    "$3" build "$out" -o "$4"
fi
