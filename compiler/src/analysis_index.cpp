// Compiler-derived semantic analysis: symbol indexing, reference resolution,
// and definition/hover queries (split from analysis.cpp in Campaign A3.2).
#include "analysis.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace bag {
namespace {

std::string format_fn_signature(const Function &f, bool is_builtin = false) {
    std::string out = is_builtin ? "builtin fn "
                      : f.extern_kind != ExternKind::None ? "extern \"C\" fn "
                                                          : "fn ";
    out += f.name;
    out += "(";
    for (std::size_t i = 0; i < f.params.size(); i++) {
        if (i > 0) out += ", ";
        out += f.params[i].name;
        out += ": ";
        out += type_name(f.params[i].type);
    }
    out += ") -> ";
    out += type_name(f.return_type);
    if (f.error) {
        out += " ! ";
        out += *f.error;
    }
    if (!f.extern_name.empty()) {
        out += " as ";
        out += f.extern_name;
    }
    return out;
}

std::string format_struct_signature(const StructDecl &d) {
    std::string out = d.is_extern_c ? "extern \"C\" struct " : "struct ";
    out += d.name;
    out += " { ";
    for (std::size_t i = 0; i < d.fields.size(); i++) {
        if (i > 0) out += ", ";
        out += d.fields[i].name;
        out += ": ";
        out += type_name(d.fields[i].type);
    }
    out += " }";
    return out;
}

std::string format_enum_signature(const EnumDecl &d) {
    std::string out = "enum ";
    out += d.name;
    out += " { ";
    for (std::size_t i = 0; i < d.variants.size(); i++) {
        if (i > 0) out += ", ";
        out += d.variants[i].first;
    }
    out += " }";
    return out;
}

std::string format_error_signature(const ErrorDecl &d, bool is_builtin = false) {
    std::string out = is_builtin ? "builtin error " : "error ";
    out += d.name;
    out += " { ";
    for (std::size_t i = 0; i < d.variants.size(); i++) {
        if (i > 0) out += ", ";
        out += d.variants[i].name;
        out += " = ";
        out += d.variants[i].value;
    }
    out += " }";
    return out;
}

std::optional<std::uint64_t> scalar_size(Scalar s) {
    switch (s) {
    case Scalar::Bool: case Scalar::U8: return 1;
    case Scalar::U16: return 2;
    case Scalar::U32: return 4;
    case Scalar::I64: case Scalar::U64: case Scalar::Size: return 8;  // current D3 representation is a u64 cell
    }
    return std::nullopt;
}

class IndexBuilder {
public:
    IndexBuilder(AnalysisResult &res, const Program &prog, const std::map<std::string_view, std::uint64_t> &struct_sizes)
        : res_(res), prog_(prog), struct_sizes_(struct_sizes) {}

    void build(const AnalysisData &analysis) {
        register_builtins();
        register_top_level();
        add_parameters();
        for (const AnalysisLocal &l : analysis.locals) add_local(l);
        add_references(analysis);
    }

private:
    AnalysisResult &res_;
    const Program &prog_;
    const std::map<std::string_view, std::uint64_t> &struct_sizes_;

    std::map<std::string_view, std::size_t> top_items_;  // name -> declaration id
    std::map<const Function *, SymbolInfo *> fn_symbols_;
    // (parent_name, member_name) -> declaration id for struct fields and enum/error variants
    std::map<std::pair<std::string_view, std::string_view>, std::size_t> member_ids_;

    std::size_t add_declaration(SymbolInfo sym) {
        sym.id = res_.declarations.size();
        res_.declarations.push_back(sym);
        return sym.id;
    }

    void add_reference(std::string_view name, std::string kind, const Type &resolved_ty, const Span &composed_sp,
                       std::size_t target_id, bool is_resolved = true) {
        ReferenceInfo ref;
        ref.name = std::string(name);
        ref.kind = std::move(kind);
        ref.resolved_type = type_name(resolved_ty);
        ref.composed_span = composed_sp;
        ref.range = res_.context.composed_span_to_original(composed_sp);
        ref.target_symbol_id = target_id;
        ref.resolved = is_resolved;
        res_.references.push_back(std::move(ref));
    }

