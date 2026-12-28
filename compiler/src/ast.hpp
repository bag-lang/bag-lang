// Abstract syntax tree for B1 (B1-CORE §3) plus B3 (B3-CORE §3). Nodes own
// their children; names and literal texts are views into the source bytes.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "source.hpp"

namespace bag {

// Size: the general profile's extent type (ADR-0026 D3, proposed), whose abstract domain
// is the natural numbers. It lowers to a u64 cell; only checked add and mul differ (ir.hpp).
enum class Scalar { I64, U8, U16, U32, U64, Bool, Size };

// B3-CORE §4.1, B8-CORE §4.1. B1 programs only ever use Scalar I64 and Bool.
struct Type {
    // Own: `own []T` (B3-02 §4.1). Struct, Enum: B8-CORE §4.1.
    enum class Kind { Scalar, Error, Array, Slice, Own, Struct, Enum };
    Kind kind = Kind::Scalar;
    Scalar scalar = Scalar::I64;  // Scalar; the element type of Array, Slice and Own when `elem` is Scalar
    // Error, Struct, Enum: the declaration's name. Array, Slice, Own: the
    // element's name when the element is a named type (`elem` != Scalar).
    // A type name the parser could not classify is Kind::Error (or elem Error):
    // the checker reports it (T001 unknown, T003 not an element type).
    std::string_view error;
    Span name_span;                // source identifier for a named type; not part of type equality
    std::uint32_t len = 0;        // Array
    bool is_mut = false;          // Slice: []mut T
    Kind elem = Kind::Scalar;     // Array, Slice, Own: Scalar, Struct, Enum or (invalid) Error

    static Type of(Scalar s) {
        Type type;
        type.kind = Kind::Scalar;
        type.scalar = s;
        return type;
    }
    static Type named(Kind k, std::string_view name, Span source_span = {}) {
        Type type;
        type.kind = k;
        type.error = name;
        type.name_span = source_span;
        return type;
    }
    static const Type I64, Bool;

