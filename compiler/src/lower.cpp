// AST -> IR lowering (ADR-0013 §1–§4, ADR-0016 D1–D4a). Input must have
// passed bag::check(); every type comes from the checker's TypeTable.
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "ir.hpp"
#include "token.hpp"

// Keeps a helper's locals out of its recursive caller's frame (see Lowerer::call).
#if defined(_MSC_VER)
#define BAG_NOINLINE __declspec(noinline)
#else
#define BAG_NOINLINE __attribute__((noinline))
#endif

namespace bag::ir {
namespace {

Inst make(Op op) {
    Inst i;
    i.op = op;
    return i;
}

Base base_of(Scalar s) {
    switch (s) {
    case Scalar::I64: return Base::I64;
    case Scalar::U8: return Base::U8;
    case Scalar::U16: return Base::U16;
    case Scalar::U32: return Base::U32;
    case Scalar::U64: return Base::U64;
    case Scalar::Size: return Base::U64;  // ADR-0026 D3: a u64 cell with SizeAdd and SizeMul
    case Scalar::Bool: return Base::Bool;
    }
    return Base::I64;
}

// A checker guarantee did not hold. Internal control flow only; lower()
// converts it into LowerResult::error.
struct LowerError {
    Diagnostic diag;
};

[[noreturn]] void broken(const Span &at, const std::string &what) {
    throw LowerError{Diagnostic{"IR00", at, "internal error: lowering precondition violated: " + what}};
}

// Module-wide declarations (B8): struct ids in dependency order, and enums.
struct Decls {
    std::map<std::string_view, int> sid;                        // struct name -> Module::structs index
    std::map<std::string_view, const StructDecl *> structs;
    std::map<std::string_view, const EnumDecl *> enums;
    std::vector<const StructDecl *> by_sid;                     // Module::structs index -> declaration
};
const Decls *g_decls = nullptr;  // set by lower() for the duration of one call

// The IR type of a value or element of source type t (ADR-0016 D2, ADR-0024 D1).
Ty value_ty(const Type &t, const Span &at) {
    switch (t.kind) {
    case Type::Kind::Scalar: return Ty::of(base_of(t.scalar));
    case Type::Kind::Error: return Ty::Err;
    case Type::Kind::Enum: return Ty::of(Base::U16);  // ordinals (ADR-0024 D1)
    case Type::Kind::Struct: {
        const auto it = g_decls->sid.find(t.error);
        if (it == g_decls->sid.end()) broken(at, "unknown struct (T001 not enforced)");
        return Ty::strct(it->second);
    }
    default: break;
    }
    broken(at, "a sequence type used as an element");
}

// The IR type of a value of source type t. Arrays are slots, never values.
Ty to_ty(const Type &t, const Span &at) {
    switch (t.kind) {
    case Type::Kind::Slice: {
        Ty e = value_ty(t.element(), at);
        e.slice = true;
        e.mut = t.is_mut;
        return e;
    }
    case Type::Kind::Own: {
        Ty e = value_ty(t.element(), at);
        e.own = true;
        return e;
    }
    case Type::Kind::Array: break;
    default: return value_ty(t, at);
    }
    broken(at, "an array used as a value (B3-CORE §4.2 not enforced)");
}

struct Signature {
    std::vector<Ty> params;
    Ty ret;
    bool fallible = false;
    bool host = false;     // B8-CORE §4.9: a host primitive, lowered to `io` like the stream functions
    bool foreign = false;  // B5 (proposed, A2.2): extern "C" import, lowered to `call.foreign`
};

// B8-CORE §4.7, §4.9: a program that calls a standard-stream function or an allowed host primitive anywhere.
bool expr_uses_io(const Expr &e, unsigned allowed) {
    if (e.kind == Expr::Kind::Call && (is_io_builtin(e.text) || is_host_call(e.text, allowed))) return true;
    for (const auto &k : e.kids)
        if (expr_uses_io(*k, allowed)) return true;
    return false;
}
bool block_uses_io(const bag::Block &b, unsigned allowed);
bool stmt_uses_io(const Stmt &s, unsigned allowed) {
    if ((s.expr && expr_uses_io(*s.expr, allowed)) || (s.expr2 && expr_uses_io(*s.expr2, allowed))) return true;
    if (block_uses_io(s.body, allowed) || (s.else_branch && stmt_uses_io(*s.else_branch, allowed))) return true;
    for (const Arm &a : s.arms)
        if (block_uses_io(a.body, allowed)) return true;
    return false;
}
bool block_uses_io(const bag::Block &b, unsigned allowed) {
    for (const auto &s : b)
        if (stmt_uses_io(*s, allowed)) return true;
    return false;
}
bool uses_io(const Program &p) {
    for (const bag::Function &f : p.functions)
        if (block_uses_io(f.body, p.allowed)) return true;
    return false;
}

// ADR-0016 D4a: does evaluating e open new blocks?
bool branches(const Expr &e) {
    if (e.branches_memo >= 0) return e.branches_memo == 1;
    check_host_stack();
    bool found = e.kind == Expr::Kind::Try || (e.kind == Expr::Kind::Binary && (e.text == "&&" || e.text == "||"));
    for (std::size_t k = 0; !found && k < e.kids.size(); k++) found = branches(*e.kids[k]);
    e.branches_memo = found ? 1 : 0;
    return found;
}

class Lowerer {
public:
    Lowerer(const bag::Function &src, const std::map<std::string_view, Signature> &sigs, const TypeTable &types,
            const std::map<std::string_view, const ErrorDecl *> &errors)
        : src_(src), sigs_(sigs), types_(types), errors_(errors) {}

    ir::Function run() {
        out_.name = std::string(src_.name);
        out_.ret = to_ty(src_.return_type, src_.name_span);
        out_.fallible = src_.error.has_value();
        out_.extern_kind = src_.extern_kind;
        if (src_.extern_kind != ExternKind::None) {
            out_.extern_name = src_.extern_name.empty() ? std::string(src_.name) : literal_bytes(src_.extern_name);
        }
        push_scope();
        for (const Param &p : src_.params) {
            const int s = bind(p.name, to_ty(p.type, p.span));
            out_.slots[static_cast<std::size_t>(s)].mut = false;  // B3-02 §4.6: owned parameters are not mut
        }
        out_.nparams = out_.slots.size();
        if (src_.extern_kind == ExternKind::Import) return std::move(out_);
        cur_ = new_block("entry");
        block(src_.body, src_.body_span);
        if (cur_ >= 0) broken(src_.name_span, "body of '" + out_.name + "' can reach its end (T006 not enforced)");
        return std::move(out_);
    }

private:
    const bag::Function &src_;
    const std::map<std::string_view, Signature> &sigs_;
    const TypeTable &types_;
    const std::map<std::string_view, const ErrorDecl *> &errors_;
    ir::Function out_;
    std::vector<std::map<std::string_view, int>> scopes_;  // name -> slot
    std::vector<std::vector<int>> owners_;  // B3-02: the owner slots declared in each scope, in order
    std::map<std::string, int> name_uses_;
    // B8: the enclosing loops. `scopes` is owners_.size() outside the loop's body.
    struct LoopCtx {
        int continue_b;
        int break_b;  // created on demand for `loop`, else always present
        std::size_t scopes;
    };
    std::vector<LoopCtx> loops_;
    int cur_ = -1;  // current block, or -1 after a terminator
    int labels_ = 0;
    int hidden_ = 0;

