// B3-02 §5: ownership states (T020), loops (T021) and borrows held by a call
// (T022). Runs only on programs that passed every other static rule (§5.8),
// so every name resolves and every expression has a recorded type.
//
// Each owner variable is `live`, `dead` or `maybe` at each point. The walk
// follows B3-CORE §7.2's evaluation order exactly: a move changes the state at
// the position of its argument, and a borrow checks it at its own position.
#include "ownership.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace bag {
namespace {

struct OwnershipError {
    Diagnostic diag;
};

[[noreturn]] void fail(const char *code, const Span &at, std::string message) {
    throw OwnershipError{Diagnostic{code, at, std::move(message)}};
}

enum class State { Live, Dead, Maybe };

State join(State a, State b) { return a == b ? a : State::Maybe; }

const char *describe(State s) {
    switch (s) {
    case State::Live: return "holds its buffer";
    case State::Dead: return "has been moved or dropped";
    case State::Maybe: return "may have been moved or dropped";
    }
    return "?";
}

// Owner name -> state. Names are unique among visible bindings (no shadowing),
// so a map per function suffices; a block's own owners are erased at its end.
// A sorted flat vector, not std::map: every branch copies the states and every
// join merges two of them, so copies must be contiguous (Luna B8-01b eval
// review #1 timed 5 000 owners x 5 000 ifs at 181 s with std::map).
class States {
public:
    using Entry = std::pair<std::string_view, State>;
    [[nodiscard]] std::size_t count(std::string_view n) const { return find(n) != end() ? 1 : 0; }
    [[nodiscard]] State at(std::string_view n) const {
        const auto it = find(n);
        if (it == end()) throw std::out_of_range("owner state");
        return it->second;
    }
    State &operator[](std::string_view n) {
        auto it = std::lower_bound(v_.begin(), v_.end(), n, less);
        if (it == v_.end() || it->first != n) it = v_.insert(it, Entry{n, State::Live});
        return it->second;
    }
    void erase(std::string_view n) {
        const auto it = std::lower_bound(v_.begin(), v_.end(), n, less);
        if (it != v_.end() && it->first == n) v_.erase(it);
    }
    [[nodiscard]] std::vector<Entry>::const_iterator find(std::string_view n) const {
        const auto it = std::lower_bound(v_.begin(), v_.end(), n, less);
        return it != v_.end() && it->first == n ? it : v_.end();
    }
    [[nodiscard]] std::vector<Entry>::const_iterator begin() const { return v_.begin(); }
    [[nodiscard]] std::vector<Entry>::const_iterator end() const { return v_.end(); }
    std::vector<Entry>::iterator begin() { return v_.begin(); }
    std::vector<Entry>::iterator end() { return v_.end(); }

private:
    static bool less(const Entry &e, std::string_view n) { return e.first < n; }
    std::vector<Entry> v_;
};

// Each owner of a keeps a's entry, joined with b's state if b has it.
States join(const States &a, const States &b) {
    States out = a;
    auto it = b.begin();
    for (auto &[name, s] : out) {
        while (it != b.end() && it->first < name) ++it;
        if (it != b.end() && it->first == name) s = join(s, it->second);
    }
    return out;
}

// B8-CORE §6.2: "cannot complete normally" replaces B3's "terminates".
bool terminates(const Stmt &s) { return !can_complete(s); }
bool block_terminates(const Block &b) { return !block_can_complete(b); }

// B8-CORE §6.4: the loop being checked. `entry` holds the outer owners' loop-entry states.
struct LoopFrame {
    States entry;
    std::vector<States> breaks;
    Span span;
};

class Ownership {
public:
    Ownership(const Function &f, const TypeTable &types) : f_(f), types_(types) {}

    void run() {
        for (const Param &p : f_.params)
            if (p.type.kind == Type::Kind::Own) states_[p.name] = State::Live;  // §5.1
        block(f_.body);
    }

private:
    const Function &f_;
    const TypeTable &types_;
    States states_;
    std::vector<std::string_view> borrowed_;  // roots of slice arguments of calls whose arguments are being evaluated
    std::vector<LoopFrame> loops_;

