# Bag-Lang B8-01 evaluator questions and chosen interpretations

This file records ambiguities encountered while implementing the normative
text in `docs/spec/B8-CORE.md`. The seven findings in
`docs/evidence/B8-01-spec-review-luna2.md` were clarified by the amended spec at
`a9ac342`; batch 2 clarifications were added at `b398e39`. Those
interpretations are marked resolved below. The evaluator implements these
choices.

1. **Escape interrupted by a line ending or EOF (§2.2–2.3) — resolved by the
   amendment.** An LF, CR or EOF interrupting an escape is L005 at the opening
   quote; a malformed escape with another byte available is L006 at the
   backslash. This includes `\` at EOF and `\x4` at EOF. An incomplete
   `\x4"` is instead malformed and reports L006.

2. **String length before a later closing quote (§2.2).** L008 is raised as
   soon as the decoded value reaches 65,537 bytes, even if the literal would
   also be unterminated later. The text does not state a precedence between
   L008 and L005.

3. **Extra character-literal element diagnostics (§2.3) — resolved by the
   amendment.** An invalid raw byte where the closing quote should be is L001
   at that byte, before L007; a malformed escape is L006 at its backslash;
   otherwise a second valid element is L007 at the opening quote. Thus
   `'a<TAB>` is L001, while `'ab'` and `'a\n'` are L007.

4. **Struct-literal diagnostic order (§4.4) — resolved by batch 2.** The
   evaluator checks initializers left to right, reporting an unknown field as
   T001 or a repeated field as T024 where written, and checking each
   initializer's type in that order. Missing fields are reported as T024 only
   after all written initializers have been checked. It checks the expected
   outer type after checking the literal's fields.

5. **Positions for new static diagnostics (§4, §6).** Where the spec gives no
   position, the evaluator uses the struct declaration name for T025, the
   struct name for missing-field T024, `match` for T026, the later pattern for
   T027, and the loop keyword for loop-entry/back-edge T021 (a violating
   `continue` is reported at `continue`).

6. **Breaks and normal completion (§6.2).** A syntactic break belonging to a
   `loop` makes it potentially normally completing even inside a constant
   branch such as `if false`. Breaks inside nested loops do not count for the
   outer loop. The spec does not require constant-condition reachability
   analysis.

7. **Unreachable ownership paths (§6.4).** The ownership pass analyzes both
   branches of conditionals and every match arm without constant folding. A
   normal path or continue present in the syntax must satisfy the loop-entry
   state rule, even if its condition appears constant.

8. **I/O failure after user bytes have accumulated (§7.5, §9.2).** On host
   input/output failure, the evaluator best-effort writes already accumulated
   user output, then writes a host resource-failure message to stderr. It
   exits 4 and does not append a Bag-Lang outcome line. If a host stream is
   unavailable, further writes to it are skipped.

9. **Variant-shaped patterns (§3.1, §3.4) — resolved by the amendment.**
   `IDENT.IDENT` in a pattern is always a variant-shaped pattern; the declared
   type-name pre-scan only disambiguates expressions. An unknown left name is
   T001. A known name that is not an enum or error type, including a struct,
   function or local, is T003. A known enum/error with an unknown variant is
   T001.

10. **Match ownership joins (§6.4a) — resolved by the amendment.** The state
    after a match is the join of normally completing arm states only. Return
    and fail arms do not join; break and continue arms feed the enclosing loop
    frame. A match with no normally completing arm has no following state.

11. **Conformance I/O headers (§9.3) — resolved by the amendment.** Source
    calls alone determine I/O-ness. `stdin` and `stdout` headers are valid only
    for an I/O program; the harness supplies/compares them, and an I/O program
    without headers uses empty input and expected stdout. `tools/b1/conformance.py`
    remains the existing B1–B3 corpus runner and has not been extended here to
    parse B8 I/O headers; process-level I/O behavior is implemented by the
    evaluator and was exercised with scratch programs.

12. **Field reads versus field assignment order (§7.2) — resolved by the
    amendment.** For a read of `a[i].f`, the evaluator evaluates and
    bounds-checks `i` before selecting the field. For `a[i].f = v`, it
    evaluates `i`, evaluates `v`, checks bounds, then stores, following B3's
    indexed-assignment ordering.

13. **Integer match exhaustiveness (§6.3) — resolved by the amendment.**
    `i64`, `u32` and `u64` require `else`; `u8` and `u16` may be exhaustive by
    enumerating their complete domains (the latter is exactly the 65,536
    pattern limit). Enum and error matches may enumerate all variants.

14. **Allocation element types (§4.1, §4.4) — resolved by batch 2.** Although
    B3-02 §4.5 called for scalar `alloc` elements, B8 explicitly replaces that
    restriction: scalar, enum and struct values are valid elements. Error
    values remain invalid and produce T003.

15. **Struct field type grammar (§3, §4.2) — resolved by batch 2.** A struct
    field takes a `value_type`, not an array/slice/owned type. Since those
    forms are not in `value_type`, `[4]u8` in a field declaration is rejected
    syntactically as P001.

16. **Slices passed to standard-stream functions (§4.6–4.7) — resolved by
    batch 2.** The B3 §5.3 phrase “user function” includes the three standard
    stream functions, so a direct slice expression is accepted as their
    argument, subject to the same element and mutability checks as any other
    function call.
