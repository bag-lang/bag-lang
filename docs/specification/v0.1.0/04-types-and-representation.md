# Chapter 04 — Types and Representation

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` (`size`: `Experimental`) | **Owner Status:** `Accepted as experimental only`

## 4.1 Scalar Types

- **`[SPEC-04-001]` (Normative, Proposed):** Supported primitive scalar types are:
  - `i64`: signed 64-bit two's-complement integer `[-2^63, 2^63 - 1]`, size 8 bytes, alignment 8.
  - `u8`: unsigned 8-bit integer `[0, 255]`, size 1 byte, alignment 1.
  - `u16`: unsigned 16-bit integer `[0, 65535]`, size 2 bytes, alignment 2.
  - `u32`: unsigned 32-bit integer `[0, 2^32 - 1]`, size 4 bytes, alignment 4.
  - `u64`: unsigned 64-bit integer `[0, 2^64 - 1]`, size 8 bytes, alignment 8.
  - `bool`: `{false, true}`, represented as 1 byte (`0` or `1`) in aggregates/ABI and canonical 0/1 in registers.
- **`[SPEC-04-002]` (Normative, Proposed):** Implicit integer widening or narrowing conversions are REJECTED (`T001`/`T011`). All numeric conversions MUST use explicit `expr as T`.
- **`[SPEC-04-003]` (Normative, Proposed):** Floating-point types (`f32`, `f64`) are UNSUPPORTED in v0.1.0.
- **`[SPEC-04-004]` (Normative, Proposed — Experimental, General Profile):** In `--profile general`, `size` denotes an abstract non-negative extent/index integer paired with `extent(x)`. **IMPLEMENTATION-DEFINED:** In the current x86-64 implementation, `size` is physically stored in an unsigned 64-bit cell; this physical representation is not an abstract-language ceiling.

## 4.2 Compound Value Types

- **`[SPEC-04-005]` (Normative, Proposed):** `struct S { f1: T1, ... }` defines a nominal value-copied product type. Struct fields MUST NOT contain `own []T` or borrowed slices (`ADR-0022` OPEN). Internal layout of non-`extern "C"` structs is IMPLEMENTATION-DEFINED; `extern "C" struct` layout follows Chapter 13 (`0x000100A2`). In bounded profile, abstract struct size MUST NOT exceed `65,536` bytes (`T025`).
- **`[SPEC-04-006]` (Normative, Proposed):** `enum E { V1, V2, ... }` defines a unit-variant nominal enumeration (no payloads). Variants support `==`, `!=`, and exhaustive `match`.
- **`[SPEC-04-007]` (Normative, Proposed):** `[N]T` is a fixed-length value array of `N` elements of type `T`. In bounded profile, `N <= 65,536` and local array byte size `<= 524,288` bytes (`T018`).
- **`[SPEC-04-008]` (Normative, Proposed):** `[]T` (immutable slice) and `[]mut T` (mutable slice) are **second-class call-scoped borrowed views** carrying `(ptr, len)`. Slices MAY appear only as function parameters; returning slices or storing slices in locals/structs/arrays is REJECTED (`T013`). `len(x)` returns the length as `i64`; `extent(x)` returns `size` in general profile.
