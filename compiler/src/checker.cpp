// Static checker. Each rule cites the B1-CORE, B3-CORE, B3-02 or B8-CORE section it implements.
#include "checker.hpp"

#include "check_observer.hpp"
#include "checker_internal.hpp"
#include "ownership.hpp"
#include "token.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace bag {
namespace {

struct CheckError {
    Diagnostic diag;
};

[[noreturn]] void fail(const char *code, const Span &at, std::string message) {
    throw CheckError{Diagnostic{code, at, std::move(message)}};
}

struct Local {
    Local(Type t, bool m) : type(std::move(t)), is_mut(m) {}
    Type type;
    bool is_mut;
    Span declaration{};
};

// Analysis only: the type of a binding whose initialiser did not check.
constexpr std::string_view kUnknownType = "<unknown>";

// B3-CORE §4.4: an expression whose type is decided by its context.
bool flexible_now(const Expr &e);
bool flexible(const Expr &e) {
    if (e.flexible_memo < 0) e.flexible_memo = flexible_now(e) ? 1 : 0;
    return e.flexible_memo == 1;
}
bool flexible_now(const Expr &e) {
    check_host_stack();
    switch (e.kind) {
    case Expr::Kind::Int: return true;  // character literals too (B8-CORE §4.8)
    case Expr::Kind::Unary: return (e.text == "-" || e.text == "~") && flexible(*e.kids[0]);
    case Expr::Kind::Binary: {
        const std::string_view op = e.text;
        if (op == "<<" || op == ">>") return flexible(*e.kids[0]);  // the count is always u32
        const bool arith = op == "+" || op == "-" || op == "*" || op == "/" || op == "%" || op == "&" || op == "|" || op == "^";
        return arith && flexible(*e.kids[0]) && flexible(*e.kids[1]);
    }
    default: return false;
    }
}

// ADR-0026: the general profile has no limit on arrays or structs, but both backends
// address a frame with signed 32-bit displacements; `own []T` has no such limit.
constexpr std::uint64_t kFrameEncodingBytes = 2147483647;

bool is_bare_name(const Expr &e) { return e.kind == Expr::Kind::Name && !e.parens; }
bool is_literal(const Expr &e) { return e.kind == Expr::Kind::Int && !e.parens && !e.is_char; }

std::uint64_t max_of(Scalar s) {
    switch (s) {
    case Scalar::I64: return 9223372036854775807ull;  // B1 §6.6, also under unary minus
    case Scalar::U8: return 0xFFull;
    case Scalar::U16: return 0xFFFFull;
    case Scalar::U32: return 0xFFFFFFFFull;
    case Scalar::U64: return 0xFFFFFFFFFFFFFFFFull;
    case Scalar::Size: return 0xFFFFFFFFFFFFFFFFull;  // of this representation; the domain is unbounded
    case Scalar::Bool: return 0;
    }
    return 0;
}

class Checker {
public:
    Checker(const Program &p, TypeTable *types, CheckObserver *observer = nullptr, CheckRecovery *recovery = nullptr)
        : program_(p), types_(types), observer_(observer), recovery_(recovery) {}

    void register_builtins() {
        errors_.emplace("Alloc", &builtin_alloc_error());  // B3-02 §4.3: a declared `Alloc` is then T002
        for (const Function &f : builtin_io_functions()) functions_.emplace(f.name, &f);  // B8-CORE §4.7
        for (const HostPrimitive &p : host_primitives())  // B8-CORE §4.9: only an allowed service's primitives
            if (program_.allowed & p.service) functions_.emplace(p.f.name, &p.f);
    }

    void register_item(ItemKind kind, std::size_t i) {  // B1 §5.1, B3 §5.1, B8 §5.1: one namespace for items
        std::string_view name;
        Span at;
        switch (kind) {
        case ItemKind::Error: name = program_.errors[i].name; at = program_.errors[i].name_span; break;
        case ItemKind::Function: name = program_.functions[i].name; at = program_.functions[i].name_span; break;
        case ItemKind::Struct: name = program_.structs[i].name; at = program_.structs[i].name_span; break;
        case ItemKind::Enum: name = program_.enums[i].name; at = program_.enums[i].name_span; break;
        }
        if (is_item(name)) fail("T002", at, "duplicate item '" + std::string(name) + "'");
        switch (kind) {
        case ItemKind::Error: errors_.emplace(name, &program_.errors[i]); break;
        case ItemKind::Function: functions_.emplace(name, &program_.functions[i]); break;
        case ItemKind::Struct: structs_.emplace(name, &program_.structs[i]); break;
        case ItemKind::Enum: enums_.emplace(name, &program_.enums[i]); break;
        }
    }

    void run() {
        register_builtins();
        for (const auto &[kind, i] : program_.order) register_item(kind, i);
        for (const ErrorDecl &d : program_.errors) error_decl(d);
        for (const EnumDecl &d : program_.enums) enum_decl(d);
        for (const StructDecl &d : program_.structs) struct_decl(d);
        for (const StructDecl &d : program_.structs) struct_size(d.name, d.name_span);  // T025
        for (const StructDecl &d : program_.structs) extern_struct_check(d);            // F004
        for (const Function &f : program_.functions) function(f);
        check_main();
    }

    void check_error_decl(const ErrorDecl &d) { error_decl(d); }
    void check_enum_decl(const EnumDecl &d) { enum_decl(d); }
    void check_struct_decl(const StructDecl &d) { struct_decl(d); }
    void check_struct_size(const StructDecl &d) { struct_size(d.name, d.name_span); }
    void check_extern_struct(const StructDecl &d) { extern_struct_check(d); }
    void check_function(const Function &f) { function(f); }
    [[nodiscard]] const std::map<std::string_view, std::uint64_t> &struct_sizes() const { return sizes_; }

    void check_main() {
        if (program_.library_mode) return;
        const auto main_it = functions_.find("main");  // B1 §6.7, B3 §6.1
        if (main_it == functions_.end()) fail("T009", Span{}, "program has no 'fn main() -> i64'");
        const Function &m = *main_it->second;
        if (!m.params.empty() || m.return_type != Type::I64 || m.error)
            fail("T009", m.name_span, "'main' must be declared exactly as 'fn main() -> i64'");
    }

private:
    const Program &program_;
    TypeTable *types_;
    std::map<std::string_view, const Function *> functions_;
    std::map<std::string_view, const ErrorDecl *> errors_;
    std::map<std::string_view, const StructDecl *> structs_;  // B8-CORE §4.3
    std::map<std::string_view, const EnumDecl *> enums_;      // B8-CORE §4.5
    std::map<std::string_view, std::uint64_t> sizes_;         // struct sizes, once computed (§4.3)
    std::set<std::string> extern_symbols_;                    // B5 (proposed): distinct external C symbol names (F003)
    int loops_ = 0;                                           // enclosing loops of the current statement (T023)
    std::vector<std::map<std::string_view, Local>> scopes_;  // innermost last; scopes_[0] = parameters
    const Function *current_ = nullptr;
    CheckObserver *observer_ = nullptr;       // analysis only; null in every compile
    CheckRecovery *recovery_ = nullptr;       // analysis only; null in every compile