    void register_builtins() {
        // Built-in error Alloc { EXHAUSTED = 1 } (B3-02 §4.3)
        {
            const ErrorDecl &alloc_err = builtin_alloc_error();
            SymbolInfo err_sym;
            err_sym.name = std::string(alloc_err.name);
            err_sym.kind = "error";
            err_sym.lsp_kind = 10;
            err_sym.type = std::string(alloc_err.name);
            err_sym.signature = format_error_signature(alloc_err, true);
            err_sym.is_builtin = true;
            err_sym.size_bytes = 1;
            const std::size_t err_id = add_declaration(err_sym);
            top_items_.emplace(alloc_err.name, err_id);

            for (const Variant &v : alloc_err.variants) {
                SymbolInfo vsym;
                vsym.name = std::string(v.name);
                vsym.kind = "error_variant";
                vsym.lsp_kind = 22;
                vsym.type = std::string(alloc_err.name);
                vsym.container_name = std::string(alloc_err.name);
                vsym.signature = "Alloc." + std::string(v.name) + " = " + std::string(v.value);
                vsym.is_builtin = true;
                vsym.variant_value = literal_value(v.value);
                const std::size_t vid = add_declaration(vsym);
                member_ids_.emplace(std::make_pair(alloc_err.name, v.name), vid);
            }
        }
        // Built-in standard stream functions (B8-CORE §4.7)
        for (const Function &f : builtin_io_functions()) {
            SymbolInfo fsym;
            fsym.name = std::string(f.name);
            fsym.kind = "function";
            fsym.lsp_kind = 12;
            fsym.type = type_name(f.return_type);
            fsym.signature = format_fn_signature(f, true);
            fsym.is_builtin = true;
            const std::size_t fid = add_declaration(fsym);
            top_items_.emplace(f.name, fid);
        }
        // Built-in host primitives for allowed services (B8-CORE §4.9)
        for (const HostPrimitive &p : host_primitives()) {
            if (prog_.allowed & p.service) {
                SymbolInfo psym;
                psym.name = std::string(p.f.name);
                psym.kind = "function";
                psym.lsp_kind = 12;
                psym.type = type_name(p.f.return_type);
                psym.signature = format_fn_signature(p.f, true);
                psym.is_builtin = true;
                const std::size_t pid = add_declaration(psym);
                top_items_.emplace(p.f.name, pid);
            }
        }
    }

