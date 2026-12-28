# bageval — independent B1 reference evaluator (Python)

**Packet:** B1-04 · **Decision:** ADR-0009 (PROPOSED) · **Spec:** [B1-CORE](../docs/spec/B1-CORE.md) (PROPOSED)

`bageval.py` is a second, deliberately separate implementation of B1: lexer, parser, static checker and tree-walking evaluator in one Python file, standard library only. It is written from the spec, **not** from the C++ front end. It shares no code, AST or helpers with `compiler/`, and uses a different parsing technique: precedence climbing, where `bagc` has one function per grammar level. It is an **oracle**, used to cross-check `bagc` and the hand-derived conformance expectations. It is not a product or a Baglang runtime.

```sh
python3 evaluator/bageval.py FILE           # return V | trap K | reject CODE line:col
python3 evaluator/bageval.py --lex FILE     # same format as `bagc lex`
python3 evaluator/bageval.py --parse FILE   # same format as `bagc parse`
python3 evaluator/bageval.py --check FILE   # ok | CODE line:col
```

**Two engines, one oracle.** The tree walker is the definition. By default each function is first written out once as a Python function that does the same steps, which is about 2.5 times faster in the B10 suite. `--engine tree` uses the walker, `--engine prepared` refuses to fall back to it. `tools/ci/r1/test_evaluator_engines.py` requires both to agree. They share the parser, checker, allocation and division, so their agreement says nothing about those: the frozen expectations do.

Exit status: 0 for return or ok, 1 for reject, 3 for trap, 2 for usage or I/O errors.

## Python pitfalls handled (ADR-0009)

| Pitfall | Handling |
|---|---|
| `//` and `%` floor; B1 truncates (§7.5–§7.6) | `div_trunc` and `rem_trunc` implement truncation explicitly. Planted floor mutants are caught by the seed. |
| Unbounded Python integers | Every `+ - *` and unary `-` result is range-checked (`checked`), and traps `OVERFLOW` outside `i64`. |
| Recursion limit vs the exact call depth (§7.10) | Baglang depth is counted explicitly and traps `STACK_LIMIT` above 1 000. The program runs in a thread with a raised recursion limit and a 512 MiB stack on POSIX or the largest supported 128 MiB stack reserve on Windows, so Python's `RecursionError` is never an outcome. A planted "no depth limit" mutant shows the harness notices if it ever is. |
| Decoding source as text | Source is read and lexed as bytes (§1). |

## How it is checked

`tools/b1/check.sh` runs [tools/b1/conformance.py](../tools/b1/conformance.py) with both implementations:
- **eval-seed:** the full outcome of every seed case: return value, trap kind, or reject code.
- **eval-lex-tokens, eval-parse-ast, eval-check-static:** the same frozen front-end oracles `bagc` is held to.
- **diff-lex, diff-parse, diff-check:** `bagc` and `bageval` must agree on every input file in `conformance/b1`.
- **Planted evaluator defects:** floor division and modulo, wrapping `+`, unchecked `-MIN`, depth limit off by one, no depth limit, `&&` without short-circuit, right-to-left evaluation of operands and arguments, `*` at `+` precedence, and shadowing allowed. Each must be caught.

Both implementations were written by the same author, a coding agent, from the same spec text. A shared *misreading of the spec* would pass both. The hand-derived expectations, which were written before either implementation existed, are the guard against that.

## Experimental B5 FFI support (Campaign A2.9, PROPOSED)

`bageval.py` + `ffi_tape.py` also model the experimental B5 foreign-function boundary (`extern "C" struct`, `extern "C" fn` imports and exports, `--allow foreign`, `--ffi-allow`, `--library`, `--lib-prefix`, `--ffi-tape FILE`).

- **Tape schema (`bagffi-tape-1`):** Versioned JSON recording `abi_version` (`0x000100A2`), optional library export `calls`, and ordered foreign import `events` (`symbol`, `args`, optional `callbacks`, optional `mutations`, `return`). Any missing tape, unexpected call, symbol/argument/buffer mismatch, illegal mutation of `[]u8`, out-of-bounds mutation, malformed callback, or unconsumed trailing event fails deterministically with exit status 5.
- **Semantic modelling ONLY — NOT physical ABI qualification:** `bageval` never loads or invokes native foreign code, contains no pointer addresses, struct padding, calling-convention registers, stack alignment, or unwind metadata, and cannot substitute for physical native x86-64 ABI qualification. It serves solely as an independent semantic oracle cross-checking the hosted C and native B9 backends.