    const Type &type_of(const Expr &e) const {
        const auto t = types_.find(&e);
        if (t == types_.end()) broken(e.span, "expression without a recorded type (ADR-0016 D1)");
        return t->second;
    }
    Ty ty_of(const Expr &e) const { return to_ty(type_of(e), e.span); }

    int add_slot(std::string unique, Ty ty) {
        out_.slots.push_back(Slot{std::move(unique), ty});
        return static_cast<int>(out_.slots.size()) - 1;
    }
    std::string unique_name(std::string_view name) {
        std::string unique(name);
        const int n = name_uses_[unique]++;
        if (n > 0) unique += "." + std::to_string(n);  // sibling scopes may reuse a name (§5.3)
        return unique;
    }
    int bind(std::string_view name, Ty ty) {
        const int id = add_slot(unique_name(name), ty);
        scopes_.back()[name] = id;
        if (ty.own) owners_.back().push_back(id);
        return id;
    }
    void push_scope() {
        scopes_.emplace_back();
        owners_.emplace_back();
    }
    // Leaving a scope normally drops its owners, newest first (B3-02 §6.3).
    void pop_scope(const Span &span) {
        if (cur_ >= 0)
            for (auto it = owners_.back().rbegin(); it != owners_.back().rend(); ++it) drop(*it, span);
        scopes_.pop_back();
        owners_.pop_back();
    }
    void drop(int slot, const Span &span) {
        Inst d = make(Op::Drop);
        d.slot = slot;
        emit(std::move(d), span);
    }
    // Before a return, fail, or failing try: every owner of the call (§6.3).
    void drop_all(const Span &span) {
        for (auto s = owners_.rbegin(); s != owners_.rend(); ++s)
            for (auto it = s->rbegin(); it != s->rend(); ++it) drop(*it, span);
    }
    int hidden(const char *tag, Ty ty) { return add_slot("$" + std::string(tag) + "." + std::to_string(hidden_++), ty); }
    int slot_of(std::string_view name, const Span &at) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            const auto f = it->find(name);
            if (f != it->end()) return f->second;
        }
        broken(at, "unknown name '" + std::string(name) + "' (T001 not enforced)");
    }
    // The slot of an index, slice or len source: a bare name of array, slice or owned type.
    int seq_slot(const Expr &base) const {
        if (base.kind != Expr::Kind::Name) broken(base.span, "indexed or sliced source is not a name (§3.3a not enforced)");
        const int s = slot_of(base.text, base.span);
        const Slot &sl = out_.slots[static_cast<std::size_t>(s)];
        if (!sl.array && !sl.ty.slice && !sl.ty.own) broken(base.span, "indexed or sliced name is not an array, slice or owner");
        return s;
    }
    // An owned value moves out of its slot (B3-02 §6.4); anything else is loaded.
    int load_or_take(int slot, const Span &span) {
        if (!out_.slots[static_cast<std::size_t>(slot)].ty.own) return load(slot, span);
        Inst t = make(Op::Take);
        t.slot = slot;
        t.dst = new_temp(out_.slots[static_cast<std::size_t>(slot)].ty);
        return emit(std::move(t), span).dst;
    }
    int new_block(const std::string &hint) {
        out_.blocks.push_back(Block{hint == "entry" ? hint : hint + "." + std::to_string(labels_++), {}});
        return static_cast<int>(out_.blocks.size()) - 1;
    }
    int new_temp(Ty ty) {
        if (out_.temps.size() >= 2147483647u) host_resource_failure("IR temporaries of one function exceed this compiler's table");
        out_.temps.push_back(ty);
        return static_cast<int>(out_.temps.size()) - 1;
    }
    Ty temp_ty(int t) const { return out_.temps[static_cast<std::size_t>(t)]; }
    Inst &emit(Inst i, const Span &span) {
        if (cur_ < 0) broken(span, "statement after a terminating statement (T007 not enforced)");
        i.span = span;
        i.has_span = true;
        auto &insts = out_.blocks[static_cast<std::size_t>(cur_)].insts;
        insts.push_back(std::move(i));
        Inst &last = insts.back();
        if (is_terminator(last.op)) cur_ = -1;
        return last;
    }
    int emit_value(Op op, Ty ty, std::vector<int> args, const Span &span) {
        Inst i = make(op);
        i.dst = new_temp(ty);
        i.args = std::move(args);
        return emit(std::move(i), span).dst;
    }
    void jmp(int target, const Span &span) {
        Inst i = make(Op::Jmp);
        i.target = target;
        emit(std::move(i), span);
    }
    void store(int slot, int v, const Span &span) {
        Inst st = make(Op::Store);
        st.slot = slot;
        st.args = {v};
        emit(std::move(st), span);
    }
    int load(int slot, const Span &span) {
        Inst l = make(Op::Load);
        l.slot = slot;
        l.dst = new_temp(out_.slots[static_cast<std::size_t>(slot)].ty);
        return emit(std::move(l), span).dst;
    }
    // ADR-0016 D4a: keep a temporary alive across blocks opened by a later operand.
    int spill(int t, const Span &span) {
        const int s = hidden("spill", temp_ty(t));
        store(s, t, span);
        return s;
    }
    int cnst_i64(std::int64_t v, const Span &span) {
        Inst c = make(Op::ConstI64);
        c.dst = new_temp(Ty::I64);
        c.imm = v;
        return emit(std::move(c), span).dst;
    }

    void block(const bag::Block &b, const Span &end) {
        push_scope();
        for (const auto &s : b) statement(*s);
        pop_scope(end);
    }

