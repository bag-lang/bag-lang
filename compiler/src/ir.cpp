// IR printer and validator (ADR-0013 §5, ADR-0016 D5).
#include <algorithm>
#include <map>
#include <set>
#include <string>

#include "ir.hpp"

namespace bag::ir {

const char *base_name(Base b) {
    switch (b) {
    case Base::I64: return "i64";
    case Base::U8: return "u8";
    case Base::U16: return "u16";
    case Base::U32: return "u32";
    case Base::U64: return "u64";
    case Base::Bool: return "bool";
    case Base::Err: return "err";
    case Base::Struct: return "struct";
    }
    return "?";
}

std::string ty_name(const Ty &t) {
    const std::string b = t.base == Base::Struct ? "struct#" + std::to_string(t.sid) : base_name(t.base);
    if (t.slice) return std::string(t.mut ? "[]mut " : "[]") + b;
    if (t.own) return "own []" + b;
    return b;
}

int bits(Base b) {
    switch (b) {
    case Base::U8: return 8;
    case Base::U16: return 16;
    case Base::U32: return 32;
    default: return 64;
    }
}

namespace {

std::string label_of(const Function &f, int b) {
    return b >= 0 && static_cast<std::size_t>(b) < f.blocks.size() ? f.blocks[static_cast<std::size_t>(b)].label
                                                                    : "<bad:" + std::to_string(b) + ">";
}

std::string slot_type(const Slot &s) {
    if (s.ty.own) return ty_name(s.ty) + (s.mut ? " mut" : "");
    return s.array ? "[" + std::to_string(s.len) + "]" + ty_name(s.ty) + (s.mut ? " mut" : "") : ty_name(s.ty);
}

}  // namespace

std::string print(const Module &m) {
    std::string out;
    for (std::size_t k = 0; k < m.structs.size(); k++) {
        out += "struct#" + std::to_string(k) + " " + m.structs[k].name + " {";
        for (const auto &[n, t] : m.structs[k].fields) out += " " + n + ": " + ty_name(t) + ";";
        out += " } size " + std::to_string(m.structs[k].size);
        if (m.structs[k].is_extern_c) out += " extern \"C\"";
        out += "\n";
    }
    if (m.io) out += "io program\n";
    if (m.allow_foreign) out += "foreign program\n";
    if (!m.structs.empty() || m.io || m.allow_foreign) out += "\n";
    for (const Function &f : m.functions) {
        if (f.extern_kind == ExternKind::Import) out += "extern \"C\" import \"" + f.extern_name + "\" ";
        else if (f.extern_kind == ExternKind::Export) out += "extern \"C\" export \"" + f.extern_name + "\" ";
        out += "fn " + f.name + "(";
        for (std::size_t i = 0; i < f.nparams && i < f.slots.size(); i++) {
            if (i) out += ", ";
            out += "s" + std::to_string(i) + " " + f.slots[i].name + ": " + slot_type(f.slots[i]);
        }
        out += ") -> " + ty_name(f.ret) + (f.fallible ? " !" : "") + "\n";
        for (std::size_t i = f.nparams; i < f.slots.size(); i++)
            out += "  slot s" + std::to_string(i) + " " + f.slots[i].name + ": " + slot_type(f.slots[i]) + "\n";
        for (const Block &b : f.blocks) {
            out += b.label + ":\n";
            for (const Inst &in : b.insts) {
                std::string line = "  ";
                if (in.dst >= 0) line += "t" + std::to_string(in.dst) + (in.dst2 >= 0 ? ", t" + std::to_string(in.dst2) : "") + " = ";
                line += op_name(in.op);
                if (in.op == Op::ConstU || in.op == Op::Cast) line += "." + ty_name(in.ty);
                std::string operands;
                auto add = [&](const std::string &s) { operands += (operands.empty() ? " " : ", ") + s; };
                switch (in.op) {
                case Op::ConstI64: add(std::to_string(in.imm)); break;
                case Op::ConstBool: add(in.bimm ? "true" : "false"); break;
                case Op::ConstU: case Op::ConstErr: add(std::to_string(in.uimm)); break;
                case Op::Alloc: add(ty_name(in.ty)); break;
                case Op::Load: case Op::Store: case Op::Len: case Op::IndexLoad:
                case Op::IndexStore: case Op::Slice: case Op::Take: case Op::Drop:
                    add("s" + std::to_string(in.slot));
                    break;
                case Op::ArrayFill:
                    add("s" + std::to_string(in.slot));
                    if (in.imm > 0) {
                        add(std::to_string(in.uimm));
                        add(std::to_string(in.imm));
                    }
                    break;
                case Op::ArrayData:
                    add("s" + std::to_string(in.slot));
                    add(std::to_string(in.uimm));
                    break;
                case Op::ArraySet: add("s" + std::to_string(in.slot) + "[" + std::to_string(in.uimm) + "]"); break;
                case Op::Call: case Op::Io: case Op::CallForeign: add(in.callee); break;
                case Op::Field: add("." + std::to_string(in.uimm)); break;
                case Op::StoreField: case Op::IndexStoreField: {
                    std::string p = "s" + std::to_string(in.slot);
                    for (const int k : in.path) p += "." + std::to_string(k);
                    add(p);
                    break;
                }
                case Op::ConstStr: {
                    std::string q = "\"";
                    for (const char c : in.str) {
                        const auto u = static_cast<unsigned char>(c);
                        if (u >= 0x20 && u < 0x7F && c != '"' && c != '\\') {
                            q += c;
                        } else {
                            static const char *hex = "0123456789abcdef";
                            q += "\\x";
                            q += hex[u >> 4];
                            q += hex[u & 15];
                        }
                    }
                    add(q + "\"");
                    break;
                }
                default: break;
                }
                for (const int a : in.args) add("t" + std::to_string(a));
                if (in.op == Op::ArrayData)
                    for (auto value : in.array_data) add(std::to_string(value));
                if (in.op == Op::Jmp) add(label_of(f, in.target));
                if (in.op == Op::Br) {
                    add(label_of(f, in.target));
                    add(label_of(f, in.target2));
                }
                if (in.op == Op::Match) {
                    add(label_of(f, in.target));
                    for (const auto &r : in.match_ranges)
                        add(std::to_string(r.low) + ".." + std::to_string(r.high) + " " + label_of(f, r.target));
                }
                line += operands;
                if (in.has_span) line += "  @" + std::to_string(in.span.start.line) + ":" + std::to_string(in.span.start.col);
                out += line + "\n";
            }
        }
        out += "\n";
    }
    return out;
}

// Rules (each corruption test in ir_tests.cpp targets exactly one):
//   IR01 function has no blocks          IR10 call to an unknown function
//   IR02 block does not end in a term.   IR11 call arity mismatch
//   IR03 terminator before block end     IR12 call argument type mismatch
//   IR04 jump/branch target missing      IR13 instruction without a source span
//   IR05 temp used before def / other blk IR14 result temp has the wrong type
//   IR06 temp defined twice / bad id     IR15 wrong operand count / bad slot
//   IR07 operand has the wrong type      IR16 slot of the wrong kind / bad element index / not writable
//   IR08 store type differs from slot's  IR17 fallibility: call results, fail, iserr
//   IR09 ret type differs from function's IR18 slice temporary used other than as a call argument
//   IR19 owned temporary not consumed exactly once, by a store, call argument or ret (ADR-0019 D3)
//   IR20 owner slot used while it may be empty, stored while it may be full, or full at an exit
//   IR21 struct or standard-stream operation malformed: bad struct id, field index, path or value (ADR-0024 D3)
namespace {

// IR20: owner slots tracked over the control-flow graph (ADR-0019 D3). The
// lattice is empty | full | unknown; a join of different states is unknown.
// States only grow less precise as the fixed point is approached, so a check
// that fails on the way also fails at the fixed point.
enum class OwnState : unsigned char { Empty, Full, Unknown };

std::optional<Diagnostic> owner_flow(const Function &f) {
    std::vector<std::size_t> owners;
    for (std::size_t k = 0; k < f.slots.size(); k++)
        if (f.slots[k].ty.own) owners.push_back(k);
    if (owners.empty()) return std::nullopt;
    auto bad = [&](const std::string &what, const Inst &at) {
        return std::optional<Diagnostic>(Diagnostic{"IR20", at.span, "invalid IR in '" + f.name + "': " + what});
    };
    using States = std::vector<OwnState>;  // indexed by slot
    std::vector<std::optional<States>> in(f.blocks.size());
    States entry(f.slots.size(), OwnState::Empty);
    for (const std::size_t k : owners)
        if (k < f.nparams) entry[k] = OwnState::Full;  // owned parameters hold their buffers on entry
    in[0] = entry;
    std::vector<std::size_t> work = {0};
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        States st = *in[b];
        // A fallible owned result (of alloc, or of a fallible call) holds a
        // buffer only if its err temporary is 0. Stored into a slot, it leaves
        // the slot unknown, until a `br` on `iserr` of that err temporary: the
        // success edge proves it full (Codex B3-02b review #1).
        std::map<int, int> fallible_err;  // owned temporary -> its err temporary
        std::map<int, int> iserr_of;      // bool temporary -> the err temporary it tests
        std::map<int, int> pending;       // owner slot -> the err temporary its content depends on
        auto flow_to = [&](int t, const States &s) {
            const auto tb = static_cast<std::size_t>(t);
            if (!in[tb]) {
                in[tb] = s;
                work.push_back(tb);
                return;
            }
            bool changed = false;
            for (const std::size_t k : owners)
                if ((*in[tb])[k] != s[k] && (*in[tb])[k] != OwnState::Unknown) {
                    (*in[tb])[k] = OwnState::Unknown;
                    changed = true;
                }
            if (changed) work.push_back(tb);
        };
        for (const Inst &in_ : f.blocks[b].insts) {
            const bool own_slot = in_.slot >= 0 && static_cast<std::size_t>(in_.slot) < f.slots.size() &&
                                  f.slots[static_cast<std::size_t>(in_.slot)].ty.own;
            const std::string sname = own_slot ? "'" + f.slots[static_cast<std::size_t>(in_.slot)].name + "'" : "";
            auto full = [&]() { return st[static_cast<std::size_t>(in_.slot)] == OwnState::Full; };
            if (in_.dst2 >= 0 && in_.dst >= 0 && f.temps[static_cast<std::size_t>(in_.dst)].own)
                fallible_err[in_.dst] = in_.dst2;
            if (in_.op == Op::IsErr && in_.dst >= 0 && !in_.args.empty()) iserr_of[in_.dst] = in_.args[0];
            switch (in_.op) {
            case Op::Store: {
                if (!own_slot) break;
                if (st[static_cast<std::size_t>(in_.slot)] != OwnState::Empty)
                    return bad("store into owner slot " + sname + ", which may hold a buffer", in_);
                const auto fe = in_.args.empty() ? fallible_err.end() : fallible_err.find(in_.args[0]);
                if (fe != fallible_err.end()) {
                    st[static_cast<std::size_t>(in_.slot)] = OwnState::Unknown;
                    pending[in_.slot] = fe->second;
                } else {
                    st[static_cast<std::size_t>(in_.slot)] = OwnState::Full;
                }
                break;
            }
            case Op::Take:
                if (!full()) return bad("take from owner slot " + sname + ", which may be empty", in_);
                st[static_cast<std::size_t>(in_.slot)] = OwnState::Empty;
                break;
            case Op::Drop:
                st[static_cast<std::size_t>(in_.slot)] = OwnState::Empty;
                break;
            case Op::Len: case Op::IndexLoad: case Op::IndexStore: case Op::IndexStoreField: case Op::Slice:
                if (own_slot && !full()) return bad(std::string(op_name(in_.op)) + " of owner slot " + sname + ", which may be empty", in_);
                break;
            case Op::Ret: case Op::Fail:
                for (const std::size_t k : owners)
                    if (st[k] != OwnState::Empty)
                        return bad("owner slot '" + f.slots[k].name + "' may still hold a buffer at this exit", in_);
                break;
            case Op::Jmp: flow_to(in_.target, st); break;
            case Op::Match:
                for (int arm = in_.target2; arm < in_.target2 + in_.imm; arm++) flow_to(arm, st);
                break;
            case Op::Br: {
                States on_true = st, on_false = st;
                const auto tested = in_.args.empty() ? iserr_of.end() : iserr_of.find(in_.args[0]);
                if (tested != iserr_of.end())
                    for (const auto &[slot, err] : pending)
                        if (err == tested->second) on_false[static_cast<std::size_t>(slot)] = OwnState::Full;  // no error
                flow_to(in_.target, on_true);
                flow_to(in_.target2, on_false);
                break;
            }
            default: break;
            }
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<Diagnostic> validate(const Module &m) {
    std::map<std::string, const Function *> fns;
    for (const Function &f : m.functions) fns[f.name] = &f;
    auto bad = [](const char *code, const Function &f, const std::string &what, const Inst *at) {
        Diagnostic d{code, at ? at->span : Span{}, "invalid IR in '" + f.name + "': " + what};
        return std::optional<Diagnostic>(d);
    };
    auto sid_ok_mod = [&](const Ty &t) {
        return t.base != Base::Struct || (t.sid >= 0 && static_cast<std::size_t>(t.sid) < m.structs.size());
    };
    auto is_c_ir_value = [&](const Ty &t) {
        if (t.slice || t.own || t.base == Base::Err) return false;
        if (t.base == Base::Struct) return sid_ok_mod(t) && m.structs[static_cast<std::size_t>(t.sid)].is_extern_c;
        return true;
    };
    auto is_c_ir_param = [&](const Ty &t) {
        if (is_c_ir_value(t)) return true;
        return t.slice && !t.own && t.base == Base::U8;
    };
    // IR23 (B5 proposed): validate extern "C" struct fields
    for (const StructDef &sd : m.structs) {
        if (!sd.is_extern_c) continue;
        for (const auto &[fname, fty] : sd.fields) {
            if (!is_c_ir_value(fty))
                return Diagnostic{"IR23", Span{}, "invalid IR: extern \"C\" struct '" + sd.name + "' field '" + fname + "' is not C-eligible"};
        }
    }
    std::set<std::string> seen_ext_syms;
    for (const Function &f : m.functions) {
        if (f.extern_kind != ExternKind::None) {
            if (f.extern_name.empty()) return bad("IR23", f, "extern \"C\" function has empty external symbol name", nullptr);
            if (!seen_ext_syms.insert(f.extern_name).second)
                return bad("IR23", f, "duplicate external C symbol '" + f.extern_name + "'", nullptr);
            if (f.nparams > 12) return bad("IR23", f, "extern \"C\" function exceeds 12 parameters", nullptr);
            if (f.nparams > f.slots.size()) return bad("IR15", f, "more parameters than slots", nullptr);
            if (!is_c_ir_value(f.ret)) return bad("IR23", f, "extern \"C\" return type is not C-eligible", nullptr);
            for (std::size_t pi = 0; pi < f.nparams; pi++) {
                if (f.slots[pi].array || !is_c_ir_param(f.slots[pi].ty))
                    return bad("IR23", f, "extern \"C\" parameter '" + f.slots[pi].name + "' is not C-eligible", nullptr);
            }
            if (f.extern_kind == ExternKind::Import) {
                if (!m.allow_foreign) return bad("IR23", f, "extern \"C\" import in module without allow_foreign", nullptr);
                if (std::find(m.ffi_allow.begin(), m.ffi_allow.end(), f.extern_name) == m.ffi_allow.end())
                    return bad("IR23", f, "external C symbol '" + f.extern_name + "' is not in the build allowlist", nullptr);
                if (f.fallible) return bad("IR23", f, "extern \"C\" import cannot be fallible", nullptr);
                if (!f.blocks.empty()) return bad("IR23", f, "extern \"C\" import cannot have a body", nullptr);
                continue;
            }
        } else if (!f.extern_name.empty()) {
            return bad("IR23", f, "non-extern function carries an external symbol name", nullptr);
        }
        if (f.blocks.empty()) return bad("IR01", f, "no entry block", nullptr);
        if (f.nparams > f.slots.size()) return bad("IR15", f, "more parameters than slots", nullptr);
        auto sid_ok = [&](const Ty &t) {
            return t.base != Base::Struct || (t.sid >= 0 && static_cast<std::size_t>(t.sid) < m.structs.size());
        };
        for (const Slot &sl : f.slots)
            if (!sid_ok(sl.ty)) return bad("IR21", f, "slot '" + sl.name + "' has an unknown struct id", nullptr);
        for (const Ty &t : f.temps)
            if (!sid_ok(t)) return bad("IR21", f, "temporary of an unknown struct id", nullptr);
        if (!sid_ok(f.ret)) return bad("IR21", f, "return type has an unknown struct id", nullptr);
        // IR16 (Codex B3 review 2): arrays hold scalars other than err; slices view scalars other than err.
        for (const Slot &sl : f.slots) {
            if (sl.array && (sl.ty.slice || sl.ty.base == Base::Err))
                return bad("IR16", f, "array slot '" + sl.name + "' of " + ty_name(sl.ty), nullptr);
            if (sl.ty.slice && sl.ty.base == Base::Err) return bad("IR16", f, "slice of err in slot '" + sl.name + "'", nullptr);
            if (sl.ty.own && (sl.array || sl.ty.slice || sl.ty.base == Base::Err))
                return bad("IR16", f, "malformed owner slot '" + sl.name + "'", nullptr);
        }
        for (const Ty &t : f.temps)
            if ((t.slice || t.own) && t.base == Base::Err) return bad("IR16", f, "slice or owned buffer of err", nullptr);
        std::set<int> defined_anywhere;
        for (const Block &b : f.blocks) {
            if (b.insts.empty() || !is_terminator(b.insts.back().op))
                return bad("IR02", f, "block '" + b.label + "' does not end in a terminator", b.insts.empty() ? nullptr : &b.insts.back());
            std::set<int> defined_here;
            std::map<int, int> own_uses;  // IR19: owned temporaries defined in this block -> uses
            for (std::size_t k = 0; k < b.insts.size(); k++) {
                const Inst &in = b.insts[k];
                if (!in.has_span) return bad("IR13", f, std::string(op_name(in.op)) + " has no source span", &in);
                if (is_terminator(in.op) && k + 1 != b.insts.size())
                    return bad("IR03", f, "terminator before the end of block '" + b.label + "'", &in);
                auto temp_ok = [&](int t) { return t >= 0 && static_cast<std::size_t>(t) < f.temps.size(); };
                for (const int a : in.args) {
                    if (!temp_ok(a) || !defined_here.count(a))
                        return bad("IR05", f, "t" + std::to_string(a) + " used before its definition in block '" + b.label + "'", &in);
                }
                auto ty = [&](int t) { return f.temps[static_cast<std::size_t>(t)]; };
                if (in.op != Op::Call && in.op != Op::Io && in.op != Op::CallForeign)
                    for (const int a : in.args)
                        if (ty(a).slice) return bad("IR18", f, "slice temporary used other than as a call argument", &in);
                for (const int a : in.args)
                    if (ty(a).own) {
                        if (in.op != Op::Store && in.op != Op::Call && in.op != Op::Ret)
                            return bad("IR19", f, "owned temporary used other than by a store, call or ret", &in);
                        if (++own_uses[a] > 1) return bad("IR19", f, "owned temporary t" + std::to_string(a) + " used twice", &in);
                    }
                auto nargs = [&](std::size_t n) { return in.args.size() == n; };
                auto want_dst = [&](const Ty &t) -> std::optional<Diagnostic> {
                    if (!temp_ok(in.dst)) return bad("IR06", f, "invalid result temporary", &in);
                    if (ty(in.dst) != t) return bad("IR14", f, std::string(op_name(in.op)) + " result must be " + ty_name(t), &in);
                    return std::nullopt;
                };
                auto slot_of = [&]() -> const Slot * {
                    if (in.slot < 0 || static_cast<std::size_t>(in.slot) >= f.slots.size()) return nullptr;
                    return &f.slots[static_cast<std::size_t>(in.slot)];
                };
                const Slot *s = slot_of();
                // A sequence slot: an array, or a slice parameter. Its element type:
                auto elem = [&](const Slot &x) { return x.ty.elem(); };
                // B8: the type at field path `path` inside struct type t, or nothing.
                auto at_path = [&](Ty t, const std::vector<int> &path) -> std::optional<Ty> {
                    if (path.empty()) return std::nullopt;
                    for (const int fk : path) {
                        if (t.base != Base::Struct || t.slice || t.own || !sid_ok(t)) return std::nullopt;
                        const auto &fs = m.structs[static_cast<std::size_t>(t.sid)].fields;
                        if (fk < 0 || static_cast<std::size_t>(fk) >= fs.size()) return std::nullopt;
                        t = fs[static_cast<std::size_t>(fk)].second;
                    }
                    return t;
                };
                auto is_seq = [&](const Slot &x) { return x.array || x.ty.slice || x.ty.own; };
                auto writable = [&](const Slot &x) { return x.array || x.ty.own ? x.mut : x.ty.mut; };
                std::optional<Diagnostic> r;
                switch (in.op) {
                case Op::ConstI64:
                case Op::ConstBool:
                    if (!nargs(0)) return bad("IR15", f, "constant takes no operands", &in);
                    r = want_dst(in.op == Op::ConstI64 ? Ty::I64 : Ty::Bool);
                    break;
                case Op::ConstU:
                    if (!nargs(0)) return bad("IR15", f, "constant takes no operands", &in);
                    if (!in.ty.is_unsigned()) return bad("IR07", f, "const.u type must be unsigned", &in);
                    if (bits(in.ty.base) < 64 && in.uimm >> bits(in.ty.base)) return bad("IR07", f, "constant out of range", &in);
                    r = want_dst(in.ty);
                    break;
                case Op::ConstErr:
                    if (!nargs(0)) return bad("IR15", f, "constant takes no operands", &in);
                    if (in.uimm < 1 || in.uimm > 255) return bad("IR07", f, "error constant must be 1..255", &in);
                    r = want_dst(Ty::Err);
                    break;
                case Op::Load:
                case Op::Store: {
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    // An owner slot is stored into (it receives a buffer), but never loaded: that would copy it.
                    if (is_seq(*s) && !(in.op == Op::Store && s->ty.own))
                        return bad("IR16", f, "load/store of an array, slice or owner slot", &in);
                    if (in.op == Op::Load) {
                        if (!nargs(0)) return bad("IR15", f, "load takes no operands", &in);
                        r = want_dst(s->ty);
                    } else {
                        if (!nargs(1)) return bad("IR15", f, "store takes one operand", &in);
                        if (ty(in.args[0]) != s->ty) return bad("IR08", f, "store type differs from slot type", &in);
                    }
                    break;
                }
                case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Rem:
                case Op::Lt: case Op::Le: case Op::Gt: case Op::Ge: {
                    if (!nargs(2)) return bad("IR15", f, "binary operation takes two operands", &in);
                    const Ty t = ty(in.args[0]);
                    if (!t.is_integer() || ty(in.args[1]) != t)
                        return bad("IR07", f, std::string(op_name(in.op)) + " operands must be the same integer type", &in);
                    const bool arith = in.op == Op::Add || in.op == Op::Sub || in.op == Op::Mul || in.op == Op::Div || in.op == Op::Rem;
                    r = want_dst(arith ? t : Ty::Bool);
                    break;
                }
                case Op::SizeAdd: case Op::SizeMul:
                    if (!m.general) return bad("IR22", f, "size operation in a bounded module", &in);
                    if (!nargs(2)) return bad("IR15", f, "size operation takes two operands", &in);
                    if (ty(in.args[0]) != Ty::of(Base::U64) || ty(in.args[1]) != Ty::of(Base::U64))
                        return bad("IR22", f, "size operands must be u64 cells", &in);
                    r = want_dst(Ty::of(Base::U64));
                    break;
                case Op::SizeSat:
                    if (!m.general) return bad("IR22", f, "size operation in a bounded module", &in);
                    if (!nargs(1)) return bad("IR15", f, "size.sat takes one operand", &in);
                    if (ty(in.args[0]) != Ty::of(Base::U64)) return bad("IR22", f, "size.sat operand must be a u64 cell", &in);
                    r = want_dst(Ty::I64);
                    break;
                case Op::And: case Op::Or: case Op::Xor: {
                    if (!nargs(2)) return bad("IR15", f, "bitwise operation takes two operands", &in);
                    const Ty t = ty(in.args[0]);
                    if (!t.is_unsigned() || ty(in.args[1]) != t) return bad("IR07", f, "bitwise operands must be the same unsigned type", &in);
                    r = want_dst(t);
                    break;
                }
                case Op::Shl: case Op::Shr: {
                    if (!nargs(2)) return bad("IR15", f, "shift takes two operands", &in);
                    const Ty t = ty(in.args[0]);
                    if (!t.is_unsigned() || ty(in.args[1]) != Ty::of(Base::U32))
                        return bad("IR07", f, "shift needs an unsigned value and a u32 count", &in);
                    r = want_dst(t);
                    break;
                }
                case Op::Eq: case Op::Ne:
                    if (!nargs(2)) return bad("IR15", f, "comparison takes two operands", &in);
                    if (ty(in.args[0]) != ty(in.args[1])) return bad("IR07", f, "eq/ne operands differ in type", &in);
                    if (ty(in.args[0]).base == Base::Struct || ty(in.args[0]).slice || ty(in.args[0]).own)
                        return bad("IR07", f, "eq/ne needs scalar operands", &in);
                    r = want_dst(Ty::Bool);
                    break;
                case Op::Neg: case Op::Not: case Op::BitNot: {
                    if (!nargs(1)) return bad("IR15", f, "unary operation takes one operand", &in);
                    const Ty t = ty(in.args[0]);
                    const bool ok = in.op == Op::Neg ? t == Ty::I64 : in.op == Op::Not ? t == Ty::Bool : t.is_unsigned();
                    if (!ok) return bad("IR07", f, std::string(op_name(in.op)) + " operand has the wrong type", &in);
                    r = want_dst(t);
                    break;
                }
                case Op::Cast: {
                    if (!nargs(1)) return bad("IR15", f, "cast takes one operand", &in);
                    const Ty t = ty(in.args[0]);
                    if (!(t.is_integer() || t == Ty::Err) || !in.ty.is_integer())
                        return bad("IR07", f, "cast needs an integer or err operand and an integer type", &in);
                    r = want_dst(in.ty);
                    break;
                }
                case Op::IsErr:
                    if (!nargs(1)) return bad("IR15", f, "iserr takes one operand", &in);
                    if (ty(in.args[0]) != Ty::Err) return bad("IR17", f, "iserr operand must be err", &in);
                    r = want_dst(Ty::Bool);
                    break;
                case Op::ArrayData: {
                    if (!nargs(0) || !s || in.dst >= 0 || in.dst2 >= 0 || in.array_data.empty())
                        return bad("IR15", f, "array.data needs an array slot, no operands and nonempty data", &in);
                    if (!s->array || in.uimm > s->len || in.array_data.size() > s->len - in.uimm)
                        return bad("IR16", f, "array.data range must fit within array", &in);
                    if (!s->ty.is_integer() && s->ty != Ty::Bool) return bad("IR07", f, "array.data must hold scalars", &in);
                    const std::uint64_t max = s->ty == Ty::Bool ? 1ull
                        : (s->ty == Ty::I64 || bits(s->ty.base) == 64) ? ~std::uint64_t{0}
                        : (std::uint64_t{1} << bits(s->ty.base)) - 1ull;
                    for (auto value : in.array_data)
                        if (value > max)
                            return bad("IR07", f, "array.data constant out of range", &in);
                    break;
                }
                case Op::ArrayFill:
                case Op::ArraySet:
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    if (!s->array) return bad("IR16", f, "array initialisation of a non-array slot", &in);
                    if (!nargs(1)) return bad("IR15", f, "array initialisation takes one operand", &in);
                    if (ty(in.args[0]) != elem(*s)) return bad("IR07", f, "array element type differs", &in);
                    if (in.op == Op::ArrayFill) {
                        if (in.imm < 0 || (in.imm == 0 && in.uimm != 0) ||
                            (in.imm > 0 && (in.uimm > s->len || static_cast<std::uint64_t>(in.imm) > s->len - in.uimm)))
                            return bad("IR16", f, "array.fill range out of bounds", &in);
                    }
                    if (in.op == Op::ArraySet && in.uimm >= s->len) return bad("IR16", f, "array.set index out of range", &in);
                    break;
                case Op::Len:
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    if (!is_seq(*s)) return bad("IR16", f, "len of a scalar slot", &in);
                    if (!nargs(0)) return bad("IR15", f, "len takes no operands", &in);
                    r = want_dst(Ty::I64);
                    break;
                case Op::IndexLoad:
                case Op::IndexStore:
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    if (!is_seq(*s)) return bad("IR16", f, "indexing a scalar slot", &in);
                    if (!nargs(in.op == Op::IndexLoad ? 1 : 2)) return bad("IR15", f, "wrong operand count for indexing", &in);
                    if (ty(in.args[0]) != Ty::I64) return bad("IR07", f, "index must be i64", &in);
                    if (in.op == Op::IndexLoad) {
                        r = want_dst(elem(*s));
                    } else {
                        if (ty(in.args[1]) != elem(*s)) return bad("IR07", f, "stored element type differs", &in);
                        if (!writable(*s)) return bad("IR16", f, "index.store into a read-only array or slice", &in);
                    }
                    break;
                case Op::Slice: {
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    if (!is_seq(*s)) return bad("IR16", f, "slice of a scalar slot", &in);
                    if (!nargs(0) && !nargs(2)) return bad("IR15", f, "slice takes no bounds or two", &in);
                    for (const int a : in.args)
                        if (ty(a) != Ty::I64) return bad("IR07", f, "slice bounds must be i64", &in);
                    if (!temp_ok(in.dst) || !ty(in.dst).slice || ty(in.dst).base != s->ty.base)
                        return bad("IR14", f, "slice result must be a slice of the source's element type", &in);
                    if (ty(in.dst).mut && !writable(*s)) return bad("IR16", f, "mutable slice of a read-only source", &in);
                    break;
                }
                case Op::Call: {
                    const auto c = fns.find(in.callee);
                    if (c == fns.end()) return bad("IR10", f, "call to unknown function '" + in.callee + "'", &in);
                    const Function &callee = *c->second;
                    if (callee.extern_kind == ExternKind::Import)
                        return bad("IR23", f, "foreign import '" + in.callee + "' must be called with call.foreign, not call", &in);
                    if (in.args.size() != callee.nparams) return bad("IR11", f, "call arity mismatch", &in);
                    for (std::size_t i = 0; i < in.args.size(); i++)
                        if (ty(in.args[i]) != callee.slots[i].ty || callee.slots[i].array)
                            return bad("IR12", f, "call argument type mismatch", &in);
                    if (callee.fallible != (in.dst2 >= 0)) return bad("IR17", f, "fallible call result temporaries", &in);
                    if (in.dst2 >= 0 && (!temp_ok(in.dst2) || ty(in.dst2) != Ty::Err))
                        return bad("IR17", f, "fallible call error temporary must be err", &in);
                    r = want_dst(callee.ret);
                    break;
                }
                case Op::CallForeign: {
                    if (!m.allow_foreign) return bad("IR23", f, "call.foreign in module without allow_foreign", &in);
                    const auto c = fns.find(in.callee);
                    if (c == fns.end()) return bad("IR10", f, "call.foreign to unknown function '" + in.callee + "'", &in);
                    const Function &callee = *c->second;
                    if (callee.extern_kind != ExternKind::Import)
                        return bad("IR23", f, "call.foreign target '" + in.callee + "' is not an extern \"C\" import", &in);
                    if (in.dst2 >= 0) return bad("IR23", f, "call.foreign cannot have an error temporary", &in);
                    if (in.args.size() != callee.nparams) return bad("IR11", f, "call.foreign arity mismatch", &in);
                    for (std::size_t i = 0; i < in.args.size(); i++) {
                        if (ty(in.args[i]) != callee.slots[i].ty || callee.slots[i].array)
                            return bad("IR12", f, "call.foreign argument type mismatch", &in);
                        if (!is_c_ir_param(ty(in.args[i])))
                            return bad("IR23", f, "call.foreign operand is not C-eligible", &in);
                    }
                    if (!is_c_ir_value(callee.ret))
                        return bad("IR23", f, "call.foreign return type is not C-eligible", &in);
                    r = want_dst(callee.ret);
                    break;
                }
                case Op::Jmp:
                    if (!nargs(0)) return bad("IR15", f, "jmp takes no operands", &in);
                    if (in.target < 0 || static_cast<std::size_t>(in.target) >= f.blocks.size()) return bad("IR04", f, "jump target missing", &in);
                    break;
                case Op::Br:
                    if (!nargs(1)) return bad("IR15", f, "br takes one operand", &in);
                    if (ty(in.args[0]) != Ty::Bool) return bad("IR07", f, "br condition must be bool", &in);
                    for (const int t : {in.target, in.target2})
                        if (t < 0 || static_cast<std::size_t>(t) >= f.blocks.size()) return bad("IR04", f, "branch target missing", &in);
                    break;
                case Op::Match: {
                    if (!nargs(1) || in.dst >= 0 || in.dst2 >= 0 || in.match_ranges.empty())
                        return bad("IR15", f, "match needs one operand and a nonempty range table", &in);
                    const Ty t = ty(in.args[0]);
                    if (!t.is_integer() && t != Ty::Err) return bad("IR07", f, "match needs a scalar", &in);
                    const auto nblocks = static_cast<std::int64_t>(f.blocks.size());
                    if (in.target2 < 0 || in.target2 >= nblocks || in.imm <= 0 || in.imm > nblocks - in.target2)
                        return bad("IR04", f, "match arm blocks missing", &in);
                    auto arm = [&](int target) { return target >= in.target2 && target < in.target2 + in.imm; };
                    if (!arm(in.target)) return bad("IR04", f, "match default target missing", &in);
                    const int width = t == Ty::Err ? 8 : bits(t.base);
                    const MatchRange *prev = nullptr;
                    for (const auto &range : in.match_ranges) {
                        if (!arm(range.target)) return bad("IR04", f, "match target missing", &in);
                        if (range.low > range.high || (prev && prev->high >= range.low) ||
                            (t == Ty::Err && range.low == 0) ||
                            (width < 64 && range.high >= (std::uint64_t{1} << width)))
                            return bad("IR07", f, "invalid or overlapping match range", &in);
                        prev = &range;
                    }
                    break;
                }
                case Op::Ret:
                    if (!nargs(1)) return bad("IR15", f, "ret takes one operand", &in);
                    if (ty(in.args[0]) != f.ret) return bad("IR09", f, "ret type differs from the function's", &in);
                    break;
                case Op::Fail:
                    if (!f.fallible) return bad("IR17", f, "fail in a function that cannot fail", &in);
                    if (!nargs(1) || ty(in.args[0]) != Ty::Err) return bad("IR17", f, "fail takes one err operand", &in);
                    break;
                case Op::Alloc:  // ADR-0019 D2
                    if (!nargs(2)) return bad("IR15", f, "alloc takes a value and a length", &in);
                    if (!in.ty.own || in.ty.base == Base::Err) return bad("IR07", f, "alloc needs an owned type", &in);
                    if (ty(in.args[0]) != in.ty.elem() || ty(in.args[1]) != Ty::I64)
                        return bad("IR07", f, "alloc operands must be the element type and i64", &in);
                    if (!temp_ok(in.dst2) || ty(in.dst2) != Ty::Err) return bad("IR17", f, "alloc error temporary must be err", &in);
                    r = want_dst(in.ty);
                    break;
                case Op::StructNew: {  // ADR-0024 D2
                    if (in.ty.base != Base::Struct || in.ty.slice || in.ty.own || !sid_ok(in.ty))
                        return bad("IR21", f, "struct.new of a non-struct type", &in);
                    const auto &fs = m.structs[static_cast<std::size_t>(in.ty.sid)].fields;
                    if (in.args.size() != fs.size()) return bad("IR21", f, "struct.new field count differs", &in);
                    for (std::size_t fk = 0; fk < fs.size(); fk++)
                        if (ty(in.args[fk]) != fs[fk].second) return bad("IR21", f, "struct.new field type differs", &in);
                    r = want_dst(in.ty);
                    break;
                }
                case Op::Field: {
                    if (!nargs(1)) return bad("IR15", f, "field takes one operand", &in);
                    const auto t = at_path(ty(in.args[0]), {static_cast<int>(in.uimm)});
                    if (!t || (!m.general && in.uimm > 1023)) return bad("IR21", f, "field of a non-struct or a missing field", &in);
                    r = want_dst(*t);
                    break;
                }
                case Op::StoreField: case Op::IndexStoreField: {
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    const bool indexed = in.op == Op::IndexStoreField;
                    if (!nargs(indexed ? 2 : 1)) return bad("IR15", f, "wrong operand count for a field store", &in);
                    if (indexed) {
                        if (!is_seq(*s)) return bad("IR16", f, "indexing a scalar slot", &in);
                        if (ty(in.args[0]) != Ty::I64) return bad("IR07", f, "index must be i64", &in);
                        if (!writable(*s)) return bad("IR16", f, "field store into a read-only array or slice", &in);
                    } else if (is_seq(*s)) {
                        return bad("IR16", f, "store.field into a sequence slot", &in);
                    }
                    const auto t = at_path(indexed ? elem(*s) : s->ty, in.path);
                    if (!t) return bad("IR21", f, "field path does not fit the slot's struct type", &in);
                    if (ty(in.args.back()) != *t) return bad("IR21", f, "stored field type differs", &in);
                    if (in.dst >= 0) return bad("IR14", f, "field store has no result", &in);
                    break;
                }
                case Op::ConstStr:
                    if (!nargs(0)) return bad("IR15", f, "const.str takes no operands", &in);
                    if (!m.general && in.str.size() > 65536) return bad("IR21", f, "string constant longer than 65536 bytes", &in);
                    r = want_dst(Ty{Base::U8, true, false, false});
                    break;
                case Op::Io: {  // B8-CORE §4.7
                    if (m.library_mode) return bad("IR23", f, "io in an embedded library module", &in);
                    if (const HostPrimitive *hp = host_primitive(in.callee)) {  // §4.9: scalars and slices, i64 result
                        if (!nargs(hp->f.params.size()))
                            return bad("IR21", f, "io " + in.callee + " takes " + std::to_string(hp->f.params.size()) + " operand(s)", &in);
                        for (std::size_t j = 0; j < hp->f.params.size(); j++) {
                            const Type &pt = hp->f.params[j].type;
                            const Base eb = pt.kind == Type::Kind::Slice && pt.element() == Type::of(Scalar::U32) ? Base::U32 : Base::U8;
                            const Ty want = pt.kind == Type::Kind::Slice ? Ty{eb, true, pt.is_mut, false} : Ty::I64;
                            if (ty(in.args[j]) != want) return bad("IR21", f, "io " + in.callee + " operand type differs", &in);
                        }
                        if (!m.io) return bad("IR21", f, "io in a module not marked as an I/O program", &in);
                        r = want_dst(Ty::I64);
                        break;
                    }
                    const bool rd = in.callee == "read_stdin";
                    if (!rd && in.callee != "write_stdout" && in.callee != "write_stderr")
                        return bad("IR21", f, "io of an unknown stream function '" + in.callee + "'", &in);
                    if (!nargs(1) || ty(in.args[0]) != Ty{Base::U8, true, rd, false})
                        return bad("IR21", f, "io takes one " + std::string(rd ? "[]mut u8" : "[]u8") + " operand", &in);
                    if (!m.io) return bad("IR21", f, "io in a module not marked as an I/O program", &in);
                    r = want_dst(Ty::I64);
                    break;
                }
                case Op::Take:
                case Op::Drop:
                    if (!s) return bad("IR15", f, "bad slot", &in);
                    if (!s->ty.own) return bad("IR16", f, std::string(op_name(in.op)) + " of a slot that is not an owner", &in);
                    if (!nargs(0)) return bad("IR15", f, std::string(op_name(in.op)) + " takes no operands", &in);
                    if (in.op == Op::Take) r = want_dst(s->ty);
                    else if (in.dst >= 0) return bad("IR14", f, "drop has no result", &in);
                    break;
                }
                if (r) return r;
                for (const int d : {in.dst, in.dst2}) {
                    if (d < 0) continue;
                    if (!temp_ok(d) || defined_anywhere.count(d))
                        return bad("IR06", f, "t" + std::to_string(d) + " defined more than once", &in);
                    defined_anywhere.insert(d);
                    defined_here.insert(d);
                    if (ty(d).own) own_uses[d];
                }
            }
            for (const auto &[t, uses] : own_uses)
                if (uses != 1) return bad("IR19", f, "owned temporary t" + std::to_string(t) + " is never consumed", &b.insts.back());
        }
        if (auto r = owner_flow(f)) return r;
    }
    return std::nullopt;
}

}  // namespace bag::ir
