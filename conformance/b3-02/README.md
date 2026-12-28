# B3-02 conformance corpus (PROPOSED semantics)

Hand-derived cases for [B3-02-OWNERSHIP](../../docs/spec/B3-02-OWNERSHIP.md) (ADR-0018, PROPOSED). Each `cases/*.case` file has the B1/B3 header format:
- `// expect:` is the outcome: `return V`, `trap K` or `reject CODE`;
- `// spec:` names the section;
- `// why:` gives the derivation.

| Range | Content |
|---|---|
| 001–043 | valid programs: allocation, moves, views, drops on every exit path (observed through the 16 MiB heap capacity), exhaustion, size arithmetic, zero length, evaluation order |
| 050–096 | rejected programs, one violation each: T019–T022 (new), and T002/T003/T004/T008/T009/T013/T014/T015 and P001 as B3-02 applies them |

How each case maps to an attack is in ADR-0018's adversarial table.

**Status.** At B3-02a these cases are design material. No implementation runs them yet, and the harness does not include them. B3-02b adds an implementation and the harness groups `b302-check`, `b302-eval`, `b302-native` and `b302-diff`. Until then, the expected outcomes have been derived and reviewed only, not executed.

**Corrections before submission.** Cases 036 and 057 were corrected, and 043, 094 and 095 added, before this corpus was first submitted, after `bagc` development and Codex's design review (record). From submission on, the rule below applies. Case 096 was added after submission, from Codex's B3-02b code review: a mutant of the `&&` join survived the corpus without it. It is an addition; no existing case changed.

A case is never edited to match an implementation. If a case is wrong, it is triaged in `TRIAGE.tsv`, as for B3 (conformance/b3/independent/TRIAGE.tsv). The file stays as written.
