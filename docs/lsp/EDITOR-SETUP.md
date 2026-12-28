# Editor setup

**Status:** scripted sessions of Neovim 0.9.5 and 0.11.6 pass with the packaged server. **The configurations in the table have not been run**, and no person has used an editor with either server. Please record what you find.

All editors start one command over stdio. **With the toolchain package** it is `bagc lsp`, with nothing after it: the packaged command refuses options, and settings such as `"profile": "general"` go into the LSP `initializationOptions`.

With a `bagc` built from the C++ source it is:

```text
bagc lsp --project auto
```

It takes these options:

- `--project MANIFEST` pins a `bag-project.json` instead of searching upward.
- `--target NAME` selects a target (for example `native`, `check`, `window`).
- `--allow S` allows host services (`files,clock,console,window`) for a lone file.
- `--module-path DIR` adds a folder to search for modules. It can be repeated.

## Assets

These files are in the development repository, not in the package or the public source. They start the hosted server.

| Editor | Path | Notes |
|---|---|---|
| VS Code | `editors/vscode/` | Grammar, snippets and language settings work alone. **The language server only starts if `vscode-languageclient` is installed** (`npm install` in that folder); without it the extension starts no server and shows no message |
| Neovim 0.10+ | `editors/examples/neovim-lspconfig.lua` | Honours `BAGC`, finds a repository build, otherwise uses `bagc` on `PATH` |
| Helix | `editors/examples/helix-languages.toml` | |
| Emacs (Eglot) | `editors/examples/emacs-eglot.el` | |
| Zed | `editors/examples/zed-settings.json` | |

## What you get

From the hosted server:

- **Diagnostics** from the lexer, parser, checker and ownership passes, at most one per item, for open documents.
- **Document symbols:** functions, structs, enums, error types, fields, variants, parameters and locals.
- **Go to definition,** including across files in a composed target, and on names after an error in the same function.
- **Hover:** signature, type, ownership flags, struct size and declaration location.

Syntax highlighting is lexical and independent of the server. Limits are in [PROTOCOL.md](PROTOCOL.md).

## Installed module search (RA-03)

Installed bagc and native bag-lsp search the entry directory, then explicit roots in declaration order, then the installation's lib/ directory. The first readable candidate wins. Exhaustion gives M001. Raw elaboration has no implicit library. Neither working directory nor repository ancestry supplies a default.

Use a module target in bag-project.json to configure native editor roots (module_path, relative to the manifest). For the packaged command, pass the same entry and repeat --module-path with the corresponding directories. Standalone editor sessions have no extra roots. The command's --manifest writes build metadata. It does not load bag-project.json. Keep bin/ and lib/ together when moving an installation. The packaged server reads its image location using GetModuleFileNameW or /proc/self/exe through a single trusted native import. Raw builds omit that import. Host-service prelude composition is separate.
