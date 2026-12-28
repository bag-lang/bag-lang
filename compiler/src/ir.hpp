// Typed IR (ADR-0013, extended for B3 by ADR-0016). One ir::Function per
// source function: typed slots (parameters, lets, arrays, hidden slots), typed
// block-local temporaries, basic blocks. Every instruction carries the source
// span it was lowered from.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ast.hpp"
#include "checker.hpp"
#include "diag.hpp"

namespace bag::ir {

// ADR-0016 D2. `err` holds an error value 1..255, or 0 for "no error".
// B8 (ADR-0024 D1): `struct` is a value of module struct `sid`. Enums lower to
// u16 ordinals and are not visible in the IR.
enum class Base { I64, U8, U16, U32, U64, Bool, Err, Struct };

struct Ty {
    Base base = Base::I64;
    bool slice = false;  // a slice view of `base` elements
    bool mut = false;    // slice: []mut
    bool own = false;    // B3-02 (ADR-0019 D1): an owned buffer of `base` elements
    int sid = -1;        // B8: base Struct: index into Module::structs

    static const Ty I64, Bool, Err;
    static Ty of(Base b) { return Ty{b, false, false, false}; }
    static Ty owned(Base b) { return Ty{b, false, false, true}; }
    static Ty strct(int sid) { return Ty{Base::Struct, false, false, false, sid}; }
    [[nodiscard]] Ty elem() const { return Ty{base, false, false, false, sid}; }  // of a slice or owned buffer
    [[nodiscard]] bool is_integer() const {
        return !slice && !own && base != Base::Bool && base != Base::Err && base != Base::Struct;
    }
    [[nodiscard]] bool is_unsigned() const { return is_integer() && base != Base::I64; }
    friend bool operator==(const Ty &a, const Ty &b) {
        return a.base == b.base && a.slice == b.slice && a.mut == b.mut && a.own == b.own && a.sid == b.sid;
    }
    friend bool operator!=(const Ty &a, const Ty &b) { return !(a == b); }
};
inline const Ty Ty::I64 = Ty::of(Base::I64);
inline const Ty Ty::Bool = Ty::of(Base::Bool);
inline const Ty Ty::Err = Ty::of(Base::Err);

const char *base_name(Base b);
std::string ty_name(const Ty &t);
int bits(Base b);  // width of an integer base

enum class Op {
    ConstI64, ConstBool, Load, Store,
    Add, Sub, Mul, Neg, Div, Rem,          // checked (B1-CORE §7.3–§7.6, B3-CORE §7.3)
    Lt, Le, Gt, Ge, Eq, Ne, Not,
    Call,
    Jmp, Br, Ret,                          // terminators (B1)
    // B3 (ADR-0016 D3)
    ConstU, ConstErr,                      // unsigned immediate in `uimm`, of type `ty`; error number
    And, Or, Xor, BitNot, Shl, Shr,        // B3-CORE §7.4
    Cast,                                  // to `ty` (§7.5)
    ArrayFill, ArraySet,                   // array slot initialisation (ArraySet index in `uimm`)
    Len, IndexLoad, IndexStore, Slice,     // §7.2, §7.6
    IsErr,
    Fail,                                  // terminator: fail with an err operand
    // B3-02 (ADR-0019 D2)
    Alloc,                                 // (own, err) = alloc v, n: may fail with Alloc.EXHAUSTED; n < 0 traps
    Take,                                  // own = take s: moves the buffer out of owner slot s, leaving it empty
    Drop,                                  // drop s: releases owner slot s's buffer if it holds one; empty after
    // B8 (ADR-0024 D2)
    StructNew,                             // struct `ty` from field values, in declaration order
    Field,                                 // field `uimm` of a struct temporary
    StoreField,                            // slot s (a struct) . path = v
    IndexStoreField,                       // sequence slot s [i] . path = v (checked like index.store)
    ConstStr,                              // a []u8 view of static string `str` (B8-CORE §4.6)
    Io,                                    // `callee` in read_stdin/write_stdout/write_stderr: i64 = io slice
    // ADR-0026 D3 (proposed), general profile only. A `size` is a u64 cell. These two
    // differ from u64 add and mul in one way: a result past the representation is a host
    // resource failure (exit 4), not a language trap, because the abstract result exists.
    SizeAdd, SizeMul,
    SizeSat,                               // i64 = sat v: min(v, 2^63 - 1): an index or count past any object
    Match,                                 // scalar dispatch (terminator)
    ArrayData,                             // initialise a scalar array slice [uimm .. uimm + size) with checked literals
    CallForeign,                           // B5 (proposed, A2.2): foreign extern "C" import call
};

bool is_terminator(Op op);
const char *op_name(Op op);

struct MatchRange {
    std::uint64_t low, high;   // canonical value bits in unsigned order, inclusive
    int target;
};

struct Inst {
    Op op;
    int dst = -1;               // temporary defined, or -1
    int dst2 = -1;              // Call to a fallible function: the err temporary
    std::vector<int> args;      // temporaries used
    std::int64_t imm = 0;       // ConstI64
    std::uint64_t uimm = 0;     // ConstU, ConstErr, ArraySet index
    Ty ty;                      // ConstU, Cast: the result type; Alloc: the owned type
    bool bimm = false;          // ConstBool
    int slot = -1;              // Load, Store, array and slice operations
    std::string callee;         // Call, Io
    std::vector<int> path;      // StoreField, IndexStoreField: field indices, outermost first
    std::string str;            // ConstStr: the bytes
    int target = -1;            // Jmp; Br when true
    int target2 = -1;           // Br when false
    Span span;
    bool has_span = false;
    std::vector<MatchRange> match_ranges;  // Match: sorted, non-overlapping
    std::vector<std::uint64_t> array_data; // ArrayData: one literal per element
};

struct Block {
    std::string label;
    std::vector<Inst> insts;
};

struct Slot {
    std::string name;     // unique within the function
    Ty ty;                // scalar slots; the element type of an array; the slice or owned type otherwise
    bool array = false;   // [len]ty, local
    std::uint32_t len = 0;
    bool mut = true;      // array or owner: declared `let mut` (IR16)
};

struct Function {
    std::string name;
    std::size_t nparams = 0;     // slots[0 .. nparams) are the parameters
    std::vector<Slot> slots;
    Ty ret = Ty::I64;
    bool fallible = false;       // B3: `-> T ! E`
    ExternKind extern_kind = ExternKind::None;  // B5 (proposed, A2.2)
    std::string extern_name;                    // effective C symbol name for Import/Export
    std::vector<Ty> temps;       // type of each temporary
    std::vector<Block> blocks;   // blocks[0] is the entry block (empty for ExternKind::Import)
};

// B8 (ADR-0024 D1): a struct's fields, in declaration order. `size` is the
// abstract size (B8-CORE §4.3), used for heap accounting only.
struct StructDef {
    std::string name;
    std::vector<std::pair<std::string, Ty>> fields;
    std::uint64_t size = 0;
    bool is_extern_c = false;    // B5 (proposed, A2.2): explicit opt-in C natural layout
};

struct Module {
    std::vector<StructDef> structs;  // a struct's fields only use structs with smaller indices
    std::vector<Function> functions;
    bool io = false;                 // B8-CORE §9.2: an I/O program
    bool general = false;            // ADR-0026 (proposed): not printed; selects the validator's limits
    bool allow_foreign = false;      // B5 (proposed, A2.2): `--allow foreign` authorized
    bool library_mode = false;       // B5 (proposed, A2.2): embedded library build (no host I/O)
    std::vector<std::string> ffi_allow; // exact authorized external names from the build options
};

struct LowerResult {
    Module module;
    std::optional<Diagnostic> error;  // "IR00": a checker guarantee was violated
};

// Lowers a program that has passed bag::check(), using the types it recorded
// (ADR-0016 D1). On such input it never fails. If the checker's guarantees
// are broken (a checker bug, or a planted defect), lowering reports IR00
// instead of continuing into undefined behaviour: these checks are always on.
LowerResult lower(const Program &program, const TypeTable &types);

// ADR-0013 §5, ADR-0016 D5 and ADR-0019 D3. Returns the first violated rule,
// or nothing if the module is valid. Diagnostic codes: "IR01".."IR21".
std::optional<Diagnostic> validate(const Module &m);

// Canonical, deterministic text form.
std::string print(const Module &m);

}  // namespace bag::ir
