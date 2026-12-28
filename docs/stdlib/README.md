# Bag-Lang First-Party Standard Library (`std::*`) — Public API Reference

- **Version:** `0.1.0-a7`
- **Import:** `use std::<module>;` (packaged `bagc` searches `lib/` automatically; in a checkout pass `--module-path lib`)
- **Stability:** Every module is **Preview** or **Experimental**. None is stable.
- **Capabilities:** Layer 0 and Layer 1 packages require **zero** `--allow` flags. Only `std::fs` (`--allow files`) and `std::time` (`--allow clock`) wrap existing `lib/sys/*` host services.

## Ownership, Error & Syntax Notes
- **Caller-backed storage:** Builders and collections separate value-struct state (`BufState`, `VecState`, `RingState`, `MapI64State`, `WriterState`) from caller-owned `[N]T` or `own []T` storage passed as `[]mut T`.
- **Owned returners:** `bytes::alloc_copy`, `collections::vec_i64_grow`, `io::read_all_stdin`, and `fs::read_file_alloc` return `own []T ! Err`; callers own and `drop` the returned slice.
- **Failure atomicity:** Buffer/format/writer ops check capacity before mutating; owned growth helpers leave the caller's original owner untouched on `Alloc.EXHAUSTED`.
- **Bag-Lang syntax reminder:** Use `let x: T = f() else e { ... }` (plain reassignment `x = f() else e` is rejected by the B8-CORE parser).

## `std::bytes` (`lib/std/bytes.bag` — Preview, Layer 0)
- **Capabilities:** none (pure) | **Depends:** none

```bag
pub error BytesErr
pub struct Span
pub struct BufState
pub fn valid_range(total: i64, start: i64, end: i64) -> bool
pub fn checked_add_index(a: i64, b: i64) -> i64 ! BytesErr
pub fn next_capacity(cur: i64, min_needed: i64, max_cap: i64) -> i64 ! BytesErr
pub fn equal(a: []u8, b: []u8) -> bool
pub fn compare(a: []u8, b: []u8) -> i64
pub fn starts_with(s: []u8, prefix: []u8) -> bool
pub fn ends_with(s: []u8, suffix: []u8) -> bool
pub fn index_of_byte(s: []u8, needle: u8) -> i64
pub fn index_of_byte_from(s: []u8, needle: u8, start: i64) -> i64
pub fn last_index_of_byte(s: []u8, needle: u8) -> i64
pub fn index_of(haystack: []u8, needle: []u8) -> i64
pub fn count_byte(s: []u8, needle: u8) -> i64
pub fn copy_exact(dst: []mut u8, src: []u8) -> i64 ! BytesErr
pub fn move_range(buf: []mut u8, dst: i64, src: i64, n: i64) -> i64 ! BytesErr
pub fn fill(dst: []mut u8, val: u8) -> i64
pub fn reverse(buf: []mut u8) -> i64
pub fn buf_init(cap: i64) -> BufState ! BytesErr
pub fn buf_remaining(st: BufState) -> i64
pub fn buf_clear(st: BufState) -> BufState
pub fn buf_push_byte(st: BufState, buf: []mut u8, b: u8) -> BufState ! BytesErr
pub fn buf_append(st: BufState, buf: []mut u8, src: []u8) -> BufState ! BytesErr
pub fn buf_append_repeat(st: BufState, buf: []mut u8, b: u8, count: i64) -> BufState ! BytesErr
pub fn alloc_copy(src: []u8, new_cap: i64) -> own []u8 ! Alloc
```

## `std::algo` (`lib/std/algo.bag` — Preview, Layer 0)
- **Capabilities:** none (pure) | **Depends:** none

```bag
pub fn is_sorted_i64(a: []i64) -> bool
pub fn is_sorted_u8(a: []u8) -> bool
pub fn sort_i64(a: []mut i64) -> i64
pub fn sort_u8(a: []mut u8) -> i64
pub fn lower_bound_i64(a: []i64, target: i64) -> i64
pub fn upper_bound_i64(a: []i64, target: i64) -> i64
pub fn binary_search_i64(a: []i64, target: i64) -> i64
pub fn reverse_i64(a: []mut i64) -> i64
pub fn dedup_sorted_i64(a: []mut i64) -> i64
```