    // T021: every outer owner of the innermost loop must be back in its loop-entry state.
    // The checker reports T023 first; this keeps a broken guarantee from
    // reaching loops_.back() on an empty stack (undefined behaviour).
    void require_loop(const Span &at) const {
        if (loops_.empty()) fail("IR00", at, "internal error: jump outside a loop (T023 not enforced)");
    }
    void require_entry(const LoopFrame &l, const Span &at, const char *where) const {
        for (const auto &[name, st] : l.entry)
            if (states_.at(name) != st)
                fail("T021", at, std::string(where) + " leaves '" + std::string(name) + "' in a different state (" +
                                     describe(states_.at(name)) + ") than the loop found it (" + describe(st) + ")");
    }
    // The states after a loop: the join of its breaks and, unless it is a `loop`, its entry.
    States after_loop(LoopFrame &l, bool include_entry) const {
        std::optional<States> out;
        if (include_entry) out = l.entry;
        for (const States &b : l.breaks) {
            States r;  // restricted to the outer owners
            for (const auto &[name, st] : l.entry) r[name] = b.at(name);
            out = out ? join(*out, r) : r;
        }
        return out ? *out : l.entry;  // no break and no entry path: unreachable afterwards
    }

    bool is_owner(std::string_view name) const { return states_.count(name) != 0; }

    bool owned_type(const Expr &e) const {
        const auto t = types_.find(&e);
        return t != types_.end() && t->second.kind == Type::Kind::Own;
    }

    // A use that needs the owner to hold its buffer: a borrow, a move or a drop (§5.2).
    void need_live(std::string_view name, const Span &at, const char *what) {
        const State s = states_.at(name);
        if (s != State::Live)
            fail("T020", at, std::string(what) + " '" + std::string(name) + "', which " + describe(s));
    }

    void move(std::string_view name, const Span &at) {
        for (const auto b : borrowed_)
            if (b == name)
                fail("T022", at, "'" + std::string(name) + "' is moved while a slice of it is an argument of a pending call");
        need_live(name, at, "move of");
        states_[name] = State::Dead;
    }

    void block(const Block &b) {
        std::vector<std::string_view> declared;
        for (const auto &s : b) statement(*s, declared);
        for (const auto name : declared) states_.erase(name);  // dropped at the block's end (§6.3)
    }

    void declare(std::string_view name, std::vector<std::string_view> &declared) {
        states_[name] = State::Live;
        declared.push_back(name);
    }

    void statement(const Stmt &s, std::vector<std::string_view> &declared) {
        check_host_stack();
        switch (s.kind) {
        case Stmt::Kind::Let:
            expr(*s.expr);
            if (owned_type(*s.expr)) declare(s.name, declared);
            return;
        case Stmt::Kind::LetElse: {
            expr(*s.expr);  // the arguments' moves happen before the call can fail (§6.4)
            const States after_call = states_;
            block(s.body);  // terminates (T016), so it does not join
            states_ = after_call;
            if (owned_type(*s.expr)) declare(s.name, declared);
            return;
        }
        case Stmt::Kind::Assign:
            expr(*s.expr);
            if (is_owner(s.name)) {  // §5.3: never overwrite a buffer
                const State st = states_.at(s.name);
                if (st != State::Dead)
                    fail("T020", s.name_span, "assignment to '" + std::string(s.name) + "', which " + describe(st) +
                                                  ": drop it or move it away first");
                states_[s.name] = State::Live;
            }
            return;
        case Stmt::Kind::AssignIndex:  // index, then value, then the store (B3 §7.2, B8 §7.2)
            expr(*s.expr);
            expr(*s.expr2);
            if (is_owner(s.name)) need_live(s.name, s.name_span, "store into");
            return;
        case Stmt::Kind::If: {
            expr(*s.expr);
            const States before = states_;
            block(s.body);
            const States then_s = states_;
            const bool then_ends = block_terminates(s.body);
            states_ = before;
            bool else_ends = false;
            if (s.else_branch) {
                std::vector<std::string_view> none;
                statement(*s.else_branch, none);
                else_ends = terminates(*s.else_branch);
            }
            if (then_ends && !else_ends) return;  // only the else path continues
            if (else_ends && !then_ends) {
                states_ = then_s;
                return;
            }
            states_ = join(then_s, states_);  // (both ending: nothing follows, T007)
            return;
        }
        case Stmt::Kind::For:  // B3-02 §5.5, B8 §6.4
        case Stmt::Kind::While:
        case Stmt::Kind::Loop: {
            if (s.kind == Stmt::Kind::For) {
                expr(*s.expr);
                expr(*s.expr2);
            }
            loops_.push_back(LoopFrame{states_, {}, s.span});
            if (s.kind == Stmt::Kind::While) {
                expr(*s.expr);
                require_entry(loops_.back(), s.expr->span, "the 'while' condition");
            }
            block(s.body);
            if (!block_terminates(s.body)) require_entry(loops_.back(), s.span, "the loop body");
            states_ = after_loop(loops_.back(), s.kind != Stmt::Kind::Loop);
            loops_.pop_back();
            return;
        }
        case Stmt::Kind::Break:
            require_loop(s.span);
            loops_.back().breaks.push_back(states_);
            return;
        case Stmt::Kind::Continue:
            require_loop(s.span);
            require_entry(loops_.back(), s.span, "'continue'");
            return;
        case Stmt::Kind::Match: {  // the join of the arms that can complete normally
            expr(*s.expr);
            const States before = states_;
            std::optional<States> out;
            for (const Arm &a : s.arms) {
                states_ = before;
                block(a.body);
                if (!block_terminates(a.body)) out = out ? join(*out, states_) : states_;
            }
            states_ = out ? *out : before;
            return;
        }
        case Stmt::Kind::Return:
        case Stmt::Kind::Fail:
        case Stmt::Kind::CallStmt:
            expr(*s.expr);
            return;
        case Stmt::Kind::Drop:
            need_live(s.name, s.name_span, "drop of");
            states_[s.name] = State::Dead;
            return;
        case Stmt::Kind::Nested:
            block(s.body);
            return;
        }
    }

