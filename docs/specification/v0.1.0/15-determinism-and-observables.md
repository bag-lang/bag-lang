# Chapter 15 — Determinism and Observables

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Proposed` | **Owner Status:** `Accepted as experimental only`

## 15.1 Observable Program Behaviour

- **`[SPEC-15-001]` (Normative, Proposed):** For a pure program (no `clock`, `console`, `window`, `files`, or `foreign` nondeterminism), observable behaviour consists of:
  1. Sequence of bytes written to `stdout` and `stderr` (and interactive flush before blocking `read_stdin`, `ADR-0027`).
  2. Deterministic exit status or trap category (`OVERFLOW`, `DIV_ZERO`, `BOUNDS`, `STACK_LIMIT`).
  3. Order of recoverable `Alloc.EXHAUSTED` and user error propagation.
  Pure programs MUST produce identical observables across Windows x64, Linux x86-64, `bageval.py`, and optimization levels `-O0`, `-O1`, `-O2`, `-O3`.

## 15.2 Reproducible Build Outputs

- **`[SPEC-15-002]` (Normative, Proposed):** Given identical source bytes, target triple, resource profile, capability mask, and optimization level, the self-hosted native compiler MUST emit byte-identical executables and objects across repeated builds and across Windows/Linux hosts (cross-host reproducibility verified in A8 Phase III).
- **`[SPEC-15-003]` (Informative):** Build manifests (`--manifest`) may contain host-specific file paths unless normalized; binary image SHA-256 identity is distinct from manifest or archive metadata identity.