    // Analysis only. `check` is the same code in both modes; in a compile `guarded`
    // is a plain call, so the first error ends the run exactly as it always has. In
    // analysis the first error of an item is kept in `recovery_` and checking continues
    // past it, to record the names after it. Later errors of that item are dropped.
    template <class F>
    void guarded(F &&check) {
        if (!recovery_) {
            check();
            return;
        }
        const std::size_t depth = scopes_.size();
        const int loops = loops_;
        try {
            check();
        } catch (const CheckError &e) {
            recovery_->record(e.diag);
            scopes_.resize(depth);
            loops_ = loops;
        }
    }
    // `guarded` for a check of expression e. After a failure, visits what that check
    // did not reach, so the names in e are still recorded.
    template <class F>
    void checked(const Expr &e, F &&check) {
        if (!recovery_) {
            check();
            return;
        }
        const std::size_t depth = scopes_.size();
        const int loops = loops_;
        bool failed = false;
        try {
            check();
        } catch (const CheckError &error) {
            recovery_->record(error.diag);
            failed = true;
        }
        // Outside the handler: MSVC runs a handler on top of the frames being unwound,
        // so recursing from inside it can overflow bagc's 1 MiB stack at the nesting limit.
        if (failed) {
            scopes_.resize(depth);
            loops_ = loops;
            revisit(e);
        }
    }
    void revisit(const Expr &e) {
        try {
            value(e, std::nullopt);
            return;
        } catch (const CheckError &) {
        }
        if (e.kind == Expr::Kind::StructLit && structs_.count(e.text)) {
            const Type t = Type::named(Type::Kind::Struct, e.text);
            for (const auto &[name, span] : e.fields) {
                try {
                    field_type(t, name, span, &span, "field_init");
                } catch (const CheckError &) {
                }
            }
        }
        for (const auto &k : e.kids)
            if (k) revisit(*k);
    }
    void flush_pending() {
        if (!recovery_) return;
        if (auto d = recovery_->take()) throw CheckError{std::move(*d)};
    }
    void bind(std::string_view name, const char *kind, const Span &reference, const Span &declaration, const Type &t,
              std::string_view container = {}) {
        if (observer_) observer_->on_binding(name, container, kind, reference, declaration, t);
    }
    void unresolved(std::string_view name, const char *kind, const Span &reference, const Type &t = Type::I64) {
        if (observer_) observer_->on_unresolved(name, kind, reference, t);
    }
    // The declaration of a top-level item, for a name used where it is not valid.
    [[nodiscard]] std::optional<Span> item_span(std::string_view name) const {
        if (const auto f = functions_.find(name); f != functions_.end()) return f->second->name_span;
        if (const auto e = errors_.find(name); e != errors_.end()) return e->second->name_span;
        if (const auto s = structs_.find(name); s != structs_.end()) return s->second->name_span;
        if (const auto n = enums_.find(name); n != enums_.end()) return n->second->name_span;
        return std::nullopt;
    }

    [[nodiscard]] const Local *lookup(std::string_view name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            const auto f = it->find(name);
            if (f != it->end()) return &f->second;
        }
        return nullptr;
    }
    [[nodiscard]] bool is_item(std::string_view name) const {
        return functions_.count(name) || errors_.count(name) || structs_.count(name) || enums_.count(name);
    }

    // B1 §5.3: no shadowing of any visible parameter, local, function or error type.
    void declare(std::string_view name, const Span &at, Local local, const char *kind = nullptr, const Span *full = nullptr) {
        if (observer_ && kind)
            observer_->on_local(name, kind, at, full ? *full : at, local.type, local.is_mut, current_);
        if (lookup(name) || is_item(name))
            fail("T002", at, "'" + std::string(name) + "' is already visible here; Baglang has no shadowing");
        local.declaration = at;
        scopes_.back().emplace(name, local);
    }

    void error_decl(const ErrorDecl &d) {  // B3-CORE §5.1
        std::set<std::string_view> names;
        std::set<std::uint64_t> values;
        for (const Variant &v : d.variants) {
            if (!names.insert(v.name).second) fail("T002", v.span, "duplicate variant '" + std::string(v.name) + "'");
            const auto value = literal_value(v.value);
            if (!value || *value < 1 || *value > 255)
                fail("T017", v.value_span, "error variant values must be 1 to 255");
            if (!values.insert(*value).second) fail("T017", v.value_span, "duplicate error variant value");
        }
    }

    void enum_decl(const EnumDecl &d) {  // B8-CORE §4.5
        std::set<std::string_view> names;
        for (const auto &[v, span] : d.variants)
            if (!names.insert(v).second) fail("T002", span, "duplicate variant '" + std::string(v) + "'");
    }

    void struct_decl(const StructDecl &d) {  // B8-CORE §4.3
        std::set<std::string_view> names;
        for (const Field &f : d.fields) {
            guarded([&] {
                if (!names.insert(f.name).second) fail("T002", f.span, "duplicate field '" + std::string(f.name) + "'");
                resolve(f.type, f.span);
            });
        }
        flush_pending();
    }

    // B8-CORE §4.3: the abstract size of a value type (T025 for a cycle or a struct over 65 536 bytes).
    std::uint64_t size_of(const Type &t, const Span &at) {
        switch (t.kind) {
        case Type::Kind::Scalar:
            switch (t.scalar) {
            case Scalar::Bool: case Scalar::U8: return 1;
            case Scalar::U16: return 2;
            case Scalar::U32: return 4;
            default: return 8;
            }
        case Type::Kind::Error: return 1;
        case Type::Kind::Enum: return 2;
        case Type::Kind::Struct: return struct_size(t.error, at);
        default: return 0;
        }
    }
    // Iterative (Luna B8-01b review #1): a legal chain of tens of thousands of
    // nested structs must neither exhaust the native stack nor go quadratic.
    std::uint64_t struct_size(std::string_view name, const Span &at) {
        if (const auto it = sizes_.find(name); it != sizes_.end()) return it->second;
        (void)at;
        struct Frame {
            std::string_view name;
            std::size_t next;  // the next field to visit
        };
        std::vector<Frame> stack{{name, 0}};
        std::set<std::string_view> active{name};
        while (!stack.empty()) {
            const auto sit = structs_.find(stack.back().name);
            if (sit == structs_.end()) fail("T001", at, "unknown type '" + std::string(stack.back().name) + "'");
            const StructDecl &d = *sit->second;
            if (stack.back().next < d.fields.size()) {
                const Field &f = d.fields[stack.back().next++];
                if (f.type.kind != Type::Kind::Struct || sizes_.count(f.type.error)) continue;
                if (active.count(f.type.error))
                    fail("T025", f.span, "struct '" + std::string(f.type.error) + "' contains itself");
                active.insert(f.type.error);
                stack.push_back({f.type.error, 0});
                continue;
            }
            std::uint64_t total = 0;  // every nested struct is sized by now
            for (const Field &f : d.fields) total += size_of(f.type, f.span);  // each <= 65 536, at most 1 023 terms
            if (program_.general) {
                if (total > kFrameEncodingBytes) host_resource_failure("struct '" + std::string(d.name) + "' does not fit this implementation's frame encoding");
            } else if (total > 65536) {
                fail("T025", d.name_span, "struct '" + std::string(d.name) + "' is larger than 65536 bytes");
            }
            sizes_.emplace(d.name, total);
            active.erase(d.name);
            stack.pop_back();
        }
        return sizes_.at(name);
    }

