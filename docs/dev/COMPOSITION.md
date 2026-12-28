# Source composition and libraries

## Modules

**EXPERIMENTAL.** Modules are proposed, not accepted as stable. The exact rules are in the source archive (`docs/specification/v0.1.0/12-modules.md`). A program can be split into files with names of their own:

```text
geom/vec.bag:   pub struct V { x: i64, y: i64 }
                pub fn add(a: V, b: V) -> V { return V { x: a.x + b.x, y: a.y + b.y }; }
                fn helper() -> i64 { return 0; }     // private to this file

main.bag:       use geom::vec;
                fn main() -> i64 {
                    let a: vec::V = vec::V { x: 1, y: 2 };
                    return vec::add(a, a).y;
                }
```

Build the entry file alone: `bagc build main.bag`.

- **A file's path is its module's name.** `use store;` finds `store.bag`; `use geom::vec;` finds `geom/vec.bag`, in the entry file's directory, then each `--module-path` directory, then `lib/`. The first found wins. Module names are lower case: `[a-z][a-z0-9_]*`, with no `__` or trailing `_`, and the first part is never `main`.
- **Each file has its own names.** `vec::V` is reached through the alias, which is the last part of the path, or the name after `as`: `use geom::vec as v;`. An alias works only in the file that declares it.
- **Items are private** unless marked `pub`. Fields and variants of a `pub` type are visible with it.
- **`::` is used only to refer to an item.** Everywhere you could write an item's name you can write `alias::name`: a call, a type, `alias::E.NAME`, `alias::S { x: 1 }`. Not `.`, and not `a::b::c`: declare an alias.
- **Cycles are allowed.** Two modules can use each other.
- **`main` lives in the entry file only.** `__` cannot appear in any name of a module program.
- **Host services are not modules.** `file_read` and the rest work unqualified in every module, under `--allow`. If a module declares an item of the same name, its own comes first in that file.

Each build reads every module. There are no object files, incremental builds, packages or registry. In the bounded profile, the 1 048 576-byte L009 limit applies to each file and to the elaborated program, which is a little larger than the sum of its files because qualified names become long ones. The general profile has no language-imposed source-length limit; the current module implementations still report M009 beyond 4 096 modules as an implementation resource limit. Diagnostics name the file and position you wrote. The names you see in the output of `bagc ir` in a checkout are elaborated ones, such as `geom__vec__add`.

Example 18 uses `util::text` from `lib/`.

## Concatenation

A program with no module syntax can also be several files, and programs written that way keep working. `bagc build a.bag b.bag` joins the files in the order given, adding a newline if one lacks it, and compiles the result as **one program**:

- Every top-level name shares one namespace. A clash is T002, whichever files the two names are in. Prefix names by hand if that helps: `lex_next`, `lex_peek`.
- There is no privacy: everything can call everything.
- Order does not matter to the language, and the program must have exactly one `main`.
- The limit of 1 048 576 bytes applies to the whole text.
- Each file is compiled every time.
- The joined text is the entry, so module syntax in **any** of the files makes the whole program a module program (MODULES §1). A `pub` at the start of an item is enough, and `lib/util/text.bag` has one: concatenated with your program it works, but any name of yours containing `__` is then M006. Use `use util::text;` instead.

`bagc` maps a diagnostic's line back to the right file. That is the wrapper's doing: the compiler sees one text. The compiler itself reads the text on standard input, and only the wrapper and `bagc-modules` know about files.

Example 16 is a two-file program.

```bag items
fn lex_is_digit(c: u8) -> bool {
    return c >= '0' && c <= '9';
}

fn lex_is_space(c: u8) -> bool {
    return c == ' ' || c == '\t' || c == '\n';
}
```

## What libraries exist

| Source | In a program when | Contents |
|---|---|---|
| `lib/std/*.bag` | you write `use std::<mod>;` (packaged `lib/` is searched automatically) | 13 first-party modules, 209 public declarations (9 Preview, 4 Experimental, 0 Stable): `bytes`, `algo`, `num`, `binary`, `text`, `utf8`, `hash`, `path`, `collections`, `json`, `io`, `fs`, `time`. See [STDLIB](STDLIB.md). |
| `lib/sys/*.bag` | `--allow` appends the service's file, after your source | the surface of [RESOURCES-ERRORS](RESOURCES-ERRORS.md) §5. Its names join your namespace: a program with its own `Key` and `--allow window` is T002, reported at the library's line |
| `lib/util/text.bag` | you write `use util::text;`, or name it: `bagc build main.bag PATH/lib/util/text.bag` | Preserved legacy helpers: `print_i64`, `bytes_equal`, `parse_i64`, `error ParseInt`. See examples 17 and 18 |

No package registry or third-party package manager exists in v0.1.0, and there are no generics or closures. Experimental native C ABI / FFI (`0x000100A2`) is available via `--emit object|header` and `--library` (see [BUILD](BUILD.md)); it carries no long-term binary compatibility guarantee.

## Working with these limits

- **Keep related state in struct values and arrays,** and pass slices down.
- **Owners are not storable,** so a function that uses several buffers takes several parameters. Long parameter lists are normal, up to 127.
- **Heap-allocated records:** `own []S` with `S` a struct works, and `alloc` charges `n × size(S)`.
- **No global state:** a value used everywhere is passed everywhere, or packed into a struct passed down and returned.
- **Text:** a `[]u8` and an offset. A string literal cannot be stored, so tables of names are `match` arms that call `write_stdout`.