    void register_top_level() {
        for (const auto &[kind, idx] : prog_.order) {
            switch (kind) {
            case ItemKind::Error: {
                const ErrorDecl &d = prog_.errors[idx];
                const Span full_sp = d.span;
                SymbolInfo sym;
                sym.name = std::string(d.name);
                sym.kind = "error";
                sym.lsp_kind = 10;
                sym.type = std::string(d.name);
                sym.signature = format_error_signature(d);
                sym.size_bytes = 1;
                sym.composed_range = full_sp;
                sym.composed_selection_range = d.name_span;
                sym.range = res_.context.composed_span_to_original(full_sp);
                sym.selection_range = res_.context.composed_span_to_original(d.name_span);

                for (const Variant &v : d.variants) {
                    const Span vfull{v.span.begin, v.value_span.end, v.span.start};
                    SymbolInfo vsym;
                    vsym.name = std::string(v.name);
                    vsym.kind = "error_variant";
                    vsym.lsp_kind = 22;
                    vsym.type = std::string(d.name);
                    vsym.container_name = std::string(d.name);
                    vsym.signature = std::string(d.name) + "." + std::string(v.name) + " = " + std::string(v.value);
                    vsym.variant_value = literal_value(v.value);
                    vsym.composed_range = vfull;
                    vsym.composed_selection_range = v.span;
                    vsym.range = res_.context.composed_span_to_original(vfull);
                    vsym.selection_range = res_.context.composed_span_to_original(v.span);
                    const std::size_t vid = add_declaration(vsym);
                    member_ids_.emplace(std::make_pair(d.name, v.name), vid);
                    sym.children.push_back(std::move(vsym));
                }
                const std::size_t id = add_declaration(sym);
                top_items_.emplace(d.name, id);
                res_.symbols.push_back(std::move(sym));
                break;
            }
            case ItemKind::Enum: {
                const EnumDecl &d = prog_.enums[idx];
                const Span full_sp = d.span;
                SymbolInfo sym;
                sym.name = std::string(d.name);
                sym.kind = "enum";
                sym.lsp_kind = 10;
                sym.type = std::string(d.name);
                sym.signature = format_enum_signature(d);
                sym.size_bytes = 2;
                sym.composed_range = full_sp;
                sym.composed_selection_range = d.name_span;
                sym.range = res_.context.composed_span_to_original(full_sp);
                sym.selection_range = res_.context.composed_span_to_original(d.name_span);

                for (std::size_t k = 0; k < d.variants.size(); k++) {
                    const auto &[vname, vspan] = d.variants[k];
                    SymbolInfo vsym;
                    vsym.name = std::string(vname);
                    vsym.kind = "enum_variant";
                    vsym.lsp_kind = 22;
                    vsym.type = std::string(d.name);
                    vsym.container_name = std::string(d.name);
                    vsym.signature = std::string(d.name) + "." + std::string(vname) + " = " + std::to_string(k);
                    vsym.variant_value = k;
                    vsym.composed_range = vspan;
                    vsym.composed_selection_range = vspan;
                    vsym.range = res_.context.composed_span_to_original(vspan);
                    vsym.selection_range = vsym.range;
                    const std::size_t vid = add_declaration(vsym);
                    member_ids_.emplace(std::make_pair(d.name, vname), vid);
                    sym.children.push_back(std::move(vsym));
                }
                const std::size_t id = add_declaration(sym);
                top_items_.emplace(d.name, id);
                res_.symbols.push_back(std::move(sym));
                break;
            }
            case ItemKind::Struct: {
                const StructDecl &d = prog_.structs[idx];
                const Span full_sp = d.span;
                SymbolInfo sym;
                sym.name = std::string(d.name);
                sym.kind = "struct";
                sym.lsp_kind = 23;
                sym.type = std::string(d.name);
                sym.signature = format_struct_signature(d);
                if (const auto sit = struct_sizes_.find(d.name); sit != struct_sizes_.end()) {
                    sym.size_bytes = sit->second;
                }
                sym.composed_range = full_sp;
                sym.composed_selection_range = d.name_span;
                sym.range = res_.context.composed_span_to_original(full_sp);
                sym.selection_range = res_.context.composed_span_to_original(d.name_span);

                for (const Field &f : d.fields) {
                    SymbolInfo fsym;
                    fsym.name = std::string(f.name);
                    fsym.kind = "field";
                    fsym.lsp_kind = 8;
                    fsym.type = type_name(f.type);
                    fsym.container_name = std::string(d.name);
                    fsym.signature = std::string(d.name) + "." + std::string(f.name) + ": " + type_name(f.type);
                    if (f.type.kind == Type::Kind::Scalar) fsym.size_bytes = scalar_size(f.type.scalar);
                    else if (f.type.kind == Type::Kind::Struct) {
                        if (const auto sit = struct_sizes_.find(f.type.error); sit != struct_sizes_.end())
                            fsym.size_bytes = sit->second;
                    }
                    fsym.composed_range = f.span;
                    fsym.composed_selection_range = f.span;
                    fsym.range = res_.context.composed_span_to_original(f.span);
                    fsym.selection_range = fsym.range;
                    const std::size_t fid = add_declaration(fsym);
                    member_ids_.emplace(std::make_pair(d.name, f.name), fid);
                    sym.children.push_back(std::move(fsym));
                }
                const std::size_t id = add_declaration(sym);
                top_items_.emplace(d.name, id);
                res_.symbols.push_back(std::move(sym));
                break;
            }
            case ItemKind::Function: {
                const Function &f = prog_.functions[idx];
                const Span full_sp = f.span;
                SymbolInfo sym;
                sym.name = std::string(f.name);
                sym.kind = "function";
                sym.lsp_kind = 12;
                sym.type = type_name(f.return_type);
                if (f.error) sym.error_type = std::string(*f.error);
                sym.signature = format_fn_signature(f);
                sym.is_owner = f.return_type.kind == Type::Kind::Own;
                sym.composed_range = full_sp;
                sym.composed_selection_range = f.name_span;
                sym.range = res_.context.composed_span_to_original(full_sp);
                sym.selection_range = res_.context.composed_span_to_original(f.name_span);

                const std::size_t id = add_declaration(sym);
                top_items_.emplace(f.name, id);
                    res_.symbols.push_back(std::move(sym));
                break;
            }
            }
        }
    }

