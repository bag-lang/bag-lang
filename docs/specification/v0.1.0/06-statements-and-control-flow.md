# Chapter 06 — Statements and Control Flow

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` | **Owner Status:** `Accepted as experimental only`

## 6.1 Bindings and Mutability

- **`[SPEC-06-001]` (Normative, Proposed):** `let x = e;` binds an immutable local; `let mut x = e;` binds a mutable local. Assigning to an immutable binding or parameter is REJECTED (`T004`). Shadowing an existing live binding in the same scope is REJECTED (`T002`/`T003`).

## 6.2 Branching and Loops

- **`[SPEC-06-002]` (Normative, Proposed):** `if cond { ... } else { ... }` requires `cond: bool` (`T005`).
- **`[SPEC-06-003]` (Normative, Proposed):** Loop forms:
  - `for i in lo..hi { ... }`: evaluates `lo` and `hi` once before entering the loop (`i` immutable inside body; half-open `[lo, hi)`; if `lo >= hi`, zero iterations).
  - `while cond { ... }`: evaluates `cond: bool` before each iteration.
  - `loop { ... }`: repeats until `break`, `return`, `fail`, or trap.
  - `break;` and `continue;` are valid only inside a loop (`T023`).

## 6.3 Exhaustive Pattern Matching

- **`[SPEC-06-004]` (Normative, Proposed):** `match scrutinee { ... }` supports **`enum`, `error`, and integer** scrutinees (`40-check.bag:L1273-1276`); `bool` is NOT a valid `match` scrutinee and is REJECTED with `T003`. Arms MUST be exhaustive (all enum/error variants covered or an `else => { ... }` arm present; integer matches require an `else` arm) and MUST NOT contain duplicate patterns (`T026`, `T027`).
