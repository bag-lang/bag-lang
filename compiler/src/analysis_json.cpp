// RFC 8259 JSON serialization for Bag-Lang compiler intelligence outputs
// (split from analysis.cpp in Campaign A3.2).
#include "analysis.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include "bag_revision.h"

namespace bag {
namespace {

void append_range_json(std::string &out, const SourceRange &r, const char *indent) {
    const std::string ind(indent);
    out += "{\n";
    out += ind + "  \"file\": \"" + json_escape_str(r.file) + "\",\n";
    out += ind + "  \"resolved_path\": \"" + json_escape_str(r.resolved_path) + "\",\n";
    out += ind + "  \"byte_start\": " + std::to_string(r.byte_start) + ",\n";
    out += ind + "  \"byte_end\": " + std::to_string(r.byte_end) + ",\n";
    out += ind + "  \"start\": {\"line\": " + std::to_string(r.start.line) +
           ", \"column\": " + std::to_string(r.start.col) + "},\n";
    out += ind + "  \"end\": {\"line\": " + std::to_string(r.end.line) +
           ", \"column\": " + std::to_string(r.end.col) + "},\n";
    out += ind + "  \"lsp_range\": {\n";
    out += ind + "    \"start\": {\"line\": " + std::to_string(r.lsp_start_line) +
           ", \"character\": " + std::to_string(r.lsp_start_character) + "},\n";
    out += ind + "    \"end\": {\"line\": " + std::to_string(r.lsp_end_line) +
           ", \"character\": " + std::to_string(r.lsp_end_character) + "}\n";
    out += ind + "  },\n";
    out += ind + "  \"composed_byte_start\": " + std::to_string(r.composed_byte_start) + ",\n";
    out += ind + "  \"composed_byte_end\": " + std::to_string(r.composed_byte_end) + "\n";
    out += ind + "}";
}

void append_symbol_json(std::string &out, const SymbolInfo &s, const std::string &ind, bool include_children) {
    out += ind + "{\n";
    out += ind + "  \"id\": " + std::to_string(s.id) + ",\n";
    out += ind + "  \"name\": \"" + json_escape_str(s.name) + "\",\n";
    out += ind + "  \"kind\": \"" + json_escape_str(s.kind) + "\",\n";
    out += ind + "  \"lsp_kind\": " + std::to_string(s.lsp_kind) + ",\n";
    out += ind + "  \"type\": \"" + json_escape_str(s.type) + "\",\n";
    out += ind + "  \"error_type\": " +
           (s.error_type.empty() ? "null" : ("\"" + json_escape_str(s.error_type) + "\"")) + ",\n";
    out += ind + "  \"signature\": \"" + json_escape_str(s.signature) + "\",\n";
    out += ind + "  \"container_name\": " +
           (s.container_name.empty() ? "null" : ("\"" + json_escape_str(s.container_name) + "\"")) + ",\n";
    out += ind + "  \"mutable\": " + (s.is_mut ? "true" : "false") + ",\n";
    out += ind + "  \"owned\": " + (s.is_owner ? "true" : "false") + ",\n";
    out += ind + "  \"builtin\": " + (s.is_builtin ? "true" : "false") + ",\n";
    out += ind + "  \"size_bytes\": " +
           (s.size_bytes ? std::to_string(*s.size_bytes) : "null") + ",\n";
    out += ind + "  \"variant_value\": " +
           (s.variant_value ? std::to_string(*s.variant_value) : "null") + ",\n";
    out += ind + "  \"file\": " +
           (s.is_builtin ? "null" : ("\"" + json_escape_str(s.range.file) + "\"")) + ",\n";
    out += ind + "  \"range\": ";
    if (s.is_builtin) {
        out += "null,\n";
    } else {
        append_range_json(out, s.range, (ind + "  ").c_str());
        out += ",\n";
    }
    out += ind + "  \"selection_range\": ";
    if (s.is_builtin) {
        out += "null";
    } else {
        append_range_json(out, s.selection_range, (ind + "  ").c_str());
    }
    if (include_children) {
        out += ",\n" + ind + "  \"children\": [";
        if (!s.children.empty()) {
            out += "\n";
            for (std::size_t i = 0; i < s.children.size(); i++) {
                append_symbol_json(out, s.children[i], ind + "    ", false);
                out += (i + 1 < s.children.size()) ? ",\n" : "\n";
            }
            out += ind + "  ]";
        } else {
            out += "]";
        }
    }
    out += "\n" + ind + "}";
}

void append_context_summary_json(std::string &out, const ComposedContext &ctx, const std::string &ind) {
    out += "{\n";
    out += ind + "  \"is_project\": " + (ctx.is_project ? "true" : "false") + ",\n";
    out += ind + "  \"schema_version\": \"" + json_escape_str(ctx.schema_version) + "\",\n";
    out += ind + "  \"project_name\": \"" + json_escape_str(ctx.project_name) + "\",\n";
    out += ind + "  \"manifest_path\": " +
           (ctx.manifest_path.empty() ? "null" : ("\"" + json_escape_str(ctx.manifest_path) + "\"")) + ",\n";
    out += ind + "  \"root_dir\": \"" + json_escape_str(ctx.root_dir) + "\",\n";
    out += ind + "  \"target_name\": \"" + json_escape_str(ctx.target_name) + "\",\n";
    out += ind + "  \"profile\": \"" + json_escape_str(ctx.profile) + "\",\n";
    out += ind + "  \"entrypoint\": \"" + json_escape_str(ctx.entrypoint) + "\",\n";
    out += ind + "  \"entrypoint_required\": " + (ctx.entrypoint_required ? "true" : "false") + ",\n";
    out += ind + "  \"allowed_services\": [";
    for (std::size_t i = 0; i < ctx.allowed_services.size(); i++) {
        if (i > 0) out += ", ";
        out += "\"" + json_escape_str(ctx.allowed_services[i]) + "\"";
    }
    out += "],\n";
    out += ind + "  \"focus_file\": \"" + json_escape_str(ctx.focus_file) + "\",\n";
    out += ind + "  \"composed_sha256\": \"" + json_escape_str(ctx.composed_sha256) + "\",\n";
    out += ind + "  \"composed_bytes\": " + std::to_string(ctx.composed_source.bytes.size()) + ",\n";
    out += ind + "  \"sources\": [\n";
    for (std::size_t i = 0; i < ctx.segments.size(); i++) {
        const SourceSegment &seg = ctx.segments[i];
        out += ind + "    {\n";
        out += ind + "      \"index\": " + std::to_string(seg.index) + ",\n";
        out += ind + "      \"path\": \"" + json_escape_str(seg.path) + "\",\n";
        out += ind + "      \"resolved_path\": \"" + json_escape_str(seg.resolved_path) + "\",\n";
        out += ind + "      \"sha256\": \"" + json_escape_str(seg.sha256) + "\",\n";
        out += ind + "      \"is_override\": " + (seg.is_override ? "true" : "false") + ",\n";
        out += ind + "      \"is_sys_library\": " + (seg.is_sys_library ? "true" : "false") + ",\n";
        out += ind + "      \"byte_length\": " + std::to_string(seg.byte_length) + ",\n";
        out += ind + "      \"line_count\": " + std::to_string(seg.line_count) + ",\n";
        out += ind + "      \"composed_byte_start\": " + std::to_string(seg.composed_byte_start) + ",\n";
        out += ind + "      \"composed_byte_end\": " + std::to_string(seg.composed_byte_end) + ",\n";
        out += ind + "      \"composed_line_start\": " + std::to_string(seg.composed_line_start) + ",\n";
        out += ind + "      \"composed_line_end\": " + std::to_string(seg.composed_line_end) + "\n";
        out += ind + "    }" + (i + 1 < ctx.segments.size() ? ",\n" : "\n");
    }
    out += ind + "  ]\n";
    out += ind + "}";
}

void append_diagnostics_json(std::string &out, const std::vector<AnalysisDiagnostic> &diags, const std::string &ind) {
    out += "[";
    if (!diags.empty()) {
        out += "\n";
        for (std::size_t i = 0; i < diags.size(); i++) {
            const AnalysisDiagnostic &d = diags[i];
            out += ind + "  {\n";
            out += ind + "    \"code\": \"" + json_escape_str(d.code) + "\",\n";
            out += ind + "    \"phase\": \"" + json_escape_str(d.phase) + "\",\n";
            out += ind + "    \"severity\": \"" + json_escape_str(d.severity) + "\",\n";
            out += ind + "    \"message\": \"" + json_escape_str(d.message) + "\",\n";
            out += ind + "    \"file\": \"" + json_escape_str(d.range.file) + "\",\n";
            out += ind + "    \"range\": ";
            append_range_json(out, d.range, (ind + "    ").c_str());
            out += "\n" + ind + "  }" + (i + 1 < diags.size() ? ",\n" : "\n");
        }
        out += ind + "]";
    } else {
        out += "]";
    }
}

bool matches_focus(const ComposedContext &ctx, std::string_view file, bool all_files) {
    if (all_files || ctx.focus_file.empty()) return true;
    return same_source_file(file, ctx.focus_file, ctx.root_dir);
}

}  // namespace

std::string json_escape_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (std::size_t i = 0; i < s.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7F) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else if (c < 0x80) {
                out.push_back(static_cast<char>(c));
            } else {
                // RFC 8259: emit valid UTF-8 sequences verbatim; replace ill-formed bytes with U+FFFD.
                std::size_t seq_len = 0;
                if (c >= 0xC2 && c <= 0xDF && i + 1 < s.size()) {
                    const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
                    if (c1 >= 0x80 && c1 <= 0xBF) seq_len = 2;
                } else if (c >= 0xE0 && c <= 0xEF && i + 2 < s.size()) {
                    const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
                    const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
                    const bool ok1 = (c == 0xE0) ? (c1 >= 0xA0 && c1 <= 0xBF)
                                   : (c == 0xED) ? (c1 >= 0x80 && c1 <= 0x9F)
                                                 : (c1 >= 0x80 && c1 <= 0xBF);
                    if (ok1 && c2 >= 0x80 && c2 <= 0xBF) seq_len = 3;
                } else if (c >= 0xF0 && c <= 0xF4 && i + 3 < s.size()) {
                    const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
                    const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
                    const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
                    const bool ok1 = (c == 0xF0) ? (c1 >= 0x90 && c1 <= 0xBF)
                                   : (c == 0xF4) ? (c1 >= 0x80 && c1 <= 0x8F)
                                                 : (c1 >= 0x80 && c1 <= 0xBF);
                    if (ok1 && c2 >= 0x80 && c2 <= 0xBF && c3 >= 0x80 && c3 <= 0xBF) seq_len = 4;
                }
                if (seq_len > 0) {
                    out.append(s.substr(i, seq_len));
                    i += seq_len - 1;
                } else {
                    out += "\\ufffd";
                }
            }
            break;
        }
    }
    return out;
}

