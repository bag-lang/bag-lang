#!/usr/bin/env python3
"""bageval: independent reference evaluator for Baglang B8 (B8-CORE).

This Python standard-library-only oracle is written from the normative spec.
It keeps parsing, static checking and execution explicit so the conformance
fixtures can exercise each phase independently.

Usage:
  bageval.py FILE           evaluate: prints "return V", "trap K" or "reject CODE line:col"
  bageval.py --profile general [--allocation-budget N] [--call-budget N] [--size-bits N] FILE
                             evaluate the general profile (ADR-0026, proposed): no
                             source, nesting, extent or call limit, and `size` values
                             are exact natural numbers. The other options inject test
                             resources; past one, the outcome is the resource failure
  bageval.py --lex FILE     token dump
  bageval.py --parse FILE   canonical AST dump
  bageval.py --check FILE   "ok", or "CODE line:col"
  bageval.py --flat FILE    the flat text of a module program (docs/spec/MODULES.md)
  bageval.py --flat-map FILE  its position map
  --module-path DIR (repeatable) one more directory to search for modules
  --engine auto|prepared|tree  how checked programs run: `tree` walks the syntax tree, which is the
                             definition; `prepared` writes each function out once first; `auto` (the
                             default) is `prepared`, or `tree` for a program nested too deeply for it

Exit status: non-I/O programs retain the B3-02 process contract. I/O programs
use B8-CORE §9.2 (data-only stdout and outcome on stderr).
"""

import sys
import threading
import copy
import os
from array import array
from decimal import Decimal

_EVAL_DIR = os.path.dirname(os.path.abspath(__file__))
if _EVAL_DIR not in sys.path:
    sys.path.insert(0, _EVAL_DIR)
import ffi_tape as _ffi_tape  # noqa: E402
from ffi_tape import (  # noqa: E402
    ForeignTape,
    TapeError,
    compare_value as _ffi_compare_value,
    contains_invalid_raw_bool as _ffi_contains_invalid_raw_bool,
    decode_bytes_spec as _ffi_decode_bytes_spec,
    parse_value as _ffi_parse_value,
    unwrap_raw_bools as _ffi_unwrap_raw_bools,
)

# B8-CORE §4.9 (B-03, ADR-0028): host-service primitives, by service. Parameters:
# ("slice", "u8", mutable) or "i64"; every primitive returns i64: a value >= 0,
# or minus a Sys category (1 NOT_FOUND .. 9 IO). Implemented independently below
# (HostServices), not from the C or native runtimes.
BYTES, MUT_BYTES = ("slice", "u8", False), ("slice", "u8", True)
HOST_PRIMITIVES = {
    "sys_file_size": ("files", [BYTES]),
    "sys_file_read": ("files", [BYTES, "i64", MUT_BYTES]),
    "sys_file_write": ("files", [BYTES, BYTES, "i64"]),
    "sys_clock_ns": ("clock", []),
    "sys_sleep_until_ns": ("clock", ["i64"]),
    "sys_console_raw": ("console", ["i64"]),
    "sys_console_poll": ("console", [MUT_BYTES]),
    "sys_window_open": ("window", ["i64", "i64", BYTES]),  # B-04
    "sys_window_present": ("window", [("slice", "u32", False)]),
    "sys_window_poll": ("window", [MUT_BYTES]),
    "sys_window_close": ("window", []),
}
# B-04 (ADR-0028 §6.3 option D): with --window-headless DIR the evaluator is a window host
# with no display: each presented frame goes to DIR/frame-NNNNN.bin (u32 little-endian),
# and each poll returns the events of the next line of --window-events FILE
# ("kind key" pairs separated by ";"; an empty line or the end of the file: none).
# Without it the evaluator has no display: window_open is UNSUPPORTED.
WINDOW_HOST = {"frames": None, "events": []}
HOST_SURFACE = {"file_size": "files", "file_read": "files", "file_write": "files",
                "clock_ns": "clock", "sleep_until_ns": "clock",
                "console_raw": "console", "console_poll": "console",
                "window_open": "window", "window_present": "window", "window_poll": "window",
                "window_close": "window"}

I64_MIN, I64_MAX = -(2**63), 2**63 - 1
MAX_DEPTH = 1000
MAX_SOURCE = 1048576
MAX_STRING = 65536
MAX_EXPR_DEPTH = 256
MAX_BLOCK_LEVEL = 128
MAX_PARAMS = 127
MAX_ARRAY = 65536
HEAP_CAPACITY = 16777216
MAX_STRUCT_FIELDS = 1023
MAX_STRUCT_SIZE = 65536
MAX_LOCAL_ARRAY_BYTES = 524288
MAX_MATCH_PATTERNS = 65536
# ADR-0026 D3 (proposed): the general profile's extent type. The evaluator holds it as an
# exact natural number; SIZE_BITS, when injected, reproduces a backend's representation.
GENERAL = False
SIZE_BITS = None


def apply_general_profile():
    """The general profile's static limits: none. A number no source can reach stands for them."""
    global GENERAL, MAX_SOURCE, MAX_EXPR_DEPTH, MAX_BLOCK_LEVEL, MAX_PARAMS, MAX_ARRAY
    global MAX_STRUCT_FIELDS, MAX_STRUCT_SIZE, MAX_LOCAL_ARRAY_BYTES, MAX_MATCH_PATTERNS, MAX_STRING
    GENERAL = True
    unlimited = 10 ** 4000
    MAX_SOURCE = MAX_EXPR_DEPTH = MAX_BLOCK_LEVEL = MAX_PARAMS = MAX_ARRAY = unlimited
    MAX_STRUCT_FIELDS = MAX_STRUCT_SIZE = MAX_LOCAL_ARRAY_BYTES = MAX_MATCH_PATTERNS = MAX_STRING = unlimited
    SCALARS.add("size")
    INTEGERS.add("size")
    sys.set_int_max_str_digits(0)
    sys.setrecursionlimit(1 << 30)


SCALARS = {"i64", "u8", "u16", "u32", "u64", "bool"}
INTEGERS = {"i64", "u8", "u16", "u32", "u64"}
UNSIGNED_BITS = {"u8": 8, "u16": 16, "u32": 32, "u64": 64}
FIXED_RANGES = {"i64": (I64_MIN, I64_MAX), **{_ty: (0, (1 << _bits) - 1) for _ty, _bits in UNSIGNED_BITS.items()}}
B3_KEYWORDS = {"fn", "let", "mut", "if", "else", "return", "true", "false",
               "i64", "bool", "u8", "u16", "u32", "u64", "error", "fail",
               "try", "in", "len", "for", "as", "own", "alloc", "drop",
               "while", "loop", "break", "continue", "struct", "enum", "match"}
FORMER_RESERVED = {"while", "loop", "break", "continue", "struct", "enum", "match"}
RESERVED = {"type", "effects", "unsafe", "module", "use", "pub", "const", "static", "extern"}
TWO_CHAR = {b"->", b"=>", b"==", b"!=", b"<=", b">=", b"&&", b"||", b"..", b"<<", b">>"}
ONE_CHAR = set(b"(){}[],.;:=+-*/%<>!&|^~")


class Reject(Exception):
    def __init__(self, code, line=1, col=1, msg=""):
        super().__init__(msg)
        self.code, self.line, self.col = code, line, col


class Trap(Exception):
    def __init__(self, kind):
        super().__init__(kind)
        self.kind = kind


class Tok:
    __slots__ = ("kind", "text", "line", "col", "value")

    def __init__(self, kind, text, line, col, value=None):
        self.kind, self.text, self.line, self.col, self.value = kind, text, line, col, value


def reject_at(tok, code, msg=""):
    raise Reject(code, tok.line, tok.col, msg)


def parse_small_integer(text, limit):
    """Return the exact value when <= limit, otherwise limit+1.

    This avoids feeding arbitrarily long source tokens to Python's decimal
    integer conversion. Static rules only need to distinguish in-range values.
    """
    if text.startswith("0x"):
        digits = text[2:].lstrip("0")
        max_digits = format(limit, "x")
        if len(digits) > len(max_digits):
            return limit + 1
        value = int(digits, 16) if digits else 0
    else:
        max_digits = str(limit)
        if len(text) > len(max_digits):
            return limit + 1
        value = int(text, 10)
    return value if value <= limit else limit + 1


def literal_value(text):
    """Convert a statically accepted (at most 64-bit) integer literal."""
    return int(text[2:], 16) if text.startswith("0x") else int(text, 10)


def decimal_spelling(text):
    """Print an integer token as decimal without Python's decimal digit cap."""
    if not text.startswith("0x"):
        return text
    return format(Decimal(int(text[2:], 16)), "f")


def node(kind, tok, depth=1, **fields):
    result = {"k": kind, "tok": tok, "depth": depth}
    result.update(fields)
    return result


# ---------------------------------------------------------------- lexing (§1–§2)

def lex(data):
    if len(data) > MAX_SOURCE:
        raise Reject("L009", 1, 1, "source too large")
    toks, i, line, col, n = [], 0, 1, 1, len(data)

    def step(k):
        nonlocal i, line, col
        for _ in range(k):
            if data[i] == 0x0A:
                line, col = line + 1, 1
            else:
                col += 1
            i += 1

    def bad_literal(code, pos, opening=False):
        raise Reject(code, line, col if opening else col + pos - i)

    def escape(pos, opening_line, opening_col):
        slash = pos
        if pos + 1 >= n or data[pos + 1] in (0x0A, 0x0D):
            raise Reject("L005", opening_line, opening_col, "unterminated literal")
        kind = data[pos + 1]
        simple = {ord("n"): 10, ord("r"): 13, ord("t"): 9,
                  ord("0"): 0, ord("\\"): 92, ord('"'): 34, ord("'"): 39}
        if kind in simple:
            return simple[kind], pos + 2
        if kind == ord("x"):
            if any(k >= n or data[k] in (0x0A, 0x0D)
                   for k in (pos + 2, pos + 3)):
                raise Reject("L005", opening_line, opening_col, "unterminated literal")
            digits = data[pos + 2:pos + 4]
            if any(ch not in b"0123456789abcdefABCDEF" for ch in digits):
                bad_literal("L006", slash)
            return int(digits, 16), pos + 4
        bad_literal("L006", slash)

    while i < n:
        c = data[i]
        if c == 0:
            raise Reject("L001", line, col, "NUL")
        if c == 0x0D:
            if i + 1 >= n or data[i + 1] != 0x0A:
                raise Reject("L002", line, col, "bare CR")
            step(2)
            continue
        if c in (0x20, 0x09, 0x0A):
            step(1)
            continue
        if data[i:i + 2] == b"//":
            step(2)
            while i < n and data[i] != 0x0A:
                if data[i] == 0:
                    raise Reject("L001", line, col, "NUL in comment")
                if data[i] == 0x0D and (i + 1 >= n or data[i + 1] != 0x0A):
                    raise Reject("L002", line, col, "bare CR in comment")
                if data[i] == 0x0D:
                    break
                step(1)
            continue
        if c in (ord('"'), ord("'")):
            quote = c
            opening_line, opening_col = line, col
            j, values = i + 1, bytearray()
            if quote == ord("'") and j < n and data[j] == quote:
                raise Reject("L007", opening_line, opening_col, "empty character literal")
            while True:
                if j >= n:
                    raise Reject("L005", opening_line, opening_col, "unterminated literal")
                ch = data[j]
                if ch in (0x0A, 0x0D):
                    raise Reject("L005", opening_line, opening_col, "unterminated literal")
                if ch == quote:
                    j += 1
                    break
                if ch == ord("\\"):
                    value, j = escape(j, opening_line, opening_col)
                else:
                    if not 0x20 <= ch <= 0x7E:
                        raise Reject("L001", line, col + j - i, "invalid byte in literal")
                    value, j = ch, j + 1
                values.append(value)
                if quote == ord("'") and len(values) > 1:
                    raise Reject("L007", opening_line, opening_col, "character literal has multiple elements")
                if quote == ord('"') and len(values) > MAX_STRING:
                    raise Reject("L008", opening_line, opening_col, "string literal too long")
                if quote == ord("'") and j < n and data[j] not in (quote, 0x0A, 0x0D):
                    # An invalid escape at the closing position is still L006.
                    if data[j] == ord("\\"):
                        escape(j, opening_line, opening_col)
                    elif not 0x20 <= data[j] <= 0x7E:
                        raise Reject("L001", line, col + j - i,
                                     "invalid byte in literal")
                    raise Reject("L007", opening_line, opening_col, "character literal has multiple elements")
            if quote == ord("'") and len(values) != 1:
                raise Reject("L007", opening_line, opening_col, "empty character literal")
            spelling = data[i:j].decode("ascii")
            toks.append(Tok("STR" if quote == ord('"') else "CHAR", spelling,
                            opening_line, opening_col, bytes(values)))
            step(j - i)
            continue
        if not 0x20 <= c <= 0x7E:
            raise Reject("L001", line, col, "non-ASCII byte")
        if (65 <= c <= 90) or (97 <= c <= 122) or c == 95:
            j = i + 1
            while j < n and ((65 <= data[j] <= 90) or (97 <= data[j] <= 122)
                             or (48 <= data[j] <= 57) or data[j] == 95):
                j += 1
            word = data[i:j].decode("ascii")
            if word == "_":
                raise Reject("L003", line, col, "'_' is reserved")
            kind = "KW" if word in B3_KEYWORDS or word in RESERVED else "IDENT"
            toks.append(Tok(kind, word, line, col))
            step(j - i)
            continue
        if 48 <= c <= 57:
            if data[i:i + 2] == b"0x":
                j = i + 2
                while j < n and ((48 <= data[j] <= 57) or (65 <= data[j] <= 70)
                                 or (97 <= data[j] <= 102)):
                    j += 1
                if j == i + 2:
                    raise Reject("L004", line, col, "hex prefix without digit")
                toks.append(Tok("INT", data[i:j].decode("ascii"), line, col))
                step(j - i)
                continue
            j = i + 1
            while j < n and 48 <= data[j] <= 57:
                j += 1
            if c == 48 and j - i > 1:
                raise Reject("L004", line, col, "leading zero")
            toks.append(Tok("INT", data[i:j].decode("ascii"), line, col))
            step(j - i)
            continue
        pair = data[i:i + 2]
        if pair in TWO_CHAR:
            toks.append(Tok("PUNCT", pair.decode("ascii"), line, col))
            step(2)
            continue
        if c in ONE_CHAR:
            toks.append(Tok("PUNCT", chr(c), line, col))
            step(1)
            continue
        raise Reject("L001", line, col, f"unexpected {chr(c)!r}")
    toks.append(Tok("EOF", "", line, col))
    return toks


