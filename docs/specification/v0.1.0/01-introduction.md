# Chapter 01 — Introduction, Scope and Authority

**Specification Version:** `0.1.0-experimental` | **Status:** `PROPOSED`

## 1.1 Scope

- **`[SPEC-01-001]` (Normative, Proposed):** This specification defines the experimental Bag-Lang programming language, resource profiles, module system, experimental native C ABI (`0x000100A2`), host capability boundary, compilation/optimization modes, and first-party standard-library contracts at frozen source revision `0f4d8ceb482fc9b94fe4c141d4c2d737ac52f757`.
- **`[SPEC-01-002]` (Normative, Proposed):** Normative keywords (`MUST`, `PERMITTED`, `IMPLEMENTATION-DEFINED`, `UNSPECIFIED`, `UNSUPPORTED`, `REJECTED`, `PROPOSED`, `INFORMATIVE`) carry the exact definitions in `A9-SPECIFICATION-AUTHORITY.md`. Informative notes and examples do not create normative requirements.
- **`[SPEC-01-003]` (Normative, Proposed):** No Undefined Behaviour Rule — Bag-Lang v0.1.0 MUST NOT introduce undefined behaviour to simplify checked execution or optimization. Every checked arithmetic overflow, division by zero, out-of-bounds index, stack/call-budget exhaustion, or disallowed capability MUST produce a defined compile-time diagnostic or deterministic runtime trap/error.

## 1.2 Authority & Non-Claims (Informative)

- This document consolidates and supersedes the fragmented pre-A9 documents in `docs/spec/*.md` for A9 review while preserving those historical files intact for evidence citation.
- Implementation of a feature in `selfhost/` or `compiler/` does **not** establish formal owner acceptance. Zero features are declared `Stable` in `0.1.0-experimental`.
- Independent testing against `conformance/` and `evaluator/bageval.py` provides finite empirical assurance, not a formal mathematical proof.
