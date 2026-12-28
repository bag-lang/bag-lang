# Chapter 11 — Resource Profiles (Bounded and General)

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` (Bounded) / `Experimental` (General) | **Owner Status:** `Accepted as experimental only` (ADR-0026 PROPOSED)

## 11.1 Five Orthogonal Compilation Dimensions

- **`[SPEC-11-001]` (Normative, Proposed):** Specifications, build manifests, and developer documentation MUST keep five dimensions distinct:
  1. **Compiler executable resource profile** (bounded vs general — full selfhost compiler uses `general`).
  2. **Compilation input profile** (`--profile bounded` default vs `--profile general`).
  3. **Emitted program resource profile** (bounded runtime vs general OS-backed runtime).
  4. **Optimization level used to build the compiler** (`O0` conservative package baseline vs `O3` evaluated alternative).
  5. **Optimization level used for the target program** (`-O0` default, `-O1`, `-O2`, `-O3`).

## 11.2 Bounded Execution Profile (Default)

- **`[SPEC-11-002]` (Normative, Proposed):** The default `--profile bounded` enforces exact static and runtime ceilings verified in `selfhost/src/` and `selfhost/native/`:
  - Maximum source file size: `1,048,576` bytes (1 MiB, `L009`).
  - Maximum decoded string literal: `65,536` bytes (`L008`).
  - Parser limits (`P004`): expression nesting `256`, block nesting `128`, params/args `127`, struct fields/enum variants `1,023`, match patterns `65,536`, array list literal elements `65,536`.
  - Type limits: fixed array length `65,536` and local array bytes `524,288` (`T018`), struct abstract size `65,536` bytes (`T025`).
  - Runtime heap capacity: `16,777,216` bytes (16 MiB, `Alloc.EXHAUSTED`).
  - Active call depth: `1,000` (`STACK_LIMIT`).
- **`[SPEC-11-003]` (Normative, Proposed):** Bounded-profile limits MUST NOT be silently raised. A general-profile compiler executable MUST still be able to emit bounded-profile target programs when `--profile bounded` (the default) is selected.

## 11.3 General Execution Profile & Bootstrap Policy

- **`[SPEC-11-004]` (Normative, Proposed — Experimental):** `--profile general` lifts the fixed bounded source, literal, nesting, array/struct size, 16 MiB heap, and standalone 1,000-call ceilings, enables the `size` type and `extent(x)`, and supports optional `--allocation-budget N` (`0..INT64_MAX`) and `--call-budget N` (`0..2147483647`). General profile is **host- and implementation-bounded**, NOT mathematically unlimited.
- **`[SPEC-11-005]` (Normative, Proposed — Experimental):** Embedded libraries (`--library`) retain the `16,384` call ceiling (`BAG_E_STACK_LIMIT`) and `--stack-budget N` (default `327,680` bytes) even under `--profile general` (`selfhost/native/67-nembed.bag:L28,L33`).
- **`[SPEC-11-006]` (Normative, Proposed):** Full-featured selfhost compiler bootstrap (`native.bag` = `1,125,538` bytes > `1,048,576` bytes) MUST use `--profile general`. Bounded selfhost qualification is NOT claimed for the complete A8/A9 compiler.
