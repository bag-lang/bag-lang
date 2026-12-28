# MODULES: source-level modules (ADR-0023)

**Status:** PROPOSED. The owner chose the model on 2026-11-04 (ADR-0023); this text and its implementation await owner acceptance.

This chapter adds modules to B8-CORE. It is defined as an **elaboration**: a module program is turned into one ordinary B8-CORE program, the **flat text**, and every later rule (B1, B3, B3-02, B8) applies to that text unchanged. A module program therefore has no semantics of its own beyond naming and visibility. It is the reason a checker, evaluator, C back end and native back end cannot disagree about one.

## §1 Module mode

A source file is in **module mode** if its tokens contain any of these:

- `use` or `pub` at an **item start**: brace depth 0, and either the first token of the file or the token after a `;` or `}`.
- two adjacent `:` tokens (no bytes between them), anywhere: written `::` below. The lexer is unchanged; `::` is not a token.

A file not in module mode is compiled exactly as before: the flat text *is* the file, byte for byte. So no existing program changes meaning, and `use` and `pub` anywhere else remain P003. `module` stays reserved and unused.

Only the **entry file** decides. If it is in module mode, the whole program is a module program, and every file it reaches is treated as a module whether or not that file has a `use` of its own.

## §2 Grammar

```
file     = { use_decl } { [ "pub" ] item } EOF ;
use_decl = "use" path [ "as" IDENT ] ";" ;
path     = IDENT { "::" IDENT } ;
qualified = IDENT "::" IDENT ;       (* alias, then item *)
```

A `qualified` name may stand wherever an item name may be **referred to**: a called function, a type, the type in `E.NAME`, the struct in a struct literal. All other uses of `::` are **P001**, including: a declaration's name, a field or binding name, a variant, after `.`, followed by `:` or by another `::`. A `use` after the first item is **P001**, as is `pub` not followed by `fn`, `struct`, `enum` or `error`.

## §3 Module names and resolution

- §3.1 A module's **name** is its path: `geom::vec`. The entry file has no path and is called the **root**. Each segment matches `[a-z][a-z0-9_]*`, with no `__` and no trailing `_`, and the first segment is not `main`. Anything else is **M006**.
- §3.2 `use a::b;` finds the file `a/b.bag` under the **search list**: first the entry file's directory, then each `--module-path` directory in the order given. Installed tools append their own lib/ as a final configured root (SPEC-12-001). Raw elaboration adds nothing. The first readable file wins. None: **M001**. The identifier-only path cannot lexically traverse a search root. Resolution is not a filesystem sandbox: a symlink at a candidate path may refer elsewhere, and explicit search roots and their symlinks are trusted inputs. Segments are lower-case identifiers, so source spelling is portable, although a case-insensitive filesystem may also resolve a differently cased file. Portable projects use lower-case filenames that match their imports.
- §3.3 The default **alias** is the last segment; `as` gives another. An alias is visible only in the file that declares it, and only before `::`. It does not conflict with item or local names. Two aliases with one spelling in a file, or two `use` of one module, are **M002**. A non-root module that uses itself is **M008**.
- §3.4 **Cycles are allowed.** There are no global variables and no initialisers, so no order of initialisation exists to be ill-defined.
- §3.5 Modules are loaded depth first from the root, in the order the `use` declarations are written. A file reached twice is loaded once. The current implementations cap a project at 4 096 modules and report **M009** beyond that. This is a documented implementation resource limit, not a semantic ceiling in the abstract general profile; the current toolchain does not elaborate every abstractly finite module program.

## §4 Names and visibility

- §4.1 Each file has its own item namespace. An unqualified name refers to an item of that file, or to a built-in (`Alloc`, the §4.7 functions) or an allowed host service's surface (§6). An unqualified name found in neither is **T001**, even if another module declares it.
- §4.2 Items are private. `alias::name` needs `name` to exist in that module (**M004**) and to be `pub` (**M005**), and `alias` to be declared in this file (**M003**).
- §4.3 `pub` is accepted in the root, and has no effect there.
- §4.4 Only the root may declare `main` (**M007**). A root without `main` is **T009**, as ever.
- §4.5 No identifier in a module program may contain `__` (**M006**): §5 reserves it.
- §4.6 No module, the root included, may declare `Alloc`, `read_stdin`, `write_stdout` or `write_stderr` (**T002**, as in B8 §5.1).
- §4.7 Fields, variants and locals are as before. B1 §5.3 and B8 §5.1 apply per module: a local may not be named like an item of its own file (**T002**), and may share a name with another module's item.