    void statement(const Stmt &s) {
        check_host_stack();
        switch (s.kind) {
        case Stmt::Kind::Let: {
            const Expr &init = *s.expr;
            if (init.kind == Expr::Kind::ArrayRep || init.kind == Expr::Kind::ArrayList) {
                array_let(s);
                return;
            }
            const int v = expr(init);
            const int slot = bind(s.name, temp_ty(v));
            out_.slots[static_cast<std::size_t>(slot)].mut = s.is_mut;
            store(slot, v, s.span);
            return;
        }
        case Stmt::Kind::LetElse: {  // ADR-0016 D4; B3-02 §3.1: the initialiser may be an alloc
            const auto [v, e] = s.expr->kind == Expr::Kind::Alloc ? alloc(*s.expr) : call(*s.expr, true);
            const int else_b = new_block("let.else");
            const int ok_b = new_block("let.ok");
            branch_on_err(v, e, else_b, ok_b, s.span);  // leaves cur_ = else_b
            // The else block may contain another let ... else or try, which
            // overwrites v_ok_ and reload_err_: keep this statement's own.
            const int value_ok = v_ok_, err_reloaded = reload_err_;
            push_scope();
            store(bind(s.err_name, Ty::Err), err_reloaded, s.span);
            block(s.body, s.span);
            pop_scope(s.span);
            if (cur_ >= 0) broken(s.span, "'let ... else' block can complete normally (T016 not enforced)");
            cur_ = ok_b;
            const int slot = bind(s.name, temp_ty(value_ok));
            out_.slots[static_cast<std::size_t>(slot)].mut = s.is_mut;
            store(slot, value_ok, s.span);
            return;
        }
        case Stmt::Kind::Assign: {
            const int v = expr(*s.expr);
            const int slot = slot_of(s.name, s.name_span);
            if (s.path.empty()) {
                store(slot, v, s.span);
                return;
            }
            Inst st = make(Op::StoreField);  // B8-CORE §7.2
            st.slot = slot;
            st.path = field_indices(out_.slots[static_cast<std::size_t>(slot)].ty, s.path, s.span);
            st.args = {v};
            emit(std::move(st), s.span);
            return;
        }
        case Stmt::Kind::AssignIndex: {  // B3-CORE §7.2: index, then value, then the bounds check
            const int slot = slot_of(s.name, s.name_span);
            int i = extent_value(*s.expr);
            const int spilled = branches(*s.expr2) ? spill(i, s.span) : -1;
            const int v = expr(*s.expr2);
            if (spilled >= 0) i = load(spilled, s.span);
            Inst st = make(s.path.empty() ? Op::IndexStore : Op::IndexStoreField);
            st.slot = slot;
            if (!s.path.empty()) st.path = field_indices(out_.slots[static_cast<std::size_t>(slot)].ty.elem(), s.path, s.span);
            st.args = {i, v};
            emit(std::move(st), s.span);
            return;
        }
        case Stmt::Kind::While: {  // B8-CORE §7.1
            const int head = new_block("while.head");
            const int body = new_block("while.body");
            const int exit = new_block("while.exit");
            jmp(head, s.span);
            cur_ = head;
            const int c = expr(*s.expr);
            Inst br = make(Op::Br);
            br.args = {c};
            br.target = body;
            br.target2 = exit;
            emit(std::move(br), s.span);
            cur_ = body;
            loop_body(s, head, exit);
            if (cur_ >= 0) jmp(head, s.span);
            cur_ = exit;
            return;
        }
        case Stmt::Kind::Loop: {
            const int body = new_block("loop.body");
            jmp(body, s.span);
            cur_ = body;
            const int exit = has_break(s.body) ? new_block("loop.exit") : -1;
            loop_body(s, body, exit);
            if (cur_ >= 0) jmp(body, s.span);
            cur_ = exit;  // -1 without a break: nothing follows (B8 §6.2)
            return;
        }
        case Stmt::Kind::Break:
        case Stmt::Kind::Continue: {  // leaving blocks drops their owners (B8 §7.1)
            if (loops_.empty()) broken(s.span, "jump outside a loop (T023 not enforced)");
            LoopCtx &l = loops_.back();
            for (std::size_t k = owners_.size(); k-- > l.scopes;)
                for (auto it = owners_[k].rbegin(); it != owners_[k].rend(); ++it) drop(*it, s.span);
            if (s.kind == Stmt::Kind::Continue && l.continue_b < 0) l.continue_b = new_block("for.next");
            jmp(s.kind == Stmt::Kind::Break ? l.break_b : l.continue_b, s.span);
            return;
        }
        case Stmt::Kind::Match:
            match(s);
            return;
        case Stmt::Kind::Return: {  // the value first (it may move an owner), then every drop (B3-02 §6.3)
            Inst r = make(Op::Ret);
            r.args = {expr(*s.expr)};
            drop_all(s.span);
            emit(std::move(r), s.span);
            return;
        }
        case Stmt::Kind::Fail: {
            Inst f = make(Op::Fail);
            f.args = {expr(*s.expr)};
            drop_all(s.span);
            emit(std::move(f), s.span);
            return;
        }
        case Stmt::Kind::Drop:
            drop(slot_of(s.name, s.name_span), s.span);
            return;
        case Stmt::Kind::CallStmt:
            expr(*s.expr);
            return;
        case Stmt::Kind::Nested:
            block(s.body, s.span);
            return;
        case Stmt::Kind::For: {  // ADR-0016 D4: bounds once, into hidden slots
            const int lo_s = hidden("for.lo", Ty::I64);
            store(lo_s, expr(*s.expr), s.span);
            const int hi_s = hidden("for.hi", Ty::I64);
            store(hi_s, expr(*s.expr2), s.span);
            push_scope();
            const int i_s = bind(s.name, Ty::I64);
            store(i_s, load(lo_s, s.span), s.span);
            const int head = new_block("for.head");
            const int body = new_block("for.body");
            const int exit = new_block("for.exit");
            jmp(head, s.span);
            cur_ = head;
            const int c = emit_value(Op::Lt, Ty::Bool, {load(i_s, s.span), load(hi_s, s.span)}, s.span);
            Inst br = make(Op::Br);
            br.args = {c};
            br.target = body;
            br.target2 = exit;
            emit(std::move(br), s.span);
            cur_ = body;
            // ADR-0024 D2: a `continue` targets a for.next block, created on first use, so a
            // loop without one lowers exactly as before B8 (identical IR and C).
            const int next_b = loop_body(s, -1, exit);  // drops the body's owners at the end of every iteration
            if (next_b >= 0) {
                if (cur_ >= 0) jmp(next_b, s.span);
                cur_ = next_b;
            }
            if (cur_ >= 0) {  // i < hi <= INT64_MAX, so this checked add never traps
                const int next = emit_value(Op::Add, Ty::I64, {load(i_s, s.span), cnst_i64(1, s.span)}, s.span);
                store(i_s, next, s.span);
                jmp(head, s.span);
            }
            scopes_.pop_back();  // only the loop variable: nothing to drop
            owners_.pop_back();
            cur_ = exit;
            return;
        }
        case Stmt::Kind::If: {
            const int cond = expr(*s.expr);
            const int then_b = new_block("then");
            const int else_b = s.else_branch ? new_block("else") : -1;
            int join_b = -1;
            auto join = [&]() {
                if (join_b < 0) join_b = new_block("join");
                return join_b;
            };
            Inst br = make(Op::Br);
            br.args = {cond};
            br.target = then_b;
            br.target2 = else_b >= 0 ? else_b : join();
            emit(std::move(br), s.span);
            cur_ = then_b;
            block(s.body, s.span);
            if (cur_ >= 0) jmp(join(), s.span);
            if (else_b >= 0) {
                cur_ = else_b;
                statement(*s.else_branch);
                if (cur_ >= 0) jmp(join(), s.span);
            }
            cur_ = join_b;  // -1 if both branches terminated (then nothing follows: §6.5, T007)
            return;
        }
        }
    }

    // Returns the continue target, which a `for` passes as -1 to have it created on demand.
    int loop_body(const Stmt &s, int continue_b, int break_b) {
        loops_.push_back(LoopCtx{continue_b, break_b, owners_.size()});
        block(s.body, s.span);
        const int c = loops_.back().continue_b;
        loops_.pop_back();
        return c;
    }