    // Parameters come from the AST, so even a syntax-only analysis lists them.
    void add_parameters() {
        std::size_t sym_cursor = 0;
        for (const auto &[kind, idx] : prog_.order) {
            SymbolInfo &top_sym = res_.symbols[sym_cursor++];
            if (kind != ItemKind::Function) continue;
            const Function &f = prog_.functions[idx];
            fn_symbols_.emplace(&f, &top_sym);
            for (const Param &p : f.params) {
                SymbolInfo psym;
                psym.name = std::string(p.name);
                psym.kind = "parameter";
                psym.lsp_kind = 7;
                psym.type = type_name(p.type);
                psym.container_name = std::string(f.name);
                psym.signature = std::string(p.name) + ": " + type_name(p.type);
                psym.is_mut = (p.type.kind == Type::Kind::Slice && p.type.is_mut);
                psym.is_owner = (p.type.kind == Type::Kind::Own);
                psym.composed_range = p.span;
                psym.composed_selection_range = p.span;
                psym.range = res_.context.composed_span_to_original(p.span);
                psym.selection_range = psym.range;
                add_declaration(psym);
                top_sym.children.push_back(std::move(psym));
            }
        }
    }

    void add_local(const AnalysisLocal &l) {
        const auto owner = fn_symbols_.find(l.owner);
        if (owner == fn_symbols_.end()) return;
        const std::string_view kind = l.kind;
        const std::string prefix = kind == "loop_variable"   ? "for "
                                   : kind == "error_binding" ? "else "
                                   : l.is_mut                ? "let mut "
                                                             : "let ";
        SymbolInfo lsym;
        lsym.name = std::string(l.name);
        lsym.kind = l.kind;
        lsym.lsp_kind = 13;
        lsym.type = type_name(l.type);
        lsym.container_name = owner->second->name;
        lsym.signature = prefix + std::string(l.name) + ": " + type_name(l.type);
        lsym.is_mut = l.is_mut;
        lsym.is_owner = (l.type.kind == Type::Kind::Own);
        if (l.type.kind == Type::Kind::Struct) {
            if (const auto sit = struct_sizes_.find(l.type.error); sit != struct_sizes_.end()) lsym.size_bytes = sit->second;
        }
        lsym.composed_range = l.full_span;
        lsym.composed_selection_range = l.name_span;
        lsym.range = res_.context.composed_span_to_original(l.full_span);
        lsym.selection_range = res_.context.composed_span_to_original(l.name_span);
        add_declaration(lsym);
        owner->second->children.push_back(std::move(lsym));
    }

    // The target of a binding is the declaration the checker named. Only a built-in,
    // which has no span, is found by the name the checker resolved it to.
    std::optional<std::size_t> target_of(const AnalysisBinding &b,
                                         const std::map<std::size_t, std::size_t> &by_begin) const {
        if (b.declaration.end > b.declaration.begin) {
            const auto it = by_begin.find(b.declaration.begin);
            if (it != by_begin.end()) return it->second;
            return std::nullopt;
        }
        if (!b.container.empty()) {
            const auto it = member_ids_.find(std::make_pair(b.container, b.name));
            if (it != member_ids_.end()) return it->second;
            return std::nullopt;
        }
        const auto it = top_items_.find(b.name);
        if (it != top_items_.end()) return it->second;
        return std::nullopt;
    }

