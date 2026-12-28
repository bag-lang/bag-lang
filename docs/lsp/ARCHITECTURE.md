# Bag-Lang language server architecture

**Status:** experimental; ADR-0029 is PROPOSED with owner decisions recorded, including a plan to separate analysis code from `checker.cpp`. This describes the merged design from the two LSP stacks. It does not make the compiler's language rules normative or decide ADR-0023.

## Components

```
editor or agent
      |  stdio, Content-Length framed JSON-RPC
      v
compiler/src/lsp.cpp       transport contract, lifecycle, document versions, encodings
      |
      v
compiler/src/analysis.cpp  maps checker records to symbols, references, hover, JSON output
      |                    resolves no name itself
      v
compiler/src/project.cpp   ordered source composition, unsaved overlays, byte <-> file mapping
      |
      v
lexer, parser, checker, ownership   the compiler's own passes; the checker records bindings
```

The CLI (`bagc analyze`, `symbols`, `definition`, `hover`, `context`) and `bagc lsp` call the same in-process code, so they agree by construction. `tools/lsp/test_s1_s2.py` also checks that they do.

## Name resolution happens once

The checker records each binding where it resolves the name: `bind()` and `unresolved()` in `checker.cpp`, and `declare()` for locals. `analysis.cpp` looks up the declaration by its span. Only a built-in, which has no span, is found by the name the checker resolved it to.

AST spans from the parser (`Expr::name_span`, `member_span`, `Type::name_span`, and the full span of each item) replace searching tokens for a name.

This replaced a separate walk over the AST, which kept its own scopes. The retirement gate, kept as `tools/lsp/differential.py references`, compared old and new on all 8 project targets: 183,204 references with 0 lost or retargeted. The walker was accurate where it answered, so this removes a drift risk rather than a known wrong answer. It also missed 6 type references in `apps/bagdoom/src/10-wad.bag`, which the checker's records include.

## Recovery in the checker

A compile and an analysis run the same checking code. Each check is wrapped in `guarded` or `checked`:

- In a compile they are plain calls, so the first error ends the run exactly as before.
- In an analysis the first error of an item is kept, and checking continues past it to record later names. `checked` also revisits the parts of an expression the failed check did not reach.
- Later errors in the same item are dropped because they may be cascades of the first. The list of diagnostics therefore has at most one per item.

Two differentials hold this: `canonical` requires `lex`, `parse`, `check`, `ir` and `emit-c` to be byte-identical to a baseline compiler, and `first-error` requires the first diagnostic of `bagc analyze` to equal `bagc check`.

The parser recovers at the next top-level item, so a syntax error keeps the other items' symbols. While a lexical or syntax error is present, checker diagnostics are withheld, since the program they would describe is incomplete, but the bindings of the parsed items are still recorded.

## Project context

`bag-project.json` lists ordered source files per target. Composition concatenates them, as the build scripts do, and records each segment's byte range, so that every span maps back to its file.

- It is tooling data. It is not a module system and does not decide ADR-0023.
- A manifest is found by walking up from an opened file, so it is treated as untrusted input: a source may not leave the manifest's root by `..` or by a link.
- A manifest only speaks for the files it lists. Any other file is analysed alone.
- Unsaved buffers overlay the files on disk, and nothing is ever written to disk.
- A failed context (a bad manifest, an unreadable source) is published as a `BAGLSP0001` diagnostic. An empty, clean-looking list would hide it.

A lone file with no `main` is a component: it gets every check except T009, while `--require-main` restores that check. `bagc check` is unchanged.

## Process model

Analysis is synchronous and runs in full on each change and each query. There is no cache, cancellation or background work. A self-host edit costs about 90 ms, which does not justify the complexity yet (ROADMAP.md, C7).

In-process means a crash ends the session. The transport contract bounds what a client can cost, parser limits bound recursion on source, and each request runs under a `catch` so that an exception becomes a `-32603`.

## Prior work

The Python adapter (`tools/lsp/bag_lsp.py`, `source_map.py`, `compiler/src/machine_analysis.cpp`) is not merged. Its checker-binding design, AST spans, transport contract, tests, and position and framing modules are. Its source map and benchmark have equivalents here. It remains on its branch as a possible second reference.

## The direction

The long-term server is written in Bag-Lang over `selfhost/src`, with `bagc lsp` as its oracle. See NATIVE-PATHWAY.md.