    std::vector<int> field_indices(Ty t, const std::vector<std::pair<std::string_view, Span>> &path, const Span &at) {
        std::vector<int> out;
        for (const auto &[name, span] : path) {
            const int k = field_index(t, name, span);
            out.push_back(k);
            t = struct_ty_field(t, k);
        }
        (void)at;
        return out;
    }
    int field_index(const Ty &t, std::string_view name, const Span &at) const {
        if (t.base != Base::Struct || t.slice || t.own) broken(at, "field of a non-struct (T003 not enforced)");
        const StructDecl &d = *structs_by_sid(t.sid);
        for (std::size_t k = 0; k < d.fields.size(); k++)
            if (d.fields[k].name == name) return static_cast<int>(k);
        broken(at, "unknown field (T001 not enforced)");
    }
    const StructDecl *structs_by_sid(int sid) const {
        if (sid < 0 || static_cast<std::size_t>(sid) >= g_decls->by_sid.size()) broken(src_.name_span, "unknown struct id");
        return g_decls->by_sid[static_cast<std::size_t>(sid)];
    }
    Ty struct_ty_field(const Ty &t, int k) const {
        return value_ty(structs_by_sid(t.sid)->fields[static_cast<std::size_t>(k)].type, src_.name_span);
    }

    // B8-CORE §7.3: evaluate the scrutinee once. Checked patterns are distinct
    // constants, so large matches can dispatch by value in any order.
    void match(const Stmt &s) {
        const int v = expr(*s.expr);
        const Ty t = temp_ty(v);
        std::size_t patterns = 0;
        for (const auto &arm : s.arms) patterns += arm.patterns.size();
        const bool compact = patterns >= 128;
        int vs = -1;
        if (!compact) {
            vs = hidden("match", t);
            store(vs, v, s.span);
        }
        std::vector<int> arm_b;
        for (std::size_t a = 0; a < s.arms.size(); a++) arm_b.push_back(new_block("arm"));
        int join_b = -1;
        int else_arm = -1;
        for (std::size_t a = 0; a < s.arms.size(); a++)
            if (s.arms[a].is_else) else_arm = static_cast<int>(a);
        const int fallback = else_arm >= 0 ? arm_b[static_cast<std::size_t>(else_arm)] : arm_b.back();
        if (compact) {
            Inst dispatch = make(Op::Match);
            dispatch.args = {v};
            dispatch.target = fallback;
            dispatch.target2 = arm_b.front();
            dispatch.imm = static_cast<std::int64_t>(arm_b.size());
            for (std::size_t a = 0; a < s.arms.size(); a++)
                for (const auto &p : s.arms[a].patterns) {
                    const auto value = pattern_bits(*p);
                    add_match_range(dispatch.match_ranges, value, value, arm_b[a]);
                }
            auto &ranges = dispatch.match_ranges;
            std::sort(ranges.begin(), ranges.end(), [](const MatchRange &a, const MatchRange &b) { return a.low < b.low; });
            std::vector<MatchRange> merged;
            for (const auto &r : ranges) add_match_range(merged, r.low, r.high, r.target);
            ranges = std::move(merged);
            emit(std::move(dispatch), s.span);
        } else {
            for (std::size_t a = 0; a < s.arms.size(); a++) {
                for (const auto &p : s.arms[a].patterns) {
                    const int lhs = load(vs, p->span);
                    const int rhs = pattern_value(*p, t);
                    const int eq = emit_value(Op::Eq, Ty::Bool, {lhs, rhs}, p->span);
                    const int next_b = new_block("match.next");
                    Inst br = make(Op::Br);
                    br.args = {eq};
                    br.target = arm_b[a];
                    br.target2 = next_b;
                    emit(std::move(br), p->span);
                    cur_ = next_b;
                }
            }
            // No pattern matched: the else arm, or the unreachable exhaustive default.
            jmp(fallback, s.span);
        }
        for (std::size_t a = 0; a < s.arms.size(); a++) {
            cur_ = arm_b[a];
            block(s.arms[a].body, s.arms[a].body_span);
            if (cur_ >= 0) {
                if (join_b < 0) join_b = new_block("match.join");
                jmp(join_b, s.span);
            }
        }
        cur_ = join_b;
    }
    static void add_match_range(std::vector<MatchRange> &ranges, std::uint64_t low,
                                std::uint64_t high, int target) {
        if (!ranges.empty() && ranges.back().target == target &&
            ranges.back().high != std::numeric_limits<std::uint64_t>::max() && ranges.back().high + 1 == low) {
            ranges.back().high = high;
        } else {
            ranges.push_back({low, high, target});
        }
    }
    std::uint64_t pattern_bits(const Expr &p) {
        if (p.kind == Expr::Kind::Variant) return variant_bits(p);
        if (p.kind == Expr::Kind::Unary) {
            const auto v = literal_value(p.kids[0]->text);
            if (!v || *v > 9223372036854775807ull) broken(p.span, "pattern out of range (T008 not enforced)");
            return std::uint64_t{0} - *v;
        }
        const auto v = literal_value(p.text);
        if (!v) broken(p.span, "pattern out of range");
        return *v;
    }
    int pattern_value(const Expr &p, const Ty &t) {
        if (p.kind == Expr::Kind::Unary) {  // -INT on i64: the literal is at most 2^63 - 1 (T008)
            const auto v = literal_value(p.kids[0]->text);
            if (!v || *v > 9223372036854775807ull) broken(p.span, "pattern out of range (T008 not enforced)");
            return cnst_i64(-static_cast<std::int64_t>(*v), p.span);
        }
        if (p.kind == Expr::Kind::Variant) return expr(p);
        const auto v = literal_value(p.text);
        if (!v) broken(p.span, "pattern out of range");
        if (t == Ty::I64) return cnst_i64(static_cast<std::int64_t>(*v), p.span);
        Inst c = make(Op::ConstU);
        c.ty = t;
        c.uimm = *v;
        c.dst = new_temp(t);
        return emit(std::move(c), p.span).dst;
    }

    std::optional<std::uint64_t> const_array_elem(const Expr &e, const Ty &elem_ty) {
        if (elem_ty == Ty::Bool) {
            if (e.kind == Expr::Kind::Bool) return e.bool_value ? 1ull : 0ull;
            return std::nullopt;
        }
        if (!elem_ty.is_integer()) return std::nullopt;
        if (e.kind == Expr::Kind::Int) {
            const auto v = literal_value(e.text);
            if (!v) broken(e.span, "array literal out of range");
            return *v;
        }
        if (elem_ty == Ty::I64 && e.kind == Expr::Kind::Unary && e.text == "-" && e.kids[0]->kind == Expr::Kind::Int) {
            const auto v = literal_value(e.kids[0]->text);
            if (!v || *v > 9223372036854775807ull) broken(e.span, "array literal out of range");
            return std::uint64_t{0} - *v;
        }
        if (elem_ty == Ty::of(Base::U16) && e.kind == Expr::Kind::Variant) return variant_bits(e);
        return std::nullopt;
    }