## §5 Elaboration

- §5.1 The **mangled name** of item `x` is `x` itself for the root's `main`, `main__x` for any other root item, and the module's segments joined by `__` followed by `__x` otherwise: `geom::vec::add` is `geom__vec__add`. §3.1 and §4.5 make this injective.
- §5.2 The flat text is, for each module in **depth-first post-order** of §3.5 with the root last, the line `// module NAME` (`main` for the root) followed by the file's text, with an LF added if the last line has none. In that text:
  - every `use_decl` and `pub` is removed; the bytes around them, line ends and comments included, are kept;
  - `alias::name` is replaced by the mangled name of the item it denotes;
  - each identifier naming an item of that file is replaced by its mangled name, except where it is not a reference (§5.3).
- §5.3 An identifier naming an item of its own file is left alone when it is: directly after `.` (a field or variant); inside the braces of an `enum` or `error` declaration (a variant); directly before `:` inside the braces of a `struct` declaration (a field); or directly before `:` in a function body unless directly after `let` or `mut` (a struct literal's field). This classification is token-based, and needs no scopes, because a function is never a value and a local may not share a name with an item of its file (§4.7). A local that breaks §4.7 is renamed with the item, and the flat program reports T002 at it.
- §5.4 Diagnostics from the flat text are mapped back, §7. The bounded profile's whole-program source limit (B1 §1.4, L009) applies both to each file and to the flat text. In the general profile, source length has no semantic limit; each implementation is still subject to physical host resources. The 4 096-module cap above is a separate documented implementation resource limit.

## §6 Profiles, host services, ABI and provenance

- **Profiles.** `--profile bounded|general` applies to the flat program. Modules add no runtime behaviour, and the flat text is identical under both.
- **Host services** (B8 §4.9) stay a prelude. `--allow` appends `lib/sys` after the flat text, and their names stay unmangled and global: every module may call them unqualified. An own item of the same name takes precedence in its file.
- **Libraries** are modules found through `--module-path`. `lib/` is the search root for `use util::text;`.
- **C ABI.** This chapter defines none. The experimental C ABI is in [B5-C-ABI.md](B5-C-ABI.md). Mangled names are not an ABI: they reach C only through the back end's own numbered symbols, and no external name is promised.
- **Provenance.** A build manifest lists every module of a module program with its name, path and SHA-256. `source_sha256` is the flat text's.
- **Separate compilation** does not exist: a build reads and elaborates every file. Nothing here precludes it later; a cycle would then be one unit.

## §7 Diagnostics

- §7.1 New codes:

| Code | Meaning |
|---|---|
| M001 | a `use` names a module not found in the search list |
| M002 | a duplicate alias, or the same module used twice in one file |
| M003 | `x::y` where `x` is not an alias of this file |
| M004 | `a::y` where the module has no item `y` |
| M005 | `a::y` where `y` is not `pub` |
| M006 | an invalid module name, or an identifier containing `__` |
| M007 | `main` declared in a non-root module |
| M008 | a module uses itself |
| M009 | current implementation resource cap of more than 4 096 modules |

- §7.2 The order is fixed, so all implementations report the same first diagnostic: (1) load, depth first per §3.5; for each file in turn: its lexical errors (**L***), then its `use` declarations and items in token order; (2) rewrite, per module in flat order, in token order; (3) the flat text through the existing phases.
- §7.3 A diagnostic's machine line is `CODE line:col` when it lies in the root, and `CODE line:col NAME` when it lies in module `NAME`. Positions are those of the original file. A position in the appended host-service library or on a `// module` line is reported in the flat text's terms; the latter cannot occur.

## §8 Changed behaviour

| Input | Before | Now |
|---|---|---|
| `use` or `pub` at an item start | P003 | §2, or P001 |
| adjacent `::` in any file | P001 at the second `:`, or elsewhere | §2: M003, or P001 at the first `:`, or valid |
| `use`, `pub`, `module` anywhere else | P003 | P003 |

No program that was accepted before changes in any way.
