# Bag-Lang Feature Status Matrix (`0.1.0-experimental`)

**Status:** Experimental. **Nothing is declared stable.** "Stable candidate" means that the project hopes to keep a feature as it is, but does not promise to.

| Feature Area | Implementation | Maturity | Notes & Limits |
|---|---|---|---|
| Lexical & syntactic core | Implemented | Stable candidate | UTF-8/ASCII, CRLF/LF, `//` comments, EBNF grammar (`SPEC-02`, `SPEC-03`). |
| Primitives, structs, enums, arrays, slices | Implemented | Stable candidate | `i64`, `u8..u64`, `bool`, `[N]T`, call-scoped `[]T`/`[]mut T`, value `struct`, unit `enum`. No floats. |
| Checked arithmetic & evaluation order | Implemented | Stable candidate | Left-to-right; traps on `OVERFLOW`, `DIV_ZERO`, `BOUNDS`, `STACK_LIMIT`. |
| Control flow, loops, exhaustive `match` | Implemented | Stable candidate | `if/else`, `for`, `while`, `loop`, `break`, `continue`, `match`. |
| Recoverable errors (`error`/`fail`/`try`/`else`) | Implemented | Stable candidate | Typed error unions; cleanup on error exit. |
| Bounded resource profile (default) | Implemented | Stable candidate | 1 MiB source, 16 MiB heap, 1,000 call depth. |
| Owned buffers (`own []T`, `alloc`, `drop`) | Implemented | Experimental | Call-scoped borrows; no nested `own` (`ADR-0022` OPEN); not Rust-equivalent borrow checking. |
| General resource profile (`--profile general`) | Implemented | Experimental | Lifts fixed bounded caps; `size` (64-bit physical cell) & `extent(x)`. Host-bounded. |
| First-class modules (`use`, `pub`, `::`) | Implemented | Experimental | Whole-program elaboration (`bagc-modules`); 4,096-module cap; no separate compilation. |
| Native C ABI & FFI (`0x000100A2`) | Implemented | Experimental | `extern "C" struct/fn`, `--emit object|header`, `--library`, `CFA = rsp + 16`. No long-term ABI stability. |
| Host capabilities (`--allow files,clock,console,window,foreign`) | Implemented | Experimental | Coarse process-level authority; **NOT an OS filesystem sandbox**. |
| Opt-in native optimizer (`-O1`, `-O2`, `-O3`) | Implemented | Experimental | `-O0` default; `-O1` (1), `-O2` (63), `-O3` (2047). Runtime pruning, BCE, and inlining deferred. |
| First-party standard library (`lib/std/`) | Implemented | Preview (9) / Experimental (4) | 13 modules, 209 decls. Non-constant-time SHA-256; lexical-only path; experimental JSON writer. |
| Native language server (`bag-lsp`) | Implemented | Experimental | Diagnostics, symbols, definition, hover, `baglang/context`, overlays. No completion/rename/formatting. |
| Generics, closures, floats, ARM64, macOS | Not implemented | Unsupported | Explicitly unsupported in v0.1.0. |
