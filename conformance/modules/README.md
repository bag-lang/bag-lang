# Module conformance

`cases/` holds one directory per case, each derived by hand from [docs/spec/MODULES.md](../../docs/spec/MODULES.md): the sources and `expect`, its oracle. `tools/modules/gen_cases.py` writes them from one table, so that expectation and source can be read side by side; the written files are what is committed and run.

The harness is `tools/modules/conformance.py`. Besides these cases it compares the three elaborators byte for byte, tests the limits, and fuzzes. `tools/modules/mutants.py` plants defects in each elaborator and requires the harness to catch them.

Status: PROPOSED, like ADR-0023. Passing here is evidence, not acceptance.