## `std::num` (`lib/std/num.bag` — Preview, Layer 0)
- **Capabilities:** none (pure) | **Depends:** none

```bag
pub error NumErr
pub struct ParseI64Res
pub fn min_i64(a: i64, b: i64) -> i64
pub fn max_i64(a: i64, b: i64) -> i64
pub fn clamp_i64(v: i64, lo: i64, hi: i64) -> i64 ! NumErr
pub fn abs_i64(v: i64) -> i64 ! NumErr
pub fn checked_add_i64(a: i64, b: i64) -> i64 ! NumErr
pub fn checked_sub_i64(a: i64, b: i64) -> i64 ! NumErr
pub fn checked_mul_i64(a: i64, b: i64) -> i64 ! NumErr
pub fn checked_div_i64(a: i64, b: i64) -> i64 ! NumErr
pub fn is_pow2_i64(v: i64) -> bool
pub fn align_up_i64(v: i64, align: i64) -> i64 ! NumErr
pub fn next_pow2_i64(v: i64) -> i64 ! NumErr
pub fn parse_i64_prefix(s: []u8) -> ParseI64Res ! NumErr
pub fn parse_i64_dec(s: []u8) -> i64 ! NumErr
pub fn parse_u64_radix(s: []u8, radix: i64) -> u64 ! NumErr
pub fn parse_u64_dec(s: []u8) -> u64 ! NumErr
pub fn parse_u64_hex(s: []u8) -> u64 ! NumErr
pub fn parse_u64_bin(s: []u8) -> u64 ! NumErr
pub fn fmt_i64_len(v: i64) -> i64
pub fn fmt_i64_dec(v: i64, out: []mut u8) -> i64 ! NumErr
pub fn fmt_u64_len(v: u64, radix: i64) -> i64 ! NumErr
pub fn fmt_u64_radix(v: u64, radix: i64, upper: bool, min_width: i64, out: []mut u8) -> i64 ! NumErr
pub fn fmt_u64_dec(v: u64, out: []mut u8) -> i64 ! NumErr
pub fn fmt_u64_hex(v: u64, upper: bool, min_width: i64, out: []mut u8) -> i64 ! NumErr
pub fn fmt_u64_bin(v: u64, min_width: i64, out: []mut u8) -> i64 ! NumErr
```

## `std::binary` (`lib/std/binary.bag` — Preview, Layer 0)
- **Capabilities:** none (pure) | **Depends:** none
- **Signed codec scope:** Signed two's-complement reads are provided for little-endian only (`read_i16_le`, `read_i32_le`, `read_i64_le`, each returning `i64 ! BinaryErr`). Big-endian signed reads and signed write helpers are not provided; all write functions accept unsigned integers (`u16`, `u32`, `u64`) and are failure-atomic on `BinaryErr.OUT_OF_BOUNDS`.

```bag
pub error BinaryErr
pub fn read_u16_le(b: []u8, off: i64) -> u16 ! BinaryErr
pub fn read_i16_le(b: []u8, off: i64) -> i64 ! BinaryErr
pub fn read_u32_le(b: []u8, off: i64) -> u32 ! BinaryErr
pub fn read_i32_le(b: []u8, off: i64) -> i64 ! BinaryErr
pub fn read_u64_le(b: []u8, off: i64) -> u64 ! BinaryErr
pub fn read_i64_le(b: []u8, off: i64) -> i64 ! BinaryErr
pub fn write_u16_le(out: []mut u8, off: i64, v: u16) -> i64 ! BinaryErr
pub fn write_u32_le(out: []mut u8, off: i64, v: u32) -> i64 ! BinaryErr
pub fn write_u64_le(out: []mut u8, off: i64, v: u64) -> i64 ! BinaryErr
pub fn read_u16_be(b: []u8, off: i64) -> u16 ! BinaryErr
pub fn read_u32_be(b: []u8, off: i64) -> u32 ! BinaryErr
pub fn read_u64_be(b: []u8, off: i64) -> u64 ! BinaryErr
pub fn write_u16_be(out: []mut u8, off: i64, v: u16) -> i64 ! BinaryErr
pub fn write_u32_be(out: []mut u8, off: i64, v: u32) -> i64 ! BinaryErr
pub fn write_u64_be(out: []mut u8, off: i64, v: u64) -> i64 ! BinaryErr
```