std::string format_error_json(std::string_view command, std::string_view message) {
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"" + json_escape_str(command) + "\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": false,\n";
    out += "  \"error\": \"" + json_escape_str(message) + "\"\n";
    out += "}\n";
    return out;
}

std::string format_context_json(const ComposedContext &ctx, bool utf8_pos) {
    if (!ctx.ok) return format_error_json("context", ctx.error_message);
    if (ctx.module_error) {
        std::string msg = "module elaboration failed";
        if (!ctx.module_error_path.empty()) msg += " in '" + ctx.module_error_path + "'";
        return format_error_json("context", msg);
    }
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"context\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": true,\n";
    out += "  \"position_encoding\": {\n";
    out += "    \"cli_line_base\": 1,\n";
    out += "    \"cli_column_base\": 1,\n";
    out += "    \"cli_column_unit\": \"bytes\",\n";
    out += "    \"lsp_line_base\": 0,\n";
    out += "    \"lsp_character_base\": 0,\n";
    out += std::string("    \"lsp_character_unit\": \"") + (utf8_pos ? "utf8" : "utf16") + "\"\n";
    out += "  },\n";
    out += "  \"context\": ";
    append_context_summary_json(out, ctx, "  ");
    out += "\n}\n";
    return out;
}

std::string format_symbols_json(const AnalysisResult &res, bool all_files) {
    if (!res.ok) return format_error_json("symbols", res.context.error_message);
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"symbols\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": true,\n";
    out += "  \"status\": \"" + std::string(res.clean ? "ok" : "diagnostics") + "\",\n";
    out += "  \"phase_reached\": \"" + json_escape_str(res.phase_reached) + "\",\n";
    out += "  \"syntax_complete\": " + std::string(res.syntax_complete ? "true" : "false") + ",\n";
    out += "  \"semantic_complete\": " + std::string(res.semantic_complete ? "true" : "false") + ",\n";
    out += "  \"context\": ";
    append_context_summary_json(out, res.context, "  ");
    out += ",\n  \"diagnostics\": ";
    append_diagnostics_json(out, res.diagnostics, "  ");
    out += ",\n  \"symbols\": [";

    std::vector<const SymbolInfo *> filtered;
    for (const SymbolInfo &s : res.symbols) {
        if (matches_focus(res.context, s.range.file, all_files)) filtered.push_back(&s);
    }
    if (!filtered.empty()) {
        out += "\n";
        for (std::size_t i = 0; i < filtered.size(); i++) {
            append_symbol_json(out, *filtered[i], "    ", true);
            out += (i + 1 < filtered.size()) ? ",\n" : "\n";
        }
        out += "  ]\n";
    } else {
        out += "]\n";
    }
    out += "}\n";
    return out;
}

