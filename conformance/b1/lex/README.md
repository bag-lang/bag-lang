# B1 lexer token-stream fixtures (PROPOSED)

An **independent positive oracle** for B1 tokenisation ([B1-CORE §1–§2](../../../docs/spec/B1-CORE.md)), added after review of B0-04. Two lexers agreeing with each other does not show either is right: both could share a misreading of the spec.

Each `NNN-name.in` is raw input bytes. `NNN-name.tokens` is the expected output, **derived by hand from the spec**, not produced by running a lexer:
- one token per line (`KW fn`, `IDENT x`, `INT 42`, `PUNCT ->`), ending in `EOF`; or
- a single `Lnnn line:col` for the first lexical error, positioned as §2.8 specifies.

The fixtures target places two implementations could plausibly misread together: longest-match punctuators, keyword-prefixed identifiers, `/` versus `//`, a comment at end of file, CR LF and tab column counting, unchecked integer length, and the position rule for each error kind.

`.in` files contain deliberate CR, NUL and UTF-8 bytes, and are protected by `.gitattributes`. Agreement between this set and an implementation is checked by `research/bootstrap-spike/run.sh` for the two spike lexers. A future B1 lexer must pass it too.

**B3 note (2026-10-16).** B3-CORE makes `&`, `|`, `^`, `~`, `.`, `[` and `]` valid punctuators, so the expected output of `012-err-third-ampersand` and `013-err-single-pipe` changed from an L001 error to tokens, and `002-longest-match-comparisons` now ends in one `<<` token (B3-CORE §11). The file names keep their B1 history. The B0 bootstrap-spike lexers implement B1 and are expected to disagree on these three fixtures.

**B8 note (2026-10-20).** B8-CORE §2.2 adds string literals, so `020-err-string-quote` (`"s"`) now lexes as one `STR "s"` token instead of L001 (B8-CORE §11). The file name keeps its B1 history.
