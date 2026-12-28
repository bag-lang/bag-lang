#!/usr/bin/env python3
"""Independent foreign-call tape engine for bageval (B5 §13 / ABI-D14, PROPOSED).

Semantic modelling ONLY — NOT physical ABI qualification:
- Represents Bag-Lang semantic values (fixed-width scalars, bools, extern "C" structs by
  field name, borrowed byte buffers as exact byte sequences).
- Contains NO physical pointer addresses, NO C struct padding, NO calling-convention
  registers, NO stack alignment, and NO unwind metadata.
- Never invokes native foreign code or executes any B9 object file.

Versioned tape schema: tape_version == "bagffi-tape-1".
"""
import json

TAPE_VERSION = "bagffi-tape-1"
ABI_VERSION = "0x000100A2"
BORROW_CAPACITY = 64

I64_MIN, I64_MAX = -(1 << 63), (1 << 63) - 1
UNSIGNED_MAX = {"u8": 0xFF, "u16": 0xFFFF, "u32": 0xFFFFFFFF, "u64": 0xFFFFFFFFFFFFFFFF}


class TapeError(Exception):
    """Deterministic foreign-call tape validation or replay divergence."""


def decode_bytes_spec(spec, context):
    if not isinstance(spec, dict):
        raise TapeError(f"{context}: buffer value must be an object with 'bytes' or 'hex'")
    extra = set(spec.keys()) - {"bytes", "hex"}
    if extra or len(spec) != 1:
        raise TapeError(f"{context}: buffer object must contain exactly one of 'bytes' or 'hex'")
    if "bytes" in spec:
        arr = spec["bytes"]
        if not isinstance(arr, list):
            raise TapeError(f"{context}: 'bytes' must be a list of integers 0..255")
        out = bytearray()
        for idx, b in enumerate(arr):
            if isinstance(b, bool) or not isinstance(b, int) or b < 0 or b > 255:
                raise TapeError(f"{context}: byte[{idx}]={b!r} out of range 0..255")
            out.append(b)
        return bytes(out)
    hx = spec["hex"]
    if not isinstance(hx, str):
        raise TapeError(f"{context}: 'hex' must be a hex string")
    try:
        return bytes.fromhex(hx)
    except ValueError as exc:
        raise TapeError(f"{context}: invalid hex string: {exc}") from exc


def validate_scalar(val, ty, context, allow_raw_bool=False):
    if ty == "bool":
        if allow_raw_bool and isinstance(val, dict) and set(val.keys()) == {"raw_bool"}:
            rb = val["raw_bool"]
            if isinstance(rb, bool) or not isinstance(rb, int) or rb < 0 or rb > 255:
                raise TapeError(f"{context}: raw_bool must be int 0..255, got {rb!r}")
            return ("raw_bool", rb)
        if not isinstance(val, bool):
            raise TapeError(f"{context}: expected bool, got {val!r}")
        return val
    if isinstance(val, bool) or not isinstance(val, int):
        raise TapeError(f"{context}: expected {ty} integer, got {val!r}")
    if ty == "i64":
        if val < I64_MIN or val > I64_MAX:
            raise TapeError(f"{context}: i64 value {val} out of range")
        return val
    if ty in UNSIGNED_MAX:
        if val < 0 or val > UNSIGNED_MAX[ty]:
            raise TapeError(f"{context}: {ty} value {val} out of range")
        return val
    raise TapeError(f"{context}: unsupported scalar type {ty!r}")


def parse_value(spec, ty, structs, context, allow_raw_bool=False):
    """Validate and convert a JSON value against a Bag-Lang C-eligible value type."""
    if isinstance(ty, str) and (ty == "bool" or ty == "i64" or ty in UNSIGNED_MAX):
        return validate_scalar(spec, ty, context, allow_raw_bool=allow_raw_bool)
    if isinstance(ty, str) and ty in structs:
        if not isinstance(spec, dict):
            raise TapeError(f"{context}: struct {ty} value must be a JSON object")
        fields = structs[ty]["fields"]
        want_names = {f["name"] for f in fields}
        got_names = set(spec.keys())
        if got_names != want_names:
            raise TapeError(
                f"{context}: struct {ty} fields mismatch: missing={sorted(want_names - got_names)} "
                f"extra={sorted(got_names - want_names)}"
            )
        out = {}
        for f in fields:
            out[f["name"]] = parse_value(
                spec[f["name"]], f["resolved_type"], structs, f"{context}.{f['name']}",
                allow_raw_bool=allow_raw_bool,
            )
        return out
    raise TapeError(f"{context}: unsupported boundary type {ty!r}")


