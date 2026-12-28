# Coding-agent integration

**Status:** configuration only, for the hosted server and the commands of the C++ `bagc`. The packaged `bagc` has only `bagc lsp`, without options ([overview](README.md)). **No coding agent has been run against either server or these commands**, so agent outcomes are NOT RUN, and no productivity claim is made.

## Modes

**Language server.** For a host that speaks LSP over stdio, start `bagc lsp --project auto`. An OpenCode configuration is in `tools/lsp/agent_configs/opencode.json`. OpenCode's LSP support is opt-in, and its agent-facing tool was experimental when last read; check its documentation.

**CLI tools.** For a host that runs commands, these are stateless and print JSON. `tools/lsp/agent_configs/pi-tools.json` lists them as tool definitions in a format of our own; confirm what your Pi version expects before relying on it. A third-party adapter, `pi-lsp-adapter`, exposes LSP servers to Pi. It is not a Bag-Lang dependency and has not been reviewed.

```bash
bagc analyze --json --all-files path/to/file.bag
bagc symbols --json path/to/file.bag
bagc definition --json path/to/file.bag --line 12 --column 18
bagc hover --json path/to/file.bag --line 12 --column 18
```

`syntax_complete` and `semantic_complete` say whether the tables are whole. After an error they hold what was recorded, which is usually most of the program.

Analysis never runs user code, starts a C compiler or grants host services to anything. A manifest is untrusted input, and its sources may not leave its root.

## The scripted test is not an agent evaluation

`tools/lsp/agent_workflow_test.py` follows a fixed repair script over a 3-file project with three seeded defects. It is a useful regression test of the CLI. Its "3 versus 29 file reads" comparison is **not** evidence about agents: both paths are hand-written, the fixes are hard-coded, and the baseline re-reads files by construction. An earlier version of this document presented that number as a measured comparison; that was wrong.

## The experiment still to run

Once a real agent runtime is available:

1. Give both conditions the same documentation, compiler, isolated workspace and permissions. Only one condition gets the LSP tools.
2. Use several matched fixtures, covering diagnostic repair and navigation between similar names, and do not include the solution in the prompt.
3. Record compile failures, wrong references, tool calls, correction attempts, completion, elapsed time and tool overhead.