# ---------------------------------------------------------------- parsing (§3)
class Parser:
    def __init__(self, toks):
        self.t, self.i = toks, 0
        self.block_level = 0
        self.expr_nesting = 0
        self.type_names = {"Alloc"}
        self.user_extent = any(p.kind == "KW" and p.text == "fn" and c.kind == "IDENT" and c.text == "extent"
                               for p, c in zip(toks, toks[1:]))
        for previous, current in zip(toks, toks[1:]):
            if (previous.kind == "KW" and previous.text in {"struct", "enum", "error"}
                    and current.kind == "IDENT"):
                self.type_names.add(current.text)

    def peek(self, k=0):
        return self.t[min(self.i + k, len(self.t) - 1)]

    def take(self):
        tok = self.t[self.i]
        if tok.kind != "EOF":
            self.i += 1
        return tok

    def is_p(self, text, k=0):
        tok = self.peek(k)
        return tok.kind == "PUNCT" and tok.text == text

    def is_kw(self, text, k=0):
        tok = self.peek(k)
        return tok.kind == "KW" and tok.text == text

    def err(self, code="P001", tok=None):
        tok = tok or self.peek()
        raise Reject(code, tok.line, tok.col, f"unexpected {tok.text or 'end of file'!r}")

    def need_p(self, text):
        if not self.is_p(text):
            self.err()
        return self.take()

    def need_kw(self, text):
        if not self.is_kw(text):
            self.err()
        return self.take()

    def ident(self):
        tok = self.peek()
        if tok.kind == "KW" and (tok.text in RESERVED or tok.text in FORMER_RESERVED):
            self.err("P003", tok)
        if tok.kind != "IDENT":
            self.err()
        return self.take()

    def at_size(self):
        # `size` is no keyword: a type only here, in the general profile, unless declared.
        tok = self.peek()
        return GENERAL and tok.kind == "IDENT" and tok.text == "size" and "size" not in self.type_names

    def scalar(self):
        tok = self.peek()
        if (tok.kind == "KW" and tok.text in SCALARS) or self.at_size():
            self.take()
            return tok.text
        self.err()

    def elem_type(self):
        if (self.peek().kind == "KW" and self.peek().text in SCALARS) or self.at_size():
            return self.scalar()
        return self.ident().text

    def value_type(self):
        return self.elem_type()

    def param_type(self):
        if self.is_kw("own"):
            self.take()
            self.need_p("[")
            self.need_p("]")
            return ("own", self.elem_type())
        if self.is_p("["):
            self.take()
            self.need_p("]")
            mut = False
            if self.is_kw("mut"):
                self.take()
                mut = True
            return ("slice", self.elem_type(), mut)
        return self.value_type()

    def let_type(self):
        if self.is_kw("own"):
            self.take()
            self.need_p("[")
            self.need_p("]")
            return ("own", self.elem_type())
        if self.is_p("["):
            self.take()
            tok = self.peek()
            if tok.kind != "INT":
                self.err()
            self.take()
            self.need_p("]")
            elem = self.elem_type()
            return {"kind": "array-type", "length_raw": tok.text,
                    "length": parse_small_integer(tok.text, MAX_ARRAY), "elem": elem, "tok": tok}
        return self.value_type()

    def return_type(self):
        if self.is_kw("own"):
            self.take()
            self.need_p("[")
            self.need_p("]")
            return ("own", self.elem_type())
        return self.value_type()

    def program(self):
        items = []
        while self.peek().kind != "EOF":
            if self.is_kw("error"):
                items.append(self.error_decl())
            elif self.is_kw("struct"):
                items.append(self.struct_decl())
            elif self.is_kw("enum"):
                items.append(self.enum_decl())
            elif self.is_kw("fn"):
                items.append(self.function())
            elif self.is_kw("extern"):
                items.append(self.extern_item())
            else:
                self.err()
        return items

    def extern_item(self):
        self.need_kw("extern")
        if self.peek().kind != "STR":
            self.err()
        abi = self.take()
        if abi.value != b"C":
            self.err("F001", abi)
        if self.is_kw("struct"):
            return self.struct_decl(is_extern_c=True)
        if self.is_kw("fn"):
            return self.function(is_extern_c=True)
        self.err()

    def error_decl(self):
        self.need_kw("error")
        name = self.ident()
        self.need_p("{")
        variants = []
        while True:
            vname = self.ident()
            self.need_p("=")
            val = self.peek()
            if val.kind != "INT":
                self.err()
            self.take()
            variants.append({"name": vname.text, "raw": val.text, "tok": vname,
                             "value_tok": val})
            if not self.is_p(","):
                break
            self.take()
            if self.is_p("}"):
                self.err("P001")
        self.need_p("}")
        return {"kind": "error", "name": name.text, "variants": variants, "tok": name}

    def struct_decl(self, is_extern_c=False):
        self.need_kw("struct")
        name = self.ident()
        self.need_p("{")
        fields = []
        if self.is_p("}"):
            self.err("P001")
        while True:
            if len(fields) >= MAX_STRUCT_FIELDS:
                self.err("P004")
            field = self.ident()
            self.need_p(":")
            ty = self.value_type()
            fields.append({"name": field.text, "type": ty, "tok": field, "type_tok": self.t[self.i - 1]})
            if not self.is_p(","):
                break
            self.take()
            if self.is_p("}"):
                self.err("P001")
        self.need_p("}")
        return {"kind": "struct", "name": name.text, "fields": fields, "tok": name,
                "extern_c": is_extern_c}

    def enum_decl(self):
        self.need_kw("enum")
        name = self.ident()
        self.need_p("{")
        variants = []
        if self.is_p("}"):
            self.err("P001")
        while True:
            if len(variants) >= MAX_STRUCT_FIELDS:
                self.err("P004")
            variant = self.ident()
            variants.append({"name": variant.text, "tok": variant, "ordinal": len(variants)})
            if not self.is_p(","):
                break
            self.take()
            if self.is_p("}"):
                self.err("P001")
        self.need_p("}")
        return {"kind": "enum", "name": name.text, "variants": variants, "tok": name}

    def function(self, is_extern_c=False):
        self.need_kw("fn")
        name = self.ident()
        self.need_p("(")
        params = []
        if not self.is_p(")"):
            while True:
                if len(params) >= MAX_PARAMS:
                    self.err("P004")
                p = self.ident()
                self.need_p(":")
                pty = self.param_type()
                params.append({"name": p.text, "type": pty, "tok": p})
                if not self.is_p(","):
                    break
                self.take()
        self.need_p(")")
        self.need_p("->")
        ret = self.return_type()
        fallible = None
        if self.is_p("!"):
            self.take()
            fallible = self.ident()
        if is_extern_c:
            extern_name = None
            extern_name_tok = None
            if self.is_kw("as"):
                self.take()
                if self.peek().kind != "STR":
                    self.err()
                sym_tok = self.take()
                extern_name = sym_tok.value.decode("latin1")
                extern_name_tok = sym_tok
            if self.is_p(";"):
                semi = self.take()
                return {"kind": "fn", "name": name.text, "params": params, "ret": ret,
                        "error": fallible.text if fallible else None,
                        "error_tok": fallible, "body": None, "body_tok": semi, "tok": name,
                        "extern_kind": "import", "extern_name": extern_name,
                        "extern_name_tok": extern_name_tok}
            body_tok = self.peek()
            body = self.block()
            return {"kind": "fn", "name": name.text, "params": params, "ret": ret,
                    "error": fallible.text if fallible else None,
                    "error_tok": fallible, "body": body, "body_tok": body_tok, "tok": name,
                    "extern_kind": "export", "extern_name": extern_name,
                    "extern_name_tok": extern_name_tok}
        body_tok = self.peek()
        body = self.block()
        return {"kind": "fn", "name": name.text, "params": params, "ret": ret,
                "error": fallible.text if fallible else None,
                "error_tok": fallible, "body": body, "body_tok": body_tok, "tok": name,
                "extern_kind": None, "extern_name": None, "extern_name_tok": None}

    def block(self):
        self.block_level += 1
        if self.block_level > MAX_BLOCK_LEVEL:
            self.err("P004")
        self.need_p("{")
        body = []
        while not self.is_p("}"):
            if self.peek().kind == "EOF":
                self.err()
            body.append(self.stmt())
        self.take()
        self.block_level -= 1
        return body

    def stmt(self):
        tok = self.peek()
        if self.is_kw("let"):
            self.take()
            mut = bool(self.is_kw("mut"))
            if mut:
                self.take()
            name = self.ident()
            annotation = None
            if self.is_p(":"):
                self.take()
                annotation = self.let_type()
            self.need_p("=")
            init = self.expr()
            if self.is_p(";"):
                self.take()
                return {"k": "let", "mut": mut, "name": name.text, "annotation": annotation,
                        "expr": init, "tok": name}
            if self.is_kw("else"):
                otherwise_tok = self.take()
                errname = self.ident()
                alt = self.block()
                if init["k"] not in {"call", "alloc"}:
                    self.err("P001", otherwise_tok)
                return {"k": "let-else", "mut": mut, "name": name.text,
                        "annotation": annotation, "call": init, "errname": errname.text,
                        "errtok": errname, "otherwise": alt, "tok": name, "let_tok": tok}
            self.err()
        if self.is_kw("if"):
            return self.if_stmt()
        if self.is_kw("while"):
            start = self.take()
            cond = self.expr()
            body = self.block()
            return {"k": "while", "cond": cond, "body": body, "tok": start}
        if self.is_kw("loop"):
            start = self.take()
            body = self.block()
            return {"k": "loop", "body": body, "tok": start}
        if self.is_kw("break") or self.is_kw("continue"):
            start = self.take()
            self.need_p(";")
            return {"k": start.text, "tok": start}
        if self.is_kw("match"):
            return self.match_stmt()
        if self.is_kw("drop"):
            start = self.take()
            name = self.ident()
            self.need_p(";")
            return {"k": "drop", "name": name.text, "tok": start, "name_tok": name}
        if self.is_kw("for"):
            start = self.take()
            var = self.ident()
            self.need_kw("in")
            lo = self.expr()
            self.need_p("..")
            hi = self.expr()
            body = self.block()
            return {"k": "for", "name": var.text, "lo": lo, "hi": hi,
                    "body": body, "tok": var, "start": start}
        if self.is_kw("return"):
            self.take()
            e = self.expr()
            self.need_p(";")
            return {"k": "return", "expr": e, "tok": tok}
        if self.is_kw("fail"):
            self.take()
            e = self.expr()
            self.need_p(";")
            return {"k": "fail", "expr": e, "tok": tok}
        if self.is_p("{"):
            return {"k": "block", "body": self.block(), "tok": tok}
        if self.is_kw("try"):
            tr = self.try_expr()
            if tr["call"]["k"] != "call":
                self.err("P001", tok)
            self.need_p(";")
            return {"k": "do", "expr": tr, "tok": tok}
        if tok.kind == "IDENT":
            assigned = self.assignment_stmt()
            if assigned is not None:
                return assigned
            if self.is_p("(", 1):
                call = self.call()
                self.need_p(";")
                return {"k": "do", "expr": call, "tok": tok}
        if tok.kind == "KW" and (tok.text in RESERVED or tok.text in FORMER_RESERVED):
            # These seven words used to be reserved (P003) wherever an IDENT
            # was required. At statement start, the five statement keywords
            # above parse their own forms; a malformed form is P001.
            self.err("P003", tok)
        self.err()

    def assignment_stmt(self):
        saved = self.i
        root = self.ident()
        index = None
        index_tok = None
        fields = []
        if self.is_p("["):
            index_tok = self.take()
            index = self.expr()
            self.need_p("]")
        while self.is_p("."):
            self.take()
            fields.append(self.ident())
        if not self.is_p("="):
            self.i = saved
            return None
        self.take()
        value = self.expr()
        self.need_p(";")
        if not fields and index is None:
            return {"k": "set", "name": root.text, "expr": value, "tok": root}
        if not fields:
            return {"k": "set-index", "name": root.text, "index": index,
                    "expr": value, "tok": root}
        place = node("name", root, name=root.text)
        if index is not None:
            place = node("index", index_tok, 1 + max(place["depth"], index["depth"]),
                         base=place, index=index)
            self.limited(place)
        for field in fields:
            place = node("field", field, 1 + place["depth"], base=place,
                         name=field.text, field_tok=field)
            self.limited(place)
        return {"k": "set-field", "name": root.text, "index": index,
                "fields": [field.text for field in fields], "place": place,
                "expr": value, "tok": root}

    def match_pattern(self):
        tok = self.peek()
        if tok.kind == "INT":
            self.take()
            return node("int", tok, text=tok.text)
        if tok.kind == "CHAR":
            self.take()
            return node("char", tok, text=tok.text, value=tok.value[0])
        if self.is_p("-"):
            minus = self.take()
            if self.peek().kind != "INT":
                self.err()
            integer = self.take()
            return node("neg-pattern", minus, text=integer.text, int_tok=integer)
        if tok.kind == "IDENT" or (tok.kind == "KW" and tok.text in FORMER_RESERVED):
            typ = self.ident()
            if not self.is_p("."):
                self.err("P001", typ)
            self.take()
            variant = self.ident()
            return node("variant", typ, error=typ.text, name=variant.text,
                        variant_tok=variant)
        self.err()

    def match_stmt(self):
        tok = self.need_kw("match")
        expr = self.expr()
        self.need_p("{")
        arms = []
        total_patterns = 0
        saw_else = False
        while not self.is_p("}"):
            if self.peek().kind == "EOF":
                self.err()
            if self.is_kw("else"):
                if saw_else:
                    self.err("P001")
                else_tok = self.take()
                self.need_p("=>")
                body = self.block()
                arms.append({"else": True, "patterns": [], "body": body, "tok": else_tok})
                saw_else = True
                if not self.is_p("}"):
                    self.err("P001")
                break
            if saw_else:
                self.err("P001")
            patterns = [self.match_pattern()]
            total_patterns += 1
            while self.is_p("|"):
                self.take()
                patterns.append(self.match_pattern())
                total_patterns += 1
                if total_patterns > MAX_MATCH_PATTERNS:
                    self.err("P004", patterns[-1]["tok"])
            if total_patterns > MAX_MATCH_PATTERNS:
                self.err("P004", patterns[-1]["tok"])
            self.need_p("=>")
            body = self.block()
            arms.append({"else": False, "patterns": patterns, "body": body,
                         "tok": patterns[0]["tok"]})
        self.need_p("}")
        return {"k": "match", "expr": expr, "arms": arms, "tok": tok}

    def if_stmt(self):
        tok = self.need_kw("if")
        cond = self.expr()
        then = self.block()
        alt = None
        if self.is_kw("else"):
            self.take()
            if self.is_kw("if"):
                self.block_level += 1  # an else-if is nested in the else branch (§3.7)
                if self.block_level > MAX_BLOCK_LEVEL:
                    self.err("P004")
                alt = self.if_stmt()
                self.block_level -= 1
            else:
                alt = {"k": "block", "body": self.block(), "tok": self.peek()}
        return {"k": "if", "cond": cond, "then": then, "else": alt, "tok": tok}

    def expr(self):
        return self.parse_expr()

    def make_bin(self, op, left, right, tok):
        return self.limited(node("bin", left["tok"], 1 + max(left["depth"], right["depth"]),
                                 op=op, left=left, right=right))

    def enter_expr_nesting(self):
        self.expr_nesting += 1
        if self.expr_nesting > MAX_EXPR_DEPTH:
            self.err("P004")

    def leave_expr_nesting(self):
        self.expr_nesting -= 1

    def limited(self, e):
        if e["depth"] > MAX_EXPR_DEPTH:
            tok = e["tok"]
            self.err("P004", tok)
        return e

    def parse_expr(self, min_prec=1):
        # Precedence climbing keeps flat, left-associative operator chains
        # iterative. Recursive nesting is limited at its syntax entry points.
        left = self.primary()
        while True:
            tok = self.peek()
            if tok.kind == "KW" and tok.text == "as":
                prec = 10
                if prec < min_prec:
                    return left
                self.enter_expr_nesting()
                try:
                    self.take()
                    target = self.scalar()
                    # Casts repeat iteratively; this per-node check bounds
                    # long cast chains without growing the Python call stack.
                    left = self.limited(node("cast", left["tok"], 1 + left["depth"],
                                             expr=left, target=target))
                finally:
                    self.leave_expr_nesting()
                continue

            op = tok.text if tok.kind == "PUNCT" else None
            prec = {"||": 1, "&&": 2,
                    "==": 3, "!=": 3, "<": 3, "<=": 3, ">": 3, ">=": 3,
                    "|": 4, "^": 5, "&": 6, "<<": 7, ">>": 7,
                    "+": 8, "-": 8, "*": 9, "/": 9, "%": 9}.get(op)
            if prec is None or prec < min_prec:
                return left
            self.take()
            right = self.parse_expr(prec + 1)
            left = self.make_bin(op, left, right, tok)
            if prec == 3:
                nxt = self.peek()
                if nxt.kind == "PUNCT" and nxt.text in {"==", "!=", "<", "<=", ">", ">="}:
                    self.err("P002", nxt)

    def primary(self):
        tok = self.peek()
        if tok.kind == "PUNCT" and tok.text in {"-", "!", "~"}:
            self.enter_expr_nesting()
            try:
                self.take()
                inner = self.primary()
            finally:
                self.leave_expr_nesting()
            return self.limited(node("un", tok, 1 + inner["depth"],
                                     op=tok.text, expr=inner))

        if tok.kind == "INT":
            self.take()
            e = node("int", tok, text=tok.text)
        elif tok.kind == "CHAR":
            self.take()
            e = node("char", tok, text=tok.text, value=tok.value[0])
        elif tok.kind == "STR":
            self.take()
            e = node("string", tok, value=tok.value, text=tok.text)
        elif self.is_kw("true") or self.is_kw("false"):
            self.take()
            e = node("bool", tok, value=tok.text == "true")
        elif self.is_kw("try"):
            e = self.try_expr()
        elif self.is_kw("alloc"):
            e = self.alloc_expr()
        elif self.is_kw("len") or (GENERAL and not self.user_extent and tok.kind == "IDENT"
                                   and tok.text == "extent" and self.is_p("(", 1)):
            self.take()
            self.enter_expr_nesting()
            try:
                self.need_p("(")
                arg = self.expr()
                self.need_p(")")
            finally:
                self.leave_expr_nesting()
            e = self.limited(node("len", tok, 1 + arg["depth"], expr=arg, sized=tok.kind == "IDENT"))
        elif self.is_p("("):
            self.enter_expr_nesting()
            try:
                self.take()
                inner = self.expr()
                self.need_p(")")
            finally:
                self.leave_expr_nesting()
            e = self.limited(node("paren", tok, 1 + inner["depth"], expr=inner))
        elif self.is_p("["):
            e = self.array_lit()
        elif tok.kind == "KW" and (tok.text in RESERVED or tok.text in FORMER_RESERVED):
            self.err("P003", tok)
        elif tok.kind == "IDENT":
            if self.is_p("(", 1):
                e = self.call()
            elif tok.text in self.type_names and self.is_p("{", 1):
                e = self.struct_lit()
            else:
                name = self.take()
                if name.text in self.type_names and self.is_p("."):
                    self.take()
                    variant = self.ident()
                    e = node("variant", name, error=name.text, name=variant.text,
                             depth=1, variant_tok=variant)
                else:
                    e = node("name", name, name=name.text)
        else:
            self.err()

        while self.is_p("[") or self.is_p("."):
            if self.is_p("."):
                self.enter_expr_nesting()
                try:
                    self.take()
                    field = self.ident()
                    e = self.limited(node("field", e["tok"], 1 + e["depth"],
                                          base=e, name=field.text, field_tok=field))
                finally:
                    self.leave_expr_nesting()
                continue
            self.enter_expr_nesting()
            try:
                self.take()
                if self.is_p(".."):
                    self.take()
                    self.need_p("]")
                    e = self.limited(node("slice", e["tok"], 1 + e["depth"],
                                          base=e, lo=None, hi=None))
                    continue
                first = self.expr()
                if self.is_p(".."):
                    self.take()
                    hi = self.expr()
                    self.need_p("]")
                    e = self.limited(node("slice", e["tok"],
                                          1 + max(e["depth"], first["depth"], hi["depth"]),
                                          base=e, lo=first, hi=hi))
                else:
                    self.need_p("]")
                    e = self.limited(node("index", e["tok"],
                                          1 + max(e["depth"], first["depth"]),
                                          base=e, index=first))
            finally:
                self.leave_expr_nesting()
        return e

    def struct_lit(self):
        self.enter_expr_nesting()
        try:
            typ = self.ident()
            self.need_p("{")
            fields = []
            if not self.is_p("}"):
                while True:
                    field = self.ident()
                    self.need_p(":")
                    value = self.expr()
                    fields.append({"name": field.text, "expr": value, "tok": field})
                    if len(fields) > MAX_STRUCT_FIELDS:
                        self.err("P004", field)
                    if not self.is_p(","):
                        break
                    self.take()
                    if self.is_p("}"):
                        self.err("P001")
            self.need_p("}")
        finally:
            self.leave_expr_nesting()
        depth = 1 + max((f["expr"]["depth"] for f in fields), default=0)
        return self.limited(node("struct-lit", typ, depth, name=typ.text,
                                 fields=fields, type_tok=typ))

    def try_expr(self):
        tok = self.need_kw("try")
        self.enter_expr_nesting()
        try:
            if self.is_kw("alloc"):
                call = self.alloc_expr()
            elif self.peek().kind == "IDENT" and self.is_p("(", 1):
                call = self.call()
            else:
                self.err("P001")
        finally:
            self.leave_expr_nesting()
        return self.limited(node("try", tok, 1 + call["depth"], call=call))

    def alloc_expr(self):
        tok = self.need_kw("alloc")
        self.enter_expr_nesting()
        try:
            self.need_p("[")
            value = self.expr()
            self.need_p(";")
            length = self.expr()
            self.need_p("]")
        finally:
            self.leave_expr_nesting()
        return self.limited(node("alloc", tok, 1 + max(value["depth"], length["depth"]),
                                 value=value, length=length))

    def array_lit(self):
        self.enter_expr_nesting()
        try:
            tok = self.need_p("[")
            first = self.expr()
            if self.is_p(";"):
                self.take()
                count = self.peek()
                if count.kind != "INT":
                    self.err()
                self.take()
                self.need_p("]")
                return self.limited(node("array-repeat", tok, 1 + first["depth"],
                                         value=first, count_raw=count.text,
                                         count=parse_small_integer(count.text, MAX_ARRAY),
                                         count_tok=count))
            values = [first]
            while self.is_p(","):
                self.take()
                if len(values) >= MAX_ARRAY:
                    self.err("P004")
                values.append(self.expr())
            self.need_p("]")
            d = 1 + max(v["depth"] for v in values)
            return self.limited(node("array", tok, d, values=values))
        finally:
            self.leave_expr_nesting()

    def call(self):
        self.enter_expr_nesting()
        try:
            name = self.ident()
            self.need_p("(")
            args = []
            if not self.is_p(")"):
                while True:
                    if len(args) >= MAX_PARAMS:
                        self.err("P004")
                    mut = bool(self.is_kw("mut"))
                    if mut:
                        self.take()
                    arg = self.expr()
                    # The mut prefix requires a slice-shaped expression. Whether
                    # its source is a bare name is a T003 static rule (§3.3a).
                    if mut and arg["k"] != "slice":
                        self.err("P001", arg["tok"])
                    args.append({"mut": mut, "expr": arg, "tok": arg["tok"]})
                    if not self.is_p(","):
                        break
                    self.take()
            self.need_p(")")
        finally:
            self.leave_expr_nesting()
        d = 1 + max([a["expr"]["depth"] for a in args], default=0)
        return self.limited(node("call", name, d, name=name.text, args=args))


# ---------------------------------------------------------------- canonical dumps (§9)
def dump_type(ty):
    if isinstance(ty, dict) and ty.get("kind") == "array-type":
        return f"(array {decimal_spelling(ty['length_raw'])} {ty['elem']})"
    if isinstance(ty, tuple) and ty[0] == "slice":
        return f"({'slice-mut' if ty[2] else 'slice'} {ty[1]})"
    if isinstance(ty, tuple) and ty[0] == "own":
        return f"(own {ty[1]})"
    if ty is None:
        return "_"
    return str(ty)


def dump_expr(e):
    k = e["k"]
    if k in {"int", "name"}:
        return e["text"] if k == "int" else e["name"]
    if k in {"char", "string"}:
        return e["text"]
    if k == "bool":
        return "true" if e["value"] else "false"
    if k == "paren":
        return dump_expr(e["expr"])
    if k == "variant":
        return f"(variant {e['error']} {e['name']})"
    if k == "field":
        return f"(field {dump_expr(e['base'])} {e['name']})"
    if k == "struct-lit":
        fields = "".join(f" ({f['name']} {dump_expr(f['expr'])})" for f in e["fields"])
        return f"(struct-lit {e['name']}{fields})"
    if k == "un":
        labels = {"-": "neg", "!": "not", "~": "bitnot"}
        return f"({labels[e['op']]} {dump_expr(e['expr'])})"
    if k == "bin":
        return f"({e['op']} {dump_expr(e['left'])} {dump_expr(e['right'])})"
    if k == "cast":
        return f"(as {dump_expr(e['expr'])} {e['target']})"
    if k == "call":
        return "(call " + " ".join([e["name"]] + [dump_arg(a) for a in e["args"]]) + ")"
    if k == "alloc":
        return f"(alloc {dump_expr(e['value'])} {dump_expr(e['length'])})"
    if k == "try":
        return f"(try {dump_expr(e['call'])})"
    if k == "len":
        return f"(len {dump_expr(e['expr'])})"
    if k == "index":
        return f"(index {dump_expr(e['base'])} {dump_expr(e['index'])})"
    if k == "slice":
        lo = "_" if e["lo"] is None else dump_expr(e["lo"])
        hi = "_" if e["hi"] is None else dump_expr(e["hi"])
        return f"(slice {dump_expr(e['base'])} {lo} {hi})"
    if k == "array-repeat":
        return f"(array-rep {dump_expr(e['value'])} {e['count_raw']})"
    if k == "array":
        return "(array" + "".join(" " + dump_expr(v) for v in e["values"]) + ")"
    raise AssertionError(f"unknown expression node {k}")


def dump_arg(arg):
    text = dump_expr(arg["expr"])
    return f"(mut {text})" if arg["mut"] else text


def dump_block(body):
    return "(block" + "".join(" " + dump_stmt(s) for s in body) + ")"


def dump_stmt(s):
    k = s["k"]
    if k == "let":
        return f"({'let-mut' if s['mut'] else 'let'} {s['name']} {dump_type(s['annotation'])} {dump_expr(s['expr'])})"
    if k == "let-else":
        suffix = "-mut" if s["mut"] else ""
        annotation = dump_type(s["annotation"])
        return (f"(let-else{suffix} {s['name']} {annotation} {dump_expr(s['call'])} "
                f"{s['errname']} {dump_block(s['otherwise'])})")
    if k == "set":
        return f"(set {s['name']} {dump_expr(s['expr'])})"
    if k == "set-index":
        return f"(set-index {s['name']} {dump_expr(s['index'])} {dump_expr(s['expr'])})"
    if k == "set-field":
        return f"(set-field {dump_expr(s['place'])} {dump_expr(s['expr'])})"
    if k == "if":
        tail = "" if s["else"] is None else " " + dump_stmt(s["else"])
        return f"(if {dump_expr(s['cond'])} {dump_block(s['then'])}{tail})"
    if k == "for":
        return f"(for {s['name']} {dump_expr(s['lo'])} {dump_expr(s['hi'])} {dump_block(s['body'])})"
    if k == "while":
        return f"(while {dump_expr(s['cond'])} {dump_block(s['body'])})"
    if k == "loop":
        return f"(loop {dump_block(s['body'])})"
    if k in {"break", "continue"}:
        return f"({k})"
    if k == "match":
        arms = " ".join(dump_match_arm(arm) for arm in s["arms"])
        return f"(match {dump_expr(s['expr'])}{(' ' + arms) if arms else ''})"
    if k == "return":
        return f"(return {dump_expr(s['expr'])})"
    if k == "fail":
        return f"(fail {dump_expr(s['expr'])})"
    if k == "drop":
        return f"(drop {s['name']})"
    if k == "do":
        return f"(do {dump_expr(s['expr'])})"
    if k == "block":
        return dump_block(s["body"])
    raise AssertionError(f"unknown statement node {k}")


def dump_program(items):
    out = []
    for item in items:
        if item["kind"] == "error":
            variants = "".join(f" ({v['name']} {decimal_spelling(v['raw'])})" for v in item["variants"])
            out.append(f"(error {item['name']}{variants})\n")
            continue
        if item["kind"] == "struct":
            fields = "".join(f" ({field['name']} {field['type']})" for field in item["fields"])
            head = "extern-c-struct" if item.get("extern_c") else "struct"
            out.append(f"({head} {item['name']}{fields})\n")
            continue
        if item["kind"] == "enum":
            variants = "".join(f" {variant['name']}" for variant in item["variants"])
            out.append(f"(enum {item['name']}{variants})\n")
            continue
        params = " ".join(f"({p['name']} {dump_type(p['type'])})" for p in item["params"])
        ret = (dump_type(item["ret"]) if item["error"] is None
               else f"({dump_type(item['ret'])} ! {item['error']})")
        ek = item.get("extern_kind")
        if ek == "import":
            sym = item["name"] if item.get("extern_name") is None else item["extern_name"]
            out.append(f"(extern-c-import {item['name']} \"{sym}\" ({params}) {ret})\n")
        elif ek == "export":
            sym = item["name"] if item.get("extern_name") is None else item["extern_name"]
            out.append(f"(extern-c-export {item['name']} \"{sym}\" ({params}) {ret} {dump_block(item['body'])})\n")
        else:
            out.append(f"(fn {item['name']} ({params}) {ret} {dump_block(item['body'])})\n")
    return "".join(out)


# ---------------------------------------------------------------- static rules (§4–§6)
def is_flexible(e):
    memo = e.get("flexible")
    if memo is None:
        memo = e["flexible"] = flexible_now(e)
    return memo


def flexible_now(e):
    k = e["k"]
    if k in {"int", "char"}:
        return True
    if k == "paren":
        return is_flexible(e["expr"])
    if k == "un":
        return e["op"] in {"-", "~"} and is_flexible(e["expr"])
    if k == "bin":
        if e["op"] in {"+", "-", "*", "/", "%", "&", "|", "^"}:
            return is_flexible(e["left"]) and is_flexible(e["right"])
        if e["op"] in {"<<", ">>"}:
            return is_flexible(e["left"])
    return False


def loop_has_break(body):
    """Whether a syntactic break in body targets this loop."""
    def statement_has_break(stmt):
        k = stmt["k"]
        if k == "break":
            return True
        if k in {"for", "while", "loop"}:
            return False
        if k == "if":
            return (any(statement_has_break(s) for s in stmt["then"])
                    or (stmt["else"] is not None and
                        (statement_has_break(stmt["else"]) if stmt["else"]["k"] != "block"
                         else any(statement_has_break(s) for s in stmt["else"]["body"]))))
        if k == "match":
            return any(statement_has_break(s) for arm in stmt["arms"] for s in arm["body"])
        if k == "block":
            return any(statement_has_break(s) for s in stmt["body"])
        if k == "let-else":
            return any(statement_has_break(s) for s in stmt["otherwise"])
        return False
    return any(statement_has_break(s) for s in body)


def terminates(s):
    """B8's cannot-complete-normally relation (kept under its B3-era name)."""
    k = s["k"]
    if k in {"return", "fail", "break", "continue"}:
        return True
    if k == "block":
        return bool(s["body"]) and terminates(s["body"][-1])
    if k == "if":
        return (s["else"] is not None and bool(s["then"]) and terminates(s["then"][-1])
                and terminates(s["else"]))
    if k == "match":
        return all(bool(arm["body"]) and terminates(arm["body"][-1]) for arm in s["arms"])
    if k == "loop":
        return not loop_has_break(s["body"])
    return False


def block_terminates(body):
    return bool(body) and terminates(body[-1])


class Binding:
    __slots__ = ("type", "mutable", "kind")

    def __init__(self, ty, mutable=False, kind="local"):
        self.type, self.mutable, self.kind = ty, mutable, kind