std::string format_analyze_json(const AnalysisResult &res, bool all_files) {
    if (!res.ok) return format_error_json("analyze", res.context.error_message);
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"analyze\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": true,\n";
    out += "  \"status\": \"" + std::string(res.clean ? "ok" : "diagnostics") + "\",\n";
    out += "  \"phase_reached\": \"" + json_escape_str(res.phase_reached) + "\",\n";
    out += "  \"syntax_complete\": " + std::string(res.syntax_complete ? "true" : "false") + ",\n";
    out += "  \"semantic_complete\": " + std::string(res.semantic_complete ? "true" : "false") + ",\n";
    out += "  \"position_encoding\": {\n";
    out += "    \"cli_line_base\": 1,\n";
    out += "    \"cli_column_base\": 1,\n";
    out += "    \"cli_column_unit\": \"bytes\",\n";
    out += "    \"lsp_line_base\": 0,\n";
    out += "    \"lsp_character_base\": 0,\n";
    out += "    \"lsp_character_unit\": \"utf16\"\n";
    out += "  },\n";
    out += "  \"context\": ";
    append_context_summary_json(out, res.context, "  ");
    out += ",\n  \"diagnostics\": ";
    append_diagnostics_json(out, res.diagnostics, "  ");

    out += ",\n  \"symbols\": [";
    std::vector<const SymbolInfo *> filtered_syms;
    for (const SymbolInfo &s : res.symbols) {
        if (matches_focus(res.context, s.range.file, all_files)) filtered_syms.push_back(&s);
    }
    if (!filtered_syms.empty()) {
        out += "\n";
        for (std::size_t i = 0; i < filtered_syms.size(); i++) {
            append_symbol_json(out, *filtered_syms[i], "    ", true);
            out += (i + 1 < filtered_syms.size()) ? ",\n" : "\n";
        }
        out += "  ]";
    } else {
        out += "]";
    }

    out += ",\n  \"declarations\": [";
    std::vector<const SymbolInfo *> filtered_decls;
    for (const SymbolInfo &d : res.declarations) {
        if (d.is_builtin) {
            if (all_files) filtered_decls.push_back(&d);
            continue;
        }
        if (matches_focus(res.context, d.range.file, all_files)) filtered_decls.push_back(&d);
    }
    if (!filtered_decls.empty()) {
        out += "\n";
        for (std::size_t i = 0; i < filtered_decls.size(); i++) {
            append_symbol_json(out, *filtered_decls[i], "    ", false);
            out += (i + 1 < filtered_decls.size()) ? ",\n" : "\n";
        }
        out += "  ]";
    } else {
        out += "]";
    }

    out += ",\n  \"references\": [";
    std::vector<const ReferenceInfo *> filtered_refs;
    for (const ReferenceInfo &r : res.references) {
        if (matches_focus(res.context, r.range.file, all_files)) filtered_refs.push_back(&r);
    }
    if (!filtered_refs.empty()) {
        out += "\n";
        for (std::size_t i = 0; i < filtered_refs.size(); i++) {
            const ReferenceInfo &r = *filtered_refs[i];
            out += "    {\n";
            out += "      \"name\": \"" + json_escape_str(r.name) + "\",\n";
            out += "      \"kind\": \"" + json_escape_str(r.kind) + "\",\n";
            out += "      \"resolved_type\": \"" + json_escape_str(r.resolved_type) + "\",\n";
            out += "      \"resolved\": " + std::string(r.resolved ? "true" : "false") + ",\n";
            out += "      \"range\": ";
            append_range_json(out, r.range, "      ");
            out += ",\n      \"target\": ";
            if (r.resolved && r.target_symbol_id < res.declarations.size()) {
                const SymbolInfo &t = res.declarations[r.target_symbol_id];
                out += "{\n";
                out += "        \"id\": " + std::to_string(t.id) + ",\n";
                out += "        \"name\": \"" + json_escape_str(t.name) + "\",\n";
                out += "        \"kind\": \"" + json_escape_str(t.kind) + "\",\n";
                out += "        \"signature\": \"" + json_escape_str(t.signature) + "\",\n";
                out += "        \"builtin\": " + std::string(t.is_builtin ? "true" : "false") + ",\n";
                out += "        \"file\": " +
                       (t.is_builtin ? "null" : ("\"" + json_escape_str(t.range.file) + "\"")) + ",\n";
                out += "        \"selection_range\": ";
                if (t.is_builtin) {
                    out += "null\n";
                } else {
                    append_range_json(out, t.selection_range, "        ");
                    out += "\n";
                }
                out += "      }\n";
            } else {
                out += "null\n";
            }
            out += "    }" + std::string(i + 1 < filtered_refs.size() ? ",\n" : "\n");
        }
        out += "  ]\n";
    } else {
        out += "]\n";
    }
    out += "}\n";
    return out;
}

