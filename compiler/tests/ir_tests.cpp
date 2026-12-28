// Negative tests for the IR validator (ADR-0013 §5): lower a real program,
// confirm it validates, then apply one corruption per rule and require the
// validator to report exactly that rule's code. Exit 0 iff every test passes.
#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "checker.hpp"
#include "ir.hpp"
#include "lexer.hpp"
#include "parser.hpp"

namespace {

// Exercises every instruction kind: arithmetic, comparisons, not, calls,
// short-circuit (so several blocks), if/else and return.
constexpr const char *kProgram = R"(fn helper(a: i64, b: bool) -> i64 {
    if b && a > 0 {
        return a * 2 - 1;
    } else {
        return -a / 3 % 2;
    }
}

fn main() -> i64 {
    let mut x = helper(5, true);
    x = x + helper(1, !false);
    if x == 9 || false {
        return x;
    }
    return 0;
}
)";

// B3 baseline (ADR-0016): arrays, slices of arrays, a fallible function with
// fail and let-else, for, bitwise operators, a shift, casts.
constexpr const char *kB3Program = R"(error E { BAD = 3 }
fn fill(s: []mut u8, v: u8) -> i64 {
    for k in 0..len(s) { s[k] = v ^ (k as u8); }
    return len(s);
}
fn pick(s: []u8, i: i64) -> u8 ! E {
    if i >= len(s) { fail E.BAD; }
    return s[i] << 1;
}
fn main() -> i64 {
    let mut a: [4]u8 = [0; 4];
    let b = [1, 2];
    let n = fill(mut a[1..3], 0x10);
    let x = pick(a[..], 2) else e { return e as i64; }
    return n + (x as i64) + b[1];
}
)";

// B3-02 baseline (ADR-0019): owner parameters, a fallible owned result, try
// alloc, let ... else alloc, element writes, views, a move by let, an
// explicit drop, a move into a call, and the drops lowering adds at exits.
constexpr const char *kB302Program = R"(fn take(p: own []u8) -> i64 {
    return len(p);
}
fn make(n: i64) -> own []u8 ! Alloc {
    return try alloc [7; n];
}
fn sum(s: []u8) -> i64 {
    let mut t = 0;
    for i in 0..len(s) { t = t + (s[i] as i64); }
    return t;
}
fn main() -> i64 {
    let mut a = make(3) else e { return 0 - 1; }
    a[0] = 1;
    let k = sum(a[..]);
    let b = a;
    let c: own []u8 = alloc [0; 2] else e { return 0 - 2; }
    drop c;
    return take(b) + k;
}
)";

struct Corruption {
    const char *name;
    const char *want_code;
    std::function<void(bag::ir::Module &)> apply;
};

bag::ir::Function &fn(bag::ir::Module &m, const char *name) {
    for (auto &f : m.functions)
        if (f.name == name) return f;
    std::fprintf(stderr, "no function %s\n", name);
    std::exit(2);
}

// First instruction in `f` with operation `op` (searching all blocks).
bag::ir::Inst &first(bag::ir::Function &f, bag::ir::Op op) {
    for (auto &b : f.blocks)
        for (auto &i : b.insts)
            if (i.op == op) return i;
    std::fprintf(stderr, "no %s in %s\n", bag::ir::op_name(op), f.name.c_str());
    std::exit(2);
}

}  // namespace

// B8-01 (ADR-0024): every new instruction, in a program that validates.
constexpr const char *kB8Program = R"(struct In { v: i64 }
struct P { a: In, b: u8 }
enum K { X, Y }
fn get(p: P) -> i64 { return p.a.v; }
fn main() -> i64 {
    let mut p = P { a: In { v: 1 }, b: 2 };
    p.a.v = 3;
    let mut arr: [2]P = [P { a: In { v: 0 }, b: 0 }; 2];
    arr[1].a.v = 4;
    let k = K.Y;
    write_stdout("ok");
    if k == K.X { return 0; }
    let mut o = alloc [In { v: 0 }; 2] else e { return 9; }
    o[1].v = 6;
    return get(p) + arr[1].a.v;
}
)";