def contains_invalid_raw_bool(val):
    """Returns True if val (scalar or nested struct) contains a non-canonical raw_bool in 2..255."""
    if isinstance(val, tuple) and len(val) == 2 and val[0] == "raw_bool":
        return val[1] > 1
    if isinstance(val, dict):
        return any(contains_invalid_raw_bool(v) for v in val.values())
    return False


def unwrap_raw_bools(val):
    """Convert valid raw_bool(0/1) leaves into Python bools."""
    if isinstance(val, tuple) and len(val) == 2 and val[0] == "raw_bool":
        return val[1] != 0
    if isinstance(val, dict):
        return {k: unwrap_raw_bools(v) for k, v in val.items()}
    return val


def compare_value(actual, expected, ty, structs, context):
    if isinstance(ty, str) and (ty == "bool" or ty == "i64" or ty in UNSIGNED_MAX):
        if type(actual) is not type(expected) or actual != expected:
            raise TapeError(f"{context}: expected {expected!r} ({ty}), got {actual!r}")
        return
    if isinstance(ty, str) and ty in structs:
        for f in structs[ty]["fields"]:
            fname = f["name"]
            compare_value(actual[fname], expected[fname], f["resolved_type"], structs, f"{context}.{fname}")
        return
    raise TapeError(f"{context}: unsupported comparison type {ty!r}")


class BorrowTable:
    """Semantic model of B5's 64-entry active reentrant borrow table (ABI-D06 / D-B)."""

    def __init__(self):
        self.entries = []  # list of (root_id, lo, hi, mutable)

    @staticmethod
    def overlaps(a_lo, a_hi, b_lo, b_hi):
        return a_lo < a_hi and b_lo < b_hi and a_lo < b_hi and b_lo < a_hi

    def conflicts(self, root_id, lo, hi, mutable):
        for eroot, elo, ehi, emut in self.entries:
            if eroot == root_id and (mutable or emut) and self.overlaps(lo, hi, elo, ehi):
                return True
        return False

    def reserve_and_push(self, items):
        """Reserve capacity for all `items` atomically (R3-P1 rule). Returns False on overflow."""
        if len(self.entries) + len(items) > BORROW_CAPACITY:
            return False
        self.entries.extend(items)
        return True

    def pop(self, count):
        if count > 0:
            del self.entries[-count:]