    void add_references(const AnalysisData &analysis) {
        std::map<std::size_t, std::size_t> by_begin;  // the first declaration wins a duplicate
        for (const SymbolInfo &d : res_.declarations) {
            if (!d.is_builtin) by_begin.emplace(d.composed_selection_range.begin, d.id);
        }
        // The checker may visit a name more than once (a recheck after an error, `let ... else`).
        std::vector<const AnalysisBinding *> order;
        order.reserve(analysis.bindings.size());
        for (const AnalysisBinding &b : analysis.bindings) order.push_back(&b);
        std::stable_sort(order.begin(), order.end(), [](const AnalysisBinding *x, const AnalysisBinding *y) {
            return x->reference.begin != y->reference.begin ? x->reference.begin < y->reference.begin
                                                            : x->reference.end < y->reference.end;
        });
        const AnalysisBinding *previous = nullptr;
        for (const AnalysisBinding *b : order) {
            if (previous && previous->reference.begin == b->reference.begin && previous->reference.end == b->reference.end) continue;
            previous = b;
            const std::optional<std::size_t> target = b->resolved ? target_of(*b, by_begin) : std::nullopt;
            add_reference(b->name, b->kind, b->type, b->reference, target.value_or(0), target.has_value());
        }
    }
};


}  // namespace

AnalysisResult analyze(const ContextOptions &opts) {
    return analyze_context(build_composed_context(opts));
}

namespace {

// MODULES §5.1: results use the written name, not its flat-name encoding.
void show_module_names(SymbolInfo &s) {
    s.name = demangle_message(s.name);
    s.type = demangle_message(s.type);
    s.error_type = demangle_message(s.error_type);
    s.signature = demangle_message(s.signature);
    s.container_name = demangle_message(s.container_name);
    for (SymbolInfo &c : s.children) show_module_names(c);
}

void show_module_names(AnalysisResult &res) {
    for (AnalysisDiagnostic &d : res.diagnostics) {
        if (d.phase != "modules") d.message = demangle_message(d.message);
    }
    for (SymbolInfo &s : res.symbols) show_module_names(s);
    for (SymbolInfo &s : res.declarations) show_module_names(s);
    for (ReferenceInfo &r : res.references) {
        r.name = demangle_message(r.name);
        r.resolved_type = demangle_message(r.resolved_type);
    }
}

AnalysisResult analyze_unmapped(ComposedContext ctx);

const char *phase_of_code(const std::string &code) {
    if (code.empty()) return "check";
    if (code[0] == 'L') return "lex";
    if (code[0] == 'P') return "parse";
    if (code[0] == 'M') return "module";
    return "check";
}

}  // namespace

AnalysisResult analyze_context(ComposedContext ctx) {
    AnalysisResult res = analyze_unmapped(std::move(ctx));
    if (res.context.elaboration.module_mode) show_module_names(res);
    return res;
}

