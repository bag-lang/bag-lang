# Chapter 19 — Conformance and Traceability

**Specification Version:** `0.1.0-experimental` | **Status:** `PROPOSED`

## 19.1 Clause-to-Evidence Traceability Rules

- **`[SPEC-19-001]` (Normative, Proposed):** Every substantive normative clause in `docs/specification/v0.1.0/` MUST have a unique clause identifier `[SPEC-XX-NNN]` and a corresponding record in `docs/qualification/v010/a9/evidence/conformance-map.json` binding it to implementation locations, positive and negative fixtures, independent oracle applicability, resource profiles, targets, source revision, and honest test disposition (`PASS`, `PARTIAL`, `FAIL`, `NOT_RUN`, `BLOCKED`, `NOT_APPLICABLE`, `PENDING_OWNER`).
- **`[SPEC-19-002]` (Normative, Proposed):** Evidence Integrity — A conformance map MUST NOT:
  - claim `PASS` without applicable executed evidence bound to the current source identity,
  - silently convert `NOT_RUN`, `PARTIAL`, or `FAIL` to `PASS`,
  - omit known counterexamples or limitations, or
  - infer formal owner acceptance from passing tests.

## 19.2 Independent Oracles and Executable Examples

- **`[SPEC-19-003]` (Normative, Proposed):** Compiler conformance relies on independent oracles: the Python reference evaluator (`evaluator/bageval.py`), the hosted C++20 compiler (`compiler/src/`), frozen cross-host byte comparisons, and planted-defect/negative-control suites.
- **`[SPEC-19-004]` (Normative, Proposed):** All executable specification examples under `examples/spec/` are automatically executed on Windows x64 and WSL2 Linux x64 (`tools/a9/run_spec_examples.py`), verifying both positive outputs and expected negative diagnostic rejections.