class Checker:
    def __init__(self, items, allowed=frozenset(), ffi_allow=frozenset(), library_mode=False, lib_prefix=""):
        self.items = items
        self.allowed = allowed
        self.ffi_allow = frozenset(ffi_allow)
        self.library_mode = bool(library_mode)
        self.lib_prefix = lib_prefix or ""
        self.functions = {}
        self.errors = {"Alloc": {"kind": "error", "name": "Alloc",
                                  "variants": [{"name": "EXHAUSTED", "raw": "1"}]}}
        self.structs = {}
        self.enums = {}
        self.variant_maps = {}
        self.item_names = {"Alloc", "read_stdin", "write_stdout", "write_stderr"}
        self.host = {n for n, (s, _) in HOST_PRIMITIVES.items() if s in self.allowed}  # B8-CORE §4.9
        self.item_names |= self.host
        self.signatures = {}
        self.extern_symbols = set()
        self.exports_by_sym = {}
        self.expr_types = {}
        self.scopes = []
        self.current_error = None
        self.current_return = None
        self.loop_depth = 0
        self.uses_io = False
        self.type_sizes = {"i64": 8, "u8": 1, "u16": 2, "u32": 4,
                           "u64": 8, "size": 8, "bool": 1, "Alloc": 1}

    @staticmethod
    def is_valid_c_ident(s):
        if not s or len(s) > 512:
            return False
        c0 = ord(s[0])
        if not ((65 <= c0 <= 90) or (97 <= c0 <= 122) or c0 == 95):
            return False
        for ch in s[1:]:
            c = ord(ch)
            if not ((65 <= c <= 90) or (97 <= c <= 122) or (48 <= c <= 57) or c == 95):
                return False
        return True

    @staticmethod
    def is_reserved_ffi_symbol(s):
        return (s == "main" or s.startswith("__bag_") or s.startswith("bag_rt_")
                or s.startswith("bagffi_") or s.startswith("__imp_"))

    @staticmethod
    def is_lifecycle_collision(s, pfx):
        if not pfx or len(s) <= len(pfx) or not s.startswith(pfx):
            return False
        return s[len(pfx):] in {"_init", "_shutdown", "_abi_version", "_debug_state", "_debug_inject_fault"}

    @staticmethod
    def is_c_scalar(ty):
        return isinstance(ty, str) and ty in {"i64", "u8", "u16", "u32", "u64", "bool"}

    def is_c_value_type(self, ty):
        if self.is_c_scalar(ty):
            return True
        return isinstance(ty, str) and ty in self.structs and bool(self.structs[ty].get("extern_c"))

    def is_c_param_type(self, ty):
        if self.is_c_value_type(ty):
            return True
        return isinstance(ty, tuple) and ty[0] == "slice" and ty[1] == "u8"

    def fail(self, tok, code, msg=""):
        reject_at(tok, code, msg)

    def collect_items(self):
        for item in self.items:
            name = item["name"]
            if name in self.item_names:
                self.fail(item["tok"], "T002", "duplicate top-level item")
            self.item_names.add(name)
            if item["kind"] == "error":
                self.errors[name] = item
                names, values = set(), set()
                for variant in item["variants"]:
                    if variant["name"] in names:
                        self.fail(variant["tok"], "T002", "duplicate error variant")
                    names.add(variant["name"])
                    value = parse_small_integer(variant["raw"], 255)
                    if value < 1 or value > 255 or value in values:
                        self.fail(variant["value_tok"], "T017", "invalid or repeated variant number")
                    values.add(value)
            elif item["kind"] == "struct":
                self.structs[name] = item
                names = set()
                for field in item["fields"]:
                    if field["name"] in names:
                        self.fail(field["tok"], "T002", "duplicate struct field")
                    names.add(field["name"])
            elif item["kind"] == "enum":
                self.enums[name] = item
                names = set()
                for variant in item["variants"]:
                    if variant["name"] in names:
                        self.fail(variant["tok"], "T002", "duplicate enum variant")
                    names.add(variant["name"])
            else:
                self.functions[name] = item

        for item in self.items:
            if item["kind"] == "struct":
                for field in item["fields"]:
                    field["resolved_type"] = self.resolve_type(field["type"], field["type_tok"],
                                                                  allow_error=True)
        self.compute_type_sizes()

        for item in self.items:
            if item["kind"] == "struct" and item.get("extern_c"):
                for field in item["fields"]:
                    if not self.is_c_value_type(field["resolved_type"]):
                        self.fail(field["tok"], "F004", "field not eligible in extern \"C\" struct")

        self.signatures.update({
            "read_stdin": {"params": [("slice", "u8", True)], "ret": "i64",
                           "error": None, "builtin": "read_stdin"},
            "write_stdout": {"params": [("slice", "u8", False)], "ret": "i64",
                             "error": None, "builtin": "write_stdout"},
            "write_stderr": {"params": [("slice", "u8", False)], "ret": "i64",
                             "error": None, "builtin": "write_stderr"},
        })
        for name in self.host:
            self.signatures[name] = {"params": list(HOST_PRIMITIVES[name][1]), "ret": "i64",
                                     "error": None, "builtin": name}

        for name, fn in self.functions.items():
            ek = fn.get("extern_kind")
            ext_sym = None
            if ek is not None:
                ext_sym = fn["name"] if fn.get("extern_name") is None else fn["extern_name"]
                sym_tok = fn["tok"] if fn.get("extern_name") is None else fn["extern_name_tok"]
                if (not self.is_valid_c_ident(ext_sym) or self.is_reserved_ffi_symbol(ext_sym)
                        or (self.library_mode and self.is_lifecycle_collision(ext_sym, self.lib_prefix))
                        or fn["name"] == "main"):
                    self.fail(sym_tok, "F002", "invalid or reserved external C symbol")
                if ext_sym in self.extern_symbols:
                    self.fail(sym_tok, "F003", "duplicate external C symbol")
                self.extern_symbols.add(ext_sym)
                if ek == "import":
                    if fn["error"] is not None:
                        self.fail(fn["error_tok"], "F005", "foreign import cannot declare an error type")
                    if "foreign" not in self.allowed:
                        self.fail(fn["tok"], "F007", "foreign import requires --allow foreign")
                    if ext_sym not in self.ffi_allow:
                        self.fail(sym_tok, "F008", "foreign import not in --ffi-allow allowlist")
                if len(fn["params"]) > 12:
                    self.fail(fn["tok"], "F006", "extern \"C\" function exceeds 12-parameter limit")
            err = None
            if fn["error"] is not None:
                if fn["error"] not in self.errors:
                    self.fail(fn["error_tok"], "T001", "unknown error type")
                err = fn["error"]
            ret = self.resolve_type(fn["ret"], fn["tok"], allow_owned=True,
                                    allow_error=False)
            if ek is not None and not self.is_c_value_type(ret):
                self.fail(fn["tok"], "F004", "return type not eligible at extern \"C\" boundary")
            param_types = []
            for p in fn["params"]:
                pty = self.resolve_type(p["type"], p["tok"], allow_array=False,
                                        allow_slice=True, allow_owned=True)
                if ek is not None and not self.is_c_param_type(pty):
                    self.fail(p["tok"], "F004", "parameter type not eligible at extern \"C\" boundary")
                param_types.append(pty)
            self.signatures[name] = {"params": param_types, "ret": ret, "error": err,
                                     "fn": fn, "extern_kind": ek, "extern_sym": ext_sym}
            if ek == "export":
                self.exports_by_sym[ext_sym] = name

        if not self.library_mode:
            main = self.signatures.get("main")
            if main is None:
                raise Reject("T009", 1, 1, "missing or ill-formed main")
            if main["params"] != [] or main["ret"] != "i64" or main["error"] is not None:
                self.fail(main["fn"]["tok"], "T009", "missing or ill-formed main")

    def resolve_element_type(self, name, tok):
        if name in SCALARS:
            return name
        if name in self.structs or name in self.enums:
            return name
        if name in self.errors:
            self.fail(tok, "T003", "error type is not an element type")
        self.fail(tok, "T001", "unknown element type")

    def resolve_type(self, syntax, tok, allow_array=False, allow_slice=False, allow_owned=False,
                     allow_error=True):
        if isinstance(syntax, dict) and syntax.get("kind") == "array-type":
            if not allow_array:
                self.fail(tok, "T003", "array type not allowed here")
            if syntax["length"] > MAX_ARRAY:
                self.fail(tok, "T018", "array length limit")
            elem = self.resolve_element_type(syntax["elem"], tok)
            if syntax["length"] * self.type_sizes[elem] > MAX_LOCAL_ARRAY_BYTES:
                self.fail(tok, "T018", "local array byte limit")
            return ("array", syntax["length"], elem)
        if isinstance(syntax, tuple) and syntax[0] == "slice":
            if not allow_slice:
                self.fail(tok, "T003", "slice type not allowed here")
            return ("slice", self.resolve_element_type(syntax[1], tok), syntax[2])
        if isinstance(syntax, tuple) and syntax[0] == "own":
            if not allow_owned:
                self.fail(tok, "T003", "owned type not allowed here")
            return ("own", self.resolve_element_type(syntax[1], tok))
        if syntax in SCALARS:
            return syntax
        if syntax in self.errors:
            if allow_error:
                return syntax
            self.fail(tok, "T003", "error type cannot be returned")
        if syntax in self.structs or syntax in self.enums:
            return syntax
        if syntax in self.functions or syntax in self.item_names:
            self.fail(tok, "T001", "item name is not a type")
        self.fail(tok, "T001", "unknown type")

    def compute_type_sizes(self):
        for name, enum in self.enums.items():
            self.type_sizes[name] = 2
        for name in self.errors:
            self.type_sizes[name] = 1
        visiting = set()
        done = set()

        # Iterative (CPython 3.12 and 3.13 cap C-level recursion below a legal
        # 20 000-deep struct chain, whatever the recursion limit): an explicit
        # stack of (name, next field index, running total), visiting fields in
        # declaration order exactly as the recursive version did.
        def size_of(root):
            def enter(name, via_tok=None):
                if name in visiting:
                    self.fail(via_tok if via_tok is not None else self.structs[name]["tok"], "T025", "recursive struct")
                if name not in self.structs:
                    self.fail(self.structs[next(iter(self.structs))]["tok"], "T001", "unknown struct type")
                visiting.add(name)
                stack.append([name, 0, 0])

            if root in self.type_sizes:
                return self.type_sizes[root]
            stack = []
            enter(root)
            while stack:
                frame = stack[-1]
                name = frame[0]
                fields = self.structs[name]["fields"]
                if frame[1] < len(fields):
                    fld = fields[frame[1]]
                    child = fld["resolved_type"]
                    frame[1] += 1
                    if child in self.type_sizes:
                        frame[2] += self.type_sizes[child]
                    else:
                        frame[1] -= 1  # revisit this field once the child is sized
                        enter(child, fld["tok"])
                    continue
                total = frame[2]
                visiting.remove(name)
                if total > MAX_STRUCT_SIZE:
                    self.fail(self.structs[name]["tok"], "T025", "struct too large")
                self.type_sizes[name] = total
                done.add(name)
                stack.pop()
            return self.type_sizes[root]

        for name in self.structs:
            if name not in done:
                size_of(name)

    def find(self, name):
        for scope in reversed(self.scopes):
            if name in scope:
                return scope[name]
        return None

    def bind(self, name, ty, mutable, tok, kind="local"):
        if self.find(name) is not None or name in self.item_names:
            self.fail(tok, "T002", "shadowing")
        self.scopes[-1][name] = Binding(ty, mutable, kind)

    def name_binding(self, e, value_use=True):
        name = e["name"]
        binding = self.find(name)
        if binding is not None:
            return binding
        if (name in self.functions or name in self.errors or name in self.structs
                or name in self.enums or name in {"read_stdin", "write_stdout", "write_stderr"}):
            self.fail(e["tok"], "T003", "item name used as a value")
        self.fail(e["tok"], "T001", "unknown name")

    def remember(self, e, ty):
        self.expr_types[id(e)] = ty
        return ty

    def expect_same(self, actual, expected, tok):
        if expected is not None and actual != expected:
            self.fail(tok, "T003", "type mismatch")

    @staticmethod
    def is_integer(ty):
        return isinstance(ty, str) and ty in INTEGERS

    @staticmethod
    def is_unsigned(ty):
        return isinstance(ty, str) and ty in UNSIGNED_BITS

    def check_extent(self, e):
        # An index, slice bound or allocation count: i64, or in the general profile size.
        if not GENERAL or is_flexible(e):
            self.check_expr(e, expected="i64")
        elif self.check_expr(e) not in {"i64", "size"}:
            self.fail(e["tok"], "T003", "extent operand must be i64 or size")

    def check_literal(self, e, ty):
        if not self.is_integer(ty):
            self.fail(e["tok"], "T003", "integer literal expected as non-integer")
        if ty == "size":  # exact, however long; only an injected representation can refuse it
            value = e["value"] if e["k"] == "char" else int(e["text"], 16 if e["text"].startswith("0x") else 10)
            if SIZE_BITS is not None and value >> SIZE_BITS:
                raise ResourceFailure("a size literal exceeds the injected representation")
            return self.remember(e, ty)
        maximum = I64_MAX if ty == "i64" else (1 << UNSIGNED_BITS[ty]) - 1
        value = (e["value"] if e["k"] == "char"
                 else parse_small_integer(e["text"], maximum))
        if value > maximum:
            self.fail(e["tok"], "T008", "integer literal outside final type")
        return self.remember(e, ty)

    def check_flexible(self, e, expected=None):
        ty = expected if expected is not None else "i64"
        if not self.is_integer(ty):
            self.fail(e["tok"], "T003", "flexible integer has no integer type")
        k = e["k"]
        if k in {"int", "char"}:
            return self.check_literal(e, ty)
        if k == "paren":
            self.check_flexible(e["expr"], ty)
            return self.remember(e, ty)
        if k == "un":
            if e["op"] == "-":
                if ty != "i64":
                    self.fail(e["tok"], "T003", "unary minus requires i64")
            elif e["op"] == "~":
                if not self.is_unsigned(ty):
                    self.fail(e["tok"], "T003", "bitwise not requires unsigned type")
            else:
                self.fail(e["tok"], "T003", "not a flexible unary expression")
            self.check_flexible(e["expr"], ty)
            return self.remember(e, ty)
        if k == "bin":
            op = e["op"]
            if op in {"<<", ">>"}:
                if not self.is_unsigned(ty):
                    self.fail(e["tok"], "T003", "shift requires unsigned left operand")
                self.check_flexible(e["left"], ty)
                right = self.check_expr(e["right"], expected="u32")
                if right != "u32":
                    self.fail(e["tok"], "T003", "shift count must be u32")
                return self.remember(e, ty)
            self.check_flexible(e["left"], ty)
            self.check_flexible(e["right"], ty)
            if op in {"&", "|", "^"} and not self.is_unsigned(ty):
                self.fail(e["tok"], "T003", "bitwise operator requires unsigned type")
            return self.remember(e, ty)
        raise AssertionError("is_flexible disagreed with flexible checker")

    def check_expr(self, e, expected=None, allow_slice=False, mutable_slice=False,
                   allow_alloc=False):
        if is_flexible(e):
            ty = self.check_flexible(e, expected)
            self.expect_same(ty, expected, e["tok"])
            return ty
        k = e["k"]
        if k == "paren":
            ty = self.check_expr(e["expr"], expected=expected)
            return self.remember(e, ty)
        if k == "int":
            ty = self.check_literal(e, expected or "i64")
            self.expect_same(ty, expected, e["tok"])
            return ty
        if k == "bool":
            self.expect_same("bool", expected, e["tok"])
            return self.remember(e, "bool")
        if k == "name":
            ty = self.name_binding(e).type
            self.expect_same(ty, expected, e["tok"])
            return self.remember(e, ty)
        if k == "variant":
            decl = self.errors.get(e["error"]) or self.enums.get(e["error"])
            if decl is None:
                if e["error"] in self.structs:
                    self.fail(e["tok"], "T003", "struct type is not a variant type")
                self.fail(e["tok"], "T001", "unknown type")
            variants = {v["name"]: v for v in decl["variants"]}
            if e["name"] not in variants:
                self.fail(e["variant_tok"], "T001", "unknown error variant")
            self.expect_same(e["error"], expected, e["tok"])
            return self.remember(e, e["error"])
        if k == "field":
            base_ty = self.check_expr(e["base"])
            if not isinstance(base_ty, str) or base_ty not in self.structs:
                self.fail(e["tok"], "T003", "field access requires a struct")
            fields = {field["name"]: field for field in self.structs[base_ty]["fields"]}
            field = fields.get(e["name"])
            if field is None:
                self.fail(e["field_tok"], "T001", "unknown struct field")
            self.expect_same(field["resolved_type"], expected, e["tok"])
            return self.remember(e, field["resolved_type"])
        if k == "struct-lit":
            decl = self.structs.get(e["name"])
            if decl is None:
                self.fail(e["type_tok"], "T003", "struct literal needs a struct type")
            fields = {field["name"]: field for field in decl["fields"]}
            seen = set()
            for field_init in e["fields"]:
                field = fields.get(field_init["name"])
                if field is None:
                    self.fail(field_init["tok"], "T001", "unknown struct field")
                if field_init["name"] in seen:
                    self.fail(field_init["tok"], "T024", "repeated struct field")
                seen.add(field_init["name"])
                self.check_expr(field_init["expr"], expected=field["resolved_type"])
            if seen != fields.keys():
                self.fail(e["tok"], "T024", "missing struct field")
            self.expect_same(e["name"], expected, e["tok"])
            return self.remember(e, e["name"])
        if k == "un":
            if e["op"] == "!":
                inner = self.check_expr(e["expr"], expected="bool")
                if inner != "bool":
                    self.fail(e["tok"], "T003", "logical not requires bool")
                self.expect_same("bool", expected, e["tok"])
                return self.remember(e, "bool")
            # A non-flexible - or ~ has a non-flexible operand only when it is a name/call/etc.
            inner = self.check_expr(e["expr"])
            if e["op"] == "-":
                if inner != "i64":
                    self.fail(e["tok"], "T003", "unary minus requires i64")
                result = "i64"
            else:
                if not self.is_unsigned(inner):
                    self.fail(e["tok"], "T003", "bitwise not requires unsigned type")
                result = inner
            self.expect_same(result, expected, e["tok"])
            return self.remember(e, result)
        if k == "bin":
            return self.check_binary(e, expected)
        if k == "cast":
            source = self.check_expr(e["expr"])
            target = e["target"]
            if not self.is_integer(source) and source not in self.errors and source not in self.enums:
                self.fail(e["tok"], "T003", "invalid cast source")
            if target not in INTEGERS:
                self.fail(e["tok"], "T003", "invalid cast target")
            self.expect_same(target, expected, e["tok"])
            return self.remember(e, target)
        if k == "call":
            ty = self.check_call(e, allow_fallible=False)
            self.expect_same(ty, expected, e["tok"])
            return self.remember(e, ty)
        if k == "try":
            ty = self.check_try(e, expected=expected)
            self.expect_same(ty, expected, e["tok"])
            return self.remember(e, ty)
        if k == "alloc":
            if not allow_alloc:
                self.fail(e["tok"], "T014", "alloc must be consumed by try or let-else")
            return self.check_alloc(e, expected)
        if k == "len":
            operand = e["expr"]
            if self.contains_slice(operand):
                self.check_expr(operand)
            if operand["k"] != "name":
                self.fail(e["tok"], "T003", "len requires a bare name")
            ty = self.name_binding(operand).type
            if not (isinstance(ty, tuple) and ty[0] in {"array", "slice", "own"}):
                self.fail(e["tok"], "T003", "len requires array or slice")
            result = "size" if e.get("sized") else "i64"
            self.expect_same(result, expected, e["tok"])
            return self.remember(e, result)
        if k == "string":
            self.fail(e["tok"], "T011", "string outside a direct []u8 argument")
        if k == "index":
            if self.contains_string(e["base"]):
                self.check_expr(e["base"])
            ty = self.check_named_sequence(e["base"], e["tok"])
            self.check_extent(e["index"])
            elem = ty[2] if ty[0] == "array" else ty[1]
            self.expect_same(elem, expected, e["tok"])
            return self.remember(e, elem)
        if k == "slice":
            if not allow_slice:
                self.fail(e["tok"], "T011", "slice outside direct call argument")
            if self.contains_string(e["base"]):
                self.check_expr(e["base"])
            source_ty = self.check_named_sequence(e["base"], e["tok"])
            if mutable_slice:
                source = self.name_binding(e["base"])
                writable = (source.mutable if source_ty[0] in {"array", "own"}
                            else source_ty[2])
                if not writable:
                    self.fail(e["tok"], "T004", "mutable slice from immutable source")
            if e["lo"] is not None:
                self.check_extent(e["lo"])
                self.check_extent(e["hi"])
            elem = source_ty[2] if source_ty[0] == "array" else source_ty[1]
            result = ("slice", elem, bool(mutable_slice))
            self.expect_same(result, expected, e["tok"])
            return self.remember(e, result)
        if k in {"array", "array-repeat"}:
            ty = self.check_array(e, expected)
            self.expect_same(ty, expected, e["tok"])
            return self.remember(e, ty)
        raise AssertionError(f"unknown expression kind {k}")

    def contains_slice(self, e):
        if e["k"] in {"slice", "string"}:
            return True
        if e["k"] == "paren":
            return self.contains_slice(e["expr"])
        if e["k"] in {"un", "cast", "len"}:
            return self.contains_slice(e["expr"])
        if e["k"] == "bin":
            return self.contains_slice(e["left"]) or self.contains_slice(e["right"])
        if e["k"] == "call":
            return any(self.contains_slice(a["expr"]) for a in e["args"])
        if e["k"] == "try":
            return any(self.contains_slice(a["expr"]) for a in e["call"]["args"])
        if e["k"] == "array":
            return any(self.contains_slice(v) for v in e["values"])
        if e["k"] == "array-repeat":
            return self.contains_slice(e["value"])
        if e["k"] == "index":
            return (self.contains_slice(e["base"]) or self.contains_slice(e["index"]))
        return False

    def contains_string(self, e):
        k = e["k"]
        if k == "string":
            return True
        if k in {"paren", "un", "cast", "len"}:
            return self.contains_string(e["expr"])
        if k == "field":
            return self.contains_string(e["base"])
        if k == "bin":
            return self.contains_string(e["left"]) or self.contains_string(e["right"])
        if k == "call":
            return any(self.contains_string(a["expr"]) for a in e["args"])
        if k == "try":
            return self.contains_string(e["call"])
        if k == "alloc":
            return self.contains_string(e["value"]) or self.contains_string(e["length"])
        if k == "index":
            return self.contains_string(e["base"]) or self.contains_string(e["index"])
        if k == "slice":
            return (self.contains_string(e["base"])
                    or (e["lo"] is not None and
                        (self.contains_string(e["lo"]) or self.contains_string(e["hi"]))))
        if k == "struct-lit":
            return any(self.contains_string(field["expr"]) for field in e["fields"])
        if k == "array":
            return any(self.contains_string(value) for value in e["values"])
        if k == "array-repeat":
            return self.contains_string(e["value"])
        return False

    def check_named_sequence(self, base, tok):
        if base["k"] != "name":
            self.fail(tok, "T003", "index and slice source must be a bare name")
        ty = self.name_binding(base).type
        if not (isinstance(ty, tuple) and ty[0] in {"array", "slice", "own"}):
            self.fail(tok, "T003", "index and slice source must be array or slice")
        if base["k"] == "name" and ty[0] == "slice":
            binding = self.name_binding(base)
            # Element stores are checked separately; this function only returns its type.
            _ = binding
        return ty

    def check_binary(self, e, expected):
        op, left, right, tok = e["op"], e["left"], e["right"], e["tok"]
        if op in {"&&", "||"}:
            lt = self.check_expr(left, expected="bool")
            rt = self.check_expr(right, expected="bool")
            if lt != "bool" or rt != "bool":
                self.fail(tok, "T003", "logical operands must be bool")
            self.expect_same("bool", expected, tok)
            return self.remember(e, "bool")
        if op in {"<<", ">>"}:
            if is_flexible(left):
                lty = self.check_flexible(left, expected if self.is_integer(expected) else "i64")
            else:
                lty = self.check_expr(left)
            rty = self.check_expr(right, expected="u32")
            if not self.is_unsigned(lty) or rty != "u32":
                self.fail(tok, "T003", "shift needs unsigned left and u32 count")
            self.expect_same(lty, expected, tok)
            return self.remember(e, lty)

        lf, rf = is_flexible(left), is_flexible(right)
        if lf and rf:
            # Fully flexible non-shift arithmetic/bitwise expressions are normally
            # handled by check_flexible; comparisons reach here and default to i64.
            operand_expected = "i64"
            lt = self.check_expr(left, expected=operand_expected)
            rt = self.check_expr(right, expected=operand_expected)
        elif lf:
            rt = self.check_expr(right)
            lt = self.check_expr(left, expected=rt)
        elif rf:
            lt = self.check_expr(left)
            rt = self.check_expr(right, expected=lt)
        else:
            lt, rt = self.check_expr(left), self.check_expr(right)

        if op in {"+", "-", "*", "/", "%"}:
            if not self.is_integer(lt) or lt != rt:
                self.fail(tok, "T003", "arithmetic operands must share integer type")
            result = lt
        elif op in {"&", "|", "^"}:
            if not self.is_unsigned(lt) or lt != rt:
                self.fail(tok, "T003", "bitwise operands must share unsigned type")
            result = lt
        elif op in {"<", "<=", ">", ">="}:
            if not self.is_integer(lt) or lt != rt:
                self.fail(tok, "T003", "relational operands must share integer type")
            result = "bool"
        elif op in {"==", "!="}:
            if lt != rt or not (lt in SCALARS or lt in self.errors or lt in self.enums):
                self.fail(tok, "T003", "equality operands must share scalar or error type")
            result = "bool"
        else:
            raise AssertionError(f"unknown binary operator {op}")
        self.expect_same(result, expected, tok)
        return self.remember(e, result)

    def check_array(self, e, expected):
        expected_array = expected if isinstance(expected, tuple) and expected[0] == "array" else None
        if expected is not None and expected_array is None:
            self.fail(e["tok"], "T003", "array literal in non-array position")
        if expected_array is not None and expected_array[1] > MAX_ARRAY:
            self.fail(e["tok"], "T018", "array length limit")
        if e["k"] == "array-repeat":
            length = e["count"]
            if length > MAX_ARRAY:
                self.fail(e["count_tok"], "T018", "repeat length limit")
            if expected_array is not None and length != expected_array[1]:
                self.fail(e["tok"], "T003", "array annotation length mismatch")
            elem = expected_array[2] if expected_array is not None else None
            if elem is None:
                if is_flexible(e["value"]):
                    elem = "i64"
                else:
                    elem = self.check_expr(e["value"])
            if not self.is_element_type(elem):
                self.fail(e["tok"], "T003", "invalid array element type")
            self.check_expr(e["value"], expected=elem)
            result = ("array", length, elem)
            self.check_array_size(e, result)
            return result

        values = e["values"]
        length = len(values)
        if expected_array is not None and length != expected_array[1]:
            self.fail(e["tok"], "T003", "array annotation length mismatch")
        elem = expected_array[2] if expected_array is not None else None
        if elem is None:
            for value in values:
                if not is_flexible(value):
                    elem = self.check_expr(value)
                    break
            if elem is None:
                elem = "i64"
        if not self.is_element_type(elem):
            self.fail(e["tok"], "T003", "invalid array element type")
        for value in values:
            self.check_expr(value, expected=elem)
        result = ("array", length, elem)
        self.check_array_size(e, result)
        return result

    def is_element_type(self, ty):
        return ty in SCALARS or ty in self.enums or ty in self.structs

    def check_array_size(self, expr, ty):
        if ty[1] * self.type_sizes[ty[2]] > MAX_LOCAL_ARRAY_BYTES:
            self.fail(expr["tok"], "T018", "local array byte limit")

    def check_call(self, e, allow_fallible=False):
        name = e["name"]
        if name in {"read_stdin", "write_stdout", "write_stderr"} or name in self.host:
            self.uses_io = True
        if self.find(name) is not None:
            self.fail(e["tok"], "T003", "local value called as function")
        sig = self.signatures.get(name)
        if sig is None:
            if name in self.errors or name in self.structs or name in self.enums:
                self.fail(e["tok"], "T003", "type called")
            service = HOST_PRIMITIVES.get(name, (HOST_SURFACE.get(name),))[0]
            if service and service not in self.allowed:
                self.fail(e["tok"], "T028", "host service not allowed by this build")
            self.fail(e["tok"], "T001", "unknown function")
        if self.library_mode and (name in {"read_stdin", "write_stdout", "write_stderr"} or name in self.host):
            self.fail(e["tok"], "F009", "host I/O or service not allowed in library mode")
        if len(e["args"]) != len(sig["params"]):
            self.fail(e["tok"], "T005", "wrong number of arguments")

        alias_args = []
        for arg, pty in zip(e["args"], sig["params"]):
            expr = arg["expr"]
            if expr["k"] == "string":
                if isinstance(pty, tuple) and pty[0] == "slice" and pty[1] != "u8":
                    self.fail(arg["tok"], "T003", "string element type is u8")
                if pty != ("slice", "u8", False) or arg["mut"]:
                    self.fail(arg["tok"], "T011", "string outside immutable []u8 argument")
                actual = self.remember(expr, ("slice", "u8", False))
            elif expr["k"] == "slice":
                actual = self.check_expr(expr, expected=pty, allow_slice=True,
                                         mutable_slice=arg["mut"])
                alias_args.append((expr, arg["mut"]))
            else:
                if arg["mut"]:
                    self.fail(arg["tok"], "P001", "mut argument is not a direct slice")
                actual = self.check_expr(expr, expected=pty if not (isinstance(pty, tuple) and pty[0] == "slice") else None)
                if isinstance(pty, tuple) and pty[0] == "slice":
                    self.fail(arg["tok"], "T003", "slice parameters require a slice expression")
            if actual != pty:
                self.fail(arg["tok"], "T003", "argument type or mutability mismatch")
        self.check_aliases(alias_args, e["tok"])
        if sig["error"] is not None and not allow_fallible:
            self.fail(e["tok"], "T014", "fallible call must be consumed")
        return self.remember(e, sig["ret"])

    def literal_endpoint(self, expr):
        if expr is None or expr["k"] != "int":
            return None
        return literal_value(expr["text"])

    def check_aliases(self, args, calltok):
        for i, (a, amut) in enumerate(args):
            if a["base"]["k"] != "name":
                continue
            root = a["base"]["name"]
            alo, ahi = self.literal_endpoint(a["lo"]), self.literal_endpoint(a["hi"])
            for b, bmut in args[i + 1:]:
                if (b["base"]["k"] != "name" or b["base"]["name"] != root
                        or not (amut or bmut)):
                    continue
                blo, bhi = self.literal_endpoint(b["lo"]), self.literal_endpoint(b["hi"])
                disjoint = (alo is not None and ahi is not None and blo is not None and bhi is not None
                            and (ahi <= blo or bhi <= alo))
                if not disjoint:
                    self.fail(b["tok"], "T013", "mutable slice aliases another slice")

    def check_alloc(self, e, expected=None):
        expected_elem = (expected[1] if isinstance(expected, tuple) and expected[0] == "own"
                         else None)
        if expected is not None and expected_elem is None:
            # An expected non-owned type cannot contextualise an allocation.
            expected_elem = None
        value_ty = self.check_expr(e["value"], expected=expected_elem)
        if not self.is_element_type(value_ty):
            self.fail(e["value"]["tok"], "T003", "allocation value must be an element type")
        self.check_extent(e["length"])
        result = ("own", value_ty)
        self.expect_same(result, expected, e["tok"])
        return self.remember(e, result)

    def check_try(self, e, expected=None):
        call = e["call"]
        if call["k"] == "alloc":
            if self.current_error is None or self.current_error != "Alloc":
                self.fail(e["tok"], "T015", "try alloc requires an enclosing ! Alloc function")
            return self.check_alloc(call, expected)
        sig = self.signatures.get(call["name"])
        if sig is None:
            self.check_call(call, allow_fallible=True)
            raise AssertionError("unknown callee should reject")
        if sig["error"] is None:
            self.fail(e["tok"], "T015", "try requires fallible call")
        if self.current_error is None or sig["error"] != self.current_error:
            self.fail(e["tok"], "T015", "try error type differs from enclosing function")
        return self.check_call(call, allow_fallible=True)

    def check_annotation(self, syntax, tok):
        return self.resolve_type(syntax, tok, allow_array=True, allow_slice=False,
                                 allow_owned=True)

    def check_match(self, stmt):
        scrutinee_ty = self.check_expr(stmt["expr"])
        if not (self.is_integer(scrutinee_ty) or scrutinee_ty in self.errors
                or scrutinee_ty in self.enums):
            self.fail(stmt["expr"]["tok"], "T003", "match needs an integer, enum or error value")

        seen = set()
        has_else = False
        for arm in stmt["arms"]:
            if arm["else"]:
                has_else = True
                self.check_block(arm["body"])
                continue
            for pattern in arm["patterns"]:
                kind = pattern["k"]
                if kind == "variant":
                    ptype = pattern["error"]
                    variants = self.errors.get(ptype) or self.enums.get(ptype)
                    if variants is None:
                        if ptype in self.item_names or self.find(ptype) is not None:
                            self.fail(pattern["tok"], "T003", "name is not a variant type")
                        self.fail(pattern["tok"], "T001", "unknown variant type")
                    by_name = self.variant_maps.get(ptype)
                    if by_name is None:
                        by_name = {v["name"]: v for v in variants["variants"]}
                        self.variant_maps[ptype] = by_name
                    variant = by_name.get(pattern["name"])
                    if variant is None:
                        self.fail(pattern["variant_tok"], "T001", "unknown variant")
                    if ptype != scrutinee_ty:
                        self.fail(pattern["tok"], "T003", "variant pattern type mismatch")
                    if ptype in self.errors:
                        value = parse_small_integer(variant["raw"], 255)
                    else:
                        value = variant["ordinal"]
                elif kind == "neg-pattern":
                    if scrutinee_ty != "i64":
                        self.fail(pattern["tok"], "T003", "negative pattern requires i64")
                    magnitude = parse_small_integer(pattern["text"], I64_MAX)
                    if magnitude > I64_MAX:
                        self.fail(pattern["int_tok"], "T008", "integer pattern outside i64")
                    value = -magnitude
                else:
                    if not self.is_integer(scrutinee_ty):
                        self.fail(pattern["tok"], "T003", "integer pattern needs integer scrutinee")
                    if scrutinee_ty == "size":
                        # As check_literal: exact, however long; only an injected representation can
                        # refuse it (B10-GENERAL §4, §7; W4, D-26).
                        text = pattern.get("text", "")
                        value = (pattern["value"] if kind == "char"
                                 else int(text, 16 if text.startswith("0x") else 10))
                        if SIZE_BITS is not None and value >> SIZE_BITS:
                            raise ResourceFailure("a size literal exceeds the injected representation")
                    else:
                        maximum = (I64_MAX if scrutinee_ty == "i64" else (1 << UNSIGNED_BITS[scrutinee_ty]) - 1)
                        value = (pattern["value"] if kind == "char"
                                 else parse_small_integer(pattern["text"], maximum))
                        if value > maximum:
                            self.fail(pattern["tok"], "T008", "integer pattern outside scrutinee type")
                pattern["resolved_value"] = value
                if value in seen:
                    self.fail(pattern["tok"], "T027", "duplicate match pattern")
                seen.add(value)
            self.check_block(arm["body"])

        if has_else:
            return
        if scrutinee_ty in self.enums:
            exhaustive = len(seen) == len(self.enums[scrutinee_ty]["variants"])
        elif scrutinee_ty in self.errors:
            exhaustive = len(seen) == len(self.errors[scrutinee_ty]["variants"])
        else:
            exhaustive = (scrutinee_ty in UNSIGNED_BITS
                          and len(seen) == (1 << UNSIGNED_BITS[scrutinee_ty]))
        if not exhaustive:
            self.fail(stmt["tok"], "T026", "match is not exhaustive")

    @staticmethod
    def valid_owner_producer(expr):
        if expr["k"] in {"name", "call"}:
            return True
        return expr["k"] == "try" and expr["call"]["k"] in {"call", "alloc"}

    def check_block(self, body, new_scope=True):
        if new_scope:
            self.scopes.append({})
        for i, stmt in enumerate(body):
            if i and terminates(body[i - 1]):
                self.fail(stmt["tok"], "T007", "unreachable statement")
            self.check_stmt(stmt)
        if new_scope:
            self.scopes.pop()

    def check_stmt(self, s):
        k = s["k"]
        if k == "let":
            annotation = None if s["annotation"] is None else self.check_annotation(s["annotation"], s["tok"])
            initializer = s["expr"]
            while initializer["k"] == "paren":
                initializer = initializer["expr"]
            value_ty = self.check_expr(s["expr"], expected=annotation)
            if (self.is_owner_type(value_ty)
                    and not self.valid_owner_producer(s["expr"])):
                self.fail(s["tok"], "T003", "invalid owned expression")
            if isinstance(value_ty, tuple) and value_ty[0] in {"array", "slice"}:
                if value_ty[0] != "array" or initializer["k"] not in {"array", "array-repeat"}:
                    self.fail(s["tok"], "T003", "array or slice initializer must be a literal")
            if annotation is not None and value_ty != annotation:
                self.fail(s["tok"], "T003", "initializer type mismatch")
            self.bind(s["name"], value_ty, s["mut"], s["tok"])
            return
        if k == "let-else":
            call = s["call"]
            if call["k"] == "alloc":
                value_ty = self.check_expr(call, expected=s["annotation"] and
                                           self.check_annotation(s["annotation"], s["tok"]),
                                           allow_alloc=True)
                error_type = "Alloc"
            else:
                sig = self.signatures.get(call["name"])
                if sig is None:
                    self.check_call(call, allow_fallible=True)
                    raise AssertionError("unknown callee should reject")
                if sig["error"] is None:
                    self.fail(call["tok"], "T015", "let-else requires fallible call")
                value_ty = self.check_call(call, allow_fallible=True)
                error_type = sig["error"]
            annotation = None if s["annotation"] is None else self.check_annotation(s["annotation"], s["tok"])
            if annotation is not None and annotation != value_ty:
                self.fail(call["tok"], "T003", "let-else result annotation mismatch")
            self.scopes.append({})
            self.bind(s["errname"], error_type, False, s["errtok"], "error-local")
            self.check_block(s["otherwise"], new_scope=False)
            self.scopes.pop()
            if not block_terminates(s["otherwise"]):
                self.fail(s["let_tok"], "T016", "let-else block may complete normally")
            self.bind(s["name"], value_ty, s["mut"], s["tok"])
            return
        if k == "set":
            binding = self.find(s["name"])
            if binding is None:
                if s["name"] in self.item_names:
                    self.fail(s["tok"], "T003", "cannot assign item name")
                self.fail(s["tok"], "T001", "unknown assignment target")
            if isinstance(binding.type, tuple) and binding.type[0] != "own":
                self.fail(s["tok"], "T003", "arrays and slices cannot be assigned as a whole")
            if not binding.mutable:
                self.fail(s["tok"], "T004", "assignment to immutable binding")
            value_ty = self.check_expr(s["expr"], expected=binding.type)
            if (self.is_owner_type(value_ty)
                    and not self.valid_owner_producer(s["expr"])):
                self.fail(s["tok"], "T003", "invalid owned expression")
            if value_ty != binding.type:
                self.fail(s["tok"], "T003", "assignment type mismatch")
            return
        if k == "set-index":
            binding = self.find(s["name"])
            if binding is None:
                if s["name"] in self.item_names:
                    self.fail(s["tok"], "T003", "item name is not an array")
                self.fail(s["tok"], "T001", "unknown assignment target")
            ty = binding.type
            if not (isinstance(ty, tuple) and ty[0] in {"array", "slice", "own"}):
                self.fail(s["tok"], "T003", "element assignment target is not array or slice")
            writable = (binding.mutable if ty[0] in {"array", "own"} else ty[2])
            if not writable:
                self.fail(s["tok"], "T004", "element assignment through immutable source")
            elem = ty[2] if ty[0] == "array" else ty[1]
            self.check_extent(s["index"])
            self.check_expr(s["expr"], expected=elem)
            return
        if k == "set-field":
            binding = self.find(s["name"])
            if binding is None:
                if s["name"] in self.item_names:
                    self.fail(s["tok"], "T003", "item name is not an assignable place")
                self.fail(s["tok"], "T001", "unknown assignment target")
            ty = binding.type
            if s["index"] is not None:
                if not (isinstance(ty, tuple) and ty[0] in {"array", "slice", "own"}):
                    self.fail(s["tok"], "T003", "indexed field place needs a sequence")
                writable = binding.mutable if ty[0] in {"array", "own"} else ty[2]
                if not writable:
                    self.fail(s["tok"], "T004", "field assignment through immutable source")
                field_ty = ty[2] if ty[0] == "array" else ty[1]
                self.check_extent(s["index"])
            else:
                if not binding.mutable:
                    self.fail(s["tok"], "T004", "field assignment to immutable binding")
                field_ty = ty
            field_tokens = list(self._field_tokens(s["place"]))
            for field_name, field_tok in zip(s["fields"], field_tokens):
                if not isinstance(field_ty, str) or field_ty not in self.structs:
                    self.fail(field_tok, "T003", "field place needs a struct")
                fields = {field["name"]: field for field in self.structs[field_ty]["fields"]}
                field = fields.get(field_name)
                if field is None:
                    self.fail(field_tok, "T001", "unknown struct field")
                field_ty = field["resolved_type"]
            self.check_expr(s["expr"], expected=field_ty)
            return
        if k == "drop":
            binding = self.find(s["name"])
            if binding is None:
                if s["name"] in self.item_names:
                    self.fail(s["name_tok"], "T003", "drop requires an owner variable")
                self.fail(s["name_tok"], "T001", "unknown owner")
            if not self.is_owner_type(binding.type):
                self.fail(s["name_tok"], "T003", "drop requires an owner variable")
            return
        if k == "if":
            cond_ty = self.check_expr(s["cond"])
            if cond_ty != "bool":
                self.fail(s["cond"]["tok"], "T010", "if condition must be bool")
            self.check_block(s["then"])
            if s["else"] is not None:
                self.check_stmt(s["else"])
            return
        if k == "for":
            self.check_expr(s["lo"], expected="i64")
            self.check_expr(s["hi"], expected="i64")
            self.scopes.append({})
            self.bind(s["name"], "i64", False, s["tok"], "loop")
            self.loop_depth += 1
            try:
                self.check_block(s["body"], new_scope=False)
            finally:
                self.loop_depth -= 1
                self.scopes.pop()
            return
        if k == "while":
            cond_ty = self.check_expr(s["cond"])
            if cond_ty != "bool":
                self.fail(s["cond"]["tok"], "T010", "while condition must be bool")
            self.loop_depth += 1
            try:
                self.check_block(s["body"])
            finally:
                self.loop_depth -= 1
            return
        if k == "loop":
            self.loop_depth += 1
            try:
                self.check_block(s["body"])
            finally:
                self.loop_depth -= 1
            return
        if k in {"break", "continue"}:
            if self.loop_depth == 0:
                self.fail(s["tok"], "T023", f"{k} outside a loop")
            return
        if k == "match":
            self.check_match(s)
            return
        if k == "return":
            value_ty = self.check_expr(s["expr"], expected=self.current_return)
            if (self.is_owner_type(value_ty)
                    and not self.valid_owner_producer(s["expr"])):
                self.fail(s["expr"]["tok"], "T003", "invalid owned return expression")
            if value_ty != self.current_return:
                self.fail(s["expr"]["tok"], "T003", "return type mismatch")
            return
        if k == "fail":
            if self.current_error is None:
                self.fail(s["tok"], "T015", "fail outside fallible function")
            value_ty = self.check_expr(s["expr"], expected=self.current_error)
            if value_ty != self.current_error:
                self.fail(s["tok"], "T003", "fail error type mismatch")
            return
        if k == "do":
            self.check_expr(s["expr"])
            return
        if k == "block":
            self.check_block(s["body"])
            return
        raise AssertionError(f"unknown statement {k}")

    @staticmethod
    def _field_tokens(place):
        if place["k"] == "field":
            yield from Checker._field_tokens(place["base"])
            yield place["field_tok"]

    def check(self):
        self.collect_items()
        for item in self.items:
            if item["kind"] != "fn":
                continue
            sig = self.signatures[item["name"]]
            self.scopes = [{}]
            self.current_return = sig["ret"]
            self.current_error = sig["error"]
            self.loop_depth = 0
            for param, pty in zip(item["params"], sig["params"]):
                self.bind(param["name"], pty, False, param["tok"], "parameter")
            if item["body"] is None:
                continue
            self.check_block(item["body"])
            if not block_terminates(item["body"]):
                self.fail(item["body_tok"], "T006", "function body may complete normally")
        return self.expr_types

    @staticmethod
    def is_owner_type(ty):
        return isinstance(ty, tuple) and ty[0] == "own"