    // A named type must name a declaration of its kind (B8-CORE §3.1 lets the
    // parser classify it; anything it could not is Kind::Error).
    void resolve_name(Type::Kind kind, std::string_view name, const Span &at, const Span &reference) {
        if (kind == Type::Kind::Struct) {
            if (const auto d = structs_.find(name); d != structs_.end()) {
                bind(name, "type_ref", reference, d->second->name_span, Type::named(kind, name));
                return;
            }
            unresolved(name, "type_ref", reference, Type::named(Type::Kind::Error, name));
            fail("T001", at, "unknown type '" + std::string(name) + "'");
        }
        if (kind == Type::Kind::Enum) {
            if (const auto d = enums_.find(name); d != enums_.end()) {
                bind(name, "type_ref", reference, d->second->name_span, Type::named(kind, name));
                return;
            }
            unresolved(name, "type_ref", reference, Type::named(Type::Kind::Error, name));
            fail("T001", at, "unknown type '" + std::string(name) + "'");
        }
        if (const auto d = errors_.find(name); d != errors_.end()) {
            bind(name, "type_ref", reference, d->second->name_span, Type::named(Type::Kind::Error, name));
            return;
        }
        unresolved(name, "type_ref", reference, Type::named(Type::Kind::Error, name));
        if (functions_.count(name)) fail("T001", at, "'" + std::string(name) + "' is a function, not a type");
        fail("T001", at, "unknown type '" + std::string(name) + "'");
    }

    // A type written in a parameter, annotation, field or return must name something that exists.
    void resolve(const Type &t, const Span &at) {
        const Span &reference = t.name_span.end > t.name_span.begin ? t.name_span : at;
        if (t.kind == Type::Kind::Error || t.kind == Type::Kind::Struct || t.kind == Type::Kind::Enum)
            resolve_name(t.kind, t.error, at, reference);
        if (t.is_sequence() && t.elem != Type::Kind::Scalar) {
            resolve_name(t.elem, t.error, at, reference);
            if (t.elem == Type::Kind::Error)  // B3 §4.1, B8 §4.1: an error type is not an element type
                fail("T003", at, "an error type cannot be an element type");
        }
        if (t.kind == Type::Kind::Array) {
            array_extent(t.len, size_of(t.element(), at), at);
        }
    }

    // B3 §3.7, B8 §4.4. In the general profile only the frame encoding can refuse an array.
    void array_extent(std::uint64_t count, std::uint64_t element_bytes, const Span &at) const {
        if (program_.general) {
            if (count * element_bytes > kFrameEncodingBytes || count > kFrameEncodingBytes)
                host_resource_failure("a local array does not fit this implementation's frame encoding; use own []T");
            return;
        }
        if (count > 65536) fail("T018", at, "array length exceeds 65536");
        if (count * element_bytes > 524288) fail("T018", at, "array larger than 524288 bytes");
    }

    // An index, slice bound or allocation count: i64, or in the general profile size (ADR-0026 D3).
    void extent_operand(const Expr &e) {
        if (!program_.general || flexible(e)) {
            expect(e, Type::I64);
            return;
        }
        const Type t = value(e, std::nullopt);
        if (t != Type::I64 && !t.is_scalar(Scalar::Size)) fail("T003", e.span, "expected i64 or size, found " + type_name(t));
    }

