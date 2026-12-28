# Chapter 18 — Compatibility and Language Evolution

**Specification Version:** `0.1.0-experimental` | **Status:** `PROPOSED` | **Owner Status:** `Accepted as experimental only` (#180, #181)

## 18.1 Pre-1.0 Compatibility Contract

- **`[SPEC-18-001]` (Normative, Proposed):** Under pre-1.0 versioning (`0.x.y`):
  - Minor releases (`0.x -> 0.(x+1)`) MAY introduce breaking changes to syntax, semantics, library APIs, CLI flags, or ABI `0x000100A2`, provided each breaking change is documented with a specification update, compatibility snapshot diff, and tested migration example.
  - Patch releases (`0.1.z`) fix defects only and MUST preserve valid `0.1.0` programs unless fixing an unsoundness or specification violation.
- **`[SPEC-18-002]` (Normative, Proposed):** Distinct version identifiers (specification version, toolchain version, native ABI hex ID, stdlib API version, manifest schemas, LSP version) MUST NOT be conflated.

## 18.2 Feature Maturity and Evolution Rules

- **`[SPEC-18-003]` (Normative, Proposed):** Feature maturity (`Experimental`, `Preview`, `Stable candidate`, `Stable`) is orthogonal to implementation status, qualification status, platform status, and owner acceptance. Promoting any feature to `Stable` requires an explicit separate owner decision.
- **`[SPEC-18-004]` (Normative, Proposed):** API compatibility tooling (`tools/a9/stdlib_api_snapshot.py --compare`) detects breaking public signature/capability/error changes; source/signature compatibility is necessary but NOT sufficient for behavioural compatibility.