class OwnershipChecker:
    """Flow-sensitive owner-state pass, run only after every ordinary T rule."""

    def __init__(self, checker):
        self.checker = checker
        self.next_id = 0
        self.scopes = []
        self.loop_frames = []

    @staticmethod
    def is_owner(ty):
        return isinstance(ty, tuple) and ty[0] == "own"

    def fail(self, tok, code):
        reject_at(tok, code)

    def bind_owner(self, name, ty, state, tok):
        if not self.is_owner(ty):
            return None
        identity = self.next_id
        self.next_id += 1
        self.scopes[-1][name] = identity
        state[identity] = "live"
        return identity

    def owner_id(self, name):
        for scope in reversed(self.scopes):
            if name in scope:
                return scope[name]
        return None

    def require_live(self, identity, tok):
        if identity is not None and self._state.get(identity) != "live":
            self.fail(tok, "T020")

    def move_name(self, name, tok, state, borrows):
        identity = self.owner_id(name)
        if identity is None:
            return
        self._state = state
        self.require_live(identity, tok)
        if name in borrows:
            self.fail(tok, "T022")
        state[identity] = "dead"

    def borrow_name(self, name, tok, state):
        identity = self.owner_id(name)
        if identity is None:
            return
        self._state = state
        self.require_live(identity, tok)

    @staticmethod
    def join_state(a, b):
        if a is b:
            return a
        return {identity: (a[identity] if a[identity] == b[identity] else "maybe")
                for identity in a.keys() & b.keys()}

    def analyze_block(self, body, state):
        self.scopes.append({})
        try:
            for stmt in body:
                state = self.analyze_stmt(stmt, state)
                if state is None:
                    break
            return state
        finally:
            scope = self.scopes.pop()
            if state is not None:
                for identity in scope.values():
                    if identity is not None:
                        state.pop(identity, None)

    def _analyze_block_copy(self, body, state):
        if not body:
            return state
        branch_state = dict(state)
        result = self.analyze_block(body, branch_state)
        return result

    def analyze_if(self, stmt, state, borrows):
        state = self.analyze_expr(stmt["cond"], state, borrows)
        then_state = self._analyze_block_copy(stmt["then"], state)
        if (stmt["else"] is None
                or (stmt["else"]["k"] == "block" and not stmt["else"]["body"])):
            else_state = state
        else:
            else_state = self.analyze_stmt(stmt["else"], dict(state))
        if then_state is None:
            return else_state
        if else_state is None:
            return then_state
        return self.join_state(then_state, else_state)

    def check_loop_entry(self, frame, state, tok):
        for identity in frame["outer_ids"]:
            if state.get(identity) != frame["entry"].get(identity):
                self.fail(tok, "T021")

    def finish_loop(self, frame, include_entry):
        paths = list(frame["breaks"])
        if include_entry:
            paths.insert(0, frame["entry"])
        if not paths:
            return None
        result = dict(frame["entry"])
        for identity in frame["outer_ids"]:
            values = [path[identity] for path in paths]
            result[identity] = values[0] if all(v == values[0] for v in values) else "maybe"
        return result

    def analyze_call(self, call, state, borrows=frozenset()):
        sig = self.checker.signatures[call["name"]]
        held = set(borrows)
        for arg, param_type in zip(call["args"], sig["params"]):
            expr = arg["expr"]
            if expr["k"] == "slice":
                state = self.analyze_slice(expr, state, frozenset(held))
                root = expr["base"].get("name")
                identity = self.owner_id(root) if root is not None else None
                if identity is not None:
                    held.add(root)
            else:
                actual_type = self.checker.expr_types[id(expr)]
                state = self.analyze_expr(expr, state, frozenset(held))
                if (self.is_owner(param_type) and actual_type == param_type
                        and expr["k"] != "name"):
                    self.fail(expr["tok"], "T019")
        return state

    def analyze_slice(self, expr, state, borrows):
        if expr["lo"] is not None:
            state = self.analyze_expr(expr["lo"], state, borrows)
            state = self.analyze_expr(expr["hi"], state, borrows)
        base = expr["base"]
        if base["k"] == "name":
            self.borrow_name(base["name"], base["tok"], state)
        return state

    def analyze_expr(self, expr, state, borrows=frozenset()):
        k = expr["k"]
        if k == "name":
            ty = self.checker.expr_types[id(expr)]
            if self.is_owner(ty):
                self.move_name(expr["name"], expr["tok"], state, borrows)
            return state
        if k in {"int", "char", "string", "bool", "variant"}:
            return state
        if k == "paren":
            return self.analyze_expr(expr["expr"], state, borrows)
        if k in {"un", "cast"}:
            return self.analyze_expr(expr["expr"], state, borrows)
        if k == "field":
            return self.analyze_expr(expr["base"], state, borrows)
        if k == "struct-lit":
            for field in expr["fields"]:
                state = self.analyze_expr(field["expr"], state, borrows)
            return state
        if k == "bin":
            state = self.analyze_expr(expr["left"], state, borrows)
            if expr["op"] in {"&&", "||"}:
                skipped = dict(state)
                ran = self.analyze_expr(expr["right"], dict(state), borrows)
                return self.join_state(skipped, ran)
            return self.analyze_expr(expr["right"], state, borrows)
        if k == "call":
            return self.analyze_call(expr, state, borrows)
        if k == "try":
            target = expr["call"]
            if target["k"] == "call":
                return self.analyze_call(target, state, borrows)
            return self.analyze_expr(target, state, borrows)
        if k == "alloc":
            state = self.analyze_expr(expr["value"], state, borrows)
            return self.analyze_expr(expr["length"], state, borrows)
        if k == "len":
            base = expr["expr"]
            if base["k"] == "name":
                self.borrow_name(base["name"], base["tok"], state)
            else:
                return self.analyze_expr(base, state, borrows)
            return state
        if k == "index":
            state = self.analyze_expr(expr["index"], state, borrows)
            base = expr["base"]
            if base["k"] == "name":
                self.borrow_name(base["name"], base["tok"], state)
            return state
        if k == "slice":
            return self.analyze_slice(expr, state, borrows)
        if k == "array":
            for value in expr["values"]:
                state = self.analyze_expr(value, state, borrows)
            return state
        if k == "array-repeat":
            return self.analyze_expr(expr["value"], state, borrows)
        raise AssertionError(f"unknown expression kind in ownership pass: {k}")

    def analyze_stmt(self, stmt, state):
        k = stmt["k"]
        if k == "let":
            ty = self.checker.expr_types[id(stmt["expr"])]
            state = self.analyze_expr(stmt["expr"], state)
            self.bind_owner(stmt["name"], ty, state, stmt["tok"])
            return state
        if k == "let-else":
            if stmt["call"]["k"] == "call":
                state = self.analyze_call(stmt["call"], state)
                err_ty = self.checker.signatures[stmt["call"]["name"]]["error"]
            else:
                state = self.analyze_expr(stmt["call"], state)
                err_ty = "Alloc"
            # The failure block is checked from the state at call entry's
            # completion; any owner argument has been moved when the call began.
            self.scopes.append({})
            self.scopes[-1][stmt["errname"]] = None
            self.analyze_block(stmt["otherwise"], dict(state))
            self.scopes.pop()
            ty = self.checker.expr_types[id(stmt["call"])]
            self.bind_owner(stmt["name"], ty, state, stmt["tok"])
            return state
        if k == "set":
            state = self.analyze_expr(stmt["expr"], state)
            identity = self.owner_id(stmt["name"])
            if identity is not None:
                if state[identity] != "dead":
                    self.fail(stmt["tok"], "T020")
                state[identity] = "live"
            return state
        if k == "set-index":
            state = self.analyze_expr(stmt["index"], state)
            state = self.analyze_expr(stmt["expr"], state)
            self.borrow_name(stmt["name"], stmt["tok"], state)
            return state
        if k == "set-field":
            if stmt["index"] is not None:
                state = self.analyze_expr(stmt["index"], state)
            state = self.analyze_expr(stmt["expr"], state)
            self.borrow_name(stmt["name"], stmt["tok"], state)
            return state
        if k == "drop":
            identity = self.owner_id(stmt["name"])
            if identity is not None:
                self._state = state
                self.require_live(identity, stmt["name_tok"])
                state[identity] = "dead"
            return state
        if k == "if":
            return self.analyze_if(stmt, state, frozenset())
        if k == "for":
            state = self.analyze_expr(stmt["lo"], state)
            state = self.analyze_expr(stmt["hi"], state)
            entry = dict(state)
            frame = {"entry": entry, "outer_ids": set(entry), "breaks": []}
            self.scopes.append({})
            self.scopes[-1][stmt["name"]] = None
            self.loop_frames.append(frame)
            try:
                body_state = self._analyze_block_copy(stmt["body"], entry)
            finally:
                self.loop_frames.pop()
                self.scopes.pop()
            if body_state is not None:
                self.check_loop_entry(frame, body_state, stmt["start"])
            return self.finish_loop(frame, include_entry=True)
        if k == "while":
            entry = dict(state)
            frame = {"entry": entry, "outer_ids": set(entry), "breaks": []}
            condition_state = self.analyze_expr(stmt["cond"], dict(entry))
            self.check_loop_entry(frame, condition_state, stmt["cond"]["tok"])
            self.loop_frames.append(frame)
            try:
                body_state = self._analyze_block_copy(stmt["body"], condition_state)
            finally:
                self.loop_frames.pop()
            if body_state is not None:
                self.check_loop_entry(frame, body_state, stmt["tok"])
            return self.finish_loop(frame, include_entry=True)
        if k == "loop":
            entry = dict(state)
            frame = {"entry": entry, "outer_ids": set(entry), "breaks": []}
            self.loop_frames.append(frame)
            try:
                body_state = self._analyze_block_copy(stmt["body"], entry)
            finally:
                self.loop_frames.pop()
            if body_state is not None:
                self.check_loop_entry(frame, body_state, stmt["tok"])
            return self.finish_loop(frame, include_entry=False)
        if k == "break":
            if not self.loop_frames:
                raise AssertionError("type checker allowed break outside a loop")
            self.loop_frames[-1]["breaks"].append(dict(state))
            return None
        if k == "continue":
            if not self.loop_frames:
                raise AssertionError("type checker allowed continue outside a loop")
            self.check_loop_entry(self.loop_frames[-1], state, stmt["tok"])
            return None
        if k == "match":
            state = self.analyze_expr(stmt["expr"], state)
            normal_states = []
            for arm in stmt["arms"]:
                arm_state = self._analyze_block_copy(arm["body"], state)
                if arm_state is not None:
                    normal_states.append(arm_state)
            if not normal_states:
                return None
            result = normal_states[0]
            for arm_state in normal_states[1:]:
                result = self.join_state(result, arm_state)
            return result
        if k == "return":
            self.analyze_expr(stmt["expr"], state)
            return None
        if k == "fail":
            self.analyze_expr(stmt["expr"], state)
            return None
        if k == "do":
            expr = stmt["expr"]
            if self.is_owner(self.checker.expr_types[id(expr)]):
                # Arguments are visited first; only then is the owned result discarded.
                if expr["k"] == "try":
                    target = expr["call"]
                    state = (self.analyze_call(target, state) if target["k"] == "call"
                             else self.analyze_expr(target, state))
                elif expr["k"] == "call":
                    state = self.analyze_call(expr, state)
                else:
                    state = self.analyze_expr(expr, state)
                self.fail(stmt["tok"], "T019")
            else:
                state = self.analyze_expr(expr, state)
            return state
        if k == "block":
            return self.analyze_block(stmt["body"], state)
        raise AssertionError(f"unknown statement kind in ownership pass: {k}")

    def check(self):
        for item in self.checker.items:
            if item["kind"] != "fn" or item["body"] is None:
                continue
            sig = self.checker.signatures[item["name"]]
            self.scopes = [{}]
            self.loop_frames = []
            state = {}
            self._state = state
            for param, ty in zip(item["params"], sig["params"]):
                self.bind_owner(param["name"], ty, state, param["tok"])
            self.analyze_block(item["body"], state)