    void array_let(const Stmt &s) {  // B3-CORE §4.5, §7.2; ADR-0016 D3
        const Expr &init = *s.expr;
        const Type &t = type_of(init);
        if (t.kind != Type::Kind::Array) broken(init.span, "array literal without an array type");
        // The slot exists before its elements are evaluated, but the name is
        // bound only afterwards (B1 §5.2: the initialiser cannot see it).
        const int slot = add_slot(unique_name(s.name), value_ty(t.element(), init.span));
        Slot &sl = out_.slots[static_cast<std::size_t>(slot)];
        sl.array = true;
        sl.len = t.len;
        sl.mut = s.is_mut;
        if (init.kind == Expr::Kind::ArrayRep) {  // repetition evaluates v once, even for N = 0
            Inst f = make(Op::ArrayFill);
            f.slot = slot;
            f.args = {expr(*init.kids[0])};
            emit(std::move(f), s.span);
        } else if (init.kind == Expr::Kind::ArrayList && init.kids.size() >= 128 &&
                   (sl.ty.is_integer() || sl.ty == Ty::Bool)) {
            const std::size_t n = init.kids.size();
            for (std::size_t k = 0; k < n;) {
                const auto first = const_array_elem(*init.kids[k], sl.ty);
                if (!first) {
                    Inst set = make(Op::ArraySet);
                    set.slot = slot;
                    set.uimm = k;
                    set.args = {expr(*init.kids[k])};
                    emit(std::move(set), init.kids[k]->span);
                    k++;
                    continue;
                }
                std::vector<std::uint64_t> run_data{*first};
                bool all_same = true;
                std::size_t end = k + 1;
                while (end < n) {
                    const auto next = const_array_elem(*init.kids[end], sl.ty);
                    if (!next) break;
                    if (*next != *first) all_same = false;
                    run_data.push_back(*next);
                    end++;
                }
                const std::size_t run = end - k;
                if (k == 0 && end == n && all_same) {
                    Inst f = make(Op::ArrayFill);
                    f.slot = slot;
                    f.args = {expr(*init.kids[0])};
                    emit(std::move(f), s.span);
                } else if (run >= 4 && all_same) {
                    Inst f = make(Op::ArrayFill);
                    f.slot = slot;
                    f.uimm = k;
                    f.imm = static_cast<std::int64_t>(run);
                    f.args = {expr(*init.kids[k])};
                    emit(std::move(f), init.kids[k]->span);
                } else {
                    Inst f = make(Op::ArrayData);
                    f.slot = slot;
                    f.uimm = k;
                    f.array_data = std::move(run_data);
                    emit(std::move(f), init.kids[k]->span);
                }
                k = end;
            }
        } else {
            for (std::size_t k = 0; k < init.kids.size(); k++) {  // left to right, each stored at once
                Inst set = make(Op::ArraySet);
                set.slot = slot;
                set.uimm = k;
                set.args = {expr(*init.kids[k])};
                emit(std::move(set), init.kids[k]->span);
            }
        }
        scopes_.back()[s.name] = slot;
    }

    // Set by branch_on_err: the err reloaded in the failure block, and the
    // value reloaded in the success block (temporaries are block-local).
    int v_ok_ = -1, reload_err_ = -1;

    // After a fallible call defining v and e in the current block: branch to
    // fail_b if e is an error, else to ok_b, carrying v and e through hidden
    // slots. Leaves cur_ = fail_b.
    // An owned value (B3-02) is carried in a hidden owner slot: taken on success,
    // dropped on failure (where it holds nothing, but the slot must end empty).
    void branch_on_err(int v, int e, int fail_b, int ok_b, const Span &span) {
        const int vs = hidden("call.v", temp_ty(v));
        store(vs, v, span);
        const int es = hidden("call.e", Ty::Err);
        store(es, e, span);
        const int is = emit_value(Op::IsErr, Ty::Bool, {e}, span);
        Inst br = make(Op::Br);
        br.args = {is};
        br.target = fail_b;
        br.target2 = ok_b;
        emit(std::move(br), span);
        cur_ = fail_b;
        reload_err_ = load(es, span);
        if (out_.slots[static_cast<std::size_t>(vs)].ty.own) drop(vs, span);
        cur_ = ok_b;
        v_ok_ = load_or_take(vs, span);
        cur_ = fail_b;
    }

    // B3-02 §6.2: alloc [v; n]: v, then n, then the allocation (Alloc may fail).
    std::pair<int, int> alloc(const Expr &e) {
        const Ty t = ty_of(e);
        if (!t.own) broken(e.span, "alloc without an owned type");
        int v = expr(*e.kids[0]);
        const int spilled = branches(*e.kids[1]) ? spill(v, e.span) : -1;
        const int n = extent_value(*e.kids[1]);
        if (spilled >= 0) v = load(spilled, e.span);
        Inst a = make(Op::Alloc);
        a.ty = t;
        a.args = {v, n};
        a.dst = new_temp(t);
        a.dst2 = new_temp(Ty::Err);
        const Inst &done = emit(std::move(a), e.span);
        return {done.dst, done.dst2};
    }