std::string format_definition_json(const AnalysisResult &res, const DefinitionQueryResult &def) {
    if (!res.ok) return format_error_json("definition", res.context.error_message);
    if (!def.ok) return format_error_json("definition", def.error_message);
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"definition\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": true,\n";
    out += "  \"found\": " + std::string(def.found ? "true" : "false") + ",\n";
    out += "  \"query\": {\n";
    out += "    \"file\": \"" + json_escape_str(def.query_location.file) + "\",\n";
    out += "    \"line\": " + std::to_string(def.query_location.line) + ",\n";
    out += "    \"column\": " + std::to_string(def.query_location.column) + ",\n";
    out += "    \"lsp_position\": {\"line\": " + std::to_string(def.query_location.lsp_line) +
           ", \"character\": " + std::to_string(def.query_location.lsp_character) + "},\n";
    out += "    \"role\": \"" + json_escape_str(def.query_role) + "\",\n";
    out += "    \"symbol\": " +
           (def.queried_name.empty() ? "null" : ("\"" + json_escape_str(def.queried_name) + "\"")) + "\n";
    out += "  },\n";
    out += "  \"definition\": ";
    if (def.found && def.target_symbol) {
        append_symbol_json(out, *def.target_symbol, "  ", false);
        out += ",\n";
    } else {
        out += "null,\n";
    }
    out += "  \"definitions\": [";
    if (def.found && def.target_symbol && !def.target_symbol->is_builtin) {
        out += "\n";
        append_symbol_json(out, *def.target_symbol, "    ", false);
        out += "\n  ],\n";
    } else {
        out += "],\n";
    }
    out += "  \"diagnostics\": ";
    append_diagnostics_json(out, res.diagnostics, "  ");
    out += "\n}\n";
    return out;
}