def check_ownership(checker):
    OwnershipChecker(checker).check()


# ---------------------------------------------------------------- evaluation (§7)
class ReturnFlow(Exception):
    def __init__(self, value):
        super().__init__()
        self.value = value


class BreakFlow(Exception):
    pass


class ContinueFlow(Exception):
    pass


class FailFlow(Exception):
    def __init__(self, error_type, value):
        super().__init__()
        self.error_type, self.value = error_type, value


class AllocFailure(Exception):
    """Internal signal for deterministic abstract-heap exhaustion."""


class ResourceFailure(Exception):
    """Host resource exhaustion, outside the Baglang outcome set."""


class Cell:
    __slots__ = ("value", "type", "mutable")

    def __init__(self, value, ty, mutable):
        self.value, self.type, self.mutable = value, ty, mutable


class Buffer:
    """Compact scalar/enum storage and sparse storage for struct owners."""

    __slots__ = ("elem", "storage", "byte_size", "count")

    _TYPECODES = {"i64": "q", "u8": "B", "u16": "H", "u32": "I", "u64": "Q"}
    def __init__(self, elem, value, count, size, is_struct=False):
        self.elem = elem
        self.byte_size = count * size
        self.count = count
        if is_struct:
            self.storage = {"default": copy.deepcopy(value), "overrides": {}}
        elif elem == "bool":
            self.storage = bytearray((1 if value else 0,)) * count
        elif elem == "u8":
            self.storage = bytearray((value,)) * count
        elif elem == "size":  # exact natural numbers: no fixed-width cell can hold them
            self.storage = [value] * count
        else:
            code = "H" if size == 2 else self._TYPECODES[elem]
            sample = array(code)
            if sample.itemsize != size:
                raise ResourceFailure("host has no exact-width array storage")
            self.storage = array(code, [value]) * count

    def __len__(self):
        return self.count if self.storage is not None else 0

    def __getitem__(self, index):
        if self.storage is None:
            raise AssertionError("read of released buffer")
        if isinstance(self.storage, dict):
            value = self.storage["overrides"].get(index, self.storage["default"])
            return copy.deepcopy(value)
        value = self.storage[index]
        return bool(value) if self.elem == "bool" else value

    def __setitem__(self, index, value):
        if self.storage is None:
            raise AssertionError("write of released buffer")
        if isinstance(self.storage, dict):
            self.storage["overrides"][index] = copy.deepcopy(value)
            return
        self.storage[index] = (1 if value else 0) if self.elem == "bool" else value

    def get_ref(self, index):
        if self.storage is None:
            raise AssertionError("write through released buffer")
        if not isinstance(self.storage, dict):
            return self.storage[index]
        value = self.storage["overrides"].get(index)
        if value is None:
            value = copy.deepcopy(self.storage["default"])
            self.storage["overrides"][index] = value
        return value


class SliceView:
    __slots__ = ("root", "lo", "hi", "elem", "writable")

    def __init__(self, root, lo, hi, elem, writable):
        self.root, self.lo, self.hi, self.elem, self.writable = root, lo, hi, elem, writable


