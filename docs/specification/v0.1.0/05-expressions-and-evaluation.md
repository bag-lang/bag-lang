# Chapter 05 — Expressions and Evaluation Order

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` | **Owner Status:** `Accepted as experimental only`

## 5.1 Deterministic Evaluation Order

- **`[SPEC-05-001]` (Normative, Proposed):** Expression evaluation order is strictly **left-to-right**:
  - Binary operator operands evaluate LHS before RHS, except `&&` and `||` which short-circuit (RHS is NOT evaluated when LHS determines the result).
  - Function call arguments evaluate strictly left-to-right before entering the callee.
  - Indexing `a[i]` evaluates base `a` (if applicable) then index `i` before bounds checking.
  - Assignment `place = rhs` evaluates `place` indices before `rhs` (or as specified in B3-CORE §4; any trap in an earlier subexpression MUST occur before later side effects or traps).
  - An optimizer MUST NOT reorder observable traps, host effects, allocation failures, or error propagation.

## 5.2 Checked Integer Arithmetic

- **`[SPEC-05-002]` (Normative, Proposed):** Binary `+`, `-`, `*` on `i64`, `u8`, `u16`, `u32`, `u64`, and `size` MUST perform checked arithmetic in the operand type's mathematical domain. Any overflow or underflow MUST trap with `OVERFLOW`. Unary `-` on `i64::MIN` (`-9223372036854775808`) MUST trap with `OVERFLOW`; unary `-` on unsigned types is REJECTED at compile time.
- **`[SPEC-05-003]` (Normative, Proposed):** Division `/` and remainder `%` truncate toward zero. Division or remainder by `0` MUST trap with `DIV_ZERO`. Signed `i64::MIN / -1` and `i64::MIN % -1` MUST trap with `OVERFLOW`.
- **`[SPEC-05-004]` (Normative, Proposed):** Bitwise `&`, `|`, `^`, `~` and shifts `<<`, `>>` operate **only on unsigned integer types** (`u8`, `u16`, `u32`, `u64`); applying them to `i64` is REJECTED at compile time with `T003` (`40-check.bag:L1440-1455`). Bitwise `&`, `|`, `^`, `~` do not trap. Shifts `<<` and `>>` require the right-hand shift count `c` to have type **`u32`** (`40-check.bag:L1451, L1724`):
  - Right shift `>>` is logical and traps with `OVERFLOW` if `c >= width_bits(T)`.
  - Left shift `<<` traps with `OVERFLOW` if `c >= width_bits(T)` **or if any 1-bit would be shifted out** (`a > (MAX(T) >> c)`, `54-runtime.bag:L202`).
- **`[SPEC-05-005]` (Normative, Proposed):** Explicit conversions `e as T` between integer types MUST check that the mathematical value of `e` lies in the target domain `[min(T), max(T)]`, trapping with `OVERFLOW` if out of range (host C/x86 wrapping truncation MUST NOT be substituted for Bag-Lang `as` semantics).