## `std::text` (`lib/std/text.bag` — Preview, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::bytes, std::num
- **ASCII whitespace set:** `is_space`, `trim_start_ascii`, `trim_end_ascii`, and `trim_ascii` recognize `{SP (0x20), HT (0x09), LF (0x0A), CR (0x0D)}` only (matching `SPEC-02-001`); VT (`0x0B`) and FF (`0x0C`) are excluded.

```bag
pub error TextErr
pub fn is_ascii(c: u8) -> bool
pub fn is_digit(c: u8) -> bool
pub fn is_hex_digit(c: u8) -> bool
pub fn hex_val(c: u8) -> i64
pub fn is_upper(c: u8) -> bool
pub fn is_lower(c: u8) -> bool
pub fn is_alpha(c: u8) -> bool
pub fn is_alnum(c: u8) -> bool
pub fn is_space(c: u8) -> bool
pub fn to_lower_ascii(c: u8) -> u8
pub fn to_upper_ascii(c: u8) -> u8
pub fn equal_ignore_ascii_case(a: []u8, b: []u8) -> bool
pub fn trim_start_ascii(s: []u8) -> bytes::Span
pub fn trim_end_ascii(s: []u8) -> bytes::Span
pub fn trim_ascii(s: []u8) -> bytes::Span
pub fn split_byte(s: []u8, delim: u8, out: []mut bytes::Span) -> i64 ! TextErr
pub fn buf_append_i64(st: bytes::BufState, buf: []mut u8, v: i64) -> bytes::BufState ! TextErr
pub fn buf_append_u64_hex(st: bytes::BufState, buf: []mut u8, v: u64, upper: bool, min_width: i64) -> bytes::BufState ! TextErr
pub fn buf_append_line(st: bytes::BufState, buf: []mut u8, line: []u8) -> bytes::BufState ! TextErr
pub fn json_escaped_len(s: []u8) -> i64
pub fn buf_append_json_escaped(st: bytes::BufState, buf: []mut u8, s: []u8) -> bytes::BufState ! TextErr
```

## `std::utf8` (`lib/std/utf8.bag` — Preview, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::bytes

```bag
pub error Utf8Err
pub struct DecodeRes
pub fn decode_at(b: []u8, pos: i64) -> DecodeRes ! Utf8Err
pub fn validate(b: []u8) -> bool
pub fn is_valid_scalar(cp: u32) -> bool
pub fn encoded_len(cp: u32) -> i64 ! Utf8Err
pub fn encode_scalar(cp: u32, out: []mut u8, pos: i64) -> i64 ! Utf8Err
pub fn is_char_boundary(b: []u8, pos: i64) -> bool
pub fn utf16_len(b: []u8) -> i64 ! Utf8Err
pub fn byte_to_utf16_col(line_bytes: []u8, byte_col: i64) -> i64 ! Utf8Err
pub fn utf16_col_to_byte(line_bytes: []u8, utf16_col: i64) -> i64 ! Utf8Err
pub fn count_lines(src: []u8) -> i64
pub fn build_line_starts(src: []u8, out: []mut i64) -> i64 ! Utf8Err
pub fn offset_to_line(starts: []i64, n_lines: i64, offset: i64) -> i64 ! Utf8Err
pub fn line_span(src: []u8, starts: []i64, n_lines: i64, line: i64, strip_crlf: bool) -> bytes::Span ! Utf8Err
```

## `std::hash` (`lib/std/hash.bag` — Preview, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::bytes

```bag
pub error HashErr
pub fn fnv1a_64_init() -> u64
pub fn fnv1a_64_update(state: u64, data: []u8) -> u64
pub fn fnv1a_64(data: []u8) -> u64
pub fn mix_u64(x: u64) -> u64
pub fn adler32_init() -> u32
pub fn adler32_update(state: u32, data: []u8) -> u32
pub fn adler32(data: []u8) -> u32
pub fn sha256_bytes(data: []u8, out32: []mut u8) -> i64 ! HashErr
pub fn sha256_hex(data: []u8, out64: []mut u8) -> i64 ! HashErr
pub fn bytes_equal(a: []u8, b: []u8) -> bool
```