class Evaluator:
    def __init__(self, items, checker, input_bytes=b"", input_stream=None, profile="bounded", call_budget=None,
                 allocation_budget_bytes=None, ffi_tape=None):
        self.items = items
        self.checker = checker
        self.functions = checker.functions
        self.signatures = checker.signatures
        self.expr_types = checker.expr_types
        self.used = 0
        self.profile = profile
        self.call_budget = call_budget
        self.allocation_budget_bytes = allocation_budget_bytes
        self.ffi_tape = ffi_tape
        self.callback_cap = 128 if profile == "bounded" else 1024
        self.input_bytes = input_bytes
        self.input_stream = input_stream
        self.input_pos = 0
        self.out = bytearray()
        self.err = bytearray()
        self.host_services = HostServices()
        # B8-CORE §7.6: bytes of out and err already delivered to the host.
        self.out_sent = 0
        self.err_sent = 0

    def lookup(self, env, name):
        for scope in reversed(env):
            cell = scope.get(name)  # a Cell, never None
            if cell is not None:
                return cell
        raise AssertionError(f"unbound name after checking: {name}")

    def integer_range(self, ty):
        if ty == "i64":
            return I64_MIN, I64_MAX
        bits = UNSIGNED_BITS[ty]
        return 0, (1 << bits) - 1

    def checked(self, value, ty):
        if ty == "size":  # ADR-0026 D3: below zero is a trap; there is no top, unless injected
            if value < 0:
                raise Trap("OVERFLOW")
            if SIZE_BITS is not None and value >> SIZE_BITS:
                raise ResourceFailure("a size value exceeds the injected representation")
            return value
        lo, hi = self.integer_range(ty)
        if value < lo or value > hi:
            raise Trap("OVERFLOW")
        return value

    def copy_value(self, ty, value):
        if isinstance(ty, str) and ty in self.checker.structs:
            return {field["name"]: self.copy_value(field["resolved_type"], value[field["name"]])
                    for field in self.checker.structs[ty]["fields"]}
        return value

    @staticmethod
    def slice_read(view, index):
        at = view.lo + index
        if isinstance(view.root, bytes):
            return view.root[at]
        return view.root.value[at]

    @staticmethod
    def slice_write(view, index, value):
        at = view.lo + index
        if isinstance(view.root, bytes):
            raise AssertionError("write through immutable string view")
        view.root.value[at] = value

    def call_io(self, name, view):
        if name == "read_stdin":
            capacity = view.hi - view.lo
            if self.input_stream is None:
                count = min(capacity, len(self.input_bytes) - self.input_pos)
                try:
                    for index in range(count):
                        self.slice_write(view, index, self.input_bytes[self.input_pos + index])
                except MemoryError as exc:
                    raise ResourceFailure("host could not buffer input") from exc
                self.input_pos += count
                return count

            if capacity > 0:
                deliver_pending(self)
            count = 0
            try:
                while count < capacity:
                    chunk = self.input_stream.read(capacity - count)
                    if chunk is None:
                        raise ResourceFailure("host input stream returned no data")
                    if not chunk:
                        break
                    chunk_len = len(chunk)
                    if chunk_len > capacity - count:
                        raise ResourceFailure("host input stream returned too many bytes")
                    for offset, value in enumerate(chunk):
                        self.slice_write(view, count + offset, value)
                    count += chunk_len
            except (OSError, AttributeError) as exc:
                raise ResourceFailure(f"host could not read input: {exc}") from exc
            except MemoryError as exc:
                raise ResourceFailure("host could not buffer input") from exc
            return count

        try:
            target = self.out if name == "write_stdout" else self.err
            target.extend(self._view_bytes(view))
        except MemoryError as exc:
            raise ResourceFailure("host could not buffer output") from exc
        return view.hi - view.lo

    @staticmethod
    def div_trunc(a, b):
        if b == 0:
            raise Trap("DIV_ZERO")
        q = abs(a) // abs(b)
        return q if (a < 0) == (b < 0) else -q

    def _view_bytes(self, view):
        root = view.root
        if isinstance(root, bytes):
            return root[view.lo:view.hi]
        value = root.value
        if isinstance(value, Buffer) and isinstance(value.storage, bytearray):
            return bytes(value.storage[view.lo:view.hi])  # the elements are bytes already: copied in one step
        return bytes(self.slice_read(view, k) for k in range(view.hi - view.lo))

    def _trap_to_b5_status(self, kind):
        return {
            "RESOURCE": 1,
            "OVERFLOW": 2,
            "DIV_ZERO": 3,
            "BOUNDS": 4,
            "STACK_LIMIT": 5,
            "INVALID_FOREIGN_VALUE": 7,
        }.get(kind, 1)

    def call_foreign_import(self, name, sig, args, depth):
        sym = sig["extern_sym"]
        if self.ffi_tape is None:
            raise TapeError(f"foreign import '{sym}' called without --ffi-tape")
        ev_idx, ev = self.ffi_tape.next_event(sym)
        ctx = f"events[{ev_idx}]({sym})"
        if len(ev["args"]) != len(sig["params"]):
            raise TapeError(f"{ctx}: tape arg count {len(ev['args'])} != signature param count {len(sig['params'])}")
        borrow_items = []
        active_views = []
        for idx, (val, pty, spec) in enumerate(zip(args, sig["params"], ev["args"])):
            actx = f"{ctx}.args[{idx}]"
            if isinstance(pty, tuple) and pty[0] == "slice":
                expected_bytes = _ffi_decode_bytes_spec(spec, actx)
                actual_bytes = self._view_bytes(val)
                if actual_bytes != expected_bytes:
                    raise TapeError(
                        f"{actx}: buffer bytes mismatch: expected {expected_bytes.hex()}, got {actual_bytes.hex()}"
                    )
                borrow_items.append((id(val.root), val.lo, val.hi, bool(val.writable)))
                active_views.append(val)
            else:
                expected_val = _ffi_parse_value(spec, pty, self.checker.structs, actx, allow_raw_bool=False)
                _ffi_compare_value(val, expected_val, pty, self.checker.structs, actx)
        if not self.ffi_tape.borrows.reserve_and_push(borrow_items):
            raise Trap("RESOURCE")
        if not hasattr(self.ffi_tape, "active_views"):
            self.ffi_tape.active_views = []
        self.ffi_tape.active_views.extend(active_views)
        try:
            for j, cb in enumerate(ev.get("callbacks", [])):
                self.run_export_call(cb, f"{ctx}.callbacks[{j}]", depth, is_callback=True)
            for j, mut in enumerate(ev.get("mutations", [])):
                mctx = f"{ctx}.mutations[{j}]"
                arg_i = mut["arg"]
                if arg_i < 0 or arg_i >= len(args):
                    raise TapeError(f"{mctx}: arg index {arg_i} out of range 0..{len(args) - 1}")
                pty = sig["params"][arg_i]
                if not (isinstance(pty, tuple) and pty == ("slice", "u8", True)):
                    raise TapeError(f"{mctx}: arg {arg_i} is not a mutable []mut u8 slice")
                view = args[arg_i]
                payload = _ffi_decode_bytes_spec(
                    {k: v for k, v in mut.items() if k in ("bytes", "hex")}, mctx
                )
                off = mut["offset"]
                vlen = view.hi - view.lo
                if off < 0 or off + len(payload) > vlen:
                    raise TapeError(
                        f"{mctx}: mutation [{off}..{off + len(payload)}) out of bounds for slice len {vlen}"
                    )
                for k, b in enumerate(payload):
                    self.slice_write(view, off + k, b)
        finally:
            self.ffi_tape.borrows.pop(len(borrow_items))
            if borrow_items:
                del self.ffi_tape.active_views[-len(borrow_items):]
        ret_val = _ffi_parse_value(ev["return"], sig["ret"], self.checker.structs, f"{ctx}.return", allow_raw_bool=True)
        if _ffi_contains_invalid_raw_bool(ret_val):
            raise Trap("INVALID_FOREIGN_VALUE")
        return (True, _ffi_unwrap_raw_bools(ret_val))

    def run_export_call(self, call_spec, ctx, depth=0, is_callback=False):
        exp_sym = call_spec["export"]
        fn_name = self.checker.exports_by_sym.get(exp_sym)
        if fn_name is None:
            raise TapeError(f"{ctx}: unknown exported C symbol '{exp_sym}'")
        sig = self.signatures[fn_name]
        raw_args = call_spec.get("args", [])
        if len(raw_args) != len(sig["params"]):
            raise TapeError(f"{ctx}: arg count {len(raw_args)} != export '{exp_sym}' param count {len(sig['params'])}")

        # Check callback depth cap before executing body (B5 D-A / R3-F02).
        if is_callback and self.ffi_tape is not None and self.ffi_tape.active_exports >= self.callback_cap:
            status, result_val, arg_views = 5, None, []
        else:
            status = 0
            result_val = None
            arg_views = [None] * len(raw_args)
            call_args = []
            slice_entries = []  # (root_id, lo, hi, mut) for intra-call alias check
            invalid_arg = False
            borrow_conflict = False
            for idx, (spec, pty) in enumerate(zip(raw_args, sig["params"])):
                actx = f"{ctx}.args[{idx}]"
                if isinstance(pty, tuple) and pty[0] == "slice":
                    want_mut = bool(pty[2])
                    if isinstance(spec, dict) and "null_buf" in spec:
                        nlen = spec.get("len", 0)
                        if not isinstance(nlen, int) or isinstance(nlen, bool):
                            raise TapeError(f"{actx}: null_buf 'len' must be int")
                        if nlen != 0:
                            invalid_arg = True
                        view = SliceView(Cell(bytearray(), ("array", 0, "u8"), want_mut), 0, 0, "u8", want_mut)
                    elif isinstance(spec, dict) and "alias_active_borrow" in spec:
                        bidx = spec["alias_active_borrow"]
                        views = getattr(self.ffi_tape, "active_views", []) if self.ffi_tape is not None else []
                        if not isinstance(bidx, int) or isinstance(bidx, bool) or bidx < 0 or bidx >= len(views):
                            raise TapeError(f"{actx}: alias_active_borrow {bidx!r} out of range (active={len(views)})")
                        base_v = views[bidx]
                        off = spec.get("offset", 0)
                        blen = spec.get("len", (base_v.hi - base_v.lo) - off)
                        if off < 0 or blen < 0 or off + blen > (base_v.hi - base_v.lo):
                            raise TapeError(f"{actx}: alias_active_borrow subrange out of bounds")
                        view = SliceView(base_v.root, base_v.lo + off, base_v.lo + off + blen, "u8", want_mut)
                    elif isinstance(spec, dict) and "alias_arg" in spec:
                        aidx = spec["alias_arg"]
                        if not isinstance(aidx, int) or isinstance(aidx, bool) or aidx < 0 or aidx >= idx or arg_views[aidx] is None:
                            raise TapeError(f"{actx}: alias_arg {aidx!r} must reference an earlier buffer arg")
                        base_v = arg_views[aidx]
                        off = spec.get("offset", 0)
                        blen = spec.get("len", (base_v.hi - base_v.lo) - off)
                        if off < 0 or blen < 0 or off + blen > (base_v.hi - base_v.lo):
                            raise TapeError(f"{actx}: alias_arg subrange out of bounds")
                        view = SliceView(base_v.root, base_v.lo + off, base_v.lo + off + blen, "u8", want_mut)
                    else:
                        raw = bytearray(_ffi_decode_bytes_spec(spec, actx))
                        cell = Cell(raw, ("array", len(raw), "u8"), want_mut)
                        view = SliceView(cell, 0, len(raw), "u8", want_mut)
                    rid = id(view.root)
                    if self.ffi_tape is not None and self.ffi_tape.borrows.conflicts(rid, view.lo, view.hi, want_mut):
                        borrow_conflict = True
                    for orid, olo, ohi, omut in slice_entries:
                        if orid == rid and (want_mut or omut) and _ffi_tape.BorrowTable.overlaps(view.lo, view.hi, olo, ohi):
                            borrow_conflict = True
                    slice_entries.append((rid, view.lo, view.hi, want_mut))
                    arg_views[idx] = view
                    call_args.append(view)
                else:
                    val = _ffi_parse_value(spec, pty, self.checker.structs, actx, allow_raw_bool=True)
                    if _ffi_contains_invalid_raw_bool(val):
                        invalid_arg = True
                        call_args.append(False)
                    else:
                        call_args.append(_ffi_unwrap_raw_bools(val))

            if call_spec.get("out_alias_arg") is not None:
                borrow_conflict = True

            if invalid_arg or borrow_conflict:
                status = 6
            else:
                if self.ffi_tape is not None:
                    self.ffi_tape.active_exports += 1
                try:
                    ok, *res = self.call(fn_name, call_args, depth + 1)
                    if ok:
                        status = 0
                        result_val = res[0]
                    else:
                        status = 256 + res[1]
                except Trap as trap:
                    status = self._trap_to_b5_status(trap.kind)
                except ResourceFailure:
                    status = 1
                finally:
                    if self.ffi_tape is not None:
                        self.ffi_tape.active_exports -= 1

        if "expect_status" in call_spec and status != call_spec["expect_status"]:
            raise TapeError(f"{ctx}: export '{exp_sym}' returned status {status}, expected {call_spec['expect_status']}")
        if "expect_result" in call_spec:
            if status != 0:
                raise TapeError(f"{ctx}: expect_result specified but export '{exp_sym}' returned status {status}")
            want_res = _ffi_parse_value(call_spec["expect_result"], sig["ret"], self.checker.structs,
                                        f"{ctx}.expect_result", allow_raw_bool=False)
            _ffi_compare_value(result_val, want_res, sig["ret"], self.checker.structs, f"{ctx}.expect_result")
        if "expect_buffers" in call_spec:
            eb = call_spec["expect_buffers"]
            if not isinstance(eb, dict):
                raise TapeError(f"{ctx}.expect_buffers: must be an object mapping arg index to buffer spec")
            for k_str, bspec in eb.items():
                try:
                    aidx = int(k_str)
                except ValueError as exc:
                    raise TapeError(f"{ctx}.expect_buffers: non-integer arg index {k_str!r}") from exc
                if aidx < 0 or aidx >= len(arg_views) or arg_views[aidx] is None:
                    raise TapeError(f"{ctx}.expect_buffers[{k_str}]: not a buffer argument")
                want_bytes = _ffi_decode_bytes_spec(bspec, f"{ctx}.expect_buffers[{k_str}]")
                got_bytes = self._view_bytes(arg_views[aidx])
                if got_bytes != want_bytes:
                    raise TapeError(
                        f"{ctx}.expect_buffers[{k_str}]: expected {want_bytes.hex()}, got {got_bytes.hex()}"
                    )
        return status, result_val

    def evaluate_library(self):
        if self.ffi_tape is None or self.ffi_tape.calls is None:
            raise TapeError("--library evaluation requires --ffi-tape with a 'calls' list")
        results = []
        for idx, call_spec in enumerate(self.ffi_tape.calls):
            st, val = self.run_export_call(call_spec, f"calls[{idx}]", depth=0, is_callback=False)
            results.append((call_spec["export"], st, val))
        self.ffi_tape.verify_complete()
        return results

    def call(self, name, args, depth):
        if name in {"read_stdin", "write_stdout", "write_stderr"}:
            return (True, self.call_io(name, args[0]))
        if name in self.checker.host:
            return (True, self.host_services.call(self, name, args))
        sig = self.signatures[name]
        if sig.get("extern_kind") == "import":
            return self.call_foreign_import(name, sig, args, depth)
        self.check_depth(depth)
        fn = self.functions[name]
        env = [{}]
        for p, ty, value in zip(fn["params"], sig["params"], args):
            env[0][p["name"]] = Cell(value, ty, False)
        try:
            self.run_block(fn["body"], env, depth)
        except ReturnFlow as ret:
            self.cleanup_env(env)
            return (True, ret.value)
        except FailFlow as failure:
            self.cleanup_env(env)
            if sig["error"] is None:
                raise AssertionError("checked non-fallible function failed")
            return (False, failure.error_type, failure.value)
        except (ResourceFailure, Trap, TapeError):
            self.cleanup_env(env)
            raise
        raise AssertionError("checked function fell off its end")

    def check_depth(self, depth):
        if self.profile == "bounded" and depth > MAX_DEPTH:
            raise Trap("STACK_LIMIT")
        if self.profile == "general" and self.checker.library_mode and depth > 16384:
            raise Trap("STACK_LIMIT")
        if self.call_budget is not None and depth > self.call_budget:
            raise ResourceFailure("the injected budget of active calls is exhausted")

    def eval_call(self, call, env, depth):
        args = []
        moves = []
        param_types = self.signatures[call["name"]]["params"]
        for arg, pty in zip(call["args"], param_types):
            if arg["expr"]["k"] == "string":
                payload = arg["expr"]["value"]
                args.append(SliceView(payload, 0, len(payload), "u8", False))
            elif arg["expr"]["k"] == "slice":
                args.append(self.eval_slice(arg["expr"], env, depth, arg["mut"]))
            elif isinstance(pty, tuple) and pty[0] == "own":
                expr = arg["expr"]
                cell = self.lookup(env, expr["name"])
                args.append(cell.value)
                moves.append(cell)
            else:
                args.append(self.eval_expr(arg["expr"], env, depth))
        # Owned arguments move atomically when the call begins, after every
        # argument has completed successfully.
        for cell in moves:
            cell.value = None
        return self.call(call["name"], args, depth + 1)

    def array_length(self, cell):
        value = cell.value
        if isinstance(value, SliceView):
            return value.hi - value.lo
        return len(value)

    def drop_cell(self, cell):
        if isinstance(cell.type, tuple) and cell.type[0] == "own" and cell.value is not None:
            buf = cell.value
            if not isinstance(buf, Buffer):
                raise AssertionError("owned slot does not contain a Buffer")
            if buf.storage is not None:
                self.used -= buf.byte_size
                buf.storage = None
            cell.value = None

    def cleanup_env(self, env):
        for scope in reversed(env):
            for cell in scope.values():
                if isinstance(cell.type, tuple):
                    self.drop_cell(cell)

    def eval_alloc(self, expr, env, depth):
        # The value is evaluated once before the length, including at length 0.
        value = self.eval_expr(expr["value"], env, depth)
        length = self.eval_expr(expr["length"], env, depth)
        return self.allocate(value, length, self.expr_types[id(expr)][1])

    def allocate(self, value, length, elem):
        if length < 0:
            raise Trap("BOUNDS")
        size = self.checker.type_sizes[elem]
        byte_size = length * size
        if self.profile == "bounded":
            if byte_size > HEAP_CAPACITY - self.used:
                raise AllocFailure()
        else:
            # The host's actual addressable byte range is a physical limit, not
            # a general-profile language ceiling. The optional budget is an
            # injected resource limit used for deterministic conformance cases.
            if byte_size > sys.maxsize:
                raise AllocFailure()
            if self.allocation_budget_bytes is not None and (
                    self.used > self.allocation_budget_bytes or
                    byte_size > self.allocation_budget_bytes - self.used):
                raise AllocFailure()
        try:
            result = Buffer(elem, value, length, size, is_struct=elem in self.checker.structs)
        except (MemoryError, OverflowError) as exc:
            if self.profile == "general":
                raise AllocFailure() from exc
            raise ResourceFailure("host could not provide abstract-heap memory") from exc
        self.used += byte_size
        return result

    def move_owned_expr(self, expr, env, depth):
        if expr["k"] == "name":
            cell = self.lookup(env, expr["name"])
            value = cell.value
            cell.value = None
            return value
        return self.eval_expr(expr, env, depth)

    def source_view(self, base, env):
        cell = self.lookup(env, base["name"])
        if isinstance(cell.value, SliceView):
            view = cell.value
            return view.root, view.lo, view.hi, view.elem, view.writable
        value = cell.value
        elem = cell.type[2] if cell.type[0] == "array" else cell.type[1]
        return cell, 0, len(value), elem, cell.mutable

    def eval_slice(self, e, env, depth, want_mut):
        root, base_lo, base_hi, elem, source_writable = self.source_view(e["base"], env)
        base_len = base_hi - base_lo
        if e["lo"] is None:
            lo, hi = 0, base_len
        else:
            lo = self.eval_expr(e["lo"], env, depth)
            hi = self.eval_expr(e["hi"], env, depth)
            if lo < 0 or lo > hi or hi > base_len:
                raise Trap("BOUNDS")
        writable = bool(want_mut and source_writable)
        return SliceView(root, base_lo + lo, base_lo + hi, elem, writable)

    def index_location(self, base_name, index, env):
        cell = self.lookup(env, base_name)
        if isinstance(cell.value, SliceView):
            view = cell.value
            length = view.hi - view.lo
            if index < 0 or index >= length:
                raise Trap("BOUNDS")
            return view.root, view.lo + index
        value = cell.value
        if index < 0 or index >= len(value):
            raise Trap("BOUNDS")
        return cell, index

    def eval_expr(self, e, env, depth):
        # The kinds are mutually exclusive, so their order only matters for speed: the most frequent come first, with
        # `lookup`, `copy_value` and `checked` written out where they would do nothing but return.
        k = e["k"]
        if k == "name":
            name = e["name"]
            for scope in reversed(env):
                cell = scope.get(name)
                if cell is not None:
                    break
            else:
                raise AssertionError(f"unbound name after checking: {name}")
            ty = self.expr_types[id(e)]
            if ty in self.checker.structs:
                return self.copy_value(ty, cell.value)
            return cell.value
        if k == "int":
            value = e.get("exact")  # converted once per literal
            if value is None:
                value = e["exact"] = literal_value(e["text"])
            return value
        if k == "bin":
            op = e["op"]
            left = self.eval_expr(e["left"], env, depth)
            if op == "&&":
                return bool(left) and bool(self.eval_expr(e["right"], env, depth))
            if op == "||":
                return bool(left) or bool(self.eval_expr(e["right"], env, depth))
            right = self.eval_expr(e["right"], env, depth)
            if op == "==":
                return left == right
            if op == "!=":
                return left != right
            if op == "<":
                return left < right
            if op == "<=":
                return left <= right
            if op == ">":
                return left > right
            if op == ">=":
                return left >= right
            ty = self.expr_types[id(e)]
            if op == "+" or op == "-" or op == "*":
                value = left + right if op == "+" else left - right if op == "-" else left * right
                limits = FIXED_RANGES.get(ty)
                if limits is not None and limits[0] <= value <= limits[1]:
                    return value
                return self.checked(value, ty)
            if op == "/" or op == "%":
                quotient = self.div_trunc(left, right)
                quotient = self.checked(quotient, ty)
                if op == "/":
                    return quotient
                return left - quotient * right
            if op == "&":
                return left & right
            if op == "|":
                return left | right
            if op == "^":
                return left ^ right
            bits = UNSIGNED_BITS[ty]
            if right >= bits:
                raise Trap("OVERFLOW")
            if op == "<<":
                result = left << right
                if result > (1 << bits) - 1:
                    raise Trap("OVERFLOW")
                return result
            if op == ">>":
                return left >> right
            raise AssertionError(f"unknown operator {op}")
        if k == "index":
            index = self.eval_expr(e["index"], env, depth)
            cell, at = self.index_location(e["base"]["name"], index, env)
            value = cell[at] if isinstance(cell, bytes) else cell.value[at]
            ty = self.expr_types[id(e)]
            if ty in self.checker.structs:
                return self.copy_value(ty, value)
            return value
        if k == "char":
            return e["value"]
        if k == "string":
            raise AssertionError("string literal evaluated outside a direct call argument")
        if k == "bool":
            return e["value"]
        if k == "paren":
            return self.eval_expr(e["expr"], env, depth)
        if k == "variant":
            decl = self.checker.errors.get(e["error"]) or self.checker.enums[e["error"]]
            for v in decl["variants"]:
                if v["name"] == e["name"]:
                    return (parse_small_integer(v["raw"], 255) if "raw" in v else v["ordinal"])
            raise AssertionError("missing checked variant")
        if k == "field":
            base = self.eval_expr(e["base"], env, depth)
            return self.copy_value(self.expr_types[id(e)], base[e["name"]])
        if k == "struct-lit":
            values = {}
            fields = {field["name"]: field for field in self.checker.structs[e["name"]]["fields"]}
            for field_init in e["fields"]:
                field = fields[field_init["name"]]
                values[field_init["name"]] = self.copy_value(
                    field["resolved_type"], self.eval_expr(field_init["expr"], env, depth))
            return values
        if k == "un":
            value = self.eval_expr(e["expr"], env, depth)
            ty = self.expr_types[id(e)]
            if e["op"] == "-":
                return self.checked(-value, ty)
            if e["op"] == "!":
                return not value
            return ((1 << UNSIGNED_BITS[ty]) - 1) - value
        if k == "cast":
            value = self.eval_expr(e["expr"], env, depth)
            limits = FIXED_RANGES.get(e["target"])
            if limits is not None and limits[0] <= value <= limits[1]:
                return value
            return self.checked(value, e["target"])
        if k == "call":
            ok, *result = self.eval_call(e, env, depth)
            if not ok:
                raise AssertionError("unconsumed fallible call passed static checking")
            return result[0]
        if k == "try":
            target = e["call"]
            if target["k"] == "alloc":
                try:
                    return self.eval_alloc(target, env, depth)
                except AllocFailure:
                    raise FailFlow("Alloc", 1)
            ok, *result = self.eval_call(target, env, depth)
            if ok:
                return result[0]
            raise FailFlow(result[0], result[1])
        if k == "alloc":
            return self.eval_alloc(e, env, depth)
        if k == "len":
            cell = self.lookup(env, e["expr"]["name"])
            return self.array_length(cell)
        if k == "slice":
            return self.eval_slice(e, env, depth, False)
        if k == "array":
            elem = self.expr_types[id(e)][2]
            return [self.copy_value(elem, self.eval_expr(v, env, depth)) for v in e["values"]]
        if k == "array-repeat":
            value = self.eval_expr(e["value"], env, depth)
            elem = self.expr_types[id(e)][2]
            return [self.copy_value(elem, value) for _ in range(e["count"])]
        raise AssertionError(f"unknown expression kind {k}")

    def run_block(self, body, env, depth, initial=None):
        env.append({} if initial is None else initial)
        try:
            for s in body:
                self.run_stmt(s, env, depth)
        finally:
            for cell in env[-1].values():
                if isinstance(cell.type, tuple):
                    self.drop_cell(cell)
            env.pop()

    def run_stmt(self, s, env, depth):
        k = s["k"]
        if k == "let":
            ty = self.expr_types[id(s["expr"])]
            value = (self.move_owned_expr(s["expr"], env, depth)
                     if isinstance(ty, tuple) and ty[0] == "own"
                     else self.eval_expr(s["expr"], env, depth))
            env[-1][s["name"]] = Cell(value, ty, s["mut"])
            return
        if k == "let-else":
            if s["call"]["k"] == "alloc":
                try:
                    result = [self.eval_alloc(s["call"], env, depth)]
                    ok = True
                except AllocFailure:
                    ok, result = False, ["Alloc", 1]
            else:
                ok, *result = self.eval_call(s["call"], env, depth)
            if ok:
                ty = self.expr_types[id(s["call"])]
                env[-1][s["name"]] = Cell(result[0], ty, s["mut"])
            else:
                err_type, err_value = result
                self.run_block(s["otherwise"], env, depth,
                               {s["errname"]: Cell(err_value, err_type, False)})
                raise AssertionError("checked let-else error block completed normally")
            return
        if k == "set":
            cell = self.lookup(env, s["name"])
            value = (self.move_owned_expr(s["expr"], env, depth)
                     if isinstance(cell.type, tuple) and cell.type[0] == "own"
                     else self.eval_expr(s["expr"], env, depth))
            cell.value = value
            return
        if k == "set-index":
            index = self.eval_expr(s["index"], env, depth)
            value = self.eval_expr(s["expr"], env, depth)
            cell, at = self.index_location(s["name"], index, env)
            cell.value[at] = value
            return
        if k == "set-field":
            index = None if s["index"] is None else self.eval_expr(s["index"], env, depth)
            value = self.eval_expr(s["expr"], env, depth)
            root_cell = self.lookup(env, s["name"])
            field_ty = root_cell.type
            if s["index"] is not None:
                field_ty = field_ty[2] if field_ty[0] == "array" else field_ty[1]
                target_cell, at = self.index_location(s["name"], index, env)
                sequence = target_cell.value
                target = sequence.get_ref(at) if isinstance(sequence, Buffer) else sequence[at]
            else:
                target = root_cell.value
            for field_index, field_name in enumerate(s["fields"]):
                field = next(field for field in self.checker.structs[field_ty]["fields"]
                             if field["name"] == field_name)
                field_ty = field["resolved_type"]
                if field_index + 1 < len(s["fields"]):
                    target = target[field_name]
            target[s["fields"][-1]] = self.copy_value(field_ty, value)
            return
        if k == "if":
            if self.eval_expr(s["cond"], env, depth):
                self.run_block(s["then"], env, depth)
            elif s["else"] is not None:
                self.run_stmt(s["else"], env, depth)
            return
        if k == "for":
            lo = self.eval_expr(s["lo"], env, depth)
            hi = self.eval_expr(s["hi"], env, depth)
            for i in range(lo, hi):
                env.append({s["name"]: Cell(i, "i64", False)})
                try:
                    try:
                        self.run_block(s["body"], env, depth)
                    except ContinueFlow:
                        pass
                    except BreakFlow:
                        break
                finally:
                    env.pop()
            return
        if k == "while":
            while self.eval_expr(s["cond"], env, depth):
                try:
                    self.run_block(s["body"], env, depth)
                except ContinueFlow:
                    continue
                except BreakFlow:
                    break
            return
        if k == "loop":
            while True:
                try:
                    self.run_block(s["body"], env, depth)
                except ContinueFlow:
                    continue
                except BreakFlow:
                    break
            return
        if k == "break":
            raise BreakFlow()
        if k == "continue":
            raise ContinueFlow()
        if k == "match":
            value = self.eval_expr(s["expr"], env, depth)
            selected = None
            fallback = None
            for arm in s["arms"]:
                if arm["else"]:
                    fallback = arm
                elif any(pattern["resolved_value"] == value for pattern in arm["patterns"]):
                    selected = arm
                    break
            if selected is None:
                selected = fallback
            if selected is None:
                raise AssertionError("checked match had no selected arm")
            self.run_block(selected["body"], env, depth)
            return
        if k == "return":
            value = (self.move_owned_expr(s["expr"], env, depth)
                     if isinstance(self.expr_types[id(s["expr"])], tuple)
                     and self.expr_types[id(s["expr"])][0] == "own"
                     else self.eval_expr(s["expr"], env, depth))
            raise ReturnFlow(value)
        if k == "fail":
            value = self.eval_expr(s["expr"], env, depth)
            raise FailFlow(self.expr_types[id(s["expr"])], value)
        if k == "do":
            expr = s["expr"]
            if expr["k"] == "try":
                ok, *result = self.eval_call(expr["call"], env, depth)
                if not ok:
                    raise FailFlow(result[0], result[1])
            else:
                self.eval_expr(expr, env, depth)
            return
        if k == "drop":
            self.drop_cell(self.lookup(env, s["name"]))
            return
        if k == "block":
            self.run_block(s["body"], env, depth)
            return
        raise AssertionError(f"unknown statement kind {k}")

    def evaluate(self):
        ok, *result = self.call("main", [], 1)
        if not ok:
            raise AssertionError("main cannot be fallible")
        if self.ffi_tape is not None:
            self.ffi_tape.verify_complete()
        return result[0]


class TooDeep(Exception):
    """The program nests further than a prepared function may; the tree walker runs it."""


