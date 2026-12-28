#!/bin/sh
# Verifies an unpacked package with nothing but the package and POSIX sh: every file's hash,
# compiler runs, each example's exact result, each diagnostic, the walkthrough's commands.
# Exit status: 0 all passed; 1 otherwise. Prints one line per check.
set -u
LC_ALL=C
export LC_ALL
case "$0" in
    /*) self=$0 ;;
    *) self=$PWD/$0 ;;
esac
t=${self%/*}
root=${t%/*}
bagc=$root/bin/bagc
work=$(mktemp -d "${TMPDIR:-/tmp}/bagverify.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
pass=0
fail=0
na=0
ok() { pass=$((pass + 1)); echo "PASS $1"; }
bad() { fail=$((fail + 1)); echo "FAIL $1: $2"; }
skip() { na=$((na + 1)); echo "NOT RUN $1: $2"; }

# 1. hashes
if [ -f "$root/bin/bagc-general" ] && [ -x "$root/bin/bagc-general" ] &&
    grep -Eq '^[0-9a-f]{64}  bin/bagc-general$' "$root/SHA256SUMS"; then
    ok "required general compiler is executable and listed in SHA256SUMS"
else
    bad "required general compiler" "bin/bagc-general or its SHA256SUMS entry is missing or invalid"
fi
if command -v sha256sum >/dev/null 2>&1; then
    if (cd "$root" && sha256sum -c --quiet SHA256SUMS) > "$work/sums" 2>&1; then
        ok "every file matches SHA256SUMS ($(wc -l < "$root/SHA256SUMS") files)"
    else
        bad "SHA256SUMS" "$(head -n 3 "$work/sums")"
    fi
else
    bad "SHA256SUMS" "sha256sum is required to verify the package hashes"
fi

# 2. no other tools: the compiler is a static executable that runs here
"$bagc" version > "$work/version" 2>&1 && ok "bagc version: $(head -n 1 "$work/version")" || bad "bagc version" "$(cat "$work/version")"

# 3. examples
ex=$root/examples
# awk turns the tabs into a separator that `read` does not collapse when a field is empty.
awk -F '\t' -v OFS='|' '{ $1 = $1; print }' "$ex/EXPECTED.tsv" > "$work/expected"
while IFS='|' read -r id sources flags stdin want outcome stdout class; do
    case "$id" in \#*|'') continue ;; esac
    d=$work/$id
    mkdir -p "$d"
    files=
    set --
    oldifs=$IFS
    IFS=';'
    for s in $sources; do
        case "$s" in
            LIB/*) set -- "$@" "$root/lib/${s#LIB/}" ;;
            *) set -- "$@" "$ex/$s" ;;
        esac
    done
    IFS=$oldifs
    # shellcheck disable=SC2086
    if ! "$bagc" build -o "$d/prog" $flags "$@" > "$d/build.txt" 2>&1; then
        bad "$id build" "$(cat "$d/build.txt")"
        continue
    fi
    input=/dev/null
    [ -z "$stdin" ] || input=$ex/$stdin
    (cd "$d" && ./prog < "$input" > out.txt 2> err.txt)
    rc=$?
    got=$(tail -n 1 "$d/err.txt")
    if [ "$class" = noio ]; then
        got=$(tail -n 1 "$d/out.txt")
    elif [ -n "$stdout" ] && ! cmp -s "$d/out.txt" "$ex/expected/$stdout"; then
        if [ "$class" = window ] && [ "$(cat "$d/out.txt")" = "no display: nothing to show" ]; then
            :
        else
            bad "$id stdout" "$(head -c 200 "$d/out.txt")"
            continue
        fi
    fi
    if [ "$rc" != "$want" ] || [ "$got" != "$outcome" ]; then
        bad "$id" "exit $rc, outcome '$got'; wanted exit $want, '$outcome'"
    else
        ok "$id: exit $rc, $outcome"
    fi
done < "$work/expected"

# 4. diagnostics: every program in tests/reject gets its code, and bagc exits 1
for f in "$root"/tests/reject/*.bag; do
    n=${f##*/}
    code=${n%%-*}
    "$bagc" check "$f" > "$work/d.txt" 2>&1
    rc=$?
    if [ "$rc" = 1 ] && grep -q "error $code:" "$work/d.txt"; then
        ok "reject $n"
    else
        bad "reject $n" "exit $rc: $(head -n 1 "$work/d.txt")"
    fi
done
codes=$(cut -f 1 "$root/share/diagnostics.tsv" | wc -l)
before=$fail
for c in $(cut -f 1 "$root/share/diagnostics.tsv"); do
    "$bagc" explain "$c" > "$work/e.txt" 2>&1 && grep -q "^$c: " "$work/e.txt" || bad "explain $c" "$(cat "$work/e.txt")"
done
[ "$fail" = "$before" ] && ok "bagc explain knows all $codes codes"

