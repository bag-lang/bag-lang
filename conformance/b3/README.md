# B3 conformance material (PROPOSED)

| Path | What | Author |
|---|---|---|
| `cases/` | 131 seed cases, one rule each, expectations hand-derived from [B3-CORE](../../docs/spec/B3-CORE.md) (`// spec:` cites the section) | coordinator (Claude), generated once by `tools/gen_seed.py`, then frozen |
| `independent/codex/` | independently authored cases, written from the spec alone before the author wrote any evaluator code | Codex (GPT-6-Luna) |

`SHA256SUMS` pins `cases/` as committed. A case is never edited to make an implementation pass; a disagreement is triaged and recorded.

**Status of verification.**
- **Static outcomes** (reject codes, and `ok` for return/trap cases) are checked against both `bagc check` and `bageval --check`.
- **Run outcomes** (`return V`, `trap K`) are checked three ways:
  - by `bageval`, the independent evaluator;
  - since B3-01b, by native executables compiled from `bagc emit-c` with strict C11 flags, also under ASan+UBSan;
  - by a direct native-versus-`bageval` comparison (groups `b3-native-*`).
- **Seed additions in B3-01b:** cases 132–138 pin the ADR-0016 D4a operand-spill rule. They are appended to `tools/gen_seed.py`, so cases 001–131 are unchanged byte for byte.