    // A call. With `fallible`, returns (value, err); otherwise (value, -1).
    //
    // call() and expr() recurse once per nesting level of an expression, so
    // they keep only what the recursion needs in their own frames: every Inst
    // is built in a BAG_NOINLINE helper. B1-CORE §3.8 sizes the nesting limits
    // for bagc's 1 MiB stack (ADR-0017 D5), and an Inst in each recursive
    // frame overflowed it on Windows at expression depth 256.
    struct CallArg {
        int temp = -1;
        int spilled = -1;                // scalar spilled to this slot
        const Expr *slice = nullptr;     // slice argument to form again
        int lo_s = -1, hi_s = -1;
        int owner = -1;                  // B3-02 §6.4: owner slot moved when the call begins
        const Expr *str = nullptr;       // B8: string literal to form again
    };
    std::pair<int, int> call(const Expr &e, bool fallible) {
        if (is_io_builtin(e.text)) return {io_call(e, fallible), -1};
        const Signature &sig = sig_of(e, fallible);
        // ADR-0016 D4a: an argument followed by a branching argument is kept in
        // a slot. A slice is checked at its own position (§7.2) and formed again,
        // from its spilled bounds, just before the call; arrays never change length.
        std::vector<CallArg> args(e.kids.size());
        for (std::size_t k = 0; k < e.kids.size(); k++) {
            bool later_branch = false;
            for (std::size_t j = k + 1; j < e.kids.size(); j++) later_branch = later_branch || branches(*e.kids[j]);
            const Expr &a = *e.kids[k];
            if (sig.params[k].own) {
                if (a.kind != Expr::Kind::Name) broken(a.span, "owned argument is not an owner's name (T019 not enforced)");
                args[k].owner = slot_of(a.text, a.span);
            } else if (a.kind == Expr::Kind::Str) {  // static: formed again just before the call if needed
                args[k].temp = str(a);
                if (later_branch) args[k].str = &a;
            } else if (a.kind == Expr::Kind::Slice) {
                slice_arg(a, later_branch, args[k]);
            } else {
                args[k].temp = expr(a);
                if (later_branch) args[k].spilled = spill(args[k].temp, a.span);
            }
        }
        return finish_call(e, sig, fallible, args);
    }
    BAG_NOINLINE int io_call(const Expr &e, bool fallible) {  // B8-CORE §7.5: one slice or string argument
        if (fallible || e.kids.size() != 1) broken(e.span, "malformed standard-stream call");
        const Expr &a = *e.kids[0];
        const int arg = a.kind == Expr::Kind::Str ? str(a) : std::get<0>(slice(a));
        Inst io = make(Op::Io);
        io.callee = std::string(e.text);
        io.args = {arg};
        io.dst = new_temp(Ty::I64);
        return emit(std::move(io), e.span).dst;
    }
    BAG_NOINLINE const Signature &sig_of(const Expr &e, bool fallible) {
        const auto sig = sigs_.find(e.text);
        if (sig == sigs_.end()) broken(e.span, "call to unknown function '" + std::string(e.text) + "' (T001 not enforced)");
        if (sig->second.fallible != fallible)
            broken(e.span, fallible ? "'try' or 'let ... else' on an infallible call (T015 not enforced)"
                                    : "fallible call not consumed (T014 not enforced)");
        return sig->second;
    }
    BAG_NOINLINE void slice_arg(const Expr &a, bool later_branch, CallArg &arg) {
        const auto [t, lo, hi] = slice(a);
        arg.temp = t;
        if (later_branch) {
            arg.slice = &a;
            if (lo >= 0) {
                arg.lo_s = spill(lo, a.span);
                arg.hi_s = spill(hi, a.span);
            }
        }
    }
    BAG_NOINLINE std::pair<int, int> finish_call(const Expr &e, const Signature &sig, bool fallible, std::vector<CallArg> &args) {
        std::vector<int> temps;
        for (auto &a : args) {
            if (a.owner >= 0) a.temp = load_or_take(a.owner, e.span);
            if (a.spilled >= 0) a.temp = load(a.spilled, e.span);
            if (a.str) a.temp = str(*a.str);
            if (a.slice) {
                // load() allocates the next temporary. Keep those side effects
                // sequenced so host C++ argument-evaluation order cannot change
                // the emitted IR temporary numbering.
                const int lo = a.lo_s >= 0 ? load(a.lo_s, e.span) : -1;
                const int hi = a.hi_s >= 0 ? load(a.hi_s, e.span) : -1;
                a.temp = make_slice(*a.slice, lo, hi);
            }
            temps.push_back(a.temp);
        }
        Inst c = make(sig.host ? Op::Io : sig.foreign ? Op::CallForeign : Op::Call);
        c.dst = new_temp(sig.ret);
        if (fallible) c.dst2 = new_temp(Ty::Err);
        c.args = std::move(temps);
        c.callee = std::string(e.text);
        const Inst &done = emit(std::move(c), e.span);
        return {done.dst, done.dst2};
    }

    // A slice argument: evaluates lo then hi, then forms (and checks) the view.
    std::tuple<int, int, int> slice(const Expr &a) {
        if (a.full) return {make_slice(a, -1, -1), -1, -1};
        int lo = extent_value(*a.kids[1]);
        const int lo_s = branches(*a.kids[2]) ? spill(lo, a.span) : -1;
        const int hi = extent_value(*a.kids[2]);
        if (lo_s >= 0) lo = load(lo_s, a.span);
        return {make_slice(a, lo, hi), lo, hi};
    }
    int make_slice(const Expr &a, int lo, int hi) {
        const int src = seq_slot(*a.kids[0]);
        Inst s = make(Op::Slice);
        s.slot = src;
        if (lo >= 0) s.args = {lo, hi};
        Ty t = out_.slots[static_cast<std::size_t>(src)].ty.elem();
        t.slice = true;
        t.mut = a.is_mut;
        s.dst = new_temp(t);
        return emit(std::move(s), a.span).dst;
    }
    int str(const Expr &a) {  // B8-CORE §4.6, §7.4
        Inst c = make(Op::ConstStr);
        c.str = literal_bytes(a.text);
        c.dst = new_temp(Ty{Base::U8, true, false, false});
        return emit(std::move(c), a.span).dst;
    }

