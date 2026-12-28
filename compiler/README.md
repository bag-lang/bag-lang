# bagc — the Baglang compiler (C++20)

**State:** `bagc` implements the submitted B1–B3 packets, including the B3-02 ownership pass and B3-03 PACKET_V0 pilot. It has a lexer, parser, static checker, typed IR and validator, C11 emitter, and `bagc build`, which drives an external C compiler. The independent reference evaluator is in `evaluator/` (B1-04). The implementation and language rules remain subject to owner review; the B1 and B3 specifications and related technical ADRs retain their recorded proposed status. B1 was started by owner decision ADR-0011.

| Command | Packet | Output |
|---|---|---|
| `bagc lex [--spans] FILE` | B1-01 | One token per line (`KW fn`, `IDENT x`, `INT 42`, `PUNCT ->`, `EOF`). `--spans` appends ` @line:col+len`. |
| `bagc parse FILE` | B1-02 | Canonical AST, one S-expression per function ([format](../conformance/b1/parse/README.md)). Reports L or P diagnostics. |
| `bagc check FILE` | B1-03, B3-01a, B3-02b | `ok` if the program passes every static rule of B1 (§4–§6), [B3-CORE](../docs/spec/B3-CORE.md) and the PROPOSED [B3-02-OWNERSHIP](../docs/spec/B3-02-OWNERSHIP.md); otherwise the first L, P or T diagnostic. The ownership rules (T020–T022) are checked last (`src/ownership.cpp`). |
| `bagc emit-c FILE` | B2-02 | ISO C11 for the program (ADR-0013). The compiled program prints `return V` (exit 0) or `trap K` (exit 3). Build it with any C11 compiler, e.g. `cc -std=c11 -O1 prog.c`. |
| `bagc emit-c [--profile bounded\|general] [--allocation-budget N] FILE` | C-02 experiment | Emit C with explicit allocation-profile runtime. `bounded` is the default; `general` and deterministic test budgets are experimental under proposed ADR-0026. |
| `bagc build FILE -o EXE [--cc CC] [--cflags FLAGS] [--timeout S] [--profile bounded\|general] [--allocation-budget N]` | B2-03, C-02 experiment | Emits C and compiles it with `-std=c11` plus FLAGS (default `-O2`). Writes `EXE`, `EXE.c` and `EXE.manifest.json` (hashes, compiler identity, exact command) as one consistent set, or leaves the previous set untouched on failure (exit 5). GCC-style drivers only. The bounded profile stays default; general allocation changes remain proposed until ADR-0026 is accepted. Contract: ADR-0013 §12. |
| `bagc CMD --profile general [--host-stack BYTES] [--call-budget CALLS]` | #135 experiment | Any command: the general profile ([B10-GENERAL](../docs/spec/B10-GENERAL.md), proposed): no source, nesting or table limits; `size` and `extent`. Runs on the largest stack the host grants; exit status 4 if the host runs out. `--host-stack` and `--call-budget` (emit-c, build) inject test resources. |
| `bagc ir FILE` | B2-01 | Typed IR (ADR-0013), validated, with ` @line:col` source maps. Exit status 4 if lowering ever produced invalid IR (an internal error). Covers B3 too since B3-01b (ADR-0016: validator rules IR16–IR18). |

On a language diagnostic, stdout carries one machine-readable line (`CODE line:col`, for example `L001 3:5` or `P002 6:14`) and stderr a human-readable message. Exit status: 0 ok, 1 diagnostic, 2 usage or I/O error.

## Build

```sh
cmake -S compiler -B compiler/build -DCMAKE_BUILD_TYPE=Release && cmake --build compiler/build
cmake -S compiler -B compiler/build-asan -DBAG_SANITIZE=ON && cmake --build compiler/build-asan   # GCC/Clang only
```

The build uses standard C++20 and the standard library only, with warnings as errors (`-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow`, or `/W4 /WX` on MSVC). Native Windows x64 compiler and generated-program execution is **QUALIFIED FOR SPECIFIED SCOPE** in the Windows report. Windows ASan/UBSan is NOT RUN because the pinned target has no supported runtime. Same-revision observable Windows/Linux outcomes and emitted C are recorded in the parity report; neither report qualifies the language as a whole or closes B3. Everything OS-specific sits behind `src/platform.hpp`: `platform_posix.cpp`, and `platform_win.cpp` (ADR-0017). `tools/ci/zig-windows-cross.cmake` cross-compiles `bagc.exe` from Linux, which shows only that it compiles.

## Testing

`tools/b1/check.sh` builds both variants, runs [tools/b1/conformance.py](../tools/b1/conformance.py) against the [conformance material](../conformance/b1/README.md), runs `ir_tests` (one deliberate IR corruption per validator rule), and requires every planted lexer, parser, checker, IR and evaluator defect to be caught. Passing it shows agreement with hand-derived expectations on this host only.
