# Troubleshooting & Reporting Issues

## Common Issues

1. **Syntax error `P001` after `let x = call() else e { ... };`**
   - Do **not** place a trailing semicolon `;` after the closing `}` of `let ... else e { ... }`.
2. **Diagnostic `T028` when using `std::fs` or `std::time`**
   - Host capabilities are denied by default. Pass `--allow files` for `std::fs` or `--allow clock` for `std::time`.
3. **Diagnostic `L009` or `Alloc.EXHAUSTED` on large inputs/heaps**
   - Default `--profile bounded` caps source at 1 MiB, heap at 16 MiB, and call depth at 1,000. Pass `--profile general` for larger workloads.
4. **Module not found (`M001`)**
   - Pass `--module-path <dir>` for your project's module root. The packaged `lib/` directory (`std::*`, `sys::*`, `util::*`) is searched automatically.
5. **`bagc lsp` exits with status `2`**
   - Packaged `bagc lsp` accepts **no CLI flags**; configure `profile`, `project`, `target`, or `allowFiles` via LSP `initialize.params.initializationOptions`.
6. **Explain any diagnostic code**
   - Run `bagc explain <CODE>` (e.g., `bagc explain T020`).

## Reporting a Bug

Include:
1. Archive name and exact output of `bagc version`.
2. Operating system and architecture (note whether Linux is bare-metal or WSL2).
3. Exact command line and smallest reproducing `.bag` program.
4. Actual vs expected output and exit status.

## Security Issues

Do **not** post exploit details, credentials, or sensitive vulnerabilities in public issues. Use GitHub's private vulnerability reporting if the repository offers it. If not, open an issue that names only the affected component, and ask for a private way to send the details.