    // One frame per nesting level (see call()): the cases that build an Inst
    // do it in their own BAG_NOINLINE helpers, after any recursion.
    // An index, slice bound or count: a size operand reaches the (i64) check saturated,
    // so one past any object is BOUNDS or EXHAUSTED (ADR-0026 D3).
    int extent_value(const Expr &e) {
        const int v = expr(e);
        if (!type_of(e).is_scalar(Scalar::Size)) return v;
        Inst c = make(Op::SizeSat);
        c.args = {v};
        c.dst = new_temp(Ty::I64);
        return emit(std::move(c), e.span).dst;
    }
    int expr(const Expr &e) {
        check_host_stack();
        switch (e.kind) {
        case Expr::Kind::Int:
            return int_lit(e);
        case Expr::Kind::Bool:
            return bool_lit(e);
        case Expr::Kind::Name:
            return load_or_take(slot_of(e.text, e.span), e.span);
        case Expr::Kind::Unary:
            return unary_op(e, expr(*e.kids[0]));
        case Expr::Kind::Binary: {
            if (e.text == "&&" || e.text == "||") return short_circuit(e);
            int l = expr(*e.kids[0]);  // §7.2: left before right
            const int spilled = branches(*e.kids[1]) ? spill(l, e.span) : -1;
            const int r = expr(*e.kids[1]);
            if (spilled >= 0) l = load(spilled, e.span);
            return binary_op(e, l, r);
        }
        case Expr::Kind::Call:
            return call(e, false).first;
        case Expr::Kind::Try:  // ADR-0016 D4
            return try_expr(e, e.kids[0]->kind == Expr::Kind::Alloc ? alloc(*e.kids[0]) : call(*e.kids[0], true));
        case Expr::Kind::Index: {
            const int slot = seq_slot(*e.kids[0]);
            return index_load(e, slot, extent_value(*e.kids[1]));
        }
        case Expr::Kind::Len:
            return len_of(e);
        case Expr::Kind::Cast:
            return cast_op(e, expr(*e.kids[0]));
        case Expr::Kind::Variant:
            return variant(e);
        case Expr::Kind::Slice:
            broken(e.span, "slice outside a call argument (T011 not enforced)");
        case Expr::Kind::ArrayRep:
        case Expr::Kind::ArrayList:
            broken(e.span, "array literal outside a 'let' (B3-CORE §4.5 not enforced)");
        case Expr::Kind::Alloc:
            broken(e.span, "'alloc' not consumed by 'try' or 'let ... else' (T014 not enforced)");
        case Expr::Kind::Str:
            broken(e.span, "string literal outside a call argument (T011 not enforced)");
        case Expr::Kind::Field:  // B8-CORE §7.2: the struct value, then the field
            return field_of(e, expr(*e.kids[0]));
        case Expr::Kind::StructLit:
            return struct_lit(e);
        }
        broken(e.span, "unknown expression kind");
    }
    BAG_NOINLINE int int_lit(const Expr &e) {
        const Ty t = ty_of(e);
        const auto v = literal_value(e.text);
        if (!v) broken(e.span, "integer literal above 2^64 - 1 (T008 not enforced)");
        if (t == Ty::I64) {
            if (*v > 9223372036854775807ull) broken(e.span, "i64 literal out of range (T008 not enforced)");
            return cnst_i64(static_cast<std::int64_t>(*v), e.span);
        }
        if (!t.is_unsigned()) broken(e.span, "integer literal of a non-integer type");
        Inst c = make(Op::ConstU);
        c.ty = t;
        c.uimm = *v;
        c.dst = new_temp(t);
        return emit(std::move(c), e.span).dst;
    }
    BAG_NOINLINE int bool_lit(const Expr &e) {
        Inst c = make(Op::ConstBool);
        c.dst = new_temp(Ty::Bool);
        c.bimm = e.bool_value;
        return emit(std::move(c), e.span).dst;
    }
    BAG_NOINLINE int unary_op(const Expr &e, int v) {
        const Op op = e.text == "-" ? Op::Neg : e.text == "!" ? Op::Not : Op::BitNot;
        return emit_value(op, temp_ty(v), {v}, e.span);
    }
    BAG_NOINLINE int binary_op(const Expr &e, int l, int r) {
        static const std::map<std::string_view, Op> ops = {
            {"+", Op::Add}, {"-", Op::Sub}, {"*", Op::Mul}, {"/", Op::Div}, {"%", Op::Rem},
            {"<", Op::Lt},  {"<=", Op::Le}, {">", Op::Gt},  {">=", Op::Ge}, {"==", Op::Eq}, {"!=", Op::Ne},
            {"&", Op::And}, {"|", Op::Or},  {"^", Op::Xor}, {"<<", Op::Shl}, {">>", Op::Shr}};
        const auto op_it = ops.find(e.text);
        if (op_it == ops.end()) broken(e.span, "unknown binary operator '" + std::string(e.text) + "'");
        Op op = op_it->second;
        if (type_of(*e.kids[0]).is_scalar(Scalar::Size)) {
            if (op == Op::Add) op = Op::SizeAdd;
            if (op == Op::Mul) op = Op::SizeMul;
        }
        const bool cmp = op == Op::Lt || op == Op::Le || op == Op::Gt || op == Op::Ge || op == Op::Eq || op == Op::Ne;
        return emit_value(op, cmp ? Ty::Bool : temp_ty(l), {l, r}, e.span);
    }
    BAG_NOINLINE int try_expr(const Expr &e, std::pair<int, int> result) {
        const auto [v, err] = result;
        const int fail_b = new_block("try.fail");
        const int ok_b = new_block("try.ok");
        branch_on_err(v, err, fail_b, ok_b, e.span);  // leaves cur_ = fail_b
        Inst f = make(Op::Fail);
        f.args = {reload_err_};
        drop_all(e.span);  // B3-02 §6.3: the propagating failure drops the call's owners
        emit(std::move(f), e.span);
        cur_ = ok_b;
        return v_ok_;
    }
    BAG_NOINLINE int index_load(const Expr &e, int slot, int i) {
        Inst l = make(Op::IndexLoad);
        l.slot = slot;
        l.args = {i};
        l.dst = new_temp(out_.slots[static_cast<std::size_t>(slot)].ty.elem());
        return emit(std::move(l), e.span).dst;
    }
    BAG_NOINLINE int len_of(const Expr &e) {
        Inst l = make(Op::Len);
        l.slot = seq_slot(*e.kids[0]);
        l.dst = new_temp(Ty::I64);
        const int n = emit(std::move(l), e.span).dst;
        if (!e.sized) return n;
        Inst c = make(Op::Cast);  // extent(x): never negative, so the checked cast cannot trap
        c.ty = Ty::of(Base::U64);
        c.args = {n};
        c.dst = new_temp(c.ty);
        return emit(std::move(c), e.span).dst;
    }
    BAG_NOINLINE int cast_op(const Expr &e, int v) {
        Inst c = make(Op::Cast);
        c.ty = Ty::of(base_of(e.cast_to));
        c.args = {v};
        c.dst = new_temp(c.ty);
        return emit(std::move(c), e.span).dst;
    }
    BAG_NOINLINE std::uint64_t variant_bits(const Expr &e) {
        if (const auto en = g_decls->enums.find(e.text); en != g_decls->enums.end()) {  // ADR-0024 D1: an ordinal
            const auto &vs = en->second->variants;
            for (std::size_t k = 0; k < vs.size(); k++)
                if (vs[k].first == e.member) return k;
            broken(e.span, "unknown variant (T001 not enforced)");
        }
        const auto d = errors_.find(e.text);
        if (d == errors_.end()) broken(e.span, "unknown error type (T001 not enforced)");
        for (const Variant &v : d->second->variants)
            if (v.name == e.member) return *literal_value(v.value);
        broken(e.span, "unknown variant (T001 not enforced)");
    }
    BAG_NOINLINE int variant(const Expr &e) {
        const Ty ty = g_decls->enums.contains(e.text) ? Ty::of(Base::U16) : Ty::Err;
        Inst c = make(ty == Ty::Err ? Op::ConstErr : Op::ConstU);
        if (ty != Ty::Err) c.ty = ty;
        c.uimm = variant_bits(e);
        c.dst = new_temp(ty);
        return emit(std::move(c), e.span).dst;
    }
    BAG_NOINLINE int field_of(const Expr &e, int v) {
        const int k = field_index(temp_ty(v), e.member, e.span);
        Inst f = make(Op::Field);
        f.args = {v};
        f.uimm = static_cast<std::uint64_t>(k);
        f.dst = new_temp(struct_ty_field(temp_ty(v), k));
        return emit(std::move(f), e.span).dst;
    }

    // B8-CORE §7.2: initialisers in written order, then the value in declaration order.
    int struct_lit(const Expr &e) {
        const Ty t = ty_of(e);
        const StructDecl &d = *structs_by_sid(t.sid);
        std::vector<int> temps(e.kids.size()), spills(e.kids.size(), -1);
        for (std::size_t k = 0; k < e.kids.size(); k++) {
            bool later_branch = false;
            for (std::size_t j = k + 1; j < e.kids.size(); j++) later_branch = later_branch || branches(*e.kids[j]);
            temps[k] = expr(*e.kids[k]);
            if (later_branch) spills[k] = spill(temps[k], e.span);
        }
        for (std::size_t k = 0; k < e.kids.size(); k++)
            if (spills[k] >= 0) temps[k] = load(spills[k], e.span);
        Inst n = make(Op::StructNew);
        n.ty = t;
        for (const Field &f : d.fields) {
            std::size_t k = 0;
            while (k < e.fields.size() && e.fields[k].first != f.name) k++;
            if (k == e.fields.size()) broken(e.span, "struct literal misses a field (T024 not enforced)");
            n.args.push_back(temps[k]);
        }
        n.dst = new_temp(t);
        return emit(std::move(n), e.span).dst;
    }