class PreparedEvaluator(Evaluator):
    """The same evaluator with each function prepared once instead of walked on every step.

    `Evaluator` above is the definition. It looks up every name and every node kind each time a node runs,
    which made it the largest cost in CI (docs/qualification/v010/ci-r5/PERFORMANCE-MODEL.md). Here each
    checked Baglang function is written out once as a Python function that does the same steps in the same
    order: names become Python locals, and types, limits and kinds are settled beforehand because the checker
    fixed them. Traps, allocation, division, calls to the host and the depth limits stay in the shared methods.

    It takes the parser's tree and the checker's types, nothing from the compiler. A program that nests
    deeper than Python allows is left to the tree walker (`TooDeep`). `--engine tree` always uses the tree
    walker, and tools/ci/r1/test_evaluator_engines.py requires both to agree.
    """
    MAX_INDENT = 60   # Python: 100 levels of indentation
    MAX_NESTED = 15   # Python: 20 statically nested loops and `try` blocks
    MAX_PARENS = 180  # Python: 200 open parentheses. Refused before any text is built (review R5-D-02)
    MAX_ELIF = 300    # an `elif` chain is recursive inside Python's compiler

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.space = {"Cell": Cell, "SliceView": SliceView, "FailFlow": FailFlow, "AllocFailure": AllocFailure,
                      "check_depth": self.check_depth, "checked": self.checked, "bounds": self.p_bounds,
                      "overflow": self.p_overflow, "quotient": self.p_quotient, "remainder": self.p_remainder,
                      "shl": self.p_shl, "shr": self.p_shr, "allocate": self.allocate, "try_allocate": self.p_try_allocate,
                      "drop_cell": self.p_drop, "move": self.p_move, "call_any": self.p_call_any,
                      "sequence": self.p_sequence, "slice_of": self.p_slice, "element_ref": self.p_element_ref,
                      "repeat": self.p_repeat}
        self.constants = 0
        parts = []
        try:
            for struct in self.checker.structs.values():
                parts.append(self.copier(struct))
            for name, fn in self.functions.items():
                if fn.get("body") is not None and self.signatures[name].get("extern_kind") != "import":
                    parts.append(self.function(name, fn))
            self.source = "\n".join(parts)
            exec(compile(self.source, "<prepared>", "exec"), self.space)
        except (SyntaxError, MemoryError, RecursionError, OverflowError) as exc:
            raise TooDeep(str(exc)) from exc

    # ---- run-time helpers
    @staticmethod
    def p_bounds():
        raise Trap("BOUNDS")

    @staticmethod
    def p_overflow():
        raise Trap("OVERFLOW")

    def p_quotient(self, left, right, ty):
        return self.checked(self.div_trunc(left, right), ty)

    def p_remainder(self, left, right, ty):
        return left - self.checked(self.div_trunc(left, right), ty) * right

    @staticmethod
    def p_shl(left, right, bits):
        if right >= bits:
            raise Trap("OVERFLOW")
        result = left << right
        if result > (1 << bits) - 1:
            raise Trap("OVERFLOW")
        return result

    @staticmethod
    def p_shr(left, right, bits):
        if right >= bits:
            raise Trap("OVERFLOW")
        return left >> right

    def p_try_allocate(self, value, length, elem):
        try:
            return self.allocate(value, length, elem)
        except AllocFailure:
            raise FailFlow("Alloc", 1)

    def p_drop(self, cell):
        if cell is not None:  # None: its `let` was never reached
            self.drop_cell(cell)

    @staticmethod
    def p_move(*cells):
        """Owned arguments move together, after the last argument has completed."""
        for cell in cells:
            cell.value = None

    def p_call_any(self, name, depth, args, _moved=None):
        """A built-in, a host primitive or a foreign import."""
        ok, *result = self.call(name, args, depth)
        if not ok:
            raise FailFlow(result[0], result[1])
        return result[0]

    @staticmethod
    def p_sequence(view):
        """What a slice parameter's elements are read from while its function runs."""
        root = view.root
        if isinstance(root, bytes):
            return root
        value = root.value
        if isinstance(value, Buffer) and not isinstance(value.storage, dict):
            return value.storage
        return value

    @staticmethod
    def p_slice(root, base_lo, base_len, elem, writable, lo, hi):
        if lo < 0 or lo > hi or hi > base_len:
            raise Trap("BOUNDS")
        return SliceView(root, base_lo + lo, base_lo + hi, elem, writable)

    @staticmethod
    def p_repeat(copier, value, count):
        return [copier(value) for _ in range(count)]

    @staticmethod
    def p_element_ref(sequence, at):
        return sequence.get_ref(at) if isinstance(sequence, Buffer) else sequence[at]

    def call(self, name, args, depth):
        prepared = self.space.get("f_" + name)
        if prepared is None:
            return super().call(name, args, depth)
        try:
            return (True, prepared(depth, *args))
        except FailFlow as failure:
            if self.signatures[name]["error"] is None:
                raise AssertionError("checked non-fallible function failed")
            return (False, failure.error_type, failure.value)

    # ---- preparation
    def is_struct(self, ty):
        return isinstance(ty, str) and ty in self.checker.structs

    @staticmethod
    def in_cell(ty):
        """Arrays and owned buffers can be borrowed, so they keep a Cell; every other value is a plain local."""
        return isinstance(ty, tuple) and ty[0] in ("array", "own")

    @staticmethod
    def is_kind(ty, kind):
        return isinstance(ty, tuple) and ty[0] == kind

    def constant(self, value):
        self.constants += 1
        self.space[f"K{self.constants}"] = value
        return f"K{self.constants}"

    def temp(self):
        self.temps += 1
        return f"t{self.temps}"

    def copier(self, struct):
        fields = ", ".join(f"{f['name']!r}: " + self.copied(f"s[{f['name']!r}]", f["resolved_type"])
                           for f in struct["fields"])
        return f"def copy_{struct['name']}(s):\n return {{{fields}}}\n"

    def copied(self, text, ty):
        return f"copy_{ty}({text})" if self.is_struct(ty) else text

    def line(self, indent, text):
        if indent > self.MAX_INDENT:
            raise TooDeep("indentation")
        self.lines.append(" " * indent + text)

    def declare(self, name, ty):
        self.names += 1
        self.scopes[-1][name] = (f"v{self.names}", ty)
        return f"v{self.names}"

    def find(self, name):
        for scope in reversed(self.scopes):
            if name in scope:
                return scope[name]
        raise AssertionError(f"unbound name after checking: {name}")

    def bind_slice(self, indent, var):
        self.line(indent, f"{var}_s = sequence({var}); {var}_lo = {var}.lo; {var}_n = {var}.hi - {var}.lo")

    def store(self, indent, var, ty, text, mutable):
        """A new binding: `text` is evaluated before the name exists."""
        self.line(indent, f"{var} = Cell({text}, {ty!r}, {mutable!r})" if self.in_cell(ty) else f"{var} = {text}")
        if self.is_kind(ty, "slice"):
            self.bind_slice(indent, var)

    def function(self, name, fn):
        sig = self.signatures[name]
        self.lines, self.names, self.temps, self.scopes = [], 0, 0, [{}]
        params = [(self.declare(p["name"], ty), ty) for p, ty in zip(fn["params"], sig["params"])]
        moved = ", moved=None" if any(self.is_kind(ty, "own") for _, ty in params) else ""
        self.line(0, f"def f_{name}(d{''.join(', ' + var for var, _ in params)}{moved}):")
        self.line(1, "check_depth(d)")
        for var, ty in params:
            self.store(1, var, ty, var, False)
        owned = [var for var, ty in params if self.is_kind(ty, "own")]
        indent = 1
        if owned:
            self.line(1, "try:")
            indent = 2
        self.block(indent, fn["body"], len(owned) > 0)
        self.line(indent, "raise AssertionError('checked function fell off its end')")
        if owned:
            self.line(1, "finally:")
            for var in owned:
                self.line(2, f"drop_cell({var})")
        return "\n".join(self.lines) + "\n"

    def owner_declared(self, stmt):
        if stmt["k"] == "let":
            return self.is_kind(self.expr_types[id(stmt["expr"])], "own")
        return stmt["k"] == "let-else" and self.is_kind(self.expr_types[id(stmt["call"])], "own")

    def block(self, indent, body, nested, scope=None):
        """A block's owned bindings are dropped on every way out of it."""
        self.scopes.append({} if scope is None else scope)
        owners = any(self.owner_declared(s) for s in body)
        if nested > self.MAX_NESTED:
            raise TooDeep("nested blocks")
        if owners:
            at = len(self.lines)
            self.line(indent, "try:")
            for s in body:
                self.stmt(indent + 1, s, nested + 1)
            declared = [var for var, ty in self.owned_here]
            self.lines[at:at] = [" " * indent + " = ".join(declared) + " = None"]
            self.line(indent, "finally:")
            for var in declared:
                self.line(indent + 1, f"drop_cell({var})")
        else:
            self.line(indent, "pass")
            for s in body:
                self.stmt(indent, s, nested)
        self.scopes.pop()

    @property
    def owned_here(self):
        return [(var, ty) for var, ty in self.scopes[-1].values() if self.is_kind(ty, "own")]

    def value(self, e):
        """An expression whose owned result moves out of the name it stands for."""
        if e["k"] == "name" and self.is_kind(self.expr_types[id(e)], "own"):
            var, _ = self.find(e["name"])
            return f"({var}.value, move({var}))[0]"
        return self.expr(e)

    def stmt(self, indent, s, nested):
        k = s["k"]
        if k == "let":
            ty = self.expr_types[id(s["expr"])]
            text = self.value(s["expr"])
            self.store(indent, self.declare(s["name"], ty), ty, text, s["mut"])
        elif k == "let-else":
            call = s["call"]
            if call["k"] == "alloc":
                value, length = self.temp(), self.temp()
                self.line(indent, f"{value} = {self.expr(call['value'])}")
                self.line(indent, f"{length} = {self.expr(call['length'])}")
                run = f"allocate({value}, {length}, {self.expr_types[id(call)][1]!r})"
            else:
                args, moves = self.arguments(call)
                temps = [self.temp() for _ in args]
                for var, text in zip(temps, args):
                    self.line(indent, f"{var} = {text}")
                run = self.invoke(call["name"], temps, moves)
            result, failure = self.temp(), self.temp()
            self.line(indent, f"{failure} = None")
            self.line(indent, "try:")
            self.line(indent + 1, f"{result} = {run}")
            self.line(indent, "except AllocFailure:")
            self.line(indent + 1, f"{failure} = ('Alloc', 1)")
            self.line(indent, "except FailFlow as failed:")
            self.line(indent + 1, f"{failure} = (failed.error_type, failed.value)")
            self.line(indent, f"if {failure} is not None:")
            self.names += 1
            errvar = f"v{self.names}"
            self.line(indent + 1, f"{errvar} = {failure}[1]")
            self.block(indent + 1, s["otherwise"], nested, {s["errname"]: (errvar, None)})
            self.line(indent + 1, "raise AssertionError('checked let-else error block completed normally')")
            ty = self.expr_types[id(call)]
            self.store(indent, self.declare(s["name"], ty), ty, result, s["mut"])
        elif k == "set":
            var, ty = self.find(s["name"])
            if self.in_cell(ty):
                value = self.temp()
                self.line(indent, f"{value} = {self.value(s['expr'])}")
                self.line(indent, f"{var}.value = {value}")
            else:
                self.line(indent, f"{var} = {self.expr(s['expr'])}")
                if self.is_kind(ty, "slice"):
                    self.bind_slice(indent, var)
        elif k == "set-index":
            at, value = self.temp(), self.temp()
            self.line(indent, f"{at} = {self.expr(s['index'])}")
            self.line(indent, f"{value} = {self.expr(s['expr'])}")
            sequence, offset, length, _ = self.elements(s["name"])
            self.line(indent, f"if {at} < 0 or {at} >= {length}: bounds()")
            self.line(indent, f"{sequence}[{offset}{at}] = {value}")
        elif k == "set-field":
            at, value = self.temp(), self.temp()
            if s["index"] is not None:
                self.line(indent, f"{at} = {self.expr(s['index'])}")
            self.line(indent, f"{value} = {self.expr(s['expr'])}")
            target = self.find(s["name"])[0]
            if s["index"] is not None:
                sequence, offset, length, _ = self.elements(s["name"])
                self.line(indent, f"if {at} < 0 or {at} >= {length}: bounds()")
                target = f"element_ref({sequence}, {offset}{at})"
            path = "".join(f"[{field!r}]" for field in s["fields"])
            self.line(indent, f"{target}{path} = {value}")
        elif k == "if":
            word, links = "if", 0
            while True:
                self.line(indent, f"{word} {self.expr(s['cond'])}:")
                self.block(indent + 1, s["then"], nested)
                other = s["else"]
                if other is None:
                    break
                if other["k"] != "if":
                    self.line(indent, "else:")
                    self.stmt(indent + 1, other, nested)
                    break
                word, s, links = "elif", other, links + 1
                if links > self.MAX_ELIF:
                    raise TooDeep("else-if chain")
        elif k == "for":
            lo, hi = self.expr(s["lo"]), self.expr(s["hi"])
            self.scopes.append({})
            var = self.declare(s["name"], "i64")
            self.line(indent, f"for {var} in range({lo}, {hi}):")
            self.block(indent + 1, s["body"], nested + 1)
            self.scopes.pop()
        elif k == "while" or k == "loop":
            self.line(indent, f"while {self.expr(s['cond']) if k == 'while' else 'True'}:")
            self.block(indent + 1, s["body"], nested + 1)
        elif k == "break" or k == "continue":
            self.line(indent, k)
        elif k == "match":
            value, word, fallback = self.temp(), "if", None
            self.line(indent, f"{value} = {self.expr(s['expr'])}")
            if len(s["arms"]) > self.MAX_ELIF:
                raise TooDeep("match arms")
            for arm in s["arms"]:
                if arm["else"]:
                    fallback = arm
                    continue
                patterns = tuple(pattern["resolved_value"] for pattern in arm["patterns"])
                self.line(indent, f"{word} {value} in {self.constant(patterns)}:")
                self.block(indent + 1, arm["body"], nested)
                word = "elif"
            body = indent + 1
            if word == "if":
                self.line(indent, "if True:")
            else:
                self.line(indent, "else:")
            if fallback is None:
                self.line(body, "raise AssertionError('checked match had no selected arm')")
            else:
                self.block(body, fallback["body"], nested)
        elif k == "return":
            self.line(indent, f"return {self.value(s['expr'])}")
        elif k == "fail":
            self.line(indent, f"raise FailFlow({self.expr_types[id(s['expr'])]!r}, {self.expr(s['expr'])})")
        elif k == "do":
            self.line(indent, self.expr(s["expr"]))
        elif k == "drop":
            self.line(indent, f"drop_cell({self.find(s['name'])[0]})")
        elif k == "block":
            self.block(indent, s["body"], nested)
        else:
            raise AssertionError(f"unknown statement kind {k}")

    def elements(self, name):
        """(sequence, offset prefix, length, element type) of an indexable name."""
        var, ty = self.find(name)
        if self.is_kind(ty, "slice"):
            return f"{var}_s", f"{var}_lo + ", f"{var}_n", ty[1]
        if self.is_kind(ty, "own"):
            storage = f"{var}.value" if self.is_struct(ty[1]) else f"{var}.value.storage"
            return storage, "", f"{var}.value.count", ty[1]
        return f"{var}.value", "", f"len({var}.value)", ty[2]

    def slice_text(self, e, want_mut):
        var, ty = self.find(e["base"]["name"])
        if self.is_kind(ty, "slice"):
            root, lo, length, elem = f"{var}.root", f"{var}_lo", f"{var}_n", ty[1]
            writable = f"{var}.writable" if want_mut else "False"
        else:
            root, lo, length = var, "0", f"len({var}.value)"
            elem = ty[2] if ty[0] == "array" else ty[1]
            writable = f"{var}.mutable" if want_mut else "False"
        if e["lo"] is None:
            return f"SliceView({root}, {lo}, {lo} + {length}, {elem!r}, {writable})"
        return f"slice_of({root}, {lo}, {length}, {elem!r}, {writable}, {self.expr(e['lo'])}, {self.expr(e['hi'])})"

    def arguments(self, call):
        args, moves = [], []
        for arg, ty in zip(call["args"], self.signatures[call["name"]]["params"]):
            e = arg["expr"]
            if e["k"] == "string":
                args.append(f"SliceView({self.constant(e['value'])}, 0, {len(e['value'])}, 'u8', False)")
            elif e["k"] == "slice":
                args.append(self.slice_text(e, arg["mut"]))
            elif self.is_kind(ty, "own"):
                var = self.find(e["name"])[0]
                args.append(f"{var}.value")
                moves.append(var)
            else:
                args.append(self.expr(e))
        return args, moves

    def invoke(self, name, args, moves):
        moved = [f"move({', '.join(moves)})"] if moves else []
        fn = self.functions.get(name)
        if fn is not None and fn.get("body") is not None and self.signatures[name].get("extern_kind") != "import":
            return f"f_{name}({', '.join(['d + 1'] + args + moved)})"
        return f"call_any({', '.join([repr(name), 'd + 1', '[' + ', '.join(args) + ']'] + moved)})"

    def ranged(self, text, ty):
        limits = FIXED_RANGES.get(ty)
        if limits is None:
            return f"checked({text}, {ty!r})"
        t = self.temp()
        return f"({t} if {limits[0]} <= ({t} := {text}) <= {limits[1]} else checked({t}, {ty!r}))"

    def expr(self, e):
        """One parenthesised Python expression with the same steps, left to right."""
        if e.get("depth", 0) > self.MAX_PARENS:
            raise TooDeep("expression")
        k = e["k"]
        if k == "name":
            var, ty = self.find(e["name"])
            return self.copied(f"{var}.value" if self.in_cell(ty) else var, self.expr_types[id(e)])
        if k == "int":
            value = literal_value(e["text"])
            return str(value) if value < 1 << 64 else self.constant(value)
        if k == "char" or k == "bool":
            return repr(e["value"])
        if k == "paren":
            return self.expr(e["expr"])
        if k == "bin":
            return self.binary(e)
        if k == "index":
            sequence, offset, length, elem = self.elements(e["base"]["name"])
            at = self.temp()
            text = f"({sequence}[{offset}{at}] if 0 <= ({at} := {self.expr(e['index'])}) < {length} else bounds())"
            if elem == "bool":
                return f"({text} != 0)"
            return self.copied(text, self.expr_types[id(e)])
        if k == "variant":
            decl = self.checker.errors.get(e["error"]) or self.checker.enums[e["error"]]
            for v in decl["variants"]:
                if v["name"] == e["name"]:
                    return str(parse_small_integer(v["raw"], 255) if "raw" in v else v["ordinal"])
            raise AssertionError("missing checked variant")
        if k == "field":
            return self.copied(f"{self.expr(e['base'])}[{e['name']!r}]", self.expr_types[id(e)])
        if k == "struct-lit":
            return "{" + ", ".join(f"{f['name']!r}: {self.expr(f['expr'])}" for f in e["fields"]) + "}"
        if k == "un":
            ty = self.expr_types[id(e)]
            if e["op"] == "-":
                return self.ranged(f"-{self.expr(e['expr'])}", ty)
            if e["op"] == "!":
                return f"(not {self.expr(e['expr'])})"
            return f"({(1 << UNSIGNED_BITS[ty]) - 1} - {self.expr(e['expr'])})"
        if k == "cast":
            return self.ranged(self.expr(e["expr"]), e["target"])
        if k == "call":
            args, moves = self.arguments(e)
            return self.invoke(e["name"], args, moves)
        if k == "try":
            target = e["call"]
            if target["k"] != "alloc":
                return self.expr(target)
            return (f"try_allocate({self.expr(target['value'])}, {self.expr(target['length'])}, "
                    f"{self.expr_types[id(target)][1]!r})")
        if k == "alloc":
            return f"allocate({self.expr(e['value'])}, {self.expr(e['length'])}, {self.expr_types[id(e)][1]!r})"
        if k == "len":
            var, ty = self.find(e["expr"]["name"])
            return f"{var}_n" if self.is_kind(ty, "slice") else f"len({var}.value)"
        if k == "slice":
            return self.slice_text(e, False)
        if k == "array":
            return f"[{', '.join(self.expr(v) for v in e['values'])}]"
        if k == "array-repeat":
            elem = self.expr_types[id(e)][2]
            if elem == "u8":  # one byte per element, not eight: conformance/b10/general/042 has 1.2 GB of live frames
                return f"(bytearray(({self.expr(e['value'])},)) * {e['count']})"
            if not self.is_struct(elem):
                return f"([{self.expr(e['value'])}] * {e['count']})"
            return f"repeat(copy_{elem}, {self.expr(e['value'])}, {e['count']})"
        raise AssertionError(f"unknown expression kind {k}")

    def binary(self, e):
        op, left, right = e["op"], self.expr(e["left"]), self.expr(e["right"])
        if op == "&&" or op == "||":
            return f"({left} {'and' if op == '&&' else 'or'} {right})"
        if op in ("==", "!=", "<", "<=", ">", ">=", "&", "|", "^"):
            return f"({left} {op} {right})"
        ty = self.expr_types[id(e)]
        if op in ("+", "-", "*"):
            return self.ranged(f"{left} {op} {right}", ty)
        if op == "/" or op == "%":
            return f"{'quotient' if op == '/' else 'remainder'}({left}, {right}, {ty!r})"
        if op == "<<" or op == ">>":
            return f"{'shl' if op == '<<' else 'shr'}({left}, {right}, {UNSIGNED_BITS[ty]})"
        raise AssertionError(f"unknown operator {op}")


def make_evaluator(engine, *args, **kwargs):
    if engine != "tree":
        try:
            return PreparedEvaluator(*args, **kwargs)
        except TooDeep as exc:
            if engine == "prepared":
                raise ResourceFailure(f"program cannot be prepared: {exc}") from exc
    return Evaluator(*args, **kwargs)


def dump_pattern(pattern):
    if pattern["k"] == "variant":
        return dump_expr(pattern)
    if pattern["k"] == "neg-pattern":
        return f"(neg {pattern['text']})"
    return dump_expr(pattern)


def dump_match_arm(arm):
    if arm["else"]:
        return f"(arm else {dump_block(arm['body'])})"
    patterns = " ".join(dump_pattern(p) for p in arm["patterns"])
    return f"(arm ({patterns}) {dump_block(arm['body'])})"


def check_program(items, allowed=frozenset(), ffi_allow=frozenset(), library_mode=False, lib_prefix=""):
    checker = Checker(items, allowed, ffi_allow=ffi_allow, library_mode=library_mode, lib_prefix=lib_prefix)
    checker.check()
    check_ownership(checker)
    return checker


# ---------------------------------------------------------------- driver
def write_all(stream, payload):
    if not payload:
        return
    try:
        pos = 0
        descriptor = stream.fileno()
        while pos < len(payload):
            try:
                written = os.write(descriptor, memoryview(payload)[pos:])
            except InterruptedError:
                continue
            if written <= 0:
                raise OSError("short write")
            pos += written
    except (OSError, AttributeError, MemoryError) as exc:
        raise ResourceFailure(f"host could not write output: {exc}") from exc


def plain_outcome(line):
    """B8-CORE §9.1: a program that is not an I/O program writes only its outcome line, to standard
    output. A closed pipe there is a host write failure (§7.5): exit 4, not Python's broken-pipe
    exit 120 (W5, D-18)."""
    try:
        sys.stdout.flush()
    except (OSError, ValueError) as exc:
        raise ResourceFailure(f"host could not write output: {exc}") from exc
    write_all(sys.stdout, line.encode("ascii"))


def report_resource_failure(message):
    try:
        write_all(sys.stderr, f"bageval: resource failure: {message}\n".encode())
    except (ResourceFailure, MemoryError):
        try:
            write_all(sys.stderr, b"bageval: resource failure\n")
        except (ResourceFailure, MemoryError):
            pass


