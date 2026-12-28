# Chapter 13 — Experimental Native ABI and FFI (`0x000100A2`)

**Specification Version:** `0.1.0-experimental` | **Native ABI:** `0x000100A2` | **Maturity:** `Experimental` | **Owner Status:** `Accepted as experimental only` (ADR-0030 ACCEPTED, experimental scope)

> [!WARNING]
> **Experimental ABI — No Long-Term Binary Compatibility.** Native ABI `0x000100A2` is accepted as Experimental only (ADR-0030, with its amendments) and can change in any version. Clause SPEC-13-007 states what was tested at the sealed baseline.

## 13.1 Targets and Calling Conventions

- **`[SPEC-13-001]` (Normative, Proposed):** Experimental native C ABI `0x000100A2` (`nx_embed_abi_version() == 65698`) targets:
  - `x86_64-windows` (Microsoft x64 calling convention, COFF `.obj`, `.pdata`/`.xdata`).
  - `x86_64-linux` (System V AMD64 calling convention, ELF `.o`, `.eh_frame`).
  Internal Bag-Lang functions use a private calling convention (`rbx` frame pointer) distinct from the exported C ABI adapters.

## 13.2 Foreign Declarations, Layout and Ownership

- **`[SPEC-13-002]` (Normative, Proposed):** `extern "C" struct S { ... }` uses C-compatible scalar alignment and padding for ABI-eligible scalar/nested-C-struct fields. Non-ABI types (`own []T`, non-C structs, enums) across `extern "C"` boundaries are REJECTED (`F001`–`F009`).
- **`[SPEC-13-003]` (Normative, Proposed):** `extern "C" fn` imports require `--allow foreign`, `--emit object|header`, and explicit allow-listing via `--ffi-allow NAMES`. Foreign calls MUST NOT transfer `own []T` ownership to C; C callers pass borrowed `[]u8` / `[]mut u8` `(ptr, len)` pairs validated for non-overlap within a single call.
- **`[SPEC-13-004]` (Normative, Proposed):** Exported `extern "C" fn` definitions in `--library` mode emit status-form C adapters returning `int32_t` (`BAG_OK = 0` through `BAG_E_CONCURRENT_ENTRY = 9`, user errors `256 + variant_id`), with generated C headers (`--emit header`) and per-library lifecycle functions `<prefix>_init`, `<prefix>_shutdown`, and `<prefix>_abi_version`.

## 13.3 ABI Evolution, Unwind and Qualification Scope

- **`[SPEC-13-005]` (Normative, Proposed):** Any incompatible layout, calling convention, status code, or lifecycle change MUST increment the ABI version constant (`0x000100A2`), cause consumer `<prefix>_abi_version()` mismatch detection, and require rebuilding native C consumers.
- **`[SPEC-13-006]` (Normative, Proposed):** Embedded library objects preserve CET shadow-stack pairing, structured trap unwind, and `CFA = rsp + 16` internal Bag-Lang unwind metadata (`SPEC-10-004`, `SPEC-10-005`).
- **`[SPEC-13-007]` (Informative — Evidence Boundary):** At baseline `0f4d8ceb`, A8 Phase III verified 8/8 linked C-host executions across bounded/general O0/O1/O2/O3 on WSL2 Linux. Complete current-source Windows linked ABI execution and full A2 relocation-matrix re-execution are carried into A10/historical integration (`A9-HISTORICAL-INTEGRATION-OBLIGATIONS.md`).
