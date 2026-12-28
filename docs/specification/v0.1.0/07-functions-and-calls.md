# Chapter 07 — Functions and Calls

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` | **Owner Status:** `Accepted as experimental only`

## 7.1 Signatures and Return Checking

- **`[SPEC-07-001]` (Normative, Proposed):** Every function declares explicit parameter types and a return type `-> T` (optionally followed by `! ErrorType` for fallible functions). Every control-flow path through a function body MUST terminate in `return`, `fail`, or a non-terminating `loop` without `break` (`T008`).
- **`[SPEC-07-002]` (Normative, Proposed):** Standalone executables MUST define `fn main() -> i64`. On native standalone executables, non-stream programs emit `return <val>\n` to stdout and exit `0`, whereas stream-using programs emit `return <val>\n` to stderr and exit `0` when `val == 0` (or non-zero when `val != 0`, matching the C-emitting reference path `selfhost/src/53-emit.bag:L496-504`). Embedded libraries (`--library`) MUST NOT require `main` and export `extern "C" fn` entry points (Chapter 13).

## 7.2 Call Depth and Recursion Budget

- **`[SPEC-07-003]` (Normative, Proposed):** In the bounded profile, active Bag-Lang call depth MUST NOT exceed `1,000` (`STACK_LIMIT` trap). In the general profile, standalone executables lift the 1,000-call ceiling unless `--call-budget N` is supplied; embedded libraries enforce the `16,384` call ceiling (`BAG_E_STACK_LIMIT`) and host stack budget (Chapter 11 & 13).
- **`[SPEC-07-004]` (Normative, Proposed):** Because `bss_depth` / logical call budget is observable on trap, optimization modes `-O1..-O3` MUST NOT silently elide call-depth accounting via unapproved inlining (`A8-P3-G03` DEFERRED).
