# Chapter 10 — Errors, Traps and Cleanup

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` (Embedded unwind: `Experimental`) | **Owner Status:** `Accepted as experimental only`

## 10.1 Recoverable Errors vs Fatal Traps

- **`[SPEC-10-001]` (Normative, Proposed):** Bag-Lang strictly separates three failure categories:
  1. **Compile-time diagnostics** (`L*`, `P*`, `T*`, `M*`, `F*`, exit `1`) and **compiler resource exhaustion** (exit `4`).
  2. **Recoverable language errors** (`error E { V = 1, ... }`, propagated via `fail E.V;` / `try call(...)` / `let x = call(...) else e { ... }`).
  3. **Fatal runtime traps** (`OVERFLOW`, `DIV_ZERO`, `BOUNDS`, `STACK_LIMIT`).
- **`[SPEC-10-002]` (Normative, Proposed):** Recoverable error propagation MUST clean up all `live` `own []T` locals in the exiting frame before returning the error tag to the caller.
- **`[SPEC-10-003]` (Normative, Proposed):** In standalone executables, a fatal trap (`OVERFLOW`, `DIV_ZERO`, `BOUNDS`, `STACK_LIMIT`) terminates the process deterministically with a non-zero exit status and trap diagnostic without executing subsequent program effects.

## 10.2 Embedded Native Unwind Contract

- **`[SPEC-10-004]` (Normative, Proposed — Experimental):** In embedded C library mode (`--library`, ABI `0x000100A2`), fatal traps MUST NOT terminate the host C process and MUST NOT perform non-local `rsp` resets (preserving CET shadow-stack 1-to-1 `call`/`ret` pairing). Instead, traps jump to per-function structured unwind pads that release all live `own []T` slots and return a non-zero `int32_t` status code (`BAG_E_TRAP_*`) to the C caller.
- **`[SPEC-10-005]` (Normative, Proposed — Experimental):** Embedded native objects emit DWARF `.eh_frame` (Linux System V; CIE initial `CFA = rsp + 8`, internal Bag-Lang function frame `CFA = rsp + 16` after `push rbx`) and Win64 `.pdata`/`.xdata` `UNWIND_INFO` (Windows x64). Universal C++ exception or arbitrary cross-language unwinding is NOT claimed.