    static bool is_valid_c_ident(std::string_view s) {
        if (s.empty() || s.size() > 512) return false;
        const unsigned char c0 = static_cast<unsigned char>(s[0]);
        if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
        for (std::size_t i = 1; i < s.size(); i++) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        }
        return true;
    }

    static bool is_reserved_ffi_symbol(std::string_view s) {
        return s == "main" || s.starts_with("__bag_") || s.starts_with("bag_rt_") ||
               s.starts_with("bagffi_") || s.starts_with("__imp_");
    }

    static bool is_lifecycle_collision(std::string_view s, std::string_view pfx) {
        if (pfx.empty() || s.size() <= pfx.size() || !s.starts_with(pfx)) return false;
        const std::string_view suf = s.substr(pfx.size());
        return suf == "_init" || suf == "_shutdown" || suf == "_abi_version" ||
               suf == "_debug_state" || suf == "_debug_inject_fault";
    }

    static bool is_c_scalar(const Type &t) {
        return t.kind == Type::Kind::Scalar && t.scalar != Scalar::Size;
    }

    bool is_c_value_type(const Type &t) const {
        if (is_c_scalar(t)) return true;
        if (t.kind == Type::Kind::Struct) {
            const auto it = structs_.find(t.error);
            return it != structs_.end() && it->second->is_extern_c;
        }
        return false;
    }

    bool is_c_param_type(const Type &t) const {
        if (is_c_value_type(t)) return true;
        return t.kind == Type::Kind::Slice && t.elem == Type::Kind::Scalar && t.scalar == Scalar::U8;
    }

    void extern_struct_check(const StructDecl &d) {
        if (!d.is_extern_c) return;
        for (const Field &f : d.fields) {
            guarded([&] {
                if (!is_c_value_type(f.type))
                    fail("F004", f.span,
                         "field '" + std::string(f.name) + "' of type '" + type_name(f.type) +
                             "' is not eligible in an 'extern \"C\" struct'");
            });
        }
        flush_pending();
    }

    void function(const Function &f) {
        current_ = &f;
        scopes_.clear();
        scopes_.emplace_back();
        if (f.extern_kind != ExternKind::None) {
            const std::string ext_sym = f.extern_name.empty() ? std::string(f.name) : literal_bytes(f.extern_name);
            const Span sym_span = f.extern_name.empty() ? f.name_span : f.extern_name_span;
            guarded([&] {
                if (!is_valid_c_ident(ext_sym) || is_reserved_ffi_symbol(ext_sym) ||
                    (program_.library_mode && is_lifecycle_collision(ext_sym, program_.lib_prefix)) || f.name == "main")
                    fail("F002", sym_span, "invalid or reserved external C symbol '" + ext_sym + "'");
                if (!extern_symbols_.insert(ext_sym).second)
                    fail("F003", sym_span, "duplicate external C symbol '" + ext_sym + "'");
                if (f.extern_kind == ExternKind::Import) {
                    if (f.error) fail("F005", f.error_span, "foreign 'extern \"C\"' import cannot declare an error type");
                    if (!(program_.allowed & kServiceForeign))
                        fail("F007", f.name_span, "foreign 'extern \"C\"' import requires '--allow foreign'");
                    if (std::find(program_.ffi_allow.begin(), program_.ffi_allow.end(), ext_sym) == program_.ffi_allow.end())
                        fail("F008", sym_span, "foreign import '" + ext_sym + "' is not in the declared '--ffi-allow' allowlist");
                }
                if (f.params.size() > 12)
                    fail("F006", f.name_span, "foreign 'extern \"C\"' function exceeds the 12-parameter limit");
            });
        }
        guarded([&] {
            if (!f.error) return;
            const auto d = errors_.find(*f.error);
            if (d == errors_.end()) {
                unresolved(*f.error, "error_ref", f.error_span, Type::named(Type::Kind::Error, *f.error));
                fail("T001", f.error_span, "unknown error type '" + std::string(*f.error) + "'");
            }
            bind(*f.error, "error_ref", f.error_span, d->second->name_span, Type::named(Type::Kind::Error, *f.error));
        });
        guarded([&] {
            resolve(f.return_type, f.name_span);
            if (f.return_type.kind == Type::Kind::Error)  // B8 §4.2: error types are not returned
                fail("T003", f.name_span, "an error type cannot be a return type");
            if (f.extern_kind != ExternKind::None && !is_c_value_type(f.return_type))
                fail("F004", f.name_span,
                     "return type '" + type_name(f.return_type) + "' is not eligible at the 'extern \"C\"' boundary");
        });
        for (const Param &p : f.params) {  // B1 §5.2, §6.2
            guarded([&] {
                resolve(p.type, p.span);
                if (f.extern_kind != ExternKind::None && !is_c_param_type(p.type))
                    fail("F004", p.span,
                         "parameter '" + std::string(p.name) + "' of type '" + type_name(p.type) +
                             "' is not eligible at the 'extern \"C\"' boundary");
            });
            guarded([&] { declare(p.name, p.span, Local{p.type, false}); });
        }
        if (f.extern_kind == ExternKind::Import) {
            flush_pending();
            return;
        }
        loops_ = 0;
        block(f.body);
        guarded([&] {
            if (block_can_complete(f.body))  // B8 §6.2
                fail("T006", f.body_span, "function '" + std::string(f.name) + "' can reach its end without 'return'");
        });
        flush_pending();
    }

    void block(const Block &b, const std::vector<std::pair<Param, bool>> &bound = {}, const char *bound_kind = nullptr) {
        scopes_.emplace_back();
        for (const auto &[p, is_mut] : bound) guarded([&] { declare(p.name, p.span, Local{p.type, is_mut}, bound_kind); });
        for (std::size_t i = 0; i < b.size(); i++) {
            guarded([&] {
                if (i > 0 && !can_complete(*b[i - 1]))  // B1 §6.5, B8 §6.2
                    fail("T007", b[i]->span, "unreachable statement after one that cannot complete normally");
            });
            guarded([&] { statement(*b[i]); });
        }
        scopes_.pop_back();
    }

    // Checks call c as consumed (B3 §6.2), then requires its callee to be fallible.
    const Function &fallible_call(const Expr &c) {
        call(c, true);  // unknown names, arity and arguments first: T001, T003, T005
        const Function &callee = *functions_.find(c.text)->second;
        if (!callee.error) fail("T015", c.span, "'" + std::string(c.text) + "' cannot fail");
        record(c, callee.return_type);
        return callee;
    }

    void statement(const Stmt &s) {
        switch (s.kind) {
        case Stmt::Kind::Let: {  // B1 §5.2, §6.1; B3 §4.4, §4.5
            Type t = Type::named(Type::Kind::Error, kUnknownType);
            if (s.annotation) {
                guarded([&] { resolve(*s.annotation, s.name_span); });
                t = *s.annotation;
                checked(*s.expr, [&] {
                    if (t.kind == Type::Kind::Array) {
                        array_init(*s.expr, &t);
                    } else {
                        expect(*s.expr, t);
                    }
                });
            } else {
                checked(*s.expr, [&] {
                    if (s.expr->kind == Expr::Kind::ArrayRep || s.expr->kind == Expr::Kind::ArrayList) {
                        t = array_init(*s.expr, nullptr);
                    } else {
                        t = value(*s.expr, std::nullopt);
                        if (t.kind == Type::Kind::Array || t.kind == Type::Kind::Slice)  // B3 §4.2
                            fail("T003", s.expr->span, "arrays and slices cannot be copied into a new binding");
                    }
                });
            }
            declare(s.name, s.name_span, Local{t, s.is_mut}, "variable", &s.span);
            return;
        }
        case Stmt::Kind::LetElse: {  // B3 §6.2, §6.3; B3-02 §3.1: the initialiser may be an alloc
            Type result = s.annotation ? *s.annotation : Type::named(Type::Kind::Error, kUnknownType);
            std::string_view error_type = kUnknownType;
            bool initialised = false;
            checked(*s.expr, [&] {
                if (s.expr->kind == Expr::Kind::Alloc) {
                    if (s.annotation) resolve(*s.annotation, s.name_span);
                    result = alloc(*s.expr, s.annotation);
                    error_type = "Alloc";
                } else {
                    const Function &callee = fallible_call(*s.expr);
                    result = callee.return_type;
                    error_type = *callee.error;
                }
                initialised = true;
            });
            guarded([&] {
                if (!s.annotation) return;
                resolve(*s.annotation, s.name_span);
                if (initialised && *s.annotation != result)
                    fail("T003", s.expr->span, "initialiser is " + type_name(result) + ", declared " + type_name(*s.annotation));
            });
            Type err;
            err.kind = Type::Kind::Error;
            err.error = error_type;
            block(s.body, {{Param{s.err_name, s.err_span, err}, false}}, "error_binding");
            guarded([&] {
                if (block_can_complete(s.body))
                    fail("T016", s.span, "the 'else' block of 'let ... else' must not complete normally");
            });
            declare(s.name, s.name_span, Local{result, s.is_mut}, "variable", &s.span);
            return;
        }
        case Stmt::Kind::Assign: {  // B1 §6.2; B8 §4.4 for a field place
            checked(*s.expr, [&] {
                const Local *target = lookup(s.name);
                if (!target) {
                    unresolved(s.name, "var_write", s.name_span);
                    if (is_item(s.name)) fail("T003", s.name_span, "cannot assign to '" + std::string(s.name) + "'");
                    fail("T001", s.name_span, "unknown name '" + std::string(s.name) + "'");
                }
                bind(s.name, "var_write", s.name_span, target->declaration, target->type);
                if (target->type.kind == Type::Kind::Array || target->type.kind == Type::Kind::Slice)
                    fail("T003", s.name_span, "arrays and slices cannot be assigned as a whole");  // B3 §4.2, §5.4
                if (!s.path.empty() && target->type.kind != Type::Kind::Struct)
                    fail("T003", s.name_span, "'" + std::string(s.name) + "' has no fields");
                const Type place = field_path(target->type, s.path);
                if (!target->is_mut)
                    fail("T004", s.name_span, "'" + std::string(s.name) + "' is immutable (declare it with 'let mut')");
                expect(*s.expr, place);
            });
            return;
        }
        case Stmt::Kind::AssignIndex: {  // B3 §5.4, §7.2
            bool place_ready = false;
            Type place;
            checked(*s.expr, [&] {
                const Local *target = lookup(s.name);
                if (!target) {
                    unresolved(s.name, "var_write", s.name_span);
                    if (is_item(s.name)) fail("T003", s.name_span, "'" + std::string(s.name) + "' cannot be indexed");
                    fail("T001", s.name_span, "unknown name '" + std::string(s.name) + "'");
                }
                bind(s.name, "var_write", s.name_span, target->declaration, target->type);
                const Type &t = target->type;
                if (t.kind != Type::Kind::Array && t.kind != Type::Kind::Slice && t.kind != Type::Kind::Own)
                    fail("T003", s.name_span, "'" + std::string(s.name) + "' is not an array, slice or owned buffer");
                place = field_path(t.element(), s.path);  // B8 §4.4
                place_ready = true;
                const bool writable = t.kind == Type::Kind::Slice ? t.is_mut : target->is_mut;  // B3-02 §4.6
                if (!writable) fail("T004", s.name_span, "'" + std::string(s.name) + "' is not writable");
                extent_operand(*s.expr);
            });
            if (place_ready) {
                checked(*s.expr2, [&] { expect(*s.expr2, place); });
            } else if (recovery_) {
                revisit(*s.expr2);
            }
            return;
        }
        case Stmt::Kind::If: {  // B1 §6.4
            checked(*s.expr, [&] {
                if (value(*s.expr, std::nullopt) != Type::Bool) fail("T010", s.expr->span, "'if' condition must be bool");
            });
            block(s.body);
            if (s.else_branch) statement(*s.else_branch);
            return;
        }
        case Stmt::Kind::For: {  // B3 §5.2, §6.4
            checked(*s.expr, [&] { expect(*s.expr, Type::I64); });
            checked(*s.expr2, [&] { expect(*s.expr2, Type::I64); });
            loops_++;
            block(s.body, {{Param{s.name, s.name_span, Type::I64}, false}}, "loop_variable");
            loops_--;
            return;
        }
        case Stmt::Kind::While:  // B8 §6.1
            checked(*s.expr, [&] {
                if (value(*s.expr, std::nullopt) != Type::Bool) fail("T010", s.expr->span, "'while' condition must be bool");
            });
            loops_++;
            block(s.body);
            loops_--;
            return;
        case Stmt::Kind::Loop:
            loops_++;
            block(s.body);
            loops_--;
            return;
        case Stmt::Kind::Break:
        case Stmt::Kind::Continue:
            if (loops_ == 0) fail("T023", s.span, std::string(s.kind == Stmt::Kind::Break ? "'break'" : "'continue'") + " outside a loop");
            return;
        case Stmt::Kind::Match:
            match(s);
            return;
        case Stmt::Kind::Return:  // B1 §6.5, B3 §6.1
            checked(*s.expr, [&] { expect(*s.expr, current_->return_type); });
            return;
        case Stmt::Kind::Fail: {  // B3 §6.1
            checked(*s.expr, [&] {
                if (!current_->error) fail("T015", s.span, "'fail' in a function that cannot fail");
                Type err;
                err.kind = Type::Kind::Error;
                err.error = *current_->error;
                expect(*s.expr, err);
            });
            return;
        }
        case Stmt::Kind::CallStmt: {  // B1 §6.3; B3 §6.2
            checked(*s.expr, [&] {
                const Type t = s.expr->kind == Expr::Kind::Try ? try_expr(*s.expr, std::nullopt) : call(*s.expr, false);
                if (t.kind == Type::Kind::Own)  // B3-02 §4.4
                    fail("T019", s.expr->span, "the owned buffer this call returns would be dropped unseen: bind it with 'let'");
            });
            return;
        }
        case Stmt::Kind::Drop: {  // B3-02 §3, §5.2 (the state rules are in ownership.cpp)
            const Local *l = lookup(s.name);
            if (!l) {
                unresolved(s.name, "var_drop", s.name_span);
                if (is_item(s.name)) fail("T003", s.name_span, "'" + std::string(s.name) + "' is not an owned buffer");
                fail("T001", s.name_span, "unknown name '" + std::string(s.name) + "'");
            }
            bind(s.name, "var_drop", s.name_span, l->declaration, l->type);
            if (l->type.kind != Type::Kind::Own)
                fail("T003", s.name_span, "'drop' needs an owned buffer, found " + type_name(l->type));
            return;
        }
        case Stmt::Kind::Nested:
            block(s.body);
            return;
        }
    }

    // B8 §4.4: the type of field path `path` applied to a value of type t.
    Type field_path(Type t, const std::vector<std::pair<std::string_view, Span>> &path) {
        for (const auto &[name, span] : path) t = field_type(t, name, span);
        return t;
    }
    Type field_type(const Type &t, std::string_view name, const Span &at, const Span *reference = nullptr,
                    const char *kind = "field_access") {
        const Span &ref = reference ? *reference : at;
        if (t.kind != Type::Kind::Struct) {
            unresolved(name, kind, ref);
            fail("T003", at, type_name(t) + " has no fields");
        }
        const auto sit = structs_.find(t.error);
        if (sit == structs_.end()) fail("T001", at, "unknown type '" + std::string(t.error) + "'");
        for (const Field &f : sit->second->fields)
            if (f.name == name) {
                bind(name, kind, ref, f.span, f.type);
                return f.type;
            }
        unresolved(name, kind, ref);
        fail("T001", at, "struct '" + std::string(t.error) + "' has no field '" + std::string(name) + "'");
    }

    // B8 §6.3: match on an enum, error type or integer.
    void match(const Stmt &s) {
        Type t = Type::named(Type::Kind::Error, kUnknownType);
        checked(*s.expr, [&] {
            t = value(*s.expr, std::nullopt);
            const bool named = t.kind == Type::Kind::Enum || t.kind == Type::Kind::Error;
            if (!named && !t.is_integer()) fail("T003", s.expr->span, "'match' needs an enum, error or integer value, found " + type_name(t));
        });
        std::set<std::pair<bool, std::uint64_t>> seen;  // (negative, magnitude) or (false, ordinal/value)
        bool has_else = false;
        for (const Arm &a : s.arms) {
            if (a.is_else) has_else = true;
            for (const auto &p : a.patterns) {
                checked(*p, [&] {
                    std::pair<bool, std::uint64_t> v{false, 0};
                    if (p->kind == Expr::Kind::Variant) {
                        const Type pt = value(*p, std::nullopt);  // T001 for unknown names
                        if (pt != t) fail("T003", p->span, "pattern of type " + type_name(pt) + " for a " + type_name(t) + " value");
                        v.second = variant_number(pt, p->member);
                    } else if (p->kind == Expr::Kind::Int) {
                        if (!t.is_integer()) fail("T003", p->span, "integer pattern for a " + type_name(t) + " value");
                        flex(*p, t);  // T008
                        v.second = *literal_value(p->text);
                    } else {  // "-" INT
                        if (t != Type::I64) fail("T003", p->span, "a negative pattern needs an i64 value");
                        flex(*p, t);
                        v = {*literal_value(p->kids[0]->text) != 0, *literal_value(p->kids[0]->text)};
                    }
                    if (!seen.insert(v).second) fail("T027", p->span, "two patterns have the same value");
                });
            }
        }
        guarded([&] {
            if (has_else) return;
            std::uint64_t all = 0;
            if (t.kind == Type::Kind::Enum) {
                if (const auto eit = enums_.find(t.error); eit != enums_.end()) all = eit->second->variants.size();
            } else if (t.kind == Type::Kind::Error) {
                if (const auto erit = errors_.find(t.error); erit != errors_.end()) all = erit->second->variants.size();
            } else if (t.is_unsigned() && max_of(t.scalar) < 65536) all = max_of(t.scalar) + 1;
            if (all == 0 || seen.size() < all) fail("T026", s.span, "'match' does not cover every value; add 'else =>'");
        });
        for (const Arm &a : s.arms) block(a.body);
    }
    std::uint64_t variant_number(const Type &t, std::string_view member) const {
        if (t.kind == Type::Kind::Enum) {
            const auto eit = enums_.find(t.error);
            if (eit == enums_.end()) return 0;
            const auto &vs = eit->second->variants;
            for (std::size_t k = 0; k < vs.size(); k++)
                if (vs[k].first == member) return k;
        } else {
            const auto erit = errors_.find(t.error);
            if (erit == errors_.end()) return 0;
            for (const Variant &v : erit->second->variants)
                if (v.name == member) return *literal_value(v.value);
        }
        return 0;
    }

    // Type of e checked against `want` (with want as e's expected type).
    void expect(const Expr &e, const Type &want) {
        const Type got = value(e, want);
        if (got != want)
            fail("T003", e.span, "expected " + type_name(want) + ", found " + type_name(got));
    }

    // An integer literal with final type t (B3 §4.4; B1 §6.6).
    void literal(const Expr &e, const Type &t) {
        if (!t.is_integer()) fail("T003", e.span, "an integer literal cannot have type " + type_name(t));
        const auto v = literal_value(e.text);
        if (t.is_scalar(Scalar::Size) && !v) host_resource_failure("a size literal exceeds this implementation's 64-bit representation");
        if (!v || *v > max_of(t.scalar)) fail("T008", e.span, "integer literal out of range for " + type_name(t));
    }

    // B3-CORE §4.5. `annotation` is the declared [N]T, or null. Returns the array type.
    Type array_init(const Expr &e, const Type *annotation) {
        if (e.kind != Expr::Kind::ArrayRep && e.kind != Expr::Kind::ArrayList)
            fail("T003", e.span, "an array must be initialised with an array literal");
        std::uint64_t count = 0;
        if (e.kind == Expr::Kind::ArrayRep) {
            const auto n = literal_value(e.count);
            if (program_.general) {
                if (!n) host_resource_failure("a local array does not fit this implementation's frame encoding; use own []T");
            } else if (!n || *n > 65536) {
                fail("T018", e.count_span, "array length exceeds 65536");
            }
            count = *n;
        } else {
            count = e.kids.size();
        }
        Type elem;
        if (annotation) {
            elem = annotation->element();
            for (const auto &k : e.kids) expect(*k, elem);
        } else {
            const Expr *rigid = nullptr;
            for (const auto &k : e.kids)
                if (!flexible(*k)) {
                    rigid = k.get();
                    break;
                }
            elem = rigid ? value(*rigid, std::nullopt) : Type::I64;
            if (elem.kind != Type::Kind::Scalar && elem.kind != Type::Kind::Struct && elem.kind != Type::Kind::Enum)
                fail("T003", rigid->span, "array elements must be scalars, structs or enums");
            for (const auto &k : e.kids) expect(*k, elem);
        }
        array_extent(count, size_of(elem, e.span), e.span);  // B8 §4.4
        if (annotation && annotation->len != count)
            fail("T003", e.span, "array literal has " + std::to_string(count) + " elements, declared " +
                                     std::to_string(annotation->len));
        Type t = Type::sequence_of(Type::Kind::Array, elem);
        t.len = static_cast<std::uint32_t>(count);
        return record(e, t);
    }

    // The type of a bare name used as an index, slice or len source (B3 §3.3a, §4.3).
    Type sequence(const Expr &e) {
        if (e.kind == Expr::Kind::Str && !e.parens)  // B8 §4.6
            fail("T011", e.span, "a string literal can only be passed directly as a []u8 call argument");
        if (!is_bare_name(e)) fail("T003", e.span, "only a name can be indexed, sliced or measured");
        const Local *l = lookup(e.text);
        if (!l) {
            unresolved(e.text, "var_read", e.name_span);
            if (is_item(e.text)) fail("T003", e.span, "'" + std::string(e.text) + "' is not an array or slice");
            fail("T001", e.span, "unknown name '" + std::string(e.text) + "'");
        }
        bind(e.text, "var_read", e.name_span, l->declaration, l->type);
        if (!l->type.is_sequence()) fail("T003", e.span, "'" + std::string(e.text) + "' is not an array, slice or owned buffer");
        return record(e, l->type);
    }

    // B3 §6.2: try c. B3-02 §4.5: try alloc [v; n], typed by the expected type `want`.
    Type try_expr(const Expr &e, const std::optional<Type> &want) {
        if (e.kids[0]->kind == Expr::Kind::Alloc) {
            const Type t = alloc(*e.kids[0], want);
            if (!current_->error || *current_->error != "Alloc")
                fail("T015", e.span, "'try alloc' needs an enclosing function that fails with Alloc");
            return t;
        }
        const Function &callee = fallible_call(*e.kids[0]);
        if (!current_->error || *current_->error != *callee.error)
            fail("T015", e.span, "'try' needs an enclosing function that fails with " + std::string(*callee.error));
        return callee.return_type;
    }

    // B3-02 §4.5: alloc [v; n]. The element type comes from an expected own []T,
    // else from v by B3 §4.4 (default i64); n is i64.
    Type alloc(const Expr &e, const std::optional<Type> &want) {
        Type elem;
        if (want && want->kind == Type::Kind::Own) {
            elem = want->element();
            expect(*e.kids[0], elem);
        } else {
            elem = value(*e.kids[0], std::nullopt);
            if (elem.kind != Type::Kind::Scalar && elem.kind != Type::Kind::Struct && elem.kind != Type::Kind::Enum)
                fail("T003", e.kids[0]->span, "an owned buffer's elements must be scalars, structs or enums");
        }
        extent_operand(*e.kids[1]);
        return record(e, Type::sequence_of(Type::Kind::Own, elem));
    }

    // A call; `consumed` says whether it is under `try` or `let ... else` (B3 §6.2).
    Type call(const Expr &e, bool consumed) {
        if (lookup(e.text)) fail("T003", e.span, "'" + std::string(e.text) + "' is a variable, not a function");
        if (errors_.count(e.text) || structs_.count(e.text) || enums_.count(e.text))
            fail("T003", e.span, "'" + std::string(e.text) + "' is a type, not a function");
        const auto f = functions_.find(e.text);
        if (f == functions_.end()) {
            unresolved(e.text, "call", e.name_span);
            if (const unsigned s = host_service_of(e.text); s && !(program_.allowed & s))  // B8-CORE §4.9
                fail("T028", e.span, "'" + std::string(e.text) + "' needs the host service '" + host_service_name(s) +
                                         "', which this build does not allow");
            fail("T001", e.span, "unknown function '" + std::string(e.text) + "'");
        }
        const Function &callee = *f->second;
        bind(e.text, "call", e.name_span, callee.name_span, callee.return_type);
        if (program_.library_mode && (is_io_builtin(e.text) || host_primitive(e.text)))
            fail("F009", e.span, "host I/O or service '" + std::string(e.text) + "' is not allowed in an embedded library build");
        if (callee.error && !consumed)
            fail("T014", e.span, "the result of '" + std::string(e.text) + "' can be an error: use 'try' or 'let ... else'");
        if (callee.params.size() != e.kids.size())
            fail("T005", e.span,
                 "'" + std::string(e.text) + "' takes " + std::to_string(callee.params.size()) + " argument(s), got " +
                     std::to_string(e.kids.size()));
        for (std::size_t i = 0; i < e.kids.size(); i++) argument(*e.kids[i], callee.params[i].type);
        aliasing(e);
        return callee.return_type;
    }

    void argument(const Expr &a, const Type &param) {  // B3 §5.3, §5.4
        if (a.kind == Expr::Kind::Str) {  // B8 §4.6: only for a []u8 parameter
            if (a.parens || param.kind != Type::Kind::Slice || param.is_mut)
                fail("T011", a.span, "a string literal can only be passed for a []u8 parameter");
            if (param.element() != Type::of(Scalar::U8)) fail("T003", a.span, "a string literal is []u8, not " + type_name(param));
            record(a, param);
            return;
        }
        if (a.kind == Expr::Kind::Slice && a.parens)
            fail("T011", a.span, "a slice argument cannot be parenthesised");
        if (param.kind == Type::Kind::Own) {  // B3-02 §4.4: a move of a bare owner name
            if (a.kind == Expr::Kind::Slice) fail("T003", a.span, "a slice was passed for a " + type_name(param) + " parameter");
            if (a.kind == Expr::Kind::Name && a.parens) {  // T019, not the T003 a parenthesised owner gets elsewhere
                const Local *l = lookup(a.text);
                if (l && l->type == param)
                    fail("T019", a.span, "an owned argument must be an owner's name: remove the parentheses");
            }
            expect(a, param);
            if (!is_bare_name(a))
                fail("T019", a.span, "an owned argument must be an owner's name: bind this value with 'let' first");
            return;
        }
        if (param.kind != Type::Kind::Slice) {
            if (a.kind == Expr::Kind::Slice) fail("T003", a.span, "a slice was passed for a " + type_name(param) + " parameter");
            expect(a, param);
            return;
        }
        if (a.kind != Expr::Kind::Slice) fail("T003", a.span, "a " + type_name(param) + " parameter needs a slice argument");
        const Type src = sequence(*a.kids[0]);
        if (src.element() != param.element())
            fail("T003", a.span, "slice of " + type_name(src.element()) + " passed for " + type_name(param));
        if (a.is_mut != param.is_mut)
            fail("T003", a.span, param.is_mut ? "a []mut parameter needs a 'mut' slice argument"
                                              : "a read-only slice parameter cannot take a 'mut' slice");
        if (a.is_mut) {
            const Local *l = lookup(a.kids[0]->text);
            const bool writable = src.kind == Type::Kind::Slice ? src.is_mut : l->is_mut;  // arrays and owners: let mut
            if (!writable) fail("T004", a.span, "'" + std::string(a.kids[0]->text) + "' is not writable");
        }
        if (!a.full) {
            extent_operand(*a.kids[1]);
            extent_operand(*a.kids[2]);
        }
        record(*a.kids[0], src);
        record(a, param);
    }

    // B3-CORE §5.5: a mut slice argument must not share its root with another slice argument.
    void aliasing(const Expr &call) {
        auto literal_range = [](const Expr &s, std::uint64_t &lo, std::uint64_t &hi) {
            if (s.full || !is_literal(*s.kids[1]) || !is_literal(*s.kids[2])) return false;
            const auto l = literal_value(s.kids[1]->text), h = literal_value(s.kids[2]->text);
            if (!l || !h) return false;
            lo = *l;
            hi = *h;
            return true;
        };
        for (std::size_t i = 0; i < call.kids.size(); i++) {
            const Expr &a = *call.kids[i];
            if (a.kind != Expr::Kind::Slice || !a.is_mut) continue;
            for (std::size_t j = 0; j < call.kids.size(); j++) {
                const Expr &b = *call.kids[j];
                if (j == i || b.kind != Expr::Kind::Slice || b.kids[0]->text != a.kids[0]->text) continue;
                std::uint64_t l1 = 0, h1 = 0, l2 = 0, h2 = 0;
                if (literal_range(a, l1, h1) && literal_range(b, l2, h2) && (h1 <= l2 || h2 <= l1)) continue;
                fail("T013", b.span, "'" + std::string(a.kids[0]->text) +
                                         "' is passed as a 'mut' slice and as another slice in the same call");
            }
        }
    }

    Type record(const Expr &e, const Type &t) {
        if (types_) (*types_)[&e] = t;
        return t;
    }

    // Type of an expression whose expected type is `want` (if any), recorded
    // for lowering (ADR-0016 D1).
    Type value(const Expr &e, const std::optional<Type> &want) {
        check_host_stack();
        return record(e, value_of(e, want));
    }

    // Implements B3-CORE §4.4 for flexible expressions and §4.3 for everything else.
    Type value_of(const Expr &e, const std::optional<Type> &want) {
        if (flexible(e)) {
            const Type t = want ? *want : Type::I64;
            flex(e, t);
            return t;
        }
        switch (e.kind) {
        case Expr::Kind::Int: break;  // always flexible
        case Expr::Kind::Bool:
            return Type::Bool;
        case Expr::Kind::Name: {  // B1 §5.4, §5.5
            if (const Local *l = lookup(e.text)) {
                bind(e.text, "var_read", e.name_span, l->declaration, l->type);
                if (e.parens && l->type.kind == Type::Kind::Own)  // B3-02 §4.4: an owner moves only by its bare name
                    fail("T003", e.span, "a parenthesised owner is not a move: write the bare name");
                return l->type;
            }
            if (const auto item = item_span(e.text)) {
                bind(e.text, "var_read", e.name_span, *item, Type::I64);
                fail("T003", e.span, "'" + std::string(e.text) + "' used as a value");
            }
            unresolved(e.text, "var_read", e.name_span);
            fail("T001", e.span, "unknown name '" + std::string(e.text) + "'");
        }
        case Expr::Kind::Str:  // B8 §4.6
            fail("T011", e.span, "a string literal can only be passed directly as a []u8 call argument");
        case Expr::Kind::Field:  // B8 §4.4
            return field_type(value(*e.kids[0], std::nullopt), e.member, e.span, &e.member_span);
        case Expr::Kind::StructLit:
            return struct_lit(e);
        case Expr::Kind::Unary: {
            if (e.text == "!") {
                expect(*e.kids[0], Type::Bool);
                return Type::Bool;
            }
            const Type t = value(*e.kids[0], std::nullopt);
            if (e.text == "-" && t != Type::I64) fail("T003", e.span, "unary '-' needs i64, found " + type_name(t));
            if (e.text == "~" && !t.is_unsigned()) fail("T003", e.span, "'~' needs an unsigned type, found " + type_name(t));
            return t;
        }
        case Expr::Kind::Binary:
            return binary(e);
        case Expr::Kind::Call:
            return call(e, false);
        case Expr::Kind::Index: {
            const Type src = sequence(*e.kids[0]);
            extent_operand(*e.kids[1]);
            return src.element();
        }
        case Expr::Kind::Slice:
            fail("T011", e.span, "a slice can only be passed directly as a call argument");
        case Expr::Kind::Cast: {  // B3 §4.3, §4.4: the operand has no expected type
            const Type t = value(*e.kids[0], std::nullopt);
            if (!t.is_integer() && t.kind != Type::Kind::Error && t.kind != Type::Kind::Enum)  // B8 §4.5
                fail("T003", e.kids[0]->span, "'as' needs an integer, error or enum operand, found " + type_name(t));
            if (e.cast_to == Scalar::Bool) fail("T003", e.span, "'as bool' is not allowed");
            return Type::of(e.cast_to);
        }
        case Expr::Kind::Try:
            return try_expr(e, want);
        case Expr::Kind::Alloc:  // B3-02 §4.5: fallible, so it needs try or let ... else
            fail("T014", e.span, "'alloc' can fail: use 'try alloc' or 'let ... = alloc ... else e { ... }'");
        case Expr::Kind::Len:
            if (e.kids[0]->kind == Expr::Kind::Slice && !e.kids[0]->parens)
                fail("T011", e.kids[0]->span, "a slice can only be passed directly as a call argument");
            sequence(*e.kids[0]);
            return e.sized ? Type::of(Scalar::Size) : Type::I64;
        case Expr::Kind::Variant: {  // B3 §5.1, B8 §4.5
            if (const auto en = enums_.find(e.text); en != enums_.end()) {
                const Type t = Type::named(Type::Kind::Enum, en->second->name);
                bind(e.text, "type_ref", e.name_span, en->second->name_span, t);
                for (const auto &[v, span] : en->second->variants)
                    if (v == e.member) {
                        bind(e.member, "variant_ref", e.member_span, span, t, e.text);
                        return t;
                    }
                unresolved(e.member, "variant_ref", e.member_span, t);
                fail("T001", e.span, "'" + std::string(e.text) + "' has no variant '" + std::string(e.member) + "'");
            }
            if (structs_.count(e.text)) fail("T003", e.span, "'" + std::string(e.text) + "' is a struct, not an enum");
            const auto d = errors_.find(e.text);
            if (d == errors_.end()) {
                unresolved(e.text, "type_ref", e.name_span, Type::named(Type::Kind::Error, e.text));
                unresolved(e.member, "variant_ref", e.member_span, Type::named(Type::Kind::Error, e.text));
                fail("T001", e.span, "unknown error type '" + std::string(e.text) + "'");
            }
            Type t;
            t.kind = Type::Kind::Error;
            t.error = d->second->name;
            bind(e.text, "type_ref", e.name_span, d->second->name_span, t);
            for (const Variant &v : d->second->variants)
                if (v.name == e.member) {
                    bind(e.member, "variant_ref", e.member_span, v.span, t, e.text);
                    return t;
                }
            unresolved(e.member, "variant_ref", e.member_span, t);
            fail("T001", e.span, "'" + std::string(e.text) + "' has no variant '" + std::string(e.member) + "'");
        }
        case Expr::Kind::ArrayRep:
        case Expr::Kind::ArrayList:
            fail("T003", e.span, "an array literal can only initialise a 'let'");
        }
        fail("T003", e.span, "unexpected expression");
    }

    // B8 §4.4: P { f: e, … }: each field once (T024), unknown names T001, written order.
    Type struct_lit(const Expr &e) {
        const auto d = structs_.find(e.text);
        if (d == structs_.end()) {
            unresolved(e.text, "struct_lit", e.name_span, Type::named(Type::Kind::Struct, e.text));
            fail("T003", e.span, "'" + std::string(e.text) + "' is not a struct");
        }
        std::set<std::string_view> given;
        const Type t = Type::named(Type::Kind::Struct, d->second->name);
        bind(e.text, "struct_lit", e.name_span, d->second->name_span, t);
        for (std::size_t k = 0; k < e.kids.size(); k++) {
            const auto &[name, span] = e.fields[k];
            const Type ft = field_type(t, name, span, &span, "field_init");
            if (!given.insert(name).second) fail("T024", span, "field '" + std::string(name) + "' given twice");
            expect(*e.kids[k], ft);
        }
        for (const Field &f : d->second->fields)
            if (!given.count(f.name)) fail("T024", e.span, "field '" + std::string(f.name) + "' is missing");
        return t;
    }

    // A flexible expression given type t, down to its literals (B3 §4.4).
    void flex(const Expr &e, const Type &t) {
        check_host_stack();
        record(e, t);
        switch (e.kind) {
        case Expr::Kind::Int:
            literal(e, t);
            return;
        case Expr::Kind::Unary:
            if (e.text == "-" && t != Type::I64) fail("T003", e.span, "unary '-' needs i64, found " + type_name(t));
            if (e.text == "~" && !t.is_unsigned()) fail("T003", e.span, "'~' needs an unsigned type, found " + type_name(t));
            flex(*e.kids[0], t);
            return;
        case Expr::Kind::Binary: {
            const std::string_view op = e.text;
            if (op == "<<" || op == ">>") {
                if (!t.is_unsigned()) fail("T003", e.span, "shifts need an unsigned left operand, found " + type_name(t));
                flex(*e.kids[0], t);
                expect(*e.kids[1], Type::of(Scalar::U32));
                return;
            }
            const bool bitwise = op == "&" || op == "|" || op == "^";
            if (bitwise && !t.is_unsigned()) fail("T003", e.span, "bitwise operators need an unsigned type, found " + type_name(t));
            if (!bitwise && !t.is_integer()) fail("T003", e.span, "arithmetic needs an integer type, found " + type_name(t));
            flex(*e.kids[0], t);
            flex(*e.kids[1], t);
            return;
        }
        default:
            return;  // not flexible: unreachable
        }
    }

    // A rigid binary expression (B3 §4.3; unification rule 2 of §4.4).
    Type binary(const Expr &e) {
        const std::string_view op = e.text;
        if (op == "&&" || op == "||") {
            expect(*e.kids[0], Type::Bool);
            expect(*e.kids[1], Type::Bool);
            return Type::Bool;
        }
        if (op == "<<" || op == ">>") {  // left is rigid here (else the shift would be flexible)
            const Type t = value(*e.kids[0], std::nullopt);
            if (!t.is_unsigned()) fail("T003", e.kids[0]->span, "shifts need an unsigned left operand, found " + type_name(t));
            expect(*e.kids[1], Type::of(Scalar::U32));
            return t;
        }
        // Operand types: the rigid side decides, and a flexible side follows it.
        const Expr &l = *e.kids[0];
        const Expr &r = *e.kids[1];
        Type t;
        if (flexible(l) && !flexible(r)) {
            t = value(r, std::nullopt);
            expect(l, t);
        } else if (!flexible(l) && flexible(r)) {
            t = value(l, std::nullopt);
            expect(r, t);
        } else {
            t = value(l, std::nullopt);
            expect(r, t);
        }
        if (op == "==" || op == "!=") {
            if (t.kind != Type::Kind::Scalar && t.kind != Type::Kind::Error && t.kind != Type::Kind::Enum)
                fail("T003", e.span, "'" + std::string(op) + "' cannot compare " + type_name(t));
            return Type::Bool;
        }
        if (op == "<" || op == "<=" || op == ">" || op == ">=") {
            if (!t.is_integer()) fail("T003", e.span, "ordering needs integers, found " + type_name(t));
            return Type::Bool;
        }
        if (op == "&" || op == "|" || op == "^") {
            if (!t.is_unsigned()) fail("T003", e.span, "bitwise operators need an unsigned type, found " + type_name(t));
            return t;
        }
        if (!t.is_integer()) fail("T003", e.span, "arithmetic needs an integer type, found " + type_name(t));
        return t;
    }
};

}  // namespace

