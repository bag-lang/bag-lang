# Bag-Lang language server

There are two experimental language servers. Both speak LSP over stdio and give diagnostics, document symbols, go to definition and hover, also across the files of a project.

| Server | Where | Start | Options |
|---|---|---|---|
| **Native**, written in Bag-Lang (`bag-lsp`) | in the toolchain package | `bagc lsp`, with nothing after it | `profile`, `project`, `target` and `allowFiles` in the LSP `initializationOptions` |
| **Hosted**, part of the C++ compiler | built from this source, not in the package | `bagc lsp --project auto` | on the command line; see [CLI and project context](CLI-AND-PROJECT-CONTEXT.md) |

**The other pages of this folder describe the hosted server**, unless they say otherwise. It is the reference that the native one is compared with. Only the hosted `bagc` has the JSON commands `analyze`, `symbols`, `definition`, `hover` and `context`.

The owner accepted the design of the native server as experimental. Scripted tests pass, including Neovim sessions with the packaged server. **No person has used either server in an editor yet, and no coding agent has been run against them.**

## Start

```bash
bagc lsp                  # from the package: the native server
bagc lsp --project auto   # from a build of the C++ compiler: the hosted server
```

Point an editor at the command that fits ([setup](EDITOR-SETUP.md)). For a project made of several files, add a `bag-project.json` ([format](CLI-AND-PROJECT-CONTEXT.md)). A file with no manifest is analysed alone, and if it has no `main` it is treated as a component.

## Not implemented

In both: completion, references, rename, formatting, code actions, semantic tokens, workspace symbols, cancellation and incremental analysis. See the roadmap.

## Documents

- [Architecture](ARCHITECTURE.md): how the pieces fit
- [Protocol subset](PROTOCOL.md): the contract any server must keep
- [CLI and project context](CLI-AND-PROJECT-CONTEXT.md): commands and `bag-project.json`
- [Editor setup](EDITOR-SETUP.md) and [agent integration](AGENT-INTEGRATION.md)
- Testing: suites and differentials
- Roadmap and pathway to a native server
- Plan to separate analysis code from `checker.cpp`
- Formatter feasibility
