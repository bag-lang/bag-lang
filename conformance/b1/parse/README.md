# B1 parser AST fixtures (PROPOSED)

An independent oracle for B1 parsing ([B1-CORE §3](../../../docs/spec/B1-CORE.md)), in the same style as the [token streams](../lex/README.md). Each `NNN-name.in` is a source file. `NNN-name.ast` is the expected result, **derived by hand from the grammar**, not produced by running a parser:

- **Accepted input:** the exact canonical dump, one line per function. An empty file means a program with no functions, which is syntactically valid; `main` is a static rule (T009).
- **Rejected input:** `reject CODE`. Only the code is compared, because parse-error positions are unspecified in B1 (§8).

## Canonical dump format

| Construct | Dump |
|---|---|
| function | `(fn NAME ((p i64) (q bool)) RET BLOCK)`, or `()` with no parameters |
| block | `(block S1 S2 …)`, or `(block)` |
| `let` / `let mut` | `(let NAME TYPE EXPR)` / `(let-mut NAME TYPE EXPR)`, with `_` as TYPE when unannotated |
| assignment | `(set NAME EXPR)` |
| `if` | `(if COND BLOCK)`, or `(if COND BLOCK ELSE)` where ELSE is a `(block …)` or a nested `(if …)` |
| `return` | `(return EXPR)` |
| call statement | `(do (call F ARGS…))` |
| literals, names | `42`, `true`, `x` |
| unary | `(neg E)`, `(not E)` |
| binary | `(OP L R)`, for example `(+ 1 2)`, `(== a b)`, `(&& p q)` |
| call | `(call F A B …)` |

Parentheses in the source leave no trace: `((7))` dumps as `7`.

The fixtures cover the full precedence ladder, left-associativity, unary binding, logical precedence, non-associative comparisons (P002), reserved words in every `IDENT` position (P003, per the §3.7 clarification), B1 keywords used as identifiers (P001), malformed statements, and a lexical error taking precedence over a parse error.

They are checked by `tools/b1/conformance.py` (group `parse-ast`). Planted parser defects that only this oracle catches are listed in the B1 run records.

**B8 note (2026-10-20).** B8-CORE §2.1: at the start of a statement `loop` now begins a loop statement, so `019-reserved-at-statement-start` (`loop();`) is P001 instead of P003 (B8-CORE §11). Reserved words in other `IDENT` positions keep P003.