namespace {

AnalysisResult analyze_unmapped(ComposedContext ctx) {
    AnalysisResult res;
    res.context = std::move(ctx);
    res.phase_reached = "context";
    if (!res.context.ok) {
        return res;
    }
    res.ok = true;

    if (res.context.module_error) {
        const Diagnostic &err = *res.context.module_error;
        AnalysisDiagnostic d;
        d.code = err.code;
        d.phase = phase_of_code(err.code);
        d.message = demangle_message(err.message);
        d.composed_span = err.span;
        for (const SourceSegment &seg : res.context.segments) {
            if (same_source_file(seg.resolved_path, res.context.module_error_path, res.context.root_dir)) {
                d.range = res.context.original_span_to_range(seg, err.span);
                break;
            }
        }
        res.phase_reached = d.phase;
        res.diagnostics.push_back(std::move(d));
        res.clean = false;
        return res;
    }

    const bool general = res.context.profile == "general";
    // Bounded projects check the per-file L009 source size limit before lexing.
    for (const SourceSegment &seg : res.context.segments) {
        if (!general && seg.exceeds_max_source_bytes) {
            const Span sp{seg.composed_byte_start, seg.composed_byte_start, Pos{seg.composed_line_start, 1}};
            AnalysisDiagnostic d;
            d.code = "L009";
            d.phase = "lex";
            d.message = "source exceeds the 1 MiB implementation limit";
            d.composed_span = sp;
            d.range = res.context.composed_span_to_original(sp);
            res.diagnostics.push_back(std::move(d));
            res.phase_reached = "lex";
            res.clean = false;
            return res;
        }
    }

    res.phase_reached = "lex";
    const LexResult lexed = lex_for_analysis(res.context.composed_source, general);
    if (lexed.error) {
        AnalysisDiagnostic d;
        d.code = lexed.error->code;
        d.phase = "lex";
        d.message = lexed.error->message;
        d.composed_span = lexed.error->span;
        d.range = res.context.composed_span_to_original(lexed.error->span);
        res.diagnostics.push_back(std::move(d));
    }

    if (lexed.tokens.empty()) {
        res.clean = res.diagnostics.empty();
        return res;
    }

    res.phase_reached = "parse";
    ParseAnalysisResult parsed = parse_for_analysis(lexed.tokens, general);
    parsed.program.allowed = res.context.allowed_mask;
    parsed.program.ffi_allow = res.context.ffi_allow;
    parsed.program.library_mode = res.context.library_mode;
    if (!lexed.error) {
        for (const Diagnostic &perr : parsed.errors) {
            AnalysisDiagnostic d;
            d.code = perr.code;
            d.phase = "parse";
            d.message = perr.message;
            d.composed_span = perr.span;
            d.range = res.context.composed_span_to_original(perr.span);
            res.diagnostics.push_back(std::move(d));
        }
    }

    res.syntax_complete = !lexed.error && !parsed.error;
    if (res.context.syntax_only) {
        IndexBuilder(res, parsed.program, {}).build({});
        res.clean = res.diagnostics.empty();
        return res;
    }

    res.phase_reached = "check";
    TypeTable types;
    CheckAnalysisOptions check_opts;
    // A lone file with no `main` is a component, not a broken program: it gets every
    // other check, and no T009. An item named `main` is still checked as the entry point.
    bool has_main = false;
    for (const Function &f : parsed.program.functions) has_main = has_main || f.name == "main";
    // Suppress missing-main (T009) if entrypoint_required is false OR if earlier lex/parse errors
    // prevented parsing the rest of the file where main() might live.
    check_opts.require_main = res.context.entrypoint_required && !lexed.error && !parsed.error &&
                              (has_main || !res.context.entrypoint_optional);
    check_opts.continue_across_functions = true;

    const CheckAnalysisResult checked = check_for_analysis(parsed.program, &types, check_opts);
    if (!lexed.error && !parsed.error) {
        for (const Diagnostic &cerr : checked.check_diagnostics) {
            AnalysisDiagnostic d;
            d.code = cerr.code;
            d.phase = "check";
            d.message = cerr.message;
            d.composed_span = cerr.span;
            d.range = res.context.composed_span_to_original(cerr.span);
            res.diagnostics.push_back(std::move(d));
        }
        res.phase_reached = "ownership";
        for (const Diagnostic &oerr : checked.ownership_diagnostics) {
            AnalysisDiagnostic d;
            d.code = oerr.code;
            d.phase = "ownership";
            d.message = oerr.message;
            d.composed_span = oerr.span;
            d.range = res.context.composed_span_to_original(oerr.span);
            res.diagnostics.push_back(std::move(d));
        }
    }

    IndexBuilder(res, parsed.program, checked.struct_sizes).build(checked.analysis);
    res.clean = res.diagnostics.empty();
    res.semantic_complete = res.clean;
    return res;
}

}  // namespace

DefinitionQueryResult query_definition(const AnalysisResult &res, std::string_view file,
                                       std::size_t line_1based, std::size_t col_1based) {
    DefinitionQueryResult out;
    if (!res.ok) {
        out.ok = false;
        out.error_message = res.context.error_message;
        return out;
    }
    const std::string_view target_file = file.empty() ? std::string_view(res.context.focus_file) : file;
    const auto loc_opt = res.context.original_to_composed(target_file, line_1based, col_1based);
    if (!loc_opt) {
        out.ok = false;
        out.error_message = "position out of range or file not in compilation context";
        return out;
    }
    out.query_location = *loc_opt;
    const std::size_t qbyte = loc_opt->composed_byte_offset;

    // 1. Check resolved references covering `qbyte` (prefer narrowest span).
    const ReferenceInfo *best_ref = nullptr;
    for (const ReferenceInfo &ref : res.references) {
        if (qbyte >= ref.composed_span.begin && qbyte < ref.composed_span.end) {
            if (!best_ref ||
                (ref.composed_span.end - ref.composed_span.begin) <=
                    (best_ref->composed_span.end - best_ref->composed_span.begin)) {
                best_ref = &ref;
            }
        }
    }
    if (best_ref) {
        out.queried_name = best_ref->name;
        out.query_role = "reference";
        out.reference = *best_ref;
        if (best_ref->resolved && best_ref->target_symbol_id < res.declarations.size()) {
            out.found = true;
            out.target_symbol = res.declarations[best_ref->target_symbol_id];
        }
        return out;
    }

    // 2. Check declaration selection ranges covering `qbyte`.
    for (const SymbolInfo &decl : res.declarations) {
        if (decl.is_builtin) continue;
        if (qbyte >= decl.composed_selection_range.begin && qbyte < decl.composed_selection_range.end) {
            out.found = true;
            out.queried_name = decl.name;
            out.query_role = "declaration";
            out.target_symbol = decl;
            return out;
        }
    }

    out.query_role = "none";
    return out;
}

