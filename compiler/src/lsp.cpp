#include "lsp.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "analysis.hpp"
#include "json.hpp"
#include "project.hpp"

namespace bag {
namespace {

// Bounds from the transport contract in docs/lsp/PROTOCOL.md. A frame is read
// whole before it is parsed, so these bound the memory and stack a client can cost.
constexpr std::size_t kMaxHeaderBytes = 8 * 1024;
constexpr std::size_t kMaxMessageBytes = kMaxJsonBytes;

bool g_position_utf8 = false;  // the encoding `initialize` negotiated; UTF-16 unless the client offers UTF-8 first

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string percent_decode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex_val(s[i + 1]);
            const int lo = hex_val(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string serialize_id(const JsonValue *id) {
    if (!id || id->kind == JsonValue::Kind::Null) return "null";
    if (id->kind == JsonValue::Kind::Int) return std::to_string(id->int_val);
    if (id->kind == JsonValue::Kind::String) return "\"" + json_escape_str(id->str_val) + "\"";
    return "null";
}

void send_message(const std::string &payload) {
    std::fprintf(stdout, "Content-Length: %zu\r\n\r\n", payload.size());
    std::fwrite(payload.data(), 1, payload.size(), stdout);
    std::fflush(stdout);
}

void send_response(const JsonValue *id, const std::string &result_json) {
    std::ostringstream o;
    o << "{\"jsonrpc\":\"2.0\",\"id\":" << serialize_id(id) << ",\"result\":" << result_json << "}";
    send_message(o.str());
}

void send_error(const JsonValue *id, int code, std::string_view message) {
    std::ostringstream o;
    o << "{\"jsonrpc\":\"2.0\",\"id\":" << serialize_id(id)
      << ",\"error\":{\"code\":" << code << ",\"message\":\"" << json_escape_str(message) << "\"}}";
    send_message(o.str());
}

void send_notification(std::string_view method, const std::string &params_json) {
    std::ostringstream o;
    o << "{\"jsonrpc\":\"2.0\",\"method\":\"" << json_escape_str(method) << "\",\"params\":" << params_json << "}";
    send_message(o.str());
}

std::string format_lsp_range(const SourceRange &r) {
    // Compiler columns are 1-based bytes, so a UTF-8 character offset is that column minus one.
    const std::size_t start = g_position_utf8 ? r.start.col - 1 : r.lsp_start_character;
    const std::size_t end = g_position_utf8 ? r.end.col - 1 : r.lsp_end_character;
    std::ostringstream o;
    o << "{\"start\":{\"line\":" << r.lsp_start_line << ",\"character\":" << start
      << "},\"end\":{\"line\":" << r.lsp_end_line << ",\"character\":" << end << "}}";
    return o.str();
}

// Converts a 0-based (line, UTF-16/UTF-8 character) position in `text` to a byte offset.
// Returns false if line or character is past end of document / end of line or splits a codepoint.
bool lsp_pos_to_byte_offset_checked(std::string_view text, std::size_t target_line, std::size_t target_char,
                                    std::size_t &out_byte) {
    std::size_t line = 0;
    std::size_t i = 0;
    while (i < text.size() && line < target_line) {
        if (text[i] == '\n') line++;
        i++;
    }
    if (line < target_line) return false;
    std::size_t col = 0;
    while (i < text.size() && text[i] != '\n' && col < target_char) {
        if (text[i] == '\r') break;
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::size_t char_bytes = 1;
        std::size_t utf16_units = 1;
        if (c < 0x80u) {
            char_bytes = 1;
        } else if ((c & 0xE0u) == 0xC0u) {
            char_bytes = 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            char_bytes = 3;
        } else if ((c & 0xF8u) == 0xF0u) {
            char_bytes = 4;
            utf16_units = 2;
        }
        if (i + char_bytes > text.size()) break;
        const std::size_t step = g_position_utf8 ? char_bytes : utf16_units;
        if (col + step > target_char) return false;
        i += char_bytes;
        col += step;
    }
    if (col < target_char) return false;
    out_byte = i;
    return true;
}

bool text_mentions_use(std::string_view text) {
    for (std::size_t i = 0; i + 4 <= text.size(); i++) {
        if (text[i] == 'u' && text[i + 1] == 's' && text[i + 2] == 'e') {
            const char after = text[i + 3];
            const bool ok_before = (i == 0) || !(std::isalnum(static_cast<unsigned char>(text[i - 1])) || text[i - 1] == '_');
            const bool ok_after = (after == ' ' || after == '\t' || after == '\r' || after == '\n');
            if (ok_before && ok_after) return true;
        }
    }
    return false;
}

struct OpenDocument {
    std::string uri;
    std::string path;
    long long version = 0;
    bool has_version = false;
    std::string text;
    std::set<std::string> deps;
    bool in_project = false;
};

void write_lsp_doc_symbol(std::ostringstream &o, const SymbolInfo &s) {
    o << "{\"name\":\"" << json_escape_str(s.name) << "\""
      << ",\"detail\":\"" << json_escape_str(s.signature.empty() ? s.type : s.signature) << "\""
      << ",\"kind\":" << s.lsp_kind
      << ",\"range\":" << format_lsp_range(s.range)
      << ",\"selectionRange\":" << format_lsp_range(s.selection_range)
      << ",\"children\":[";
    for (std::size_t i = 0; i < s.children.size(); i++) {
        if (i > 0) o << ",";
        write_lsp_doc_symbol(o, s.children[i]);
    }
    o << "]}";
}

enum class Frame { Ok, End, Broken };

// One Content-Length frame. A frame that breaks the transport contract cannot be
// resynchronised, so the caller ends the session; a clean end of input is End.
Frame read_lsp_message(std::string &out_body) {
    std::size_t content_length = 0;
    bool have_length = false;
    std::size_t header_bytes = 0;
    std::string line;
    for (;;) {
        line.clear();
        bool terminated = false;
        int ch = 0;
        while ((ch = std::fgetc(stdin)) != EOF) {
            if (++header_bytes > kMaxHeaderBytes) return Frame::Broken;
            if (ch == '\n') {
                terminated = true;
                break;
            }
            line.push_back(static_cast<char>(ch));
        }
        if (!terminated) return (line.empty() && header_bytes == 0) ? Frame::End : Frame::Broken;
        if (line.empty() || line.back() != '\r') return Frame::Broken;  // header lines end in CRLF
        line.pop_back();
        if (line.empty()) {
            if (have_length) break;
            return Frame::Broken;
        }
        const std::string_view prefix = "content-length:";
        if (line.size() >= prefix.size()) {
            bool match = true;
            for (std::size_t i = 0; i < prefix.size(); i++) {
                if (std::tolower(static_cast<unsigned char>(line[i])) != prefix[i]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                if (have_length) return Frame::Broken;
                std::size_t p = prefix.size();
                while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) p++;
                if (p == line.size()) return Frame::Broken;
                for (; p < line.size(); p++) {
                    if (line[p] < '0' || line[p] > '9') return Frame::Broken;
                    content_length = content_length * 10 + static_cast<std::size_t>(line[p] - '0');
                    if (content_length > kMaxMessageBytes) return Frame::Broken;
                }
                have_length = true;
            }
        }
    }
    out_body.resize(content_length);
    std::size_t read_total = 0;
    while (read_total < content_length) {
        const std::size_t n = std::fread(out_body.data() + read_total, 1, content_length - read_total, stdin);
        if (n == 0) return Frame::Broken;
        read_total += n;
    }
    return Frame::Ok;
}

}  // namespace

bool iequals_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string path_to_file_uri(const std::string &path) {
    const std::string norm = normalize_path(path);
    std::string out = "file://";
    std::size_t start = 0;
    if (norm.size() >= 2 && norm[0] == '/' && norm[1] == '/' && (norm.size() == 2 || norm[2] != '/')) {
        // UNC path //server/share/... -> file://server/share/...
        start = 2;
    } else if (!norm.empty() && norm[0] != '/') {
        out.push_back('/');
    }
    for (std::size_t i = start; i < norm.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(norm[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') {
            out.push_back(static_cast<char>(c));
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

std::string file_uri_to_path(const std::string &uri) {
    std::string_view v = uri;
    bool unc_authority = false;
    if (v.size() >= 7 && iequals_ascii(v.substr(0, 7), "file://")) {
        v.remove_prefix(7);
        if (!v.empty() && v[0] != '/') {
            const std::size_t slash = v.find('/');
            const std::string_view auth = (slash == std::string_view::npos) ? v : v.substr(0, slash);
            if (iequals_ascii(auth, "localhost")) {
                v = (slash == std::string_view::npos) ? std::string_view{} : v.substr(slash);
            } else {
                unc_authority = true;
            }
        }
    }
    std::string decoded = percent_decode(v);
    if (unc_authority) {
        decoded.insert(0, "//");
        return normalize_path(decoded);
    }
    if (decoded.size() >= 3 && decoded[0] == '/' &&
        ((decoded[1] >= 'A' && decoded[1] <= 'Z') || (decoded[1] >= 'a' && decoded[1] <= 'z')) &&
        decoded[2] == ':') {
        decoded.erase(decoded.begin());
    }
    return normalize_path(decoded);
}

int run_lsp_server(const LspOptions &opts) {
    bool initialized = false;
    bool shutdown_requested = false;
    std::string session_profile_override = opts.profile_override;
    std::map<std::string, OpenDocument> open_docs;

    auto run_analysis_for_path = [&](const std::string &file_path) -> AnalysisResult {
        ContextOptions copts;
        copts.focus_file = file_path;
        copts.manifest_path = opts.manifest_path;
        copts.target_name = opts.target_name;
        copts.profile_override = session_profile_override;
        copts.allow_services = opts.allow_services;
        copts.module_path = opts.module_path;
        for (const auto &kv : open_docs) {
            copts.buffer_overrides[kv.first] = kv.second.text;
        }
        return analyze(copts);
    };

    // An open document's own URI, so a client gets back exactly what it sent.
    auto uri_for_path = [&](const std::string &path) {
        const auto it = open_docs.find(normalize_path(path));
        return it != open_docs.end() ? it->second.uri : path_to_file_uri(path);
    };

    auto record_doc_deps = [&](const std::string &norm_path, const AnalysisResult &ar) {
        const auto doc_it = open_docs.find(norm_path);
        if (doc_it == open_docs.end()) return;
        doc_it->second.in_project = ar.context.is_project;
        doc_it->second.deps.clear();
        for (const auto &seg : ar.context.segments) {
            if (!seg.is_sys_library && !seg.resolved_path.empty()) {
                doc_it->second.deps.insert(normalize_path(seg.resolved_path));
            }
        }
    };

    auto emit_diagnostics_for_target = [&](const AnalysisResult &ar, const std::string &tpath) {
        const auto doc_it = open_docs.find(tpath);
        const std::string uri = (doc_it != open_docs.end()) ? doc_it->second.uri : path_to_file_uri(tpath);
        std::ostringstream p;
        p << "{\"uri\":\"" << json_escape_str(uri) << "\"";
        if (doc_it != open_docs.end() && doc_it->second.has_version) {
            p << ",\"version\":" << doc_it->second.version;
        }
        p << ",\"diagnostics\":[";
        bool first = true;
        for (const auto &d : ar.diagnostics) {
            if (!same_source_file(d.range.resolved_path.empty() ? d.range.file : d.range.resolved_path,
                                  tpath, ar.context.root_dir)) {
                continue;
            }
            if (!first) p << ",";
            first = false;
            p << "{\"range\":" << format_lsp_range(d.range)
              << ",\"severity\":1"
              << ",\"code\":\"" << json_escape_str(d.code) << "\""
              << ",\"source\":\"bagc\""
              << ",\"message\":\"" << json_escape_str(d.message) << "\"}";
        }
        p << "]}";
        send_notification("textDocument/publishDiagnostics", p.str());
    };

    auto emit_context_error_for_target = [&](const AnalysisResult &ar, const std::string &norm) {
        const auto doc_it = open_docs.find(norm);
        std::ostringstream p;
        p << "{\"uri\":\"" << json_escape_str(uri_for_path(norm)) << "\"";
        if (doc_it != open_docs.end() && doc_it->second.has_version) p << ",\"version\":" << doc_it->second.version;
        p << ",\"diagnostics\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}}"
          << ",\"severity\":1,\"code\":\"BAGLSP0001\",\"source\":\"bagc\",\"message\":\""
          << json_escape_str(ar.context.error_message) << "\"}]}";
        send_notification("textDocument/publishDiagnostics", p.str());
    };

    auto publish_diagnostics_for = [&](const std::string &focus_path, bool propagate_dependents = true) {
        std::set<std::string> published;
        const std::string norm_focus = normalize_path(focus_path);
        bool focus_was_project = false;

        if (!norm_focus.empty()) {
            const AnalysisResult ar = run_analysis_for_path(norm_focus);
            focus_was_project = ar.context.is_project;
            record_doc_deps(norm_focus, ar);
            if (!ar.ok) {  // no analysis ran: say so, rather than publish an empty, clean-looking list
                emit_context_error_for_target(ar, norm_focus);
                published.insert(norm_focus);
            } else {
                std::vector<std::string> targets;
                if (!ar.context.segments.empty()) {
                    for (const auto &seg : ar.context.segments) {
                        if (!seg.is_sys_library) {
                            targets.push_back(normalize_path(seg.resolved_path));
                        }
                    }
                }
                if (std::find(targets.begin(), targets.end(), norm_focus) == targets.end()) {
                    targets.push_back(norm_focus);
                }

                for (const auto &tpath : targets) {
                    const auto doc_it = open_docs.find(tpath);
                    if (doc_it == open_docs.end() && tpath != norm_focus) continue;
                    emit_diagnostics_for_target(ar, tpath);
                    published.insert(tpath);
                }
            }
        }

        if (!propagate_dependents) return;

        // D-07: republish any other open document that imports or depends on `focus_path`
        // (e.g. an open root module whose imported module was opened, edited, saved, or closed).
        std::vector<std::string> open_keys;
        open_keys.reserve(open_docs.size());
        for (const auto &kv : open_docs) open_keys.push_back(kv.first);

        for (const std::string &other_path : open_keys) {
            if (published.count(other_path) > 0) continue;
            const auto other_it = open_docs.find(other_path);
            if (other_it == open_docs.end()) continue;
            const OpenDocument &other_doc = other_it->second;
            const bool may_depend =
                norm_focus.empty() ||
                other_doc.deps.count(norm_focus) > 0 ||
                other_doc.in_project ||
                focus_was_project ||
                text_mentions_use(other_doc.text);
            if (!may_depend) continue;

            const AnalysisResult ar2 = run_analysis_for_path(other_path);
            record_doc_deps(other_path, ar2);
            bool references_focus = norm_focus.empty();
            if (!references_focus && ar2.ok) {
                for (const auto &seg : ar2.context.segments) {
                    if (!seg.is_sys_library &&
                        same_source_file(seg.resolved_path, norm_focus, ar2.context.root_dir)) {
                        references_focus = true;
                        break;
                    }
                }
            }
            if (!references_focus && other_doc.deps.count(norm_focus) == 0 && !text_mentions_use(other_doc.text) && !ar2.context.is_project) {
                continue;
            }
            if (!ar2.ok) {
                emit_context_error_for_target(ar2, other_path);
            } else {
                emit_diagnostics_for_target(ar2, other_path);
            }
            published.insert(other_path);
        }
    };

    std::string body;
    for (;;) {
        const Frame frame = read_lsp_message(body);
        if (frame == Frame::End) break;
        if (frame == Frame::Broken) {
            std::fprintf(stderr, "bagc lsp: broken frame; ending the session\n");
            return 1;
        }
        JsonValue msg;
        if (!parse_json(body, msg)) {
            send_error(nullptr, -32700, "Parse error");
            continue;
        }
        if (msg.kind != JsonValue::Kind::Object || msg.get_str("jsonrpc") != "2.0") {
            send_error(nullptr, -32600, "Invalid Request");
            continue;
        }

        const JsonValue *id = msg.get("id");
        if (id && id->kind != JsonValue::Kind::Int && id->kind != JsonValue::Kind::String &&
            id->kind != JsonValue::Kind::Null) {
            send_error(nullptr, -32600, "Invalid Request");
            continue;
        }
        if (!msg.get("method")) {
            // A client's answer to a server request needs no reply; anything else without a method is invalid.
            if (!id || (msg.get("result") != nullptr) == (msg.get("error") != nullptr)) {
                send_error(id, -32600, "Invalid Request");
            }
            continue;
        }
        const std::string method = msg.get_str("method");
        const JsonValue *params = msg.get("params");

        try {
            if (method == "exit") {
                return shutdown_requested ? 0 : 1;
            }

            if (method == "initialize") {
                if (initialized) {
                    send_error(id, -32600, "initialize may only be requested once");
                    continue;
                }
                initialized = true;
                // The first offered encoding this server supports; UTF-16 is the protocol's default.
                g_position_utf8 = false;
                const JsonValue *caps = params ? params->get("capabilities") : nullptr;
                const JsonValue *general = caps ? caps->get("general") : nullptr;
                if (const JsonValue *offered = general ? general->get("positionEncodings") : nullptr;
                    offered && offered->kind == JsonValue::Kind::Array) {
                    for (const JsonValue &e : offered->arr_val) {
                        if (e.kind != JsonValue::Kind::String || (e.str_val != "utf-8" && e.str_val != "utf-16")) continue;
                        g_position_utf8 = e.str_val == "utf-8";
                        break;
                    }
                }
                if (session_profile_override.empty()) {
                    const JsonValue *init_opts = params ? params->get("initializationOptions") : nullptr;
                    const JsonValue *prof = init_opts ? init_opts->get("profile") : nullptr;
                    if (prof && prof->kind == JsonValue::Kind::String &&
                        (prof->str_val == "general" || prof->str_val == "bounded")) {
                        session_profile_override = prof->str_val;
                    }
                }
                std::ostringstream res;
                res << "{\"capabilities\":{"
                    << "\"positionEncoding\":\"" << (g_position_utf8 ? "utf-8" : "utf-16") << "\","
                    << "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":{\"includeText\":false}},"
                    << "\"documentSymbolProvider\":true,"
                    << "\"definitionProvider\":true,"
                    << "\"hoverProvider\":true"
                    << "},\"serverInfo\":{\"name\":\"bagc-lsp\",\"version\":\"0.1.0\"}}";
                send_response(id, res.str());
                continue;
            }

            if (!initialized) {
                if (id) send_error(id, -32002, "Server not initialized");
                continue;
            }

            if (shutdown_requested) {
                if (id) send_error(id, -32600, "Invalid request after shutdown");
                continue;
            }

            if (method == "initialized") {
                continue;
            }

            if (method == "shutdown") {
                shutdown_requested = true;
                send_response(id, "null");
                continue;
            }

            if (method == "textDocument/didOpen") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                if (td) {
                    const std::string uri = td->get_str("uri");
                    const std::string path = file_uri_to_path(uri);
                    OpenDocument doc;
                    doc.uri = uri;
                    doc.path = path;
                    if (const JsonValue *ver = td->get("version"); ver && ver->kind == JsonValue::Kind::Int) {
                        doc.version = ver->int_val;
                        doc.has_version = true;
                    }
                    doc.text = td->get_str("text");
                    open_docs[path] = doc;
                    publish_diagnostics_for(path);
                }
                continue;
            }

            if (method == "textDocument/didChange") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                const JsonValue *changes = params ? params->get("contentChanges") : nullptr;
                if (td && changes && changes->kind == JsonValue::Kind::Array) {
                    const std::string uri = td->get_str("uri");
                    const std::string path = file_uri_to_path(uri);
                    const auto doc_it = open_docs.find(path);
                    if (doc_it == open_docs.end()) continue;  // an edit to a document that was never opened
                    auto &doc = doc_it->second;
                    bool has_new_version = false;
                    long long new_version = doc.version;
                    if (const JsonValue *ver = td->get("version"); ver && ver->kind == JsonValue::Kind::Int) {
                        if (doc.has_version && ver->int_val <= doc.version) continue;  // stale: keep the newer buffer
                        new_version = ver->int_val;
                        has_new_version = true;
                    }
                    // D-08: validate and apply all contentChanges atomically on a copy;
                    // reject inverted, negative, or out-of-range edits without bumping version or publishing.
                    std::string next_text = doc.text;
                    bool valid = true;
                    for (const auto &chg : changes->arr_val) {
                        if (chg.kind != JsonValue::Kind::Object) {
                            valid = false;
                            break;
                        }
                        const JsonValue *txt = chg.get("text");
                        if (!txt || txt->kind != JsonValue::Kind::String) {
                            valid = false;
                            break;
                        }
                        const JsonValue *range = chg.get("range");
                        if (range && range->kind != JsonValue::Kind::Null) {
                            if (range->kind != JsonValue::Kind::Object) {
                                valid = false;
                                break;
                            }
                            const JsonValue *st = range->get("start");
                            const JsonValue *en = range->get("end");
                            if (!st || st->kind != JsonValue::Kind::Object || !en || en->kind != JsonValue::Kind::Object) {
                                valid = false;
                                break;
                            }
                            const JsonValue *slv = st->get("line");
                            const JsonValue *scv = st->get("character");
                            const JsonValue *elv = en->get("line");
                            const JsonValue *ecv = en->get("character");
                            if (!slv || slv->kind != JsonValue::Kind::Int || slv->int_val < 0 ||
                                !scv || scv->kind != JsonValue::Kind::Int || scv->int_val < 0 ||
                                !elv || elv->kind != JsonValue::Kind::Int || elv->int_val < 0 ||
                                !ecv || ecv->kind != JsonValue::Kind::Int || ecv->int_val < 0) {
                                valid = false;
                                break;
                            }
                            if (elv->int_val < slv->int_val || (elv->int_val == slv->int_val && ecv->int_val < scv->int_val)) {
                                valid = false;
                                break;
                            }
                            std::size_t b0 = 0;
                            std::size_t b1 = 0;
                            if (!lsp_pos_to_byte_offset_checked(next_text, static_cast<std::size_t>(slv->int_val),
                                                                static_cast<std::size_t>(scv->int_val), b0) ||
                                !lsp_pos_to_byte_offset_checked(next_text, static_cast<std::size_t>(elv->int_val),
                                                                static_cast<std::size_t>(ecv->int_val), b1) ||
                                b0 > b1 || b1 > next_text.size()) {
                                valid = false;
                                break;
                            }
                            next_text.replace(b0, b1 - b0, txt->str_val);
                        } else {
                            next_text = txt->str_val;
                        }
                    }
                    if (!valid) continue;
                    doc.text = std::move(next_text);
                    if (has_new_version) {
                        doc.version = new_version;
                        doc.has_version = true;
                    }
                    publish_diagnostics_for(path);
                }
                continue;
            }

            if (method == "textDocument/didSave") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                if (td) {
                    const std::string uri = td->get_str("uri");
                    const std::string path = file_uri_to_path(uri);
                    // D-34: ignore didSave for unopened documents; never insert a ghost empty-URI entry.
                    const auto doc_it = open_docs.find(path);
                    if (doc_it == open_docs.end()) continue;
                    if (params) {
                        if (const JsonValue *txt = params->get("text"); txt && txt->kind == JsonValue::Kind::String) {
                            doc_it->second.text = txt->str_val;
                        }
                    }
                    publish_diagnostics_for(path);
                }
                continue;
            }

            if (method == "textDocument/didClose") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                if (td) {
                    const std::string uri = td->get_str("uri");
                    const std::string path = file_uri_to_path(uri);
                    std::ostringstream p;
                    p << "{\"uri\":\"" << json_escape_str(uri) << "\"";
                    bool was_in_project = false;
                    if (const auto doc_it = open_docs.find(path); doc_it != open_docs.end()) {
                        was_in_project = doc_it->second.in_project;
                        if (doc_it->second.has_version) {
                            p << ",\"version\":" << doc_it->second.version;
                        }
                    }
                    p << ",\"diagnostics\":[]}";
                    open_docs.erase(path);
                    send_notification("textDocument/publishDiagnostics", p.str());
                    // The closed buffer is now its file on disk, which can change what its open dependents see.
                    if (!open_docs.empty()) {
                        if (was_in_project) {
                            publish_diagnostics_for("");
                        } else {
                            // Refresh every open doc that depended on `path` (or uses modules).
                            for (const auto &kv : open_docs) {
                                if (kv.second.deps.count(path) > 0 || kv.second.in_project ||
                                    text_mentions_use(kv.second.text)) {
                                    const AnalysisResult ar2 = run_analysis_for_path(kv.first);
                                    record_doc_deps(kv.first, ar2);
                                    if (!ar2.ok) {
                                        emit_context_error_for_target(ar2, kv.first);
                                    } else {
                                        emit_diagnostics_for_target(ar2, kv.first);
                                    }
                                }
                            }
                        }
                    }
                }
                continue;
            }

            if (method == "textDocument/documentSymbol") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                if (!td) {
                    send_error(id, -32602, "Missing textDocument");
                    continue;
                }
                const std::string uri = td->get_str("uri");
                const std::string path = file_uri_to_path(uri);
                const AnalysisResult ar = run_analysis_for_path(path);
                std::ostringstream res;
                res << "[";
                bool first = true;
                for (const auto &sym : ar.symbols) {
                    if (!same_source_file(sym.range.resolved_path.empty() ? sym.range.file : sym.range.resolved_path,
                                          path, ar.context.root_dir)) {
                        continue;
                    }
                    if (!first) res << ",";
                    first = false;
                    write_lsp_doc_symbol(res, sym);
                }
                res << "]";
                send_response(id, res.str());
                continue;
            }

            if (method == "textDocument/definition") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                const JsonValue *pos = params ? params->get("position") : nullptr;
                if (!td || !pos) {
                    send_error(id, -32602, "Missing textDocument or position");
                    continue;
                }
                const std::string uri = td->get_str("uri");
                const std::string path = file_uri_to_path(uri);
                const std::size_t line = static_cast<std::size_t>(std::max(0LL, pos->get_int("line")));
                const std::size_t character = static_cast<std::size_t>(std::max(0LL, pos->get_int("character")));
                const AnalysisResult ar = run_analysis_for_path(path);
                const DefinitionQueryResult dq = g_position_utf8 ? query_definition(ar, path, line + 1, character + 1)
                                                                 : query_definition_lsp(ar, path, line, character);
                if (!dq.found || !dq.target_symbol.has_value()) {
                    send_response(id, "null");
                    continue;
                }
                const SourceRange &def_range = dq.target_symbol->selection_range;
                const std::string target_file = def_range.resolved_path.empty() ? def_range.file : def_range.resolved_path;
                const std::string target_uri = uri_for_path(target_file);
                std::ostringstream res;
                res << "{\"uri\":\"" << json_escape_str(target_uri) << "\",\"range\":" << format_lsp_range(def_range) << "}";
                send_response(id, res.str());
                continue;
            }

            if (method == "textDocument/hover") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                const JsonValue *pos = params ? params->get("position") : nullptr;
                if (!td || !pos) {
                    send_error(id, -32602, "Missing textDocument or position");
                    continue;
                }
                const std::string uri = td->get_str("uri");
                const std::string path = file_uri_to_path(uri);
                const std::size_t line = static_cast<std::size_t>(std::max(0LL, pos->get_int("line")));
                const std::size_t character = static_cast<std::size_t>(std::max(0LL, pos->get_int("character")));
                const AnalysisResult ar = run_analysis_for_path(path);
                const HoverQueryResult hq = g_position_utf8 ? query_hover(ar, path, line + 1, character + 1)
                                                            : query_hover_lsp(ar, path, line, character);
                if (!hq.found) {
                    send_response(id, "null");
                    continue;
                }
                std::ostringstream res;
                res << "{\"contents\":{\"kind\":\"markdown\",\"value\":\"" << json_escape_str(hq.markdown)
                    << "\"},\"range\":" << format_lsp_range(hq.range) << "}";
                send_response(id, res.str());
                continue;
            }

            if (method == "baglang/context") {
                const JsonValue *td = params ? params->get("textDocument") : nullptr;
                const std::string uri = td ? td->get_str("uri") : "";
                const std::string path = uri.empty() ? "" : file_uri_to_path(uri);
                const AnalysisResult ar = run_analysis_for_path(path);
                send_response(id, format_context_json(ar.context, g_position_utf8));
                continue;
            }

            if (id) {
                send_error(id, -32601, "Method not found: " + method);
            }
        } catch (const std::exception &e) {  // no request may take the session down with it
            std::fprintf(stderr, "bagc lsp: request failed: %s\n", e.what());
            if (id) send_error(id, -32603, "Internal error");
        }
    }
    return shutdown_requested ? 0 : 1;
}

}  // namespace bag