## `std::path` (`lib/std/path.bag` — Preview, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::bytes, std::text

```bag
pub error PathErr
pub fn is_sep(c: u8) -> bool
pub fn has_win_drive(p: []u8) -> bool
pub fn is_unc(p: []u8) -> bool
pub fn is_abs(p: []u8) -> bool
pub fn basename_span(p: []u8) -> bytes::Span
pub fn parent_span(p: []u8) -> bytes::Span
pub fn extension_span(p: []u8) -> bytes::Span
pub fn normalize(p: []u8, out: []mut u8) -> i64 ! PathErr
pub fn join(base: []u8, rel: []u8, out: []mut u8) -> i64 ! PathErr
pub fn equal_lexical(a: []u8, b: []u8, case_insensitive: bool) -> bool ! PathErr
pub fn percent_encode(src: []u8, out: []mut u8) -> i64 ! PathErr
pub fn percent_decode(src: []u8, out: []mut u8) -> i64 ! PathErr
pub fn file_uri_to_path(uri: []u8, out: []mut u8) -> i64 ! PathErr
pub fn path_to_file_uri(p: []u8, out: []mut u8) -> i64 ! PathErr
```

## `std::collections` (`lib/std/collections.bag` — Preview, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::hash

```bag
pub error ColErr
pub struct VecState
pub fn vec_init(cap: i64) -> VecState ! ColErr
pub fn vec_i64_push(st: VecState, data: []mut i64, v: i64) -> VecState ! ColErr
pub fn vec_i64_pop(st: VecState) -> VecState ! ColErr
pub fn vec_i64_get(st: VecState, data: []i64, idx: i64) -> i64 ! ColErr
pub fn vec_i64_set(st: VecState, data: []mut i64, idx: i64, v: i64) -> i64 ! ColErr
pub fn vec_i64_clear(st: VecState) -> VecState
pub fn vec_i64_grow(old: []i64, used: i64, new_cap: i64) -> own []i64 ! Alloc
pub struct RingState
pub fn ring_init(cap: i64) -> RingState ! ColErr
pub fn ring_i64_push(st: RingState, data: []mut i64, v: i64) -> RingState ! ColErr
pub fn ring_i64_peek(st: RingState, data: []i64) -> i64 ! ColErr
pub fn ring_i64_pop(st: RingState) -> RingState ! ColErr
pub fn bitset_words_for(n_bits: i64) -> i64 ! ColErr
pub fn bitset_set(words: []mut u64, bit: i64) -> i64 ! ColErr
pub fn bitset_clear(words: []mut u64, bit: i64) -> i64 ! ColErr
pub fn bitset_test(words: []u64, bit: i64) -> bool ! ColErr
pub fn bitset_popcount(words: []u64) -> i64
pub enum SlotState
pub struct MapI64Entry
pub struct MapI64State
pub fn map_i64_empty_entry() -> MapI64Entry
pub fn map_i64_init(entries: []mut MapI64Entry) -> MapI64State ! ColErr
pub fn map_i64_get(st: MapI64State, entries: []MapI64Entry, key: i64) -> i64 ! ColErr
pub fn map_i64_contains(st: MapI64State, entries: []MapI64Entry, key: i64) -> bool
pub fn map_i64_put(st: MapI64State, entries: []mut MapI64Entry, key: i64, val: i64) -> MapI64State ! ColErr
pub fn map_i64_remove(st: MapI64State, entries: []mut MapI64Entry, key: i64) -> MapI64State ! ColErr
pub fn map_i64_rehash(st: MapI64State, src: []MapI64Entry, dst: []mut MapI64Entry) -> MapI64State ! ColErr
```

## `std::json` (`lib/std/json.bag` — Experimental, Layer 1)
- **Capabilities:** none (pure) | **Depends:** std::bytes, std::num, std::utf8
- **Parser & writer limits:** `parse` enforces caller-provided `len(toks)` (`JsonErr.TOKEN_LIMIT`) and `max_depth` (`JsonErr.DEPTH_LIMIT`). `object_find` unescapes keys into a fixed 256-byte buffer (keys > 256 unescaped bytes fail with `JsonErr.CAPACITY`). The bounded writer (`WriterState`) is failure-atomic on `JsonErr.CAPACITY`, checks `depth <= 0` on container close (`JsonErr.SYNTAX`), and tracks nesting depth and comma state only — matching `{`/`}` vs `[`/`]` and key placement are caller responsibilities.