DefinitionQueryResult query_definition_lsp(const AnalysisResult &res, std::string_view file,
                                           std::size_t lsp_line_0based, std::size_t lsp_char_0based) {
    const std::string_view target_file = file.empty() ? std::string_view(res.context.focus_file) : file;
    const auto loc = res.context.lsp_to_original(target_file, lsp_line_0based, lsp_char_0based);
    if (!loc) {
        DefinitionQueryResult out;
        out.ok = false;
        out.error_message = "LSP position out of range";
        return out;
    }
    return query_definition(res, target_file, loc->line, loc->column);
}

HoverQueryResult query_hover(const AnalysisResult &res, std::string_view file,
                             std::size_t line_1based, std::size_t col_1based) {
    HoverQueryResult out;
    const DefinitionQueryResult def = query_definition(res, file, line_1based, col_1based);
    out.ok = def.ok;
    out.error_message = def.error_message;
    out.query_location = def.query_location;
    if (!def.ok) return out;

    if (def.target_symbol) {
        const SymbolInfo &sym = *def.target_symbol;
        out.found = true;
        out.name = sym.name;
        out.kind = sym.kind;
        out.type = def.reference ? def.reference->resolved_type : sym.type;
        out.signature = sym.signature;
        out.range = def.reference ? def.reference->range : sym.selection_range;
        out.target_symbol = sym;

        std::string md = "```bag\n" + sym.signature + "\n```\n";
        md += "- **Kind:** `" + sym.kind + "`";
        if (sym.is_builtin) md += " (built-in)";
        md += "\n- **Type:** `" + out.type + "`\n";
        if (sym.size_bytes) {
            md += "- **Size:** " + std::to_string(*sym.size_bytes) + " byte(s)\n";
        }
        if (sym.variant_value) {
            md += "- **Value:** " + std::to_string(*sym.variant_value) + "\n";
        }
        if (!sym.is_builtin && !sym.range.file.empty()) {
            md += "- **Defined at:** `" + sym.range.file + ":" + std::to_string(sym.selection_range.start.line) +
                  ":" + std::to_string(sym.selection_range.start.col) + "`\n";
        }
        out.markdown = std::move(md);
    } else if (def.reference) {
        out.found = true;
        out.name = def.reference->name;
        out.kind = "unresolved_" + def.reference->kind;
        out.type = def.reference->resolved_type;
        out.signature = def.reference->name + " (unresolved)";
        out.range = def.reference->range;
        out.markdown = "```bag\n" + out.signature + "\n```\n- **Status:** unresolved symbol reference\n";
    }
    return out;
}

HoverQueryResult query_hover_lsp(const AnalysisResult &res, std::string_view file,
                                 std::size_t lsp_line_0based, std::size_t lsp_char_0based) {
    const std::string_view target_file = file.empty() ? std::string_view(res.context.focus_file) : file;
    const auto loc = res.context.lsp_to_original(target_file, lsp_line_0based, lsp_char_0based);
    if (!loc) {
        HoverQueryResult out;
        out.ok = false;
        out.error_message = "LSP position out of range";
        return out;
    }
    return query_hover(res, target_file, loc->line, loc->column);
}


}  // namespace bag
