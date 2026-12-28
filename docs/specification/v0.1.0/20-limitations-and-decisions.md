# Chapter 20 — Known Limitations and Open Owner Decisions

**Specification Version:** `0.1.0-experimental` | **Status:** `Accepted as experimental only`

## 20.1 Explicit Non-Implemented / Unsupported Features

- **`[SPEC-20-001]` (Normative, Proposed):** The following features are **UNSUPPORTED** in Bag-Lang `0.1.0-experimental`:
  - Generics / parametric polymorphism (absent, deferred).
  - Closures / function pointers / lambdas (absent, deferred).
  - Nested ownership (`own []T` inside structs/arrays/owners; `ADR-0022` OPEN).
  - Returned borrowed views (`-> []T`, deliberately bounded).
  - Separate or incremental compilation (whole-program elaboration only).
  - Floating-point types (`f32`/`f64`).
  - ARM64 and macOS native backends.
  - Deferred A8 optimization passes (runtime-unit pruning, bounds-check elimination, small-function inlining).
  - Unadvertised LSP methods (completion, rename, formatting, references, code actions, semantic tokens, cancellation).
  - OS filesystem sandboxing, general raw pointers, arbitrary syscalls, dynamic library loading, networking.

## 20.2 Material Open Owner Decisions

- **`[SPEC-20-002]` (Normative, Proposed):** Implementation or documentation **MUST NOT** silently settle an open decision. These decisions are open in `0.1.0-experimental`:
  1. Which parts, if any, become stable. The parts marked `Stable candidate` are candidates only.
  2. Nested ownership (`ADR-0022` OPEN).
  3. The design records for modules (`ADR-0023`), the native compiler (`ADR-0025`) and the general profile (`ADR-0026`). All three features are implemented and experimental. The revised wording of clause SPEC-12-001 is part of this.
  4. The licence and the publication of the project. `NOTICE.txt` in each archive states the current licence.

The project owner has accepted the following **as experimental only**: this specification; the native C ABI `0x000100A2`; call-scoped borrowing with flat owned buffers; the bounded limits and the 16,384-call ceiling for embedded general-profile code; the process-level host capability model; `-O0` as the default; the 13 standard library modules; and the design decisions of the native language server.