class HostServices:
    """B8-CORE §4.9: the primitives against the real host (B-03). Categories follow
    ADR-0028 §4.7; a directory where a file is needed is INVALID on every host."""
    # 267 ERROR_DIRECTORY (a file used as a directory inside a path) is NOT_FOUND, as ENOTDIR is on
    # POSIX (W5, D-41).
    WIN = {2: 1, 3: 1, 267: 1, 5: 2, 32: 2, 80: 3, 183: 3, 87: 4, 123: 4, 161: 4, 206: 4, 4: 5, 8: 5, 39: 6, 112: 6,
           109: 7, 232: 7, 1: 8}

    def __init__(self):
        import errno as E
        self.posix = {E.ENOENT: 1, E.ENOTDIR: 1, E.EACCES: 2, E.EPERM: 2, E.EROFS: 2, E.EEXIST: 3,
                      E.EINVAL: 4, E.EISDIR: 4, E.ENAMETOOLONG: 4, E.EMFILE: 5, E.ENFILE: 5, E.EFBIG: 5,
                      E.ENOSPC: 6, E.EPIPE: 7, E.ENOTTY: 8}
        if hasattr(E, "EDQUOT"):
            self.posix[E.EDQUOT] = 6
        self.raw_saved = None
        self.win = None  # (width, height) while the headless window is open
        self.frames = 0
        self.queue = []
        self.tape = list(WINDOW_HOST["events"])

    def sys_window_open(self, ev, w, h, tv):
        if w <= 0 or h <= 0:
            return -4
        if w > 4096 or h > 4096 or self.win is not None:
            return -5
        title = self.view_bytes(ev, tv)
        if len(title) > 4096 or 0 in title:
            return -4
        try:
            title.decode("utf-8", errors="strict")
        except UnicodeDecodeError:
            return -4
        if WINDOW_HOST["frames"] is None:
            return -8
        self.win = (w, h)
        self.queue = []
        return 0

    def sys_window_present(self, ev, pv):
        if self.win is None or pv.hi - pv.lo != self.win[0] * self.win[1]:
            return -4
        data = b"".join(int(ev.slice_read(pv, k)).to_bytes(4, "little") for k in range(pv.hi - pv.lo))
        path = os.path.join(WINDOW_HOST["frames"], f"frame-{self.frames:05d}.bin")
        try:
            with open(path, "wb") as f:
                f.write(data)
        except OSError as exc:
            return self.category(exc)
        self.frames += 1
        return 0

    def sys_window_poll(self, ev, buf):
        deliver_pending(ev)  # delivers out first, as console_poll
        if self.win is None:
            return -4
        if self.tape:
            line = self.tape.pop(0).strip()
            for pair in filter(None, (p.strip() for p in line.split(";"))):
                kind, key = (int(x) for x in pair.split())
                if len(self.queue) < 256:
                    self.queue.append((kind, key))
        k = min((buf.hi - buf.lo) // 2, len(self.queue))
        for j in range(k):
            ev.slice_write(buf, 2 * j, self.queue[j][0])
            ev.slice_write(buf, 2 * j + 1, self.queue[j][1])
        del self.queue[:k]
        return k

    def sys_window_close(self, ev):
        if self.win is None:
            return -4
        self.win = None
        return 0

    def category(self, exc, path=None):
        if os.name == "nt" and getattr(exc, "winerror", None) is not None:
            k = self.WIN.get(exc.winerror, 9)
        else:
            k = self.posix.get(exc.errno, 9)
        if k in (2, 3) and path is not None and os.path.isdir(path):  # a directory is INVALID on every host
            return -4
        return -k

    @staticmethod
    def view_bytes(evaluator, view):
        return bytes(evaluator.slice_read(view, k) for k in range(view.hi - view.lo))

    def path(self, evaluator, view):
        raw = self.view_bytes(evaluator, view)
        if not 1 <= len(raw) <= 4096 or 0 in raw:
            return None
        # A path ending in a separator names a directory: INVALID on every host, for every
        # operation (B8-CORE §4.9.1; W5, D-41).
        if raw[-1:] == b"/" or (os.name == "nt" and raw[-1:] == b"\\"):
            return None
        if os.name == "nt":
            try:
                return raw.decode("utf-8", errors="strict")
            except UnicodeDecodeError:
                return None
        return raw

    def call(self, evaluator, name, args):
        return getattr(self, name)(evaluator, *args)

    def sys_file_size(self, ev, pv):
        p = self.path(ev, pv)
        if p is None:
            return -4
        try:
            st = os.stat(p)
        except OSError as exc:
            return self.category(exc, p)
        import stat as S
        return st.st_size if S.S_ISREG(st.st_mode) else -4

    def sys_file_read(self, ev, pv, off, buf):
        p = self.path(ev, pv)
        if p is None or off < 0:
            return -4
        if os.path.isdir(p):
            return -4
        want = buf.hi - buf.lo
        try:
            with open(p, "rb") as f:
                import stat as S
                st = os.fstat(f.fileno())
                if not S.S_ISREG(st.st_mode):
                    return -4
                # At or past the end the result is 0, whatever the host would say of seeking
                # there (B8-CORE §4.9.1; W5, D-09).
                if off >= st.st_size:
                    return 0
                f.seek(off)
                data = b""
                while len(data) < want:
                    chunk = f.read(want - len(data))
                    if not chunk:
                        break
                    data += chunk
        except OSError as exc:
            return self.category(exc, p)
        for k, v in enumerate(data):
            ev.slice_write(buf, k, v)
        return len(data)

    def sys_file_write(self, ev, pv, bv, mode):
        p = self.path(ev, pv)
        if p is None or mode not in (0, 1, 2):
            return -4
        data = self.view_bytes(ev, bv)
        try:
            with open(p, ("xb", "wb", "ab")[mode]) as f:
                f.write(data)
        except OSError as exc:
            return self.category(exc, p)
        return len(data)

    def sys_clock_ns(self, ev):
        import time
        return time.monotonic_ns()

    def sys_sleep_until_ns(self, ev, t):
        import time
        now = time.monotonic_ns()
        while now < t:
            time.sleep((t - now) / 1e9)
            now = time.monotonic_ns()
        return now

    def sys_console_raw(self, ev, on):
        if os.name == "nt":
            import ctypes
            k32 = ctypes.windll.kernel32
            h = k32.GetStdHandle(-10)
            mode = ctypes.c_uint32()
            if not k32.GetConsoleMode(h, ctypes.byref(mode)):
                return -8
            if not on:
                self.restore()
                return 0
            if self.raw_saved is None:
                self.raw_saved = mode.value
            k32.SetConsoleMode(h, self.raw_saved & ~0x7)  # PROCESSED, LINE, ECHO input
            return 0
        import termios
        try:
            t = termios.tcgetattr(0)
        except termios.error as exc:
            return -8 if exc.args and exc.args[0] == __import__("errno").ENOTTY else -9
        if not on:
            self.restore()
            return 0
        if self.raw_saved is None:
            self.raw_saved = [list(x) if isinstance(x, list) else x for x in t]
        t = [list(x) if isinstance(x, list) else x for x in self.raw_saved]
        t[0] &= ~(termios.ICRNL | termios.IXON | termios.BRKINT | termios.INPCK | termios.ISTRIP)
        t[3] &= ~(termios.ECHO | termios.ICANON | termios.ISIG | termios.IEXTEN)
        t[6][termios.VMIN] = 1
        t[6][termios.VTIME] = 0
        termios.tcsetattr(0, termios.TCSANOW, t)
        return 0

    def restore(self):
        """Every exit path: the console mode before the first raw call."""
        if self.raw_saved is None:
            return
        try:
            if os.name == "nt":
                import ctypes
                k32 = ctypes.windll.kernel32
                k32.SetConsoleMode(k32.GetStdHandle(-10), self.raw_saved)
            else:
                import termios
                termios.tcsetattr(0, termios.TCSANOW, self.raw_saved)
        except Exception:
            pass
        self.raw_saved = None

    def sys_console_poll(self, ev, buf):
        want = buf.hi - buf.lo
        if want == 0:
            return 0
        deliver_pending(ev)
        data = b""
        if os.name == "nt":
            import ctypes, msvcrt
            from ctypes import wintypes
            k32 = ctypes.windll.kernel32
            h = msvcrt.get_osfhandle(0)
            mode = ctypes.c_uint32()
            if k32.GetConsoleMode(h, ctypes.byref(mode)):
                while len(data) < want and msvcrt.kbhit():
                    c = msvcrt.getwch()
                    if 0 < ord(c) < 128:
                        data += c.encode()
            else:
                avail = wintypes.DWORD()
                if k32.GetFileType(h) == 3:  # FILE_TYPE_PIPE
                    if not k32.PeekNamedPipe(h, None, 0, None, ctypes.byref(avail), None):
                        return 0 if k32.GetLastError() == 109 else -9
                    n = min(avail.value, want)
                else:
                    n = want
                data = os.read(0, n) if n else b""
        else:
            import select
            ready, _, _ = select.select([0], [], [], 0)
            if ready:
                try:
                    data = os.read(0, want)
                except OSError as exc:
                    return self.category(exc)
        for k, v in enumerate(data):
            ev.slice_write(buf, k, v)
        return len(data)


def deliver_pending(evaluator):
    """B8-CORE §7.6: before a non-empty read, everything written so far reaches the host."""
    write_user_out(evaluator)
    pending = evaluator.err[evaluator.err_sent:]
    evaluator.err_sent = len(evaluator.err)
    write_all(sys.stderr, pending)


def write_user_out(evaluator):
    pending = evaluator.out[evaluator.out_sent:]
    evaluator.out_sent = len(evaluator.out)
    write_all(sys.stdout, pending)


def write_user_stderr(evaluator):
    pending = evaluator.err[evaluator.err_sent:]
    evaluator.err_sent = len(evaluator.err)
    write_all(sys.stderr, pending)
    if evaluator.err and evaluator.err[-1] != 0x0A:
        write_all(sys.stderr, b"\n")


def io_process_result(evaluator, outcome, status):
    try:
        write_user_out(evaluator)
    except ResourceFailure as exc:
        try:
            write_user_stderr(evaluator)
        except ResourceFailure:
            pass
        report_resource_failure(str(exc))
        return 4
    try:
        write_user_stderr(evaluator)
        write_all(sys.stderr, outcome.encode("ascii"))
    except (ResourceFailure, MemoryError) as exc:
        report_resource_failure(str(exc))
        return 4
    return status


def io_resource_failure(evaluator, message):
    try:
        write_user_out(evaluator)
    except ResourceFailure:
        pass
    try:
        write_user_stderr(evaluator)
    except ResourceFailure:
        pass
    report_resource_failure(message)
    return 4


# ---------------------------------------------------------------- modules
# docs/spec/MODULES.md, written from that text: tokens carry line and column
# here, so edits are found through a line table, and the flat text is assembled
# from a sorted edit list rather than while scanning.
MODULE_LIMIT = 4096
ITEM_KEYWORDS = {"fn", "struct", "enum", "error"}
BUILTIN_ITEMS = {"Alloc", "read_stdin", "write_stdout", "write_stderr"}


class ModuleSource:
    def __init__(self, name, path, data, is_root):
        self.name, self.path, self.data, self.is_root = name, path, data, is_root
        self.toks = lex(data)
        self.first_item = 0
        self.uses = {}         # alias -> (target, first token of the path)
        self.targets = set()
        self.pub = {}          # item -> declared with `pub`
        self.line_at = [0]
        for k, byte in enumerate(data):
            if byte == 0x0A:
                self.line_at.append(k + 1)

    def offset(self, tok):
        return self.line_at[tok.line - 1] + tok.col - 1

    def reject(self, tok, code, msg=""):
        err = Reject(code, tok.line, tok.col, msg)
        err.module, err.path = self.name, self.path
        raise err


def is_tok(tok, kind, text):
    return tok.kind == kind and tok.text == text


def double_colon_at(toks, i):
    if i + 1 >= len(toks):
        return False
    a, b = toks[i], toks[i + 1]
    return is_tok(a, "PUNCT", ":") and is_tok(b, "PUNCT", ":") and a.line == b.line and b.col == a.col + 1


def opens_item(toks, i, depth):
    return depth == 0 and (i == 0 or is_tok(toks[i - 1], "PUNCT", ";") or is_tok(toks[i - 1], "PUNCT", "}"))


def module_mode(toks):
    depth = 0
    for i, tok in enumerate(toks):
        if is_tok(tok, "PUNCT", "{"):
            depth += 1
        elif is_tok(tok, "PUNCT", "}"):
            depth -= 1
        elif tok.kind == "KW" and tok.text in ("use", "pub") and opens_item(toks, i, depth):
            return True
        elif double_colon_at(toks, i):
            return True
    return False


def good_module_segment(word):
    if not ("a" <= word[0] <= "z") or word.endswith("_") or "__" in word:
        return False
    return all("a" <= c <= "z" or "0" <= c <= "9" or c == "_" for c in word)


def check_name_token(mod, tok, what):
    if tok.kind == "KW" and (tok.text in RESERVED or tok.text in FORMER_RESERVED):
        mod.reject(tok, "P003", "reserved word")
    if tok.kind != "IDENT":
        mod.reject(tok, "P001", f"expected {what}")


def scan_use_declarations(mod):
    toks, i = mod.toks, 0
    while is_tok(toks[i], "KW", "use"):
        i += 1
        first, words = toks[i], []
        while True:
            check_name_token(mod, toks[i], "a module name")
            word = toks[i].text
            if not good_module_segment(word) or (not words and word == "main"):
                mod.reject(toks[i], "M006", "invalid module name")
            words.append(word)
            i += 1
            if not double_colon_at(toks, i):
                break
            i += 2
        alias = words[-1]
        if is_tok(toks[i], "KW", "as"):
            i += 1
            check_name_token(mod, toks[i], "an alias")
            if "__" in toks[i].text:
                mod.reject(toks[i], "M006", "reserved identifier")
            alias = toks[i].text
            i += 1
        if not is_tok(toks[i], "PUNCT", ";"):
            mod.reject(toks[i], "P001", "expected ;")
        target = "::".join(words)
        if not mod.is_root and target == mod.name:
            mod.reject(first, "M008", "a module may not use itself")
        if target in mod.targets or alias in mod.uses:
            mod.reject(first, "M002", "duplicate use")
        mod.targets.add(target)
        mod.uses[alias] = (target, first)
        i += 1
    mod.first_item = i


def scan_items(mod):
    toks, depth = mod.toks, 0
    for i in range(mod.first_item, len(toks) - 1):
        tok = toks[i]
        if tok.kind == "IDENT" and "__" in tok.text:
            mod.reject(tok, "M006", "reserved identifier")
        if is_tok(tok, "PUNCT", "{"):
            depth += 1
        elif is_tok(tok, "PUNCT", "}"):
            depth -= 1
        elif is_tok(tok, "KW", "use") and opens_item(toks, i, depth):
            mod.reject(tok, "P001", "use after the first item")
        elif is_tok(tok, "KW", "pub") and opens_item(toks, i, depth):
            following = toks[i + 1]
            if not (following.kind == "KW" and (following.text in ITEM_KEYWORDS or following.text == "extern")):
                mod.reject(following, "P001", "expected an item")
        if depth == 0 and tok.kind == "KW" and tok.text in ITEM_KEYWORDS and toks[i + 1].kind == "IDENT":
            name = toks[i + 1]
            if name.text == "main" and not mod.is_root:
                mod.reject(name, "M007", "main in a module")
            if name.text in BUILTIN_ITEMS:
                mod.reject(name, "T002", "built-in name")
            pub_direct = i > 0 and is_tok(toks[i - 1], "KW", "pub")
            pub_extern = (i >= 3 and is_tok(toks[i - 3], "KW", "pub")
                          and is_tok(toks[i - 2], "KW", "extern") and toks[i - 1].kind == "STR")
            mod.pub.setdefault(name.text, pub_direct or pub_extern)


def mangle(mod, item):
    if mod.is_root:
        return "main" if item == "main" else "main__" + item
    return mod.name.replace("::", "__") + "__" + item


def not_reference(toks, i, in_body):
    """MODULES §2: `alias::name` stands only where an item is referred to. Whether toks[i] (the alias)
    is instead a binding's name (after `let`, `for`, `else`, or a `mut` that is not `[]mut`) or, at a
    statement start in a function body, an assignment's place (followed by `=`, `[`, or `.` IDENT `=`).
    Either is P001 (W4, D-24). Same rule as compiler/src/modules.cpp not_reference."""
    if i == 0:
        return False
    prev = toks[i - 1]
    if any(is_tok(prev, "KW", w) for w in ("let", "for", "else")):
        return True
    if is_tok(prev, "KW", "mut") and not (i >= 2 and is_tok(toks[i - 2], "PUNCT", "]")):
        return True
    if not in_body or not any(is_tok(prev, "PUNCT", p) for p in (";", "{", "}")):
        return False
    nxt = toks[i + 4]
    if is_tok(nxt, "PUNCT", "=") or is_tok(nxt, "PUNCT", "["):
        return True
    return is_tok(nxt, "PUNCT", ".") and toks[i + 5].kind == "IDENT" and is_tok(toks[i + 6], "PUNCT", "=")


def module_edits(mod, by_name):
    """MODULES §5.2, §5.3: (begin, end, replacement) in source order."""
    toks, edits = mod.toks, []
    i = 0
    while i < mod.first_item:  # the `use` declarations
        start = toks[i]
        while not is_tok(toks[i], "PUNCT", ";"):
            i += 1
        edits.append((mod.offset(start), mod.offset(toks[i]) + 1, b""))
        i += 1
    depth, region, body_region = 0, None, None
    implicit_c_name = None
    # region: None at item level, else "sig", "head", "fn", "fields", "variants"
    i = mod.first_item
    last = len(toks) - 1
    while i < last:
        tok = toks[i]
        if double_colon_at(toks, i):
            mod.reject(tok, "P001", "stray ::")
        if region is None:
            if is_tok(tok, "KW", "pub") and opens_item(toks, i, depth):
                begin = mod.offset(tok)
                edits.append((begin, begin + 3, b""))
                i += 1
                continue
            if is_tok(tok, "KW", "fn"):
                region, body_region = "sig", "fn"
                if i >= mod.first_item + 2 and is_tok(toks[i - 2], "KW", "extern") and toks[i + 1].kind == "IDENT":
                    implicit_c_name = toks[i + 1]
            elif is_tok(tok, "KW", "struct"):
                region, body_region = "head", "fields"
            elif is_tok(tok, "KW", "enum") or is_tok(tok, "KW", "error"):
                region, body_region = "head", "variants"
        if depth == 0 and region == "sig":
            if is_tok(tok, "KW", "as"):
                implicit_c_name = None
            if implicit_c_name is not None and (is_tok(tok, "PUNCT", ";") or is_tok(tok, "PUNCT", "{")):
                pos = mod.offset(tok)
                edits.append((pos, pos, f' as "{implicit_c_name.text}"'.encode("ascii")))
                implicit_c_name = None
        if is_tok(tok, "PUNCT", ";") and depth == 0 and region == "sig":
            region = None
            i += 1
            continue
        if is_tok(tok, "PUNCT", "{"):
            if depth == 0 and region in ("sig", "head"):
                region = body_region
            depth += 1
        elif is_tok(tok, "PUNCT", "}"):
            depth -= 1
            if depth == 0:
                region = None
        elif tok.kind == "IDENT":
            before = toks[i - 1] if i > 0 else None
            if double_colon_at(toks, i + 1):
                member = toks[i + 3]
                # Grammar first (§2), then names (§4.2): a misplaced `::` is P001 whatever it names (W4, D-24).
                if (region == "variants" or (before is not None and (is_tok(before, "PUNCT", ".") or
                                             (before.kind == "KW" and before.text in ITEM_KEYWORDS)))
                        or not_reference(toks, i, False)):
                    mod.reject(toks[i + 1], "P001", ":: not allowed here")
                if member.kind != "IDENT":
                    mod.reject(member, "P001", "expected an item")
                if is_tok(toks[i + 4], "PUNCT", ":"):
                    mod.reject(toks[i + 4], "P001", ":: not allowed here")
                if not_reference(toks, i, region == "fn"):
                    mod.reject(toks[i + 1], "P001", ":: not allowed here")
                if tok.text not in mod.uses:
                    mod.reject(tok, "M003", "unknown alias")
                target = by_name[mod.uses[tok.text][0]]
                if member.text not in target.pub:
                    mod.reject(member, "M004", "no such item")
                if not target.pub[member.text]:
                    mod.reject(member, "M005", "private item")
                edits.append((mod.offset(tok), mod.offset(member) + len(member.text),
                              mangle(target, member.text).encode("ascii")))
                i += 4
                continue
            own = tok.text in mod.pub and not (before is not None and is_tok(before, "PUNCT", "."))
            if own and region != "variants":
                colon_next = is_tok(toks[i + 1], "PUNCT", ":")
                is_field = (region == "fields" and colon_next) or (
                    region == "fn" and colon_next and not (is_tok(before, "KW", "let") or is_tok(before, "KW", "mut")))
                if not is_field:
                    begin = mod.offset(tok)
                    edits.append((begin, begin + len(tok.text), mangle(mod, tok.text).encode("ascii")))
        i += 1
    return edits


class FlatProgram:
    def __init__(self):
        self.flat = bytearray()
        self.modules = []
        self.map = []  # (flat line, flat col, module index, line, col)

    def flat_position(self):
        line = self.flat.count(b"\n") + 1
        return line, len(self.flat) - (self.flat.rfind(b"\n") + 1) + 1

    def locate(self, line, col):
        flat_lines = self.flat.count(b"\n") + 1
        if line == flat_lines and col == 1 and self.map:
            # The end of the flat text, which ends with LF (§5.2). The root is last (§5.2), so this is
            # the end of the root file, where it is in that file (§7.3; W4, D-23).
            root = self.modules[self.map[-1][2]]
            return (root,) + source_position(root.data, len(root.data))
        if line >= flat_lines:  # past the elaborated text: a library appended after it
            return None
        best = None
        for entry in self.map:
            if (entry[0], entry[1]) > (line, col):
                break
            best = entry
        if best is None:
            return None
        module = self.modules[best[2]]
        return module, best[3] + line - best[0], best[4] + col - best[1] if best[0] == line else col


def source_position(data, offset):
    line = data.count(b"\n", 0, offset) + 1
    return line, offset - (data.rfind(b"\n", 0, offset) + 1) + 1


def elaborate(path, data, module_path):
    """A FlatProgram, or None if the file is not in module mode (MODULES §1)."""
    try:
        if not module_mode(lex(data)):
            return None
    except Reject:
        return None  # the ordinary pipeline reports it
    cut = path.rfind("/")
    if os.name == "nt":
        cut = max(cut, path.rfind("\\"))
    roots = [path[:cut + 1]] + [d if d[-1] in "/\\" else d + "/" for d in module_path if d]
    by_name, post_order = {}, []

    def load(name, file_path, bytes_read, is_root):
        try:
            mod = ModuleSource(name, file_path, bytes_read, is_root)
        except Reject as err:
            err.module, err.path = name, file_path
            raise
        by_name[name] = mod
        scan_use_declarations(mod)
        scan_items(mod)
        for target, first in mod.uses.values():
            if target in by_name:
                continue
            if len(by_name) >= MODULE_LIMIT:
                mod.reject(first, "M009", "too many modules")
            relative = target.replace("::", "/") + ".bag"
            for base in roots:
                candidate = base + relative
                if os.path.isfile(candidate):
                    try:
                        with open(candidate, "rb") as fh:
                            content = fh.read()
                    except OSError:
                        continue
                    load(target, candidate, content, False)
                    break
            else:
                mod.reject(first, "M001", "module not found")
        post_order.append(mod)

    load("main", path, data, True)
    program = FlatProgram()
    for index, mod in enumerate(post_order):
        edits = module_edits(mod, by_name)
        program.modules.append(mod)
        program.flat += b"// module " + mod.name.encode("ascii") + b"\n"
        at = 0

        def entry():
            program.map.append((*program.flat_position(), index, *source_position(mod.data, at)))

        entry()
        for begin, end, text in edits:
            program.flat += mod.data[at:begin]
            at = begin
            entry()
            program.flat += text
            at = end
            entry()
        program.flat += mod.data[at:]
        if mod.data and not mod.data.endswith(b"\n"):
            program.flat += b"\n"
    return program


def map_text(program):
    out = [f"file {k} {m.name} {m.path}\n" for k, m in enumerate(program.modules)]
    out += [f"{a}:{b} {c} {d}:{e}\n" for a, b, c, d, e in program.map]
    return "".join(out)


def reject_line(r, program):
    """MODULES §7.3: `CODE line:col`, then the module's name outside the root."""
    module = getattr(r, "module", None)
    line, col = r.line, r.col
    if module is None and program is not None:
        place = program.locate(line, col)
        if place is not None:
            module, line, col = place[0].name, place[1], place[2]
    suffix = f" {module}" if module not in (None, "main") else ""
    return f"{r.code} {line}:{col}{suffix}"


def main(argv):
    global SIZE_BITS
    profile = "bounded"
    allocation_budget_bytes = None
    call_budget = None
    budget_given = False
    allowed = frozenset()
    ffi_allow = set()
    ffi_tape_path = None
    library_mode = False
    lib_prefix = ""
    engine = "auto"
    module_path = []
    program = None
    args = list(argv[1:])
    mode = None
    positional = []
    i = 0
    value_flags = ("--profile", "--allocation-budget", "--call-budget", "--size-bits", "--allow",
                   "--window-headless", "--window-events", "--module-path",
                   "--ffi-allow", "--ffi-tape", "--lib-prefix", "--engine")
    mode_flags = ("--lex", "--parse", "--check", "--flat", "--flat-map")
    while i < len(args):
        flag = args[i]
        if flag in value_flags:
            if i + 1 >= len(args):
                print(__doc__, file=sys.stderr)
                return 2
            value = args[i + 1]
            i += 2
            if flag == "--profile":
                profile = value
            elif flag in {"--call-budget", "--size-bits"}:
                budget_given = True
                if not value.isascii() or not value.isdecimal():
                    print(__doc__, file=sys.stderr)
                    return 2
                if flag == "--call-budget":
                    call_budget = int(value, 10)
                else:
                    SIZE_BITS = int(value, 10)
            elif flag == "--allocation-budget":
                budget_given = True
                try:
                    if not value.isascii() or not value.isdecimal():
                        raise ValueError()
                    allocation_budget_bytes = int(value, 10)
                    if allocation_budget_bytes > (1 << 63) - 1:
                        raise ValueError()
                except ValueError:
                    print(__doc__, file=sys.stderr)
                    return 2
            elif flag == "--allow":
                allowed = frozenset(x for x in value.split(",") if x and x != "none")
                if not allowed <= {"files", "clock", "console", "window", "foreign"}:
                    print(__doc__, file=sys.stderr)
                    return 2
            elif flag == "--ffi-allow":
                for sym in value.split(","):
                    if sym:
                        ffi_allow.add(sym)
            elif flag == "--ffi-tape":
                ffi_tape_path = value
            elif flag == "--engine":
                engine = value
                if engine not in {"auto", "prepared", "tree"}:
                    print(__doc__, file=sys.stderr)
                    return 2
            elif flag == "--lib-prefix":
                lib_prefix = value
            elif flag == "--module-path":
                module_path.append(value)
            elif flag == "--window-headless":
                WINDOW_HOST["frames"] = value
            else:
                with open(value, encoding="ascii") as fh:
                    WINDOW_HOST["events"] = fh.read().split("\n")
        elif flag == "--library":
            library_mode = True
            i += 1
        elif flag in mode_flags:
            if mode is not None:
                print(__doc__, file=sys.stderr)
                return 2
            mode = flag[2:]
            i += 1
        elif flag.startswith("-"):
            print(__doc__, file=sys.stderr)
            return 2
        else:
            positional.append(flag)
            i += 1
    if profile not in {"bounded", "general"} or (budget_given and profile != "general") or len(positional) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    if lib_prefix and not Checker.is_valid_c_ident(lib_prefix):
        print(f"bageval: invalid --lib-prefix '{lib_prefix}'", file=sys.stderr)
        return 2
    if profile == "general":
        apply_general_profile()
    if mode is None:
        mode = "eval"
    path = positional[0]
    try:
        with open(path, "rb") as fh:
            data = fh.read() if GENERAL else fh.read(MAX_SOURCE + 1)
    except OSError as exc:
        print(f"bageval: {exc}", file=sys.stderr)
        return 2
    except MemoryError:
        report_resource_failure("host could not buffer source")
        return 4
    try:
        if mode != "lex":
            program = elaborate(path, data, module_path)
            if program is not None:
                data = bytes(program.flat)
        if mode == "flat" or mode == "flat-map":
            if mode == "flat":
                sys.stdout.flush()
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
            elif program is not None:
                sys.stdout.write(map_text(program))
            return 0
        toks = lex(data)
        if mode == "lex":
            for t in toks:
                print("EOF" if t.kind == "EOF" else f"{t.kind} {t.text}")
            return 0
        items = Parser(toks).program()
        if mode == "parse":
            sys.stdout.write(dump_program(items))
            return 0
        checker = check_program(items, allowed, ffi_allow=ffi_allow, library_mode=library_mode, lib_prefix=lib_prefix)
        if mode == "check":
            print("ok")
            return 0
        ffi_tape = ForeignTape.load(ffi_tape_path) if ffi_tape_path is not None else None
        if library_mode:
            evaluator = make_evaluator(engine, items, checker, profile=profile,
                                  allocation_budget_bytes=allocation_budget_bytes,
                                  call_budget=call_budget, ffi_tape=ffi_tape)
            results = evaluator.evaluate_library()
            for exp_sym, st, val in results:
                if st == 0:
                    plain_outcome(f"call {exp_sym} status 0 return {val}\n")
                else:
                    plain_outcome(f"call {exp_sym} status {st}\n")
            return 0
        io_allowed = allowed - {"foreign"}
        # B8-CORE §4.7: a program that allows a service is an I/O program, whether or not it calls
        # one, so its outcome line goes to standard error (W5, D-19).
        if not checker.uses_io and not io_allowed:
            value = make_evaluator(engine, items, checker, profile=profile, allocation_budget_bytes=allocation_budget_bytes,
                              call_budget=call_budget, ffi_tape=ffi_tape).evaluate()
            plain_outcome(f"return {value}\n")
            return 0
        if sys.stdin is None:
            report_resource_failure("host could not read input: stdin unavailable")
            return 4
        try:
            # B8-CORE §4.9.3: console_poll reads the host directly, so nothing may sit in a buffer.
            input_stream = sys.stdin.buffer.raw if "console" in io_allowed else sys.stdin.buffer
        except (OSError, AttributeError, MemoryError) as exc:
            report_resource_failure(f"host could not read input: {exc}")
            return 4
        evaluator = make_evaluator(engine, items, checker, input_stream=input_stream, profile=profile, call_budget=call_budget,
                              allocation_budget_bytes=allocation_budget_bytes, ffi_tape=ffi_tape)
        try:
            try:
                value = evaluator.evaluate()
            finally:
                evaluator.host_services.restore()  # ADR-0028 §7: every exit path
            return io_process_result(evaluator, f"return {value}\n", 0 if value == 0 else 1)
        except Trap as t:
            return io_process_result(evaluator, f"trap {t.kind}\n", 3)
        except TapeError as exc:
            print(f"bageval: tape error: {exc}", file=sys.stderr)
            return 5
        except ResourceFailure as exc:
            return io_resource_failure(evaluator, str(exc))
        except MemoryError:
            return io_resource_failure(evaluator, "host could not buffer input or output")
    except Reject as r:
        prefix = "" if mode in {"lex", "parse", "check", "flat", "flat-map"} else "reject "
        print(f"{prefix}{reject_line(r, program)}")
        return 1
    except Trap as t:
        try:
            plain_outcome(f"trap {t.kind}\n")
        except ResourceFailure as exc:
            report_resource_failure(str(exc))
            return 4
        return 3
    except TapeError as exc:
        print(f"bageval: tape error: {exc}", file=sys.stderr)
        return 5
    except ResourceFailure as exc:
        report_resource_failure(str(exc))
        return 4
    except MemoryError:
        report_resource_failure("host could not allocate evaluator storage")
        return 4
    except RecursionError:
        # Bounded calls trap at MAX_DEPTH. General execution has no language
        # call ceiling, but this evaluator can still exhaust its host recursion
        # capacity; that is an implementation resource failure.
        report_resource_failure("host evaluator recursion capacity exhausted")
        return 4


def run_with_big_stack(argv):
    result = []
    sys.setrecursionlimit(200000)
    if sys.platform == "win32":
        # The oracle's output is a byte-level conformance interface shared
        # with bagc and the frozen LF-terminated fixtures.
        sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    # CPython's Windows thread API rejects a 512 MiB reserve (the observed
    # maximum here is 128 MiB). The evaluator still runs on a dedicated large
    # stack on Windows; POSIX retains the 512 MiB reserve used by the stress
    # fixtures.
    stack_mib = 128 if sys.platform == "win32" else 512
    threading.stack_size(stack_mib * 1024 * 1024)
    th = threading.Thread(target=lambda: result.append(main(argv)))
    th.start()
    th.join()
    return result[0] if result else 2


if __name__ == "__main__":
    sys.exit(run_with_big_stack(sys.argv))