int main() {
    using bag::ir::Op;
    using bag::ir::Ty;
    bag::SourceFile src{"<ir_tests>", kProgram};
    const bag::LexResult lexed = bag::lex(src);
    const bag::ParseResult parsed = bag::parse(lexed.tokens);
    bag::TypeTable types;
    if (lexed.error || parsed.error || bag::check(parsed.program, &types)) {
        std::fprintf(stderr, "test program does not check\n");
        return 2;
    }
    const bag::ir::LowerResult lowered = bag::ir::lower(parsed.program, types);
    if (lowered.error) {
        std::fprintf(stderr, "lowering failed: %s\n", lowered.error->message.c_str());
        return 2;
    }
    const bag::ir::Module base = lowered.module;
    int failures = 0;
    if (const auto d = bag::ir::validate(base)) {
        std::printf("FAIL  baseline: valid IR rejected with %s: %s\n", d->code.c_str(), d->message.c_str());
        failures++;
    } else {
        std::printf("PASS  baseline: lowered IR validates\n");
    }

    const std::vector<Corruption> corruptions = {
        {"no-entry-block", "IR01", [](auto &m) { fn(m, "main").blocks.clear(); }},
        {"block-without-terminator", "IR02", [](auto &m) { fn(m, "main").blocks[0].insts.pop_back(); }},
        {"terminator-mid-block", "IR03", [](auto &m) {
             auto &b = fn(m, "main").blocks[0];
             b.insts.insert(b.insts.begin(), b.insts.back());
         }},
        {"jump-to-missing-block", "IR04", [](auto &m) { first(fn(m, "helper"), Op::Jmp).target = 999; }},
        {"branch-to-missing-block", "IR04", [](auto &m) { first(fn(m, "main"), Op::Br).target2 = -1; }},
        {"use-before-definition", "IR05", [](auto &m) {
             auto &insts = fn(m, "main").blocks[0].insts;  // const 5, const true, call helper, ...
             for (std::size_t k = 0; k < insts.size(); k++)
                 if (insts[k].op == Op::Call) {
                     auto call = insts[k];
                     insts.erase(insts.begin() + static_cast<std::ptrdiff_t>(k));
                     insts.insert(insts.begin(), call);  // now before its arguments are defined
                     return;
                 }
         }},
        {"temp-from-another-block", "IR05", [](auto &m) {
             auto &f = fn(m, "helper");
             auto &ret = first(f, Op::Ret);
             ret.args[0] = f.blocks[0].insts[0].dst;  // a temp defined in the entry block
         }},
        {"temp-defined-twice", "IR06", [](auto &m) {
             auto &insts = fn(m, "main").blocks[0].insts;
             insts.insert(insts.begin() + 1, insts[0]);  // same instruction, same result temp, twice
         }},
        {"add-on-bool-operand", "IR07", [](auto &m) {
             auto &f = fn(m, "main");
             for (auto &b : f.blocks)  // the block computing x + helper(1, !false)
                 for (auto &i : b.insts)
                     if (i.op == Op::Add) {
                         i.args[0] = first(f, Op::Not).dst;  // a bool temp defined earlier in that block
                         return;
                     }
         }},
        {"branch-on-i64", "IR07", [](auto &m) {
             auto &f = fn(m, "main");
             for (auto &b : f.blocks)  // the block testing x == 9 for ||
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::Eq) {
                         b.insts.back().args[0] = b.insts[k].args[0];  // br on the loaded i64 x
                         return;
                     }
         }},
        {"store-wrong-type", "IR08", [](auto &m) {
             auto &f = fn(m, "main");
             f.slots[static_cast<std::size_t>(first(f, Op::Store).slot)].ty = Ty::Bool;
         }},
        {"ret-wrong-type", "IR09", [](auto &m) { fn(m, "helper").ret = Ty::Bool; }},
        {"call-unknown-function", "IR10", [](auto &m) { first(fn(m, "main"), Op::Call).callee = "nowhere"; }},
        {"call-wrong-arity", "IR11", [](auto &m) { first(fn(m, "main"), Op::Call).args.pop_back(); }},
        {"call-argument-type", "IR12", [](auto &m) {
             auto &call = first(fn(m, "main"), Op::Call);  // helper(5, true)
             call.args[1] = call.args[0];                     // pass the i64 5 where a bool is expected
         }},
        {"missing-source-span", "IR13", [](auto &m) { fn(m, "main").blocks[0].insts[0].has_span = false; }},
        {"wrong-result-type", "IR14", [](auto &m) {
             auto &f = fn(m, "main");
             f.temps[static_cast<std::size_t>(first(f, Op::Eq).dst)] = Ty::I64;
         }},
        {"wrong-operand-count", "IR15", [](auto &m) { first(fn(m, "main"), Op::Add).args.pop_back(); }},
        {"slot-out-of-range", "IR15", [](auto &m) { first(fn(m, "main"), Op::Store).slot = 99; }},
    };

    for (const auto &c : corruptions) {
        bag::ir::Module m = base;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d) {
            std::printf("FAIL  %-26s expected %s, validator accepted it\n", c.name, c.want_code);
            failures++;
        } else if (d->code != c.want_code) {
            std::printf("FAIL  %-26s expected %s, got %s: %s\n", c.name, c.want_code, d->code.c_str(), d->message.c_str());
            failures++;
        } else {
            std::printf("PASS  %-26s rejected with %s\n", c.name, c.want_code);
        }
    }
    // ---- B3 suite (ADR-0016 D5): IR16-IR18 and the new operand rules
    bag::ir::Module b3;
    {
        bag::SourceFile src3{"<ir_tests:b3>", kB3Program};
        const bag::LexResult lx = bag::lex(src3);
        const bag::ParseResult ps = bag::parse(lx.tokens);
        bag::TypeTable tt;
        if (lx.error || ps.error || bag::check(ps.program, &tt)) {
            std::fprintf(stderr, "B3 test program does not check\n");
            return 2;
        }
        const bag::ir::LowerResult lw = bag::ir::lower(ps.program, tt);
        if (lw.error) {
            std::fprintf(stderr, "B3 lowering failed: %s\n", lw.error->message.c_str());
            return 2;
        }
        b3 = lw.module;
    }
    if (const auto d = bag::ir::validate(b3)) {
        std::printf("FAIL  B3 baseline: valid IR rejected with %s: %s\n", d->code.c_str(), d->message.c_str());
        failures++;
    } else {
        std::printf("PASS  B3 baseline: lowered IR validates\n");
    }
    const std::vector<Corruption> b3_corruptions = {
        {"index-load-on-scalar-slot", "IR16", [](auto &m) { first(fn(m, "pick"), Op::IndexLoad).slot = 1; }},
        {"array-set-past-the-end", "IR16", [](auto &m) { first(fn(m, "main"), Op::ArraySet).uimm = 2; }},
        {"store-through-readonly-slice", "IR16", [](auto &m) { fn(m, "fill").slots[0].ty.mut = false; }},
        {"fallible-call-without-err-temp", "IR17", [](auto &m) {
             for (auto &b : fn(m, "main").blocks)
                 for (auto &i : b.insts)
                     if (i.op == Op::Call && i.callee == "pick") {
                         i.dst2 = -1;
                         return;
                     }
         }},
        {"fail-in-infallible-function", "IR17", [](auto &m) { fn(m, "pick").fallible = false; }},
        {"iserr-on-i64", "IR17", [](auto &m) {
             auto &f = fn(m, "main");
             for (auto &b : f.blocks)
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::IsErr)
                         for (std::size_t j = 0; j < k; j++)  // an i64 temp defined earlier in this block
                             if (b.insts[j].dst >= 0 && f.temps[static_cast<std::size_t>(b.insts[j].dst)] == Ty::I64) {
                                 b.insts[k].args[0] = b.insts[j].dst;
                                 return;
                             }
         }},
        {"slice-temp-stored", "IR18", [](auto &m) {
             for (auto &b : fn(m, "main").blocks)
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::Slice) {
                         bag::ir::Inst st = b.insts[k];
                         st.op = Op::Store;
                         st.args = {b.insts[k].dst};
                         st.dst = -1;
                         b.insts.insert(b.insts.begin() + static_cast<std::ptrdiff_t>(k) + 1, st);
                         return;
                     }
         }},
        {"array-of-slices", "IR16", [](auto &m) {  // Codex B3 review 2
             for (auto &sl : fn(m, "main").slots)
                 if (sl.array) {
                     sl.ty.slice = true;
                     return;
                 }
         }},
        {"slice-of-err", "IR16", [](auto &m) { fn(m, "fill").slots[0].ty.base = bag::ir::Base::Err; }},
        {"shift-count-not-u32", "IR07", [](auto &m) {
             auto &sh = first(fn(m, "pick"), Op::Shl);
             sh.args[1] = sh.args[0];  // the u8 value used as the count
         }},
    };
    for (const auto &c : b3_corruptions) {
        bag::ir::Module m = b3;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d) {
            std::printf("FAIL  %-30s expected %s, validator accepted it\n", c.name, c.want_code);
            failures++;
        } else if (d->code != c.want_code) {
            std::printf("FAIL  %-30s expected %s, got %s: %s\n", c.name, c.want_code, d->code.c_str(), d->message.c_str());
            failures++;
        } else {
            std::printf("PASS  %-30s rejected with %s\n", c.name, c.want_code);
        }
    }
    // ---- B3-02 suite (ADR-0019 D3): owners, IR19 and IR20
    bag::ir::Module b302;
    {
        bag::SourceFile src4{"<ir_tests:b302>", kB302Program};
        const bag::LexResult lx = bag::lex(src4);
        const bag::ParseResult ps = bag::parse(lx.tokens);
        bag::TypeTable tt;
        if (lx.error || ps.error || bag::check(ps.program, &tt)) {
            std::fprintf(stderr, "B3-02 test program does not check\n");
            return 2;
        }
        const bag::ir::LowerResult lw = bag::ir::lower(ps.program, tt);
        if (lw.error) {
            std::fprintf(stderr, "B3-02 lowering failed: %s\n", lw.error->message.c_str());
            return 2;
        }
        b302 = lw.module;
    }
    if (const auto d = bag::ir::validate(b302)) {
        std::printf("FAIL  B3-02 baseline: valid IR rejected with %s: %s\n", d->code.c_str(), d->message.c_str());
        failures++;
    } else {
        std::printf("PASS  B3-02 baseline: lowered IR validates\n");
    }
    auto slot_named = [](bag::ir::Function &f, const std::string &name) {
        for (std::size_t k = 0; k < f.slots.size(); k++)
            if (f.slots[k].name == name) return static_cast<int>(k);
        std::fprintf(stderr, "no slot %s in %s\n", name.c_str(), f.name.c_str());
        std::exit(2);
    };
    // The instruction with operation `op` on slot `slot` in `f` (the first one).
    auto on_slot = [](bag::ir::Function &f, Op op, int slot) -> bag::ir::Inst & {
        for (auto &b : f.blocks)
            for (auto &i : b.insts)
                if (i.op == op && i.slot == slot) return i;
        std::fprintf(stderr, "no %s on slot %d in %s\n", bag::ir::op_name(op), slot, f.name.c_str());
        std::exit(2);
    };
    const std::vector<Corruption> b302_corruptions = {
        {"every-drop-of-c-removed", "IR20", [&](auto &m) {  // the explicit drop and the exit drops:
             auto &f = fn(m, "main");                       // c still holds its buffer at main's ret
             const int c = slot_named(f, "c");
             for (auto &b : f.blocks)
                 for (std::size_t k = b.insts.size(); k-- > 0;)
                     if (b.insts[k].op == Op::Drop && b.insts[k].slot == c)
                         b.insts.erase(b.insts.begin() + static_cast<std::ptrdiff_t>(k));
         }},
        {"take-from-moved-owner", "IR20", [&](auto &m) {  // move b's buffer twice: a is already empty
             auto &f = fn(m, "main");
             on_slot(f, Op::Take, slot_named(f, "b")).slot = slot_named(f, "a");
         }},
        {"store-into-full-owner", "IR20", [&](auto &m) {  // c's buffer would overwrite b's
             auto &f = fn(m, "main");
             on_slot(f, Op::Store, slot_named(f, "c")).slot = slot_named(f, "b");
         }},
        {"len-after-drop", "IR20", [&](auto &m) {  // in take: drop p before reading its length
             auto &insts = fn(m, "take").blocks[0].insts;  // len p, drop p, ret
             std::swap(insts[0], insts[1]);
         }},
        {"fail-with-full-owner", "IR20", [&](auto &m) {  // make's failure path forgets the hidden slot
             auto &f = fn(m, "make");
             for (auto &b : f.blocks)
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::Drop && b.insts.back().op == Op::Fail) {
                         b.insts.erase(b.insts.begin() + static_cast<std::ptrdiff_t>(k));
                         return;
                     }
         }},
        {"owned-temp-never-consumed", "IR19", [&](auto &m) {  // the moved buffer of `let b = a` is lost
             auto &f = fn(m, "main");
             auto &st = on_slot(f, Op::Store, slot_named(f, "b"));
             st.op = Op::Drop;  // a drop of b instead of the store that consumed the taken temp
             st.args.clear();
         }},
        {"owned-temp-used-twice", "IR19", [&](auto &m) {
             auto &f = fn(m, "main");
             for (auto &b : f.blocks)
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::Store && b.insts[k].slot == slot_named(f, "b")) {
                         b.insts.insert(b.insts.begin() + static_cast<std::ptrdiff_t>(k), b.insts[k]);
                         return;
                     }
         }},
        {"owned-temp-as-operand", "IR19", [&](auto &m) {
             auto &f = fn(m, "main");
             const int moved = on_slot(f, Op::Take, slot_named(f, "b")).dst;
             for (auto &b : f.blocks)
                 for (auto &i : b.insts)
                     if (i.op == Op::Add) {
                         i.args[0] = moved;
                         return;
                     }
         }},
        {"fallible-owned-result-unchecked", "IR20", [&](auto &m) {  // Codex B3-02b review #1:
             auto &f = fn(m, "make");                                  // skip the iserr branch of try alloc
             for (auto &b : f.blocks)
                 if (!b.insts.empty() && b.insts.back().op == Op::Br) {
                     auto &br = b.insts.back();
                     br.op = Op::Jmp;
                     br.target = br.target2;  // straight to the success block
                     br.args.clear();
                     return;
                 }
         }},
        {"alloc-element-type-mismatch", "IR07", [](auto &m) { first(fn(m, "make"), Op::Alloc).ty.base = bag::ir::Base::U16; }},
        {"owner-slot-of-err", "IR16", [&](auto &m) {
             auto &f = fn(m, "main");
             f.slots[static_cast<std::size_t>(slot_named(f, "c"))].ty.base = bag::ir::Base::Err;
         }},
        {"drop-of-scalar-slot", "IR16", [&](auto &m) {
             auto &f = fn(m, "main");
             on_slot(f, Op::Drop, slot_named(f, "c")).slot = slot_named(f, "k");
         }},
        {"load-copies-owner", "IR16", [&](auto &m) {
             auto &f = fn(m, "main");
             on_slot(f, Op::Take, slot_named(f, "b")).op = Op::Load;
         }},
    };
    for (const auto &c : b302_corruptions) {
        bag::ir::Module m = b302;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d) {
            std::printf("FAIL  %-30s expected %s, validator accepted it\n", c.name, c.want_code);
            failures++;
        } else if (d->code != c.want_code) {
            std::printf("FAIL  %-30s expected %s, got %s: %s\n", c.name, c.want_code, d->code.c_str(), d->message.c_str());
            failures++;
        } else {
            std::printf("PASS  %-30s rejected with %s\n", c.name, c.want_code);
        }
    }
    // ---- B8-01 suite (ADR-0024 D3): structs, strings and standard streams, IR21
    bag::ir::Module b8m;
    {
        bag::SourceFile src5{"<ir_tests:b8>", kB8Program};
        const bag::LexResult lx = bag::lex(src5);
        const bag::ParseResult ps = bag::parse(lx.tokens);
        bag::TypeTable tt;
        if (lx.error || ps.error || bag::check(ps.program, &tt)) {
            std::fprintf(stderr, "B8 test program does not check\n");
            return 2;
        }
        const bag::ir::LowerResult lw = bag::ir::lower(ps.program, tt);
        if (lw.error) {
            std::fprintf(stderr, "B8 lowering failed: %s\n", lw.error->message.c_str());
            return 2;
        }
        b8m = lw.module;
    }
    if (const auto d = bag::ir::validate(b8m)) {
        std::printf("FAIL  B8 baseline: valid IR rejected with %s: %s\n", d->code.c_str(), d->message.c_str());
        failures++;
    } else {
        std::printf("PASS  B8 baseline: lowered IR validates\n");
    }
    const std::vector<Corruption> b8_corruptions = {
        {"struct-new-missing-field", "IR21", [](auto &m) { first(fn(m, "main"), Op::StructNew).args.pop_back(); }},
        {"struct-new-wrong-field-type", "IR21", [](auto &m) {  // P { a: In, b: u8 } with its operands swapped
             for (auto &b : fn(m, "main").blocks)
                 for (auto &i : b.insts)
                     if (i.op == Op::StructNew && i.args.size() == 2) {
                         std::swap(i.args[0], i.args[1]);
                         return;
                     }
         }},
        {"struct-unknown-id", "IR21", [](auto &m) {
             auto &f = fn(m, "main");
             for (auto &t : f.temps)
                 if (t.base == bag::ir::Base::Struct) {
                     t.sid = 99;
                     return;
                 }
         }},
        {"field-index-out-of-range", "IR21", [](auto &m) { first(fn(m, "get"), Op::Field).uimm = 7; }},
        {"store-field-bad-path", "IR21", [](auto &m) { first(fn(m, "main"), Op::StoreField).path = {5}; }},
        {"store-field-wrong-type", "IR21", [](auto &m) { first(fn(m, "main"), Op::StoreField).path = {1}; }},  // p.b is u8
        {"index-store-field-bad-path", "IR21", [](auto &m) { first(fn(m, "main"), Op::IndexStoreField).path.push_back(0); }},
        {"io-unknown-stream", "IR21", [](auto &m) { first(fn(m, "main"), Op::Io).callee = "write_stdlog"; }},
        {"io-in-non-io-module", "IR21", [](auto &m) { m.io = false; }},
        {"const-str-too-long", "IR21", [](auto &m) { first(fn(m, "main"), Op::ConstStr).str.assign(65537, 'x'); }},
        {"size-op-in-bounded-module", "IR22", [](auto &m) {  // ADR-0026: general modules only
             fn(m, "main").blocks.front().insts.front().op = Op::SizeSat;
         }},
        {"eq-on-structs", "IR07", [](auto &m) {
             auto &f = fn(m, "main");
             const int s1 = first(f, Op::StructNew).dst;
             for (auto &b : f.blocks)
                 for (auto &i : b.insts)
                     if (i.op == Op::Eq) {
                         i.args = {s1, s1};
                         return;
                     }
         }},
        {"index-store-field-into-empty-owner", "IR20", [&](auto &m) {  // Luna B8-01b review #4
             auto &f = fn(m, "main");
             const int o = slot_named(f, "o");
             for (auto &b : f.blocks)
                 for (std::size_t k = 0; k < b.insts.size(); k++)
                     if (b.insts[k].op == Op::IndexStoreField && b.insts[k].slot == o) {
                         bag::ir::Inst d = b.insts[k];
                         d.op = Op::Drop;
                         d.args.clear();
                         d.path.clear();
                         b.insts.insert(b.insts.begin() + static_cast<std::ptrdiff_t>(k), d);
                         return;
                     }
         }},
        {"const-str-as-operand", "IR18", [](auto &m) {
             auto &f = fn(m, "main");
             const int str = first(f, Op::ConstStr).dst;
             first(f, Op::Eq).args[0] = str;
         }},
    };
    for (const auto &c : b8_corruptions) {
        bag::ir::Module m = b8m;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d) {
            std::printf("FAIL  %-30s expected %s, validator accepted it\n", c.name, c.want_code);
            failures++;
        } else if (d->code != c.want_code) {
            std::printf("FAIL  %-30s expected %s, got %s: %s\n", c.name, c.want_code, d->code.c_str(), d->message.c_str());
            failures++;
        } else {
            std::printf("PASS  %-30s rejected with %s\n", c.name, c.want_code);
        }
    }
    std::string input = "fn main() -> i64 { let o = alloc [0; 2] else e { return 1; } let z: [4]u8 = [0; 4]; let a: [128]u8 = [0";
    for (int k = 1; k < 128; ++k) input += ", " + std::to_string(k);
    input += "]; let v: u8 = 1; match v { 1";
    for (int k = 2; k < 128; ++k) input += " | " + std::to_string(k);
    input += " => { drop o; return a[1] as i64; } 128 => { drop o; return 0; } else => { drop o; return 0; } } }";
    const bag::SourceFile w2_source{"<ir_tests:w2>", input};
    const auto w2_lexed = bag::lex(w2_source);
    const auto w2_parsed = bag::parse(w2_lexed.tokens);
    bag::TypeTable w2_types;
    if (w2_lexed.error || w2_parsed.error || bag::check(w2_parsed.program, &w2_types)) {
        std::fprintf(stderr, "W2 test program does not check\n");
        return 2;
    }
    const auto w2 = bag::ir::lower(w2_parsed.program, w2_types);
    if (w2.error || bag::ir::validate(w2.module)) {
        std::fprintf(stderr, "W2 baseline failed to lower or validate\n");
        return 2;
    }
    const std::vector<Corruption> w2_corruptions = {
        {"match-overlapping-range", "IR07", [](auto &m) {
            auto &ranges = first(fn(m, "main"), Op::Match).match_ranges;
            ranges[0].high = ranges[1].low;
        }},
        {"match-reversed-range", "IR07", [](auto &m) {
            auto &ranges = first(fn(m, "main"), Op::Match).match_ranges;
            ranges[0].low = ranges[0].high + 1;
        }},
        {"match-unsorted-ranges", "IR07", [](auto &m) {
            auto &ranges = first(fn(m, "main"), Op::Match).match_ranges;
            std::swap(ranges[0], ranges[1]);
        }},
        {"match-empty-ranges", "IR15", [](auto &m) {
            first(fn(m, "main"), Op::Match).match_ranges.clear();
        }},
        {"match-high-out-of-width", "IR07", [](auto &m) {
            first(fn(m, "main"), Op::Match).match_ranges.back().high = 256;
        }},
        {"match-err-zero", "IR07", [](auto &m) {
            auto &f = fn(m, "main");
            auto &mi = first(f, Op::Match);
            f.temps[static_cast<std::size_t>(mi.args[0])] = bag::ir::Ty::Err;
            // Make defining const.u into const.err 1 so earlier check passes, then test range 0
            for (auto &b : f.blocks)
                for (auto &in : b.insts)
                    if (in.dst == mi.args[0]) { in.op = Op::ConstErr; in.uimm = 1; }
            mi.match_ranges[0].low = 0;
        }},
        {"match-target-outside-arms", "IR04", [](auto &m) {
            first(fn(m, "main"), Op::Match).match_ranges.front().target = 0;
        }},
        {"match-default-outside-arms", "IR04", [](auto &m) {
            first(fn(m, "main"), Op::Match).target = 0;
        }},
        {"match-bool-scrutinee", "IR07", [](auto &m) {
            auto &f = fn(m, "main");
            auto &mi = first(f, Op::Match);
            f.temps[static_cast<std::size_t>(mi.args[0])] = bag::ir::Ty::Bool;
            for (auto &b : f.blocks)
                for (auto &in : b.insts)
                    if (in.dst == mi.args[0]) { in.op = Op::ConstBool; in.bimm = true; }
        }},
        {"match-leak-in-second-arm", "IR20", [](auto &m) {
            auto &f = fn(m, "main");
            const auto &ranges = first(f, Op::Match).match_ranges;
            auto &insts = f.blocks[static_cast<std::size_t>(ranges[1].target)].insts;
            std::erase_if(insts, [](const auto &i) { return i.op == Op::Drop; });
        }},
        {"array-data-empty", "IR15", [](auto &m) {
            auto &f = fn(m, "main");
            auto &ad = first(f, Op::ArrayData);
            f.slots[static_cast<std::size_t>(ad.slot)].len = 0;
            ad.array_data.clear();
        }},
        {"array-data-wrong-length", "IR16", [](auto &m) {
            first(fn(m, "main"), Op::ArrayData).array_data.push_back(0);
        }},
        {"array-data-offset-overflow", "IR16", [](auto &m) {
            first(fn(m, "main"), Op::ArrayData).uimm = 1;
        }},
        {"array-data-non-array", "IR16", [](auto &m) {
            auto &f = fn(m, "main");
            auto &ad = first(f, Op::ArrayData);
            f.slots[static_cast<std::size_t>(ad.slot)].array = false;
        }},
        {"array-data-out-of-range", "IR07", [](auto &m) {
            first(fn(m, "main"), Op::ArrayData).array_data.back() = 256;
        }},
        {"array-fill-range-overflow", "IR16", [](auto &m) {
            auto &af = first(fn(m, "main"), Op::ArrayFill);
            af.uimm = 2;
            af.imm = 3;
        }},
        {"array-fill-negative-count", "IR16", [](auto &m) {
            first(fn(m, "main"), Op::ArrayFill).imm = -1;
        }},
    };
    for (const auto &c : w2_corruptions) {
        auto m = w2.module;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d || d->code != c.want_code) {
            std::printf("FAIL  %-30s expected %s, got %s\n", c.name, c.want_code, d ? d->code.c_str() : "acceptance");
            failures++;
        } else {
            std::printf("PASS  %-30s rejected with %s\n", c.name, c.want_code);
        }
    }

    // ---- B5 FFI suite (Campaign A2.2): CallForeign & IR23 invariants
    const char *kFfiProgram =
        "extern \"C\" struct Pair { a: i64, b: u32 }\n"
        "struct Plain { x: i64 }\n"
        "extern \"C\" fn c_sum(p: Pair, buf: []u8) -> i64 as \"host_sum\";\n"
        "fn helper(x: i64) -> i64 { return x + 1; }\n"
        "extern \"C\" fn exp_fn(p: Pair, buf: []u8) -> i64 as \"b5_exp\" {\n"
        "    return c_sum(p, buf[..]) + helper(p.a);\n"
        "}\n"
        "fn main() -> i64 {\n"
        "    let p = Pair { a: 1, b: 2 };\n"
        "    return exp_fn(p, \"hi\");\n"
        "}\n";
    bag::ir::Module ffim;
    {
        bag::SourceFile s{"<ir_tests:ffi>", kFfiProgram};
        const bag::LexResult lx = bag::lex(s);
        bag::ParseResult ps = bag::parse(lx.tokens);
        ps.program.allowed = bag::kServiceForeign;
        ps.program.ffi_allow = {"host_sum"};
        bag::TypeTable tt;
        if (lx.error || ps.error || bag::check(ps.program, &tt)) {
            std::fprintf(stderr, "FFI test program does not check\n");
            return 2;
        }
        const bag::ir::LowerResult lw = bag::ir::lower(ps.program, tt);
        if (lw.error) {
            std::fprintf(stderr, "FFI test program failed lowering: %s\n", lw.error->message.c_str());
            return 2;
        }
        ffim = lw.module;
    }
    if (const auto d = bag::ir::validate(ffim)) {
        std::printf("FAIL  FFI baseline rejected with %s: %s\n", d->code.c_str(), d->message.c_str());
        failures++;
    } else {
        std::printf("PASS  FFI baseline: lowered IR validates\n");
    }
    const std::vector<Corruption> ffi_corruptions = {
        {"foreign-call-via-ordinary-call", "IR23", [](auto &m) {
            first(fn(m, "exp_fn"), Op::CallForeign).op = Op::Call;
        }},
        {"call-foreign-on-internal-fn", "IR23", [](auto &m) {
            first(fn(m, "exp_fn"), Op::Call).op = Op::CallForeign;
        }},
        {"call-foreign-unauthorized-module", "IR23", [](auto &m) {
            m.allow_foreign = false;
        }},
        {"foreign-declaration-outside-allowlist", "IR23", [](auto &m) {
            m.ffi_allow = {"c_sum"};
        }},
        {"foreign-symbol-changed-after-checking", "IR23", [](auto &m) {
            fn(m, "c_sum").extern_name = "another_provider";
        }},
        {"call-foreign-fallible-dst2", "IR23", [](auto &m) {
            auto &f = fn(m, "exp_fn");
            const int et = static_cast<int>(f.temps.size());
            f.temps.push_back(bag::ir::Ty::Err);
            first(f, Op::CallForeign).dst2 = et;
        }},
        {"extern-import-with-body", "IR23", [](auto &m) {
            bag::ir::Block b{"entry", {}};
            fn(m, "c_sum").blocks.push_back(b);
        }},
        {"extern-import-fallible", "IR23", [](auto &m) {
            fn(m, "c_sum").fallible = true;
        }},
        {"extern-duplicate-symbol", "IR23", [](auto &m) {
            fn(m, "exp_fn").extern_name = "host_sum";
        }},
        {"extern-missing-symbol", "IR23", [](auto &m) {
            fn(m, "exp_fn").extern_name.clear();
        }},
        {"extern-export-ineligible-ret", "IR23", [](auto &m) {
            fn(m, "exp_fn").ret = bag::ir::Ty::strct(1);  // Plain (not extern "C")
        }},
        {"extern-struct-ineligible-field", "IR23", [](auto &m) {
            m.structs[0].fields[0].second = bag::ir::Ty::Err;
        }},
        {"extern-too-many-params", "IR23", [](auto &m) {
            auto &f = fn(m, "c_sum");
            while (f.slots.size() < 13) f.slots.push_back(bag::ir::Slot{"p" + std::to_string(f.slots.size()), bag::ir::Ty::I64});
            f.nparams = f.slots.size();
        }},
        {"non-extern-with-extern-name", "IR23", [](auto &m) {
            fn(m, "helper").extern_name = "sneaky";
        }},
        {"library-mode-with-io", "IR23", [&](auto &m) {
            m = b8m;
            m.library_mode = true;
        }},
    };
    for (const auto &c : ffi_corruptions) {
        auto m = ffim;
        c.apply(m);
        const auto d = bag::ir::validate(m);
        if (!d || d->code != c.want_code) {
            std::printf("FAIL  %-30s expected %s, got %s\n", c.name, c.want_code, d ? d->code.c_str() : "acceptance");
            failures++;
        } else {
            std::printf("PASS  %-30s rejected with %s\n", c.name, c.want_code);
        }
    }
    std::printf("ir_tests: %zu corruptions, %d failures\n",
                corruptions.size() + b3_corruptions.size() + b302_corruptions.size() + b8_corruptions.size() +
                    w2_corruptions.size() + ffi_corruptions.size(),
                failures);
    return failures == 0 ? 0 : 1;
}
