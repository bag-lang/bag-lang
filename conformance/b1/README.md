# B1 conformance seed (PROPOSED)

**Status:** proposed with ADR-0005–ADR-0007 in packet B0-04. Nothing can run these cases yet: no Baglang lexer, parser, checker, evaluator or compiler exists. Expected outcomes were derived by hand from [docs/spec/B1-CORE.md](../../docs/spec/B1-CORE.md).

The cases use a `.case` extension rather than `.bag`, because a `.bag` file would imply tool support that doesn't exist ([examples/README.md](../../examples/README.md)).

## Format

Each case is one file and is itself the program text. The header is four `//` comment lines, which the lexer ignores (§2.2):

```
// case: b1-001
// expect: return 42            (or: trap OVERFLOW | trap DIV_ZERO | trap STACK_LIMIT | reject T003)
// spec: §7.1                   (the sections that fix the outcome)
// ---
fn main() -> i64 { ... }
```

- `return v`: the program is accepted, and evaluating `main()` returns `v`.
- `trap K`: the program is accepted, and evaluation traps with kind `K` (§7.9).
- `reject CODE`: the program is rejected in the phase the code names (L lexical, P parse, T static). Only phase and code are compared, never message text (§8).

A few cases contain deliberate bytes (CR LF line endings, a bare CR, a NUL in a comment, UTF-8 inside and outside comments). Editors may silently "fix" these, so check `tools/check_seed.py` and `git diff` after editing any case.

## Contents

81 cases: 29 `return`, 16 `trap`, and 36 `reject`. Cases b1-074 to b1-081 were added during B2, when planted backend defects survived and exposed gaps: no `if` branch that falls through, no program with more than 1 000 total calls, and no positive×negative or negative×negative multiplication overflow. Each was hand-derived, then confirmed by `bageval`. Every diagnostic code in spec §8 is exercised except L009 (the source-size limit), and so is every trap kind. The exact call-depth limit (§7.10) is pinned from both sides: depth 1 000 returns (b1-023), depth 1 001 traps (b1-072), and an argument trap at the limit wins over `STACK_LIMIT` (b1-073).

A separate set of frozen token streams for the lexer lives in [`lex/`](lex/README.md).

## Checking the seed

```sh
python3 conformance/b1/tools/check_seed.py
```

This validates structure only: headers, sequential ids, outcome syntax, cited sections that exist in the spec, codes defined in §8, and coverage of codes and trap kinds. It **does not evaluate any program**. Agreement between these expectations and an implementation can only be shown once a B1 implementation and the independent reference evaluator (ADR-0009) exist, both after B0 exit.

## Changing a case

A changed expectation is a change to language meaning. It needs an ADR update, and an accepted case is never edited in place to make an implementation pass (DECISIONS.md).