```bag
pub error JsonErr
pub enum TokKind
pub struct Token
pub struct WriterState
pub fn parse(src: []u8, toks: []mut Token, max_depth: i64) -> i64 ! JsonErr
pub fn empty_token() -> Token
pub fn unescape_string(src: []u8, tok: Token, out: []mut u8) -> i64 ! JsonErr
pub fn object_find(src: []u8, toks: []Token, n_toks: i64, obj_idx: i64, key: []u8) -> i64 ! JsonErr
pub fn writer_init(cap: i64) -> WriterState ! JsonErr
pub fn write_obj_start(st: WriterState, buf: []mut u8) -> WriterState ! JsonErr
pub fn write_obj_end(st: WriterState, buf: []mut u8) -> WriterState ! JsonErr
pub fn write_arr_start(st: WriterState, buf: []mut u8) -> WriterState ! JsonErr
pub fn write_arr_end(st: WriterState, buf: []mut u8) -> WriterState ! JsonErr
pub fn write_key(st: WriterState, buf: []mut u8, key: []u8) -> WriterState ! JsonErr
pub fn write_string(st: WriterState, buf: []mut u8, s: []u8) -> WriterState ! JsonErr
pub fn write_i64(st: WriterState, buf: []mut u8, v: i64) -> WriterState ! JsonErr
pub fn write_bool(st: WriterState, buf: []mut u8, v: bool) -> WriterState ! JsonErr
pub fn write_null(st: WriterState, buf: []mut u8) -> WriterState ! JsonErr
```

## `std::io` (`lib/std/io.bag` — Experimental, Layer 2)
- **Capabilities:** stdio | **Depends:** std::bytes, std::num

```bag
pub error IoErr
pub fn write_i64_stdout(v: i64) -> i64
pub fn write_i64_stderr(v: i64) -> i64
pub fn write_line_stdout(s: []u8) -> i64
pub fn read_exact_stdin(buf: []mut u8) -> i64 ! IoErr
pub fn read_line_stdin(buf: []mut u8) -> i64 ! IoErr
pub fn read_all_stdin(max_bytes: i64) -> own []u8 ! IoErr
```

## `std::fs` (`lib/std/fs.bag` — Experimental, Layer 2)
- **Capabilities:** files | **Depends:** lib/sys/files
- **Resource & atomicity contract:** Whole-file convenience wrappers over `lib/sys/files` (no persistent user-managed file descriptors). `read_file_into` checks `file_size <= len(buf)` before writing (in-memory failure-atomic on `FsErr.CAPACITY`). `write_file_all` does not provide atomic filesystem rename.

```bag
pub error FsErr
pub fn fail_sys(e: Sys) -> i64 ! FsErr
pub fn write_sys_error_stderr(e: Sys) -> i64
pub fn read_file_into(path: []u8, buf: []mut u8) -> i64 ! FsErr
pub fn read_file_alloc(path: []u8, max_bytes: i64) -> own []u8 ! FsErr
pub fn write_file_all(path: []u8, data: []u8, mode: WriteMode) -> i64 ! FsErr
```

## `std::time` (`lib/std/time.bag` — Experimental, Layer 2)
- **Capabilities:** clock | **Depends:** std::num, lib/sys/clock

```bag
pub error TimeErr
pub fn us_to_ns(us: i64) -> i64 ! TimeErr
pub fn ms_to_ns(ms: i64) -> i64 ! TimeErr
pub fn sec_to_ns(sec: i64) -> i64 ! TimeErr
pub fn ns_to_ms(ns: i64) -> i64
pub fn elapsed_ns(start_ns: i64, end_ns: i64) -> i64 ! TimeErr
pub fn deadline_ns(now: i64, dur_ns: i64) -> i64 ! TimeErr
pub fn now_ns() -> i64
pub fn sleep_for_ns(dur_ns: i64) -> i64 ! TimeErr
```