    [[nodiscard]] bool is_scalar(Scalar s) const { return kind == Kind::Scalar && scalar == s; }
    [[nodiscard]] bool is_integer() const { return kind == Kind::Scalar && scalar != Scalar::Bool; }
    [[nodiscard]] bool is_unsigned() const { return is_integer() && scalar != Scalar::I64 && scalar != Scalar::Size; }
    [[nodiscard]] bool is_sequence() const { return kind == Kind::Array || kind == Kind::Slice || kind == Kind::Own; }
    // True for the two B1 types: what the B2 back end supports.
    [[nodiscard]] bool is_b1() const { return is_scalar(Scalar::I64) || is_scalar(Scalar::Bool); }
    // The element type of an Array, Slice or Own.
    [[nodiscard]] Type element() const { return elem == Kind::Scalar ? of(scalar) : named(elem, error, name_span); }
    // A sequence type of kind k with element type e (a scalar, struct or enum).
    static Type sequence_of(Kind k, const Type &e) {
        Type t;
        t.kind = k;
        t.elem = e.kind;
        if (e.kind == Kind::Scalar) t.scalar = e.scalar; else t.error = e.error;
        t.name_span = e.name_span;
        return t;
    }
    friend bool operator==(const Type &a, const Type &b) {
        return a.kind == b.kind && a.scalar == b.scalar && a.error == b.error && a.len == b.len && a.is_mut == b.is_mut &&
               a.elem == b.elem;
    }
    friend bool operator!=(const Type &a, const Type &b) { return !(a == b); }
};
inline const Type Type::I64 = Type::of(Scalar::I64);
inline const Type Type::Bool = Type::of(Scalar::Bool);

const char *scalar_name(Scalar s);
std::string type_name(const Type &t);  // as in source: u8, [4]u8, []mut u8, E

struct Expr {
    enum class Kind {
        Int, Bool, Name, Unary, Binary, Call,                          // B1
        Index, Slice, Cast, Try, Len, Variant, ArrayRep, ArrayList,     // B3
        Alloc,                                                         // B3-02: `alloc [v; n]`
        Field, StructLit, Str,                                         // B8: e.f, P { f: e }, "bytes"
    };
    Kind kind;
    Span span;
    // Kept separately from the whole expression for compiler-derived
    // navigation. `member_span` identifies a field or variant name.
    Span name_span;
    Span member_span;
    // Int: literal text; Name/Call: identifier; Unary/Binary: operator; Index/Slice: source name;
    // Variant: the error or enum type's name; StructLit: the struct's name; Int (a
    // character literal) and Str: the token text, quotes included.
    std::string_view text;
    std::string_view member;       // Variant: NAME in E.NAME; Field: the field name
    bool bool_value = false;
    bool sized = false;            // Len: `extent(x)`, of type size (ADR-0026 D3, general profile only)
    // The answers to two recursive questions, kept so very deep trees stay linear.
    mutable signed char flexible_memo = -1;
    mutable signed char branches_memo = -1;
    bool is_mut = false;           // Slice: written `mut a[..]` (an argument)
    bool full = false;             // Slice: `a[..]`
    Scalar cast_to = Scalar::I64;  // Cast
    std::string_view count;        // ArrayRep: the N token's text
    Span count_span;
    int depth = 1;                 // expression depth E (B1-CORE §3.8, B3-CORE §3.7)
    bool parens = false;           // written inside parentheses (B3-CORE §3.2, §3.3a)
    bool is_char = false;          // Int: a character literal (B8-CORE §2.3), not an INT token
    std::vector<std::pair<std::string_view, Span>> fields;  // StructLit: field names, in written order
    // Unary: 1; Binary: lhs, rhs; Call: args; Index: base, index; Slice: base [, lo, hi];
    // Cast: operand; Try: the call or Alloc; Len: operand; ArrayRep: value; ArrayList: elements;
    // Alloc: value, length; Field: the struct value; StructLit: the field values, in written order.
    std::vector<std::unique_ptr<Expr>> kids;
};

struct Stmt;
using Block = std::vector<std::unique_ptr<Stmt>>;

// One arm of a `match` (B8-CORE §3): patterns, or the `else` arm.
struct Arm {
    std::vector<std::unique_ptr<Expr>> patterns;  // Variant, Int, or Unary "-" of Int; empty for else
    bool is_else = false;
    Span span;
    Block body;
    Span body_span;
};

struct Stmt {
    enum class Kind {
        Let, Assign, If, Return, CallStmt, Nested,  // B1
        LetElse, AssignIndex, For, Fail,            // B3
        Drop,                                       // B3-02: `drop x;`
        While, Loop, Break, Continue, Match,        // B8
    };
    Kind kind;
    Span span;
    std::string_view name;               // Let, LetElse, Assign, AssignIndex (the array), For (the variable), Drop
    std::vector<std::pair<std::string_view, Span>> path;  // Assign, AssignIndex: the place's fields (B8-CORE §3.2)
    Span name_span;
    bool is_mut = false;                 // Let, LetElse
    std::optional<Type> annotation;      // Let, LetElse
    std::unique_ptr<Expr> expr;          // value; If/While condition; Match scrutinee; Return/Fail value; CallStmt call; For lo; AssignIndex index
    std::unique_ptr<Expr> expr2;         // AssignIndex: the value; For: hi
    std::string_view err_name;           // LetElse: the error binding
    Span err_span;
    Block body;                          // Nested; If then-branch; For, While, Loop body; LetElse else-block
    std::vector<Arm> arms;               // Match
    std::unique_ptr<Stmt> else_branch;   // If: a Nested block or an If statement, or null
};

struct Param {
    std::string_view name;
    Span span;
    Type type;
};

enum class ExternKind { None, Import, Export };

struct Function {
    Span span;
    std::string_view name;
    Span name_span;
    std::vector<Param> params;
    Type return_type;
    std::optional<std::string_view> error;  // fallible: `-> T ! E`
    Span error_span;
    Block body;
    Span body_span;
    ExternKind extern_kind = ExternKind::None;
    std::string_view extern_name;  // optional `as "cname"` token text (quotes included), empty if omitted
    Span extern_name_span;
};

struct Variant {
    std::string_view name;
    Span span;
    std::string_view value;  // the INT token's text
    Span value_span;
};

struct ErrorDecl {
    Span span;
    std::string_view name;
    Span name_span;
    std::vector<Variant> variants;
};

// B8-CORE §3: `struct P { x: i64, q: Q }`.
struct Field {
    std::string_view name;
    Span span;
    Type type;
};

struct StructDecl {
    Span span;
    std::string_view name;
    Span name_span;
    std::vector<Field> fields;
    bool is_extern_c = false;
};

// B8-CORE §3: `enum K { A, B }`. Variant k has ordinal k.
struct EnumDecl {
    Span span;
    std::string_view name;
    Span name_span;
    std::vector<std::pair<std::string_view, Span>> variants;
};

enum class ItemKind { Function, Error, Struct, Enum };

struct Program {
    std::vector<Function> functions;
    std::vector<ErrorDecl> errors;
    std::vector<StructDecl> structs;
    std::vector<EnumDecl> enums;
    // Source order of items, for the canonical dump and the item namespace.
    std::vector<std::pair<ItemKind, std::size_t>> order;
    // B8-CORE §4.9 (B-03): host services allowed by the build (kService* bits); not part of the source.
    unsigned allowed = 0;
    // ADR-0026 (proposed): the profile selected by the build; not part of the source.
    bool general = false;
    // B5 (proposed, A2): embedded library build (main optional, host stdio/services disallowed).
    bool library_mode = false;
    // B5 (proposed, A2): library lifecycle symbol prefix (--lib-prefix), checked for F002 collisions.
    std::string lib_prefix;
    // B5 (proposed, A2): declared external C symbol allowlist for `extern "C"` imports (--ffi-allow).
    std::vector<std::string> ffi_allow;
};

// B3-02 §4.3: `error Alloc { EXHAUSTED = 1 }`, implicitly part of every program.
const ErrorDecl &builtin_alloc_error();

// B8-CORE §4.7: read_stdin, write_stdout and write_stderr, implicitly part of
// every program. Their bodies are empty: the back end provides them.
const std::vector<Function> &builtin_io_functions();
bool is_io_builtin(std::string_view name);

// B8-CORE §4.9 (B-03, ADR-0028): host services. A service's primitives are
// built-in functions (scalars and slices in, i64 out: a count or value >= 0,
// or minus a Sys category) only when the build allows the service; its surface
// names are defined by the service's library source (lib/sys), appended by the
// build. A call to either kind of name of a service that is not allowed is T028.
constexpr unsigned kServiceFiles = 1, kServiceClock = 2, kServiceConsole = 4, kServiceWindow = 8, kServiceForeign = 16;  // window: B-04; foreign: B5 (proposed)
struct HostPrimitive {
    Function f;
    unsigned service;
};
const std::vector<HostPrimitive> &host_primitives();
const HostPrimitive *host_primitive(std::string_view name);  // nullptr if not a primitive name
unsigned host_service_of(std::string_view name);             // primitive or surface name: its service, else 0
const char *host_service_name(unsigned service);
bool is_host_call(std::string_view name, unsigned allowed);  // a primitive of an allowed service

// B8-CORE §6.2 (replaces B3-CORE §6.3's "terminates"): can s, or block b,
// complete normally? `has_break` says whether a loop body contains a `break`
// belonging to that loop (not to a loop nested in it).
bool can_complete(const Stmt &s);
bool block_can_complete(const Block &b);
bool has_break(const Block &body);

// Value of a decimal or hexadecimal INT token, or of a CHAR token (its byte,
// B8-CORE §2.3), or nothing above 2^64 - 1.
std::optional<std::uint64_t> literal_value(std::string_view text);

}  // namespace bag