struct CheckerSession::Impl {
    Checker checker;
    CheckRecovery *recovery;
    Impl(const Program &p, TypeTable *types, CheckObserver *observer, CheckRecovery *rec)
        : checker(p, types, observer, rec), recovery(rec) {}
};

namespace {
template <class F>
std::optional<Diagnostic> run_phase(CheckRecovery *recovery, F &&fn) {
    try {
        fn();
        if (recovery) return recovery->take();
        return std::nullopt;
    } catch (const CheckError &e) {
        if (recovery) {
            if (auto pending = recovery->take()) return pending;
        }
        return e.diag;
    }
}
}  // namespace

CheckerSession::CheckerSession(const Program &program, TypeTable *types, CheckObserver *observer,
                               CheckRecovery *recovery)
    : impl_(std::make_unique<Impl>(program, types, observer, recovery)) {}

CheckerSession::~CheckerSession() = default;

void CheckerSession::register_builtins() { impl_->checker.register_builtins(); }
std::optional<Diagnostic> CheckerSession::register_item(ItemKind kind, std::size_t index) {
    return run_phase(impl_->recovery, [&] { impl_->checker.register_item(kind, index); });
}
std::optional<Diagnostic> CheckerSession::check_error_decl(const ErrorDecl &d) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_error_decl(d); });
}
std::optional<Diagnostic> CheckerSession::check_enum_decl(const EnumDecl &d) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_enum_decl(d); });
}
std::optional<Diagnostic> CheckerSession::check_struct_decl(const StructDecl &d) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_struct_decl(d); });
}
std::optional<Diagnostic> CheckerSession::check_struct_size(const StructDecl &d) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_struct_size(d); });
}
std::optional<Diagnostic> CheckerSession::check_extern_struct(const StructDecl &d) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_extern_struct(d); });
}
std::optional<Diagnostic> CheckerSession::check_function(const Function &f) {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_function(f); });
}
std::optional<Diagnostic> CheckerSession::check_main() {
    return run_phase(impl_->recovery, [&] { impl_->checker.check_main(); });
}
const std::map<std::string_view, std::uint64_t> &CheckerSession::struct_sizes() const {
    return impl_->checker.struct_sizes();
}

std::optional<Diagnostic> check(const Program &program, TypeTable *types) {
    TypeTable local;
    TypeTable &table = types ? *types : local;
    try {
        Checker(program, &table).run();
    } catch (const CheckError &e) {
        return e.diag;
    }
    return check_ownership(program, table);  // B3-02 §5.8: after every other static rule
}

}  // namespace bag