    // Uses in B3-CORE §7.2's order. A bare owner name reaching here is a move:
    // the checker allows owned names only in owning positions (B3-02 §4.4).
    void expr(const Expr &e) {
        check_host_stack();
        switch (e.kind) {
        case Expr::Kind::Name:
            if (is_owner(e.text) && owned_type(e)) move(e.text, e.span);
            return;
        case Expr::Kind::Index:  // the index first, then the source is read
            expr(*e.kids[1]);
            if (is_owner(e.kids[0]->text)) need_live(e.kids[0]->text, e.kids[0]->span, "read of");
            return;
        case Expr::Kind::Len:
            if (is_owner(e.kids[0]->text)) need_live(e.kids[0]->text, e.kids[0]->span, "len of");
            return;
        case Expr::Kind::Slice:  // lo, then hi, then the view is formed (B3 §7.2)
            if (!e.full) {
                expr(*e.kids[1]);
                expr(*e.kids[2]);
            }
            if (is_owner(e.kids[0]->text)) need_live(e.kids[0]->text, e.kids[0]->span, "slice of");
            return;
        case Expr::Kind::Call: {  // §5.6: a slice argument borrows its root until the call returns
            const std::size_t mark = borrowed_.size();
            for (const auto &a : e.kids) {
                expr(*a);
                if (a->kind == Expr::Kind::Slice) borrowed_.push_back(a->kids[0]->text);
            }
            borrowed_.resize(mark);
            return;
        }
        case Expr::Kind::Binary:
            if (e.text == "&&" || e.text == "||") {  // the right operand may not run
                expr(*e.kids[0]);
                const States before = states_;
                expr(*e.kids[1]);
                states_ = join(before, states_);
                return;
            }
            for (const auto &k : e.kids) expr(*k);
            return;
        default:
            for (const auto &k : e.kids) expr(*k);
            return;
        }
    }
};

}  // namespace

std::optional<Diagnostic> check_ownership(const Program &program, const TypeTable &types) {
    try {
        for (const Function &f : program.functions)
            if (f.extern_kind != ExternKind::Import) Ownership(f, types).run();
    } catch (const OwnershipError &e) {
        return e.diag;
    }
    return std::nullopt;
}

std::optional<Diagnostic> check_function_ownership(const Function &f, const TypeTable &types) {
    if (f.extern_kind == ExternKind::Import) return std::nullopt;
    try {
        Ownership(f, types).run();
    } catch (const OwnershipError &e) {
        return e.diag;
    }
    return std::nullopt;
}

}  // namespace bag