# 5. the walkthrough
cd "$work" || exit 1
printf 'fn main() -> i64 {\n    write_stdout("hello, world\\n");\n    return 0;\n}\n' > hello.bag
"$bagc" build hello.bag && [ -x hello ] && [ "$(./hello 2>/dev/null)" = "hello, world" ] && ok "walkthrough: build and run hello" || bad "walkthrough: hello" "see above"
"$bagc" build hello.bag --manifest -o h2 && grep -q '"c_compiler": null' h2.manifest.json && ok "walkthrough: --manifest" || bad "walkthrough: --manifest" "no manifest"
"$bagc" build hello.bag --target x86_64-windows -o h.exe && [ "$(head -c 2 h.exe)" = MZ ] && ok "walkthrough: cross-compile a PE" || bad "walkthrough: cross" "not a PE"
printf 'fn main() -> i64 {\n    write_stdout(123);\n    return 0;\n}\n' > wrong.bag
"$bagc" build wrong.bag > wrong.txt 2>&1
rc=$?
if [ "$rc" = 1 ] && grep -q '^wrong.bag:2:18: error T003: type mismatch$' wrong.txt && [ ! -e wrong ]; then
    ok "walkthrough: a rejected build names the file, line and code, and leaves no output"
else
    bad "walkthrough: rejected build" "exit $rc: $(cat wrong.txt)"
fi
printf 'fn main() -> i64 {\n    return 0;\n}\n' > a.bag
printf 'fn nope() -> i64 {\n    return x;\n}\n' > b.bag
"$bagc" build a.bag b.bag > two.txt 2>&1
grep -q '^b.bag:2:12: error T001' two.txt && ok "two files: a diagnostic names the right file" || bad "two files" "$(cat two.txt)"
mkdir -p mods/geom extra
printf 'use geom::vec;\nuse more;\nuse util::text;\nfn main() -> i64 {\n    text::print_i64(vec::add(1) + more::two());\n    write_stdout("\\n");\n    return 0;\n}\n' > mods/main.bag
printf 'fn helper() -> i64 {\n    return 1;\n}\npub fn add(n: i64) -> i64 {\n    return n + helper();\n}\n' > mods/geom/vec.bag
printf 'pub fn two() -> i64 {\n    return 2;\n}\n' > extra/more.bag
if "$bagc" build mods/main.bag --module-path extra --manifest -o modprog > mods.txt 2>&1 && [ "$(./modprog 2>/dev/null)" = 4 ] && grep -q '"module": "geom::vec"' modprog.manifest.json; then
    ok "modules: a program in three files and lib/ builds and runs"
else
    bad "modules" "$(cat mods.txt)"
fi
"$bagc" build mods/main.bag > mods.txt 2>&1
rc=$?
[ "$rc" = 1 ] && grep -q '^mods/main.bag:2:5: error M001' mods.txt && ok "modules: a missing module is M001" || bad "modules M001" "exit $rc: $(cat mods.txt)"
printf 'pub fn add(n: i64) -> i64 {\n    return n + nope();\n}\n' > mods/geom/vec.bag
"$bagc" build mods/main.bag --module-path extra > mods.txt 2>&1
rc=$?
[ "$rc" = 1 ] && grep -q '^mods/geom/vec.bag:2:16: error T001' mods.txt && grep -q 'nope' mods.txt && ok "modules: a diagnostic in a module names its file" || bad "modules diagnostic" "exit $rc: $(cat mods.txt)"
printf 'enum Key { A }\nfn main() -> i64 {\n    return 0;\n}\n' > clash.bag
"$bagc" build clash.bag --allow window > clash.txt 2>&1
grep -q 'lib/sys/window.bag:[0-9]*:[0-9]*: error T002' clash.txt && ok "a clash with a library is reported in the library's file" || bad "library clash" "$(cat clash.txt)"
"$bagc" build > /dev/null 2>&1
[ $? = 2 ] && ok "no file: usage, exit 2" || bad "usage" "wrong status"
"$bagc" build /no/such/file.bag > /dev/null 2>&1
[ $? = 2 ] && ok "an unreadable file: exit 2" || bad "unreadable" "wrong status"
"$bagc" build a.bag --allow nonsense > /dev/null 2>&1
[ $? = 2 ] && ok "an unknown service: exit 2" || bad "unknown service" "wrong status"

# 6. the language server: one session, by the command an editor would run
lsp_frame() { printf 'Content-Length: %s\r\n\r\n%s' "${#1}" "$1"; }
{
    lsp_frame '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}'
    lsp_frame '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///t.bag","languageId":"bag","version":1,"text":"fn main() -> i64 {\n    return nope;\n}\n"}}}'
    lsp_frame '{"jsonrpc":"2.0","id":2,"method":"shutdown"}'
    lsp_frame '{"jsonrpc":"2.0","method":"exit"}'
} > lsp.in
"$bagc" lsp < lsp.in > lsp.out 2> lsp.err
rc=$?
if [ "$rc" = 0 ] && grep -q '"positionEncoding"' lsp.out && grep -q '"line":1,"character":11' lsp.out && grep -q '"code":"T001"' lsp.out && grep -q '"id":2,"result":null' lsp.out; then
    ok "language server: a session reports T001 at the right place, and shuts down"
else
    bad "language server" "exit $rc: $(head -c 300 lsp.out)"
fi

echo
echo "verify: $pass passed, $fail failed, $na not run"
[ "$fail" = 0 ]