    // a && b  ==>  slot = a ? b : false ;   a || b  ==>  slot = a ? true : b   (§7.2)
    int short_circuit(const Expr &e) {
        const bool is_and = e.text == "&&";
        const int slot = add_slot("$sc." + std::to_string(out_.slots.size()), Ty::Bool);
        const int l = expr(*e.kids[0]);
        const int rhs_b = new_block(is_and ? "and.rhs" : "or.rhs");
        const int short_b = new_block(is_and ? "and.false" : "or.true");
        const int join_b = new_block(is_and ? "and.join" : "or.join");
        Inst br = make(Op::Br);
        br.args = {l};
        br.target = is_and ? rhs_b : short_b;
        br.target2 = is_and ? short_b : rhs_b;
        emit(std::move(br), e.span);

        cur_ = rhs_b;
        store(slot, expr(*e.kids[1]), e.span);
        jmp(join_b, e.span);

        cur_ = short_b;
        Inst c = make(Op::ConstBool);
        c.dst = new_temp(Ty::Bool);
        c.bimm = !is_and;
        store(slot, emit(std::move(c), e.span).dst, e.span);
        jmp(join_b, e.span);

        cur_ = join_b;
        return load(slot, e.span);
    }
};

}  // namespace

bool is_terminator(Op op) { return op == Op::Jmp || op == Op::Br || op == Op::Ret || op == Op::Fail || op == Op::Match; }

const char *op_name(Op op) {
    switch (op) {
    case Op::ConstI64: return "const.i64";
    case Op::ConstBool: return "const.bool";
    case Op::Load: return "load";
    case Op::Store: return "store";
    case Op::SizeAdd: return "size.add";
    case Op::SizeMul: return "size.mul";
    case Op::SizeSat: return "size.sat";
    case Op::Add: return "add";
    case Op::Sub: return "sub";
    case Op::Mul: return "mul";
    case Op::Neg: return "neg";
    case Op::Div: return "div";
    case Op::Rem: return "rem";
    case Op::Lt: return "lt";
    case Op::Le: return "le";
    case Op::Gt: return "gt";
    case Op::Ge: return "ge";
    case Op::Eq: return "eq";
    case Op::Ne: return "ne";
    case Op::Not: return "not";
    case Op::Call: return "call";
    case Op::Jmp: return "jmp";
    case Op::Br: return "br";
    case Op::Match: return "match";
    case Op::Ret: return "ret";
    case Op::ConstU: return "const";
    case Op::ConstErr: return "const.err";
    case Op::And: return "and";
    case Op::Or: return "or";
    case Op::Xor: return "xor";
    case Op::BitNot: return "bitnot";
    case Op::Shl: return "shl";
    case Op::Shr: return "shr";
    case Op::Cast: return "cast";
    case Op::ArrayFill: return "array.fill";
    case Op::ArraySet: return "array.set";
    case Op::ArrayData: return "array.data";
    case Op::Len: return "len";
    case Op::IndexLoad: return "index.load";
    case Op::IndexStore: return "index.store";
    case Op::Slice: return "slice";
    case Op::IsErr: return "iserr";
    case Op::Fail: return "fail";
    case Op::Alloc: return "alloc";
    case Op::Take: return "take";
    case Op::Drop: return "drop";
    case Op::StructNew: return "struct.new";
    case Op::Field: return "field";
    case Op::StoreField: return "store.field";
    case Op::IndexStoreField: return "index.store.field";
    case Op::ConstStr: return "const.str";
    case Op::Io: return "io";
    case Op::CallForeign: return "call.foreign";
    }
    return "?";
}

LowerResult lower(const Program &program, const TypeTable &types) {
    std::map<std::string_view, Signature> sigs;
    std::map<std::string_view, const ErrorDecl *> errors;
    errors.emplace("Alloc", &builtin_alloc_error());  // B3-02 §4.3
    for (const ErrorDecl &d : program.errors) errors.emplace(d.name, &d);
    Decls decls;
    for (const StructDecl &d : program.structs) decls.structs.emplace(d.name, &d);
    for (const EnumDecl &d : program.enums) decls.enums.emplace(d.name, &d);
    g_decls = &decls;
    LowerResult r;
    r.module.general = program.general;
    r.module.allow_foreign = (program.allowed & kServiceForeign) != 0;
    r.module.library_mode = program.library_mode;
    r.module.ffi_allow = program.ffi_allow;
    try {
        // ADR-0024 D1: struct ids in dependency order (T025 rules out cycles).
        // Iterative post-order (Luna B8-01b review #1: deep chains must not exhaust the stack).
        auto place = [&](const StructDecl &root) {
            std::vector<std::pair<const StructDecl *, std::size_t>> stack{{&root, 0}};
            std::set<std::string_view> active{root.name};
            while (!stack.empty()) {
                const StructDecl &d = *stack.back().first;
                if (decls.sid.count(d.name)) {
                    stack.pop_back();
                    continue;
                }
                if (stack.back().second < d.fields.size()) {
                    const Field &f = d.fields[stack.back().second++];
                    if (f.type.kind == Type::Kind::Struct && !decls.sid.count(f.type.error)) {
                        if (!active.insert(f.type.error).second) broken(f.span, "recursive struct (T025 not enforced)");
                        stack.emplace_back(decls.structs.at(f.type.error), 0);
                    }
                    continue;
                }
                const int id = static_cast<int>(r.module.structs.size());
                decls.sid.emplace(d.name, id);
                decls.by_sid.push_back(&d);
                StructDef def;
                def.name = std::string(d.name);
                def.is_extern_c = d.is_extern_c;
                std::uint64_t size = 0;
                for (const Field &f : d.fields) {
                    const Ty ft = value_ty(f.type, f.span);
                    def.fields.emplace_back(std::string(f.name), ft);
                    size += ft.base == Base::Struct ? r.module.structs[static_cast<std::size_t>(ft.sid)].size
                            : ft.base == Base::Err || ft.base == Base::U8 || ft.base == Base::Bool ? 1
                            : ft.base == Base::U16 ? 2 : ft.base == Base::U32 ? 4 : 8;
                }
                def.size = size;
                r.module.structs.push_back(std::move(def));
                active.erase(d.name);
                stack.pop_back();
            }
        };
        for (const StructDecl &d : program.structs) place(d);
        // B8-CORE §4.7: a program that allows a host service is an I/O program whether or not it calls
        // one (W5, D-19); with its lib/sys source appended, as documented, it always does.
        const unsigned kHostServices = kServiceFiles | kServiceClock | kServiceConsole | kServiceWindow;
        r.module.io = uses_io(program) || (program.allowed & kHostServices) != 0;
        for (const bag::Function &f : program.functions) {
            Signature s{{}, to_ty(f.return_type, f.name_span), f.error.has_value(), false, f.extern_kind == ExternKind::Import};
            for (const Param &p : f.params) s.params.push_back(to_ty(p.type, p.span));
            sigs.emplace(f.name, s);
        }
        for (const HostPrimitive &p : host_primitives()) {  // B8-CORE §4.9: never a user function when allowed
            if (!(program.allowed & p.service)) continue;
            Signature s{{}, Ty::I64, false, true};
            for (const Param &q : p.f.params) s.params.push_back(to_ty(q.type, Span{}));
            sigs.emplace(p.f.name, s);
        }
        for (const bag::Function &f : program.functions)
            r.module.functions.push_back(Lowerer(f, sigs, types, errors).run());
    } catch (const LowerError &e) {
        r.error = e.diag;
        r.module.functions.clear();
    }
    g_decls = nullptr;
    return r;
}

}  // namespace bag::ir
