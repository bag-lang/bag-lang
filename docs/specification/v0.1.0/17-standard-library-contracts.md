# Chapter 17 — First-Party Standard-Library Contracts

**Specification Version:** `0.1.0-experimental` | **Library Version:** `0.1.0-a7` | **Maturity:** `Preview` (9) / `Experimental` (4) / `Stable` (0) | **Owner Status:** `Accepted as experimental only` (#145)

## 17.1 Module Population and Maturity

- **`[SPEC-17-001]` (Normative, Proposed):** The first-party standard library under `lib/std/` (`lib/std/MANIFEST.json`) comprises 13 modules and 209 public declarations:
  - **Layer 0 (`Preview`, no capabilities):** `std::bytes` (26), `std::algo` (9), `std::num` (26), `std::binary` (16).
  - **Layer 1 (`Preview`, no capabilities):** `std::text` (22), `std::utf8` (15), `std::hash` (11), `std::path` (15), `std::collections` (29).
  - **Layer 1 (`Experimental`, no capabilities):** `std::json` (18).
  - **Layer 2 (`Experimental`, capability-gated):** `std::io` (7, `stdio`), `std::fs` (6, `files`), `std::time` (9, `clock`).
- **`[SPEC-17-002]` (Normative, Proposed):** Zero standard-library modules are `Stable` (`owner_stability_accepted: false`). Promotion of any module (including the 6-module candidate subset `std::bytes`, `std::algo`, `std::num`, `std::binary`, `std::text`, `std::utf8`) requires explicit owner authorization.

## 17.2 Preserved Limitations and Backward Compatibility

- **`[SPEC-17-003]` (Normative, Proposed):** Documented library limitations are contractual non-claims:
  - `std::hash` SHA-256 is **NOT constant-time** and MUST NOT be advertised as side-channel resistant.
  - `std::path` performs **lexical-only** operations and does NOT resolve filesystem symlinks or junctions.
  - `std::json` writer retains its documented A7 experimental limitations.
  - All allocating APIs propagate `Alloc.EXHAUSTED` explicitly; monomorphic APIs reflect the absence of generics/closures.
- **`[SPEC-17-004]` (Normative, Proposed):** Legacy `lib/util/text.bag` (`util::text`) is preserved for backward compatibility with existing examples. Authoritative machine-readable signatures are captured in `docs/qualification/v010/a9/evidence/stdlib-api-snapshot.json`.