std::string format_hover_json(const AnalysisResult &res, const HoverQueryResult &hov) {
    if (!res.ok) return format_error_json("hover", res.context.error_message);
    if (!hov.ok) return format_error_json("hover", hov.error_message);
    std::string out = "{\n";
    out += "  \"schema_version\": \"bagc-intelligence-v1\",\n";
    out += "  \"command\": \"hover\",\n";
    out += "  \"bagc_revision\": \"" + json_escape_str(BAG_REVISION) + "\",\n";
    out += "  \"ok\": true,\n";
    out += "  \"found\": " + std::string(hov.found ? "true" : "false") + ",\n";
    out += "  \"query\": {\n";
    out += "    \"file\": \"" + json_escape_str(hov.query_location.file) + "\",\n";
    out += "    \"line\": " + std::to_string(hov.query_location.line) + ",\n";
    out += "    \"column\": " + std::to_string(hov.query_location.column) + ",\n";
    out += "    \"lsp_position\": {\"line\": " + std::to_string(hov.query_location.lsp_line) +
           ", \"character\": " + std::to_string(hov.query_location.lsp_character) + "}\n";
    out += "  },\n";
    if (hov.found) {
        out += "  \"hover\": {\n";
        out += "    \"name\": \"" + json_escape_str(hov.name) + "\",\n";
        out += "    \"kind\": \"" + json_escape_str(hov.kind) + "\",\n";
        out += "    \"type\": \"" + json_escape_str(hov.type) + "\",\n";
        out += "    \"signature\": \"" + json_escape_str(hov.signature) + "\",\n";
        out += "    \"markdown\": \"" + json_escape_str(hov.markdown) + "\",\n";
        out += "    \"range\": ";
        append_range_json(out, hov.range, "    ");
        out += "\n  }\n";
    } else {
        out += "  \"hover\": null\n";
    }
    out += "}\n";
    return out;
}

}  // namespace bag
