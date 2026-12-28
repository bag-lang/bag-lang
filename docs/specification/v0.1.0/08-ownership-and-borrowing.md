# Chapter 08 — Ownership, Borrowing and Lifetimes

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Experimental` | **Owner Status:** `Accepted as experimental only` (ADR-0018, ADR-0019 PROPOSED; ADR-0022 OPEN)

> [!NOTE]
> Bag-Lang v0.1.0 implements a **deliberately bounded static ownership and call-scoped borrow checker** for `own []T` buffers. It does **not** claim Rust-equivalent lifetime polymorphism, general reference graphs, or a formally proved memory-safety theorem.

## 8.1 Core Ownership Terminology

- **`[SPEC-08-001]` (Normative, Proposed):**
  - **Owned value (`own []T`):** A heap-allocated, dynamically sized buffer with exactly one lexical owner binding at any point. Element type `T` MUST be a copyable value type (scalar, `struct`, `enum`, or fixed array without nested `own`).
  - **Static ownership state:** Every `own []T` binding is tracked statically at each program point as `live`, `dead`, or `maybe` (at control-flow joins where some predecessors moved/dropped the binding).
  - **Move:** Passing a bare owner name to `let y = x;`, `y = x;` (where `y` is `mut` and `dead`), `return x;`, or an `own []T` function parameter transfers ownership and transitions `x` to `dead`. Using a `dead` or `maybe` owner is REJECTED (`T019`, `T020`).
  - **Drop / Cleanup:** `drop x;` explicitly releases a `live` owner and transitions `x` to `dead`. At scope exit, `return`, `fail`, or embedded unwind, all remaining `live` (and runtime-tracked `maybe`) owned buffers in the frame are deterministically freed in reverse declaration order.

## 8.2 Call-Scoped Borrowing & Aliasing

- **`[SPEC-08-002]` (Normative, Proposed):** Owned buffers and fixed arrays may be borrowed for the duration of a single function call via `x[..]` / `x[lo..hi]` (`[]T`) or `mut x[..]` / `mut x[lo..hi]` (`[]mut T`).
- **`[SPEC-08-003]` (Normative, Proposed):** Exclusivity & Invalidation — Within a single call's argument list:
  - Passing a `mut` borrow of `x` alongside any other borrow or move of `x` is REJECTED (`T013`, `T022`).
  - Moving `x` while `x` is simultaneously borrowed in the same call is REJECTED (`T022`).
  - Returning a borrowed slice `[]T` / `[]mut T` from a function is REJECTED (`T013`).
- **`[SPEC-08-004]` (Normative, Proposed):** Unsupported Ownership Forms — Nested ownership (`own []T` inside `struct`, `[N]T`, or `own []own []T`) is UNSUPPORTED (`ADR-0022` OPEN) and REJECTED at compile time (`T021`).

## 8.3 Worked Positive and Negative Ownership Examples (Informative; Executable in `examples/spec/`)

- **Valid Move & Borrow:** `examples/spec/05_ownership_valid.bag` allocates `own []u8`, borrows `mut buf[..]`, moves ownership to a helper, and drops cleanly (exit `0`).
- **Invalid Use-After-Move (`T020`):** `examples/spec/06_ownership_use_after_move.bag` moves `buf` then reads `buf[0]`; compiler MUST reject with `T020` (exit `1`).
- **Invalid Mutable Aliasing (`T013`/`T022`):** `examples/spec/07_ownership_alias_reject.bag` passes `mut buf[..]` and `buf[..]` to the same call; compiler MUST reject (exit `1`).