class ForeignTape:
    """Versioned, validated, deterministic foreign-call tape."""

    def __init__(self, data, path="<tape>"):
        if not isinstance(data, dict):
            raise TapeError(f"{path}: tape root must be a JSON object")
        if data.get("tape_version") != TAPE_VERSION:
            raise TapeError(f"{path}: unsupported tape_version {data.get('tape_version')!r}, expected {TAPE_VERSION!r}")
        if "abi_version" in data and data["abi_version"] != ABI_VERSION:
            raise TapeError(f"{path}: unsupported abi_version {data['abi_version']!r}, expected {ABI_VERSION!r}")
        allowed_top = {"tape_version", "abi_version", "description", "allowed_imports", "calls", "events"}
        extra = set(data.keys()) - allowed_top
        if extra:
            raise TapeError(f"{path}: unknown top-level tape fields: {sorted(extra)}")
        events = data.get("events", [])
        if not isinstance(events, list):
            raise TapeError(f"{path}: 'events' must be a list")
        for idx, ev in enumerate(events):
            self._validate_event_shape(ev, f"events[{idx}]")
        calls = data.get("calls")
        if calls is not None:
            if not isinstance(calls, list):
                raise TapeError(f"{path}: 'calls' must be a list")
            for idx, c in enumerate(calls):
                self._validate_call_shape(c, f"calls[{idx}]")
        self.path = path
        self.allowed_imports = data.get("allowed_imports")
        self.calls = calls
        self.events = events
        self.cursor = 0
        self.borrows = BorrowTable()
        self.active_exports = 0

    @classmethod
    def load(cls, path):
        try:
            with open(path, "r", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, json.JSONDecodeError) as exc:
            raise TapeError(f"{path}: failed to load tape: {exc}") from exc
        return cls(data, path=str(path))

    @classmethod
    def _validate_call_shape(cls, call, ctx):
        if not isinstance(call, dict):
            raise TapeError(f"{ctx}: export call must be a JSON object")
        allowed = {"export", "args", "expect_status", "expect_result", "expect_buffers", "out_alias_arg"}
        extra = set(call.keys()) - allowed
        if extra:
            raise TapeError(f"{ctx}: unknown fields in export call: {sorted(extra)}")
        if not isinstance(call.get("export"), str) or not call["export"]:
            raise TapeError(f"{ctx}: 'export' must be a non-empty string")
        if not isinstance(call.get("args", []), list):
            raise TapeError(f"{ctx}: 'args' must be a list")
        if "expect_status" in call:
            st = call["expect_status"]
            if isinstance(st, bool) or not isinstance(st, int) or st < 0:
                raise TapeError(f"{ctx}: 'expect_status' must be a non-negative integer")

    @classmethod
    def _validate_event_shape(cls, ev, ctx):
        if not isinstance(ev, dict):
            raise TapeError(f"{ctx}: event must be a JSON object")
        allowed = {"symbol", "args", "callbacks", "mutations", "return"}
        extra = set(ev.keys()) - allowed
        if extra:
            raise TapeError(f"{ctx}: unknown event fields: {sorted(extra)}")
        if not isinstance(ev.get("symbol"), str) or not ev["symbol"]:
            raise TapeError(f"{ctx}: 'symbol' must be a non-empty string")
        if not isinstance(ev.get("args"), list):
            raise TapeError(f"{ctx}: 'args' must be a list")
        if "return" not in ev:
            raise TapeError(f"{ctx}: missing required 'return' field")
        if "callbacks" in ev:
            if not isinstance(ev["callbacks"], list):
                raise TapeError(f"{ctx}: 'callbacks' must be a list")
            for j, cb in enumerate(ev["callbacks"]):
                cls._validate_call_shape(cb, f"{ctx}.callbacks[{j}]")
        if "mutations" in ev:
            if not isinstance(ev["mutations"], list):
                raise TapeError(f"{ctx}: 'mutations' must be a list")
            for j, mut in enumerate(ev["mutations"]):
                if not isinstance(mut, dict):
                    raise TapeError(f"{ctx}.mutations[{j}]: must be an object")
                if not set(mut.keys()) <= {"arg", "offset", "bytes", "hex"} or "arg" not in mut or "offset" not in mut:
                    raise TapeError(f"{ctx}.mutations[{j}]: requires 'arg', 'offset', and 'bytes' or 'hex'")
                if isinstance(mut["arg"], bool) or not isinstance(mut["arg"], int):
                    raise TapeError(f"{ctx}.mutations[{j}]: 'arg' must be an integer")
                if isinstance(mut["offset"], bool) or not isinstance(mut["offset"], int):
                    raise TapeError(f"{ctx}.mutations[{j}]: 'offset' must be an integer")

    def next_event(self, symbol):
        if self.cursor >= len(self.events):
            raise TapeError(f"unexpected foreign call to '{symbol}': tape exhausted after {len(self.events)} event(s)")
        ev = self.events[self.cursor]
        idx = self.cursor
        self.cursor += 1
        if ev["symbol"] != symbol:
            raise TapeError(f"events[{idx}]: wrong foreign symbol: tape expected '{ev['symbol']}', program called '{symbol}'")
        return idx, ev

    def verify_complete(self):
        if self.cursor != len(self.events):
            remaining = [e["symbol"] for e in self.events[self.cursor:]]
            raise TapeError(f"unconsumed tape events ({len(self.events) - self.cursor} remaining): {remaining}")
