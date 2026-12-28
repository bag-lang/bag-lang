// Supplement S2: project context manifest loader and reversible source composition.
#include "project.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <utility>

#include "ast.hpp"
#include "json.hpp"
#include "lexer.hpp"
#include "platform.hpp"
#include "sha256.hpp"

namespace bag {
namespace {

std::vector<std::size_t> build_line_offsets(std::string_view bytes) {
    std::vector<std::size_t> offsets{0};
    for (std::size_t i = 0; i < bytes.size(); i++) {
        if (bytes[i] == '\n') offsets.push_back(i + 1);
    }
    return offsets;
}

// Counts UTF-16 code units in [line_start, target_byte) within `bytes`.
// For printable ASCII (all valid B1–B8 sources), 1 byte == 1 UTF-16 unit.
// For UTF-8 sequences in comments or invalid lexical fixtures, 4-byte UTF-8
// astral codepoints count as 2 UTF-16 code units (a surrogate pair).
std::size_t count_utf16_units(std::string_view bytes, std::size_t line_start, std::size_t target_byte) {
    std::size_t units = 0;
    std::size_t i = line_start;
    const std::size_t end = std::min(target_byte, bytes.size());
    while (i < end) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c < 0x80) {
            units += 1;
            i += 1;
        } else if (c >= 0xC2 && c <= 0xDF && i + 2 <= end) {
            units += 1;
            i += 2;
        } else if (c >= 0xE0 && c <= 0xEF && i + 3 <= end) {
            units += 1;
            i += 3;
        } else if (c >= 0xF0 && c <= 0xF4 && i + 4 <= end) {
            units += 2;  // UTF-16 surrogate pair
            i += 4;
        } else {
            units += 1;
            i += 1;
        }
    }
    return units;
}

std::size_t utf16_to_byte_offset_in_line(std::string_view bytes, std::size_t line_start, std::size_t line_end,
                                         std::size_t want_utf16) {
    std::size_t units = 0;
    std::size_t i = line_start;
    while (i < line_end && units < want_utf16) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c == '\r' || c == '\n') break;
        if (c < 0x80) {
            units += 1;
            i += 1;
        } else if (c >= 0xC2 && c <= 0xDF && i + 2 <= line_end) {
            units += 1;
            i += 2;
        } else if (c >= 0xE0 && c <= 0xEF && i + 3 <= line_end) {
            units += 1;
            i += 3;
        } else if (c >= 0xF0 && c <= 0xF4 && i + 4 <= line_end) {
            if (units + 2 > want_utf16) break;
            units += 2;
            i += 4;
        } else {
            units += 1;
            i += 1;
        }
    }
    return i;
}

unsigned service_bit(std::string_view s) {
    if (s == "files") return kServiceFiles;
    if (s == "clock") return kServiceClock;
    if (s == "console") return kServiceConsole;
    if (s == "window") return kServiceWindow;
    if (s == "foreign") return kServiceForeign;
    return 0;
}

bool parse_target_obj(const std::string &name, const JsonValue &obj, const std::string &default_profile,
                      ProjectTarget &out, std::string &err) {
    if (obj.kind != JsonValue::Kind::Object) {
        err = "target '" + name + "' must be a JSON object";
        return false;
    }
    out.name = name;
    out.profile = default_profile;
    if (const auto *d = obj.get("description"); d && d->kind == JsonValue::Kind::String) out.description = d->str_val;
    if (const auto *p = obj.get("profile"); p && p->kind == JsonValue::Kind::String) out.profile = p->str_val;
    if (const auto *ep = obj.get("entrypoint"); ep && ep->kind == JsonValue::Kind::String) out.entrypoint = ep->str_val;
    if (const auto *er = obj.get("entrypoint_required"); er && er->kind == JsonValue::Kind::Bool)
        out.entrypoint_required = er->bool_val;
    if (const auto *rm = obj.get("require_main"); rm && rm->kind == JsonValue::Kind::Bool)
        out.entrypoint_required = rm->bool_val;
    if (const auto *sl = obj.get("include_sys_library"); sl && sl->kind == JsonValue::Kind::Bool)
        out.include_sys_library = sl->bool_val;
    if (const auto *lib = obj.get("library"); lib && lib->kind == JsonValue::Kind::Bool)
        out.library = lib->bool_val;
    if (const auto *fa = obj.get("ffi_allow")) {
        if (fa->kind != JsonValue::Kind::Array) {
            err = "'ffi_allow' in target '" + name + "' must be an array of symbol names";
            return false;
        }
        for (const auto &item : fa->arr_val) {
            if (item.kind != JsonValue::Kind::String || item.str_val.empty()) {
                err = "every entry in 'ffi_allow' of target '" + name + "' must be a non-empty string";
                return false;
            }
            out.ffi_allow.push_back(item.str_val);
        }
    }
    if (const auto *al = obj.get("allow")) {
        if (al->kind != JsonValue::Kind::Array) {
            err = "'allow' in target '" + name + "' must be an array of service names";
            return false;
        }
        for (const auto &item : al->arr_val) {
            if (item.kind != JsonValue::Kind::String || service_bit(item.str_val) == 0) {
                err = "unknown host service in 'allow' of target '" + name + "'";
                return false;
            }
            out.allow.push_back(item.str_val);
        }
    }
    if (const auto *en = obj.get("entry"); en && en->kind == JsonValue::Kind::String) out.entry = en->str_val;
    if (const auto *mp = obj.get("module_path")) {
        if (mp->kind != JsonValue::Kind::Array) {
            err = "'module_path' in target '" + name + "' must be an array of directories";
            return false;
        }
        for (const auto &item : mp->arr_val) {
            if (item.kind != JsonValue::Kind::String || item.str_val.empty()) {
                err = "every entry in 'module_path' of target '" + name + "' must be a non-empty string";
                return false;
            }
            out.module_path.push_back(item.str_val);
        }
    }
    const auto *srcs = obj.get("sources");
    if (!out.entry.empty()) {
        if (srcs) {
            err = "target '" + name + "' has both 'entry' and 'sources'";
            return false;
        }
        return true;
    }
    if (!srcs || srcs->kind != JsonValue::Kind::Array || srcs->arr_val.empty()) {
        err = "target '" + name + "' must have a non-empty 'sources' array or an 'entry'";
        return false;
    }
    for (const auto &item : srcs->arr_val) {
        if (item.kind != JsonValue::Kind::String || item.str_val.empty()) {
            err = "every entry in 'sources' of target '" + name + "' must be a non-empty string";
            return false;
        }
        out.sources.push_back(item.str_val);
    }
    return true;
}

std::string find_repo_root(std::string_view start_dir) {
    std::string cur = normalize_path(start_dir);
    if (cur.empty()) cur = normalize_path(platform::current_dir());
    for (int depth = 0; depth < 10 && !cur.empty(); depth++) {
        const std::string sys0 = join_path(cur, "lib/sys/00-sys.bag");
        if (platform::kind_of(sys0) == platform::Kind::file) return cur;
        const std::string p = parent_dir(cur);
        if (p == cur || p.empty()) break;
        cur = p;
    }
    return "";
}

}  // namespace

std::string normalize_path(std::string_view path) {
    std::string s(path);
    for (char &c : s) {
        if (c == '\\') c = '/';
    }
    std::string prefix;
    std::size_t idx = 0;
    if (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':') {
        prefix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[0]))));
        prefix.push_back(':');
        idx = 2;
        if (idx < s.size() && s[idx] == '/') {
            prefix.push_back('/');
            idx++;
        }
    } else if (s.size() >= 2 && s[0] == '/' && s[1] == '/' && (s.size() == 2 || s[2] != '/')) {
        // Preserve UNC / network-authority prefix (//server/share/...).
        prefix = "//";
        idx = 2;
    } else if (!s.empty() && s[0] == '/') {
        prefix = "/";
        idx = 1;
    }
    std::vector<std::string> parts;
    while (idx <= s.size()) {
        const std::size_t slash = s.find('/', idx);
        const std::size_t end = slash == std::string::npos ? s.size() : slash;
        const std::string part = s.substr(idx, end - idx);
        if (!part.empty() && part != ".") {
            if (part == "..") {
                if (!parts.empty() && parts.back() != "..") {
                    parts.pop_back();
                } else if (prefix.empty()) {
                    parts.push_back(part);
                }
            } else {
                parts.push_back(part);
            }
        }
        if (slash == std::string::npos) break;
        idx = slash + 1;
    }
    std::string out = prefix;
    for (std::size_t i = 0; i < parts.size(); i++) {
        if (i > 0) out.push_back('/');
        out += parts[i];
    }
    return out.empty() ? "." : out;
}

std::string parent_dir(std::string_view path) {
    const std::string norm = normalize_path(path);
    const std::size_t slash = norm.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    if (slash == 1 && norm.size() >= 2 && norm[0] == '/' && norm[1] == '/') return "//";
    if (slash == 2 && norm.size() >= 3 && norm[1] == ':') return norm.substr(0, 3);
    return norm.substr(0, slash);
}

std::string join_path(std::string_view base, std::string_view rel) {
    if (rel.empty()) return normalize_path(base);
    if (platform::is_absolute(std::string(rel))) return normalize_path(rel);
    if (base.empty() || base == ".") return normalize_path(rel);
    std::string b(base);
    if (b.back() != '/' && b.back() != '\\') b.push_back('/');
    b.append(rel);
    return normalize_path(b);
}

bool same_source_file(std::string_view a, std::string_view b, std::string_view root) {
    if (a.empty() || b.empty()) return false;
    const std::string na = normalize_path(a);
    const std::string nb = normalize_path(b);
    if (na == nb) return true;
    const std::string cwd = normalize_path(platform::current_dir());
    const std::string ra = platform::is_absolute(std::string(a)) ? na : join_path(root.empty() ? cwd : root, na);
    const std::string rb = platform::is_absolute(std::string(b)) ? nb : join_path(root.empty() ? cwd : root, nb);
    if (ra == rb) return true;
    const std::string ca = platform::is_absolute(std::string(a)) ? na : join_path(cwd, na);
    const std::string cb = platform::is_absolute(std::string(b)) ? nb : join_path(cwd, nb);
    if (ca == cb || ca == rb || ra == cb) return true;
    return false;
}

bool load_project_manifest(const std::string &manifest_path, ProjectManifest &out, std::string &err) {
    // Enforce the JSON size bound before reading the whole file into memory (A3-M01).
    {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(std::filesystem::path(manifest_path), ec);
        if (!ec && sz > kMaxJsonBytes) {
            err = manifest_path + ": JSON input exceeds size limit";
            return false;
        }
    }
    std::string bytes;
    if (!platform::read_file(manifest_path, bytes)) {
        err = "cannot read project manifest '" + manifest_path + "'";
        return false;
    }
    JsonValue root_val;
    if (!parse_json(bytes, root_val, &err)) {
        err = manifest_path + ": " + err;
        return false;
    }
    if (root_val.kind != JsonValue::Kind::Object) {
        err = manifest_path + ": root must be a JSON object";
        return false;
    }
    out = ProjectManifest{};
    out.manifest_path = normalize_path(manifest_path);
    const std::string manifest_dir = parent_dir(out.manifest_path);

    if (const auto *sv = root_val.get("schema_version") ? root_val.get("schema_version") : root_val.get("schema")) {
        if (sv->kind != JsonValue::Kind::String || sv->str_val != "bag-project-v1") {
            err = manifest_path + ": unsupported or missing schema_version (expected 'bag-project-v1')";
            return false;
        }
        out.schema_version = sv->str_val;
    }
    if (const auto *nm = root_val.get("name"); nm && nm->kind == JsonValue::Kind::String) {
        out.name = nm->str_val;
    } else {
        out.name = "project";
    }
    std::string rel_root = ".";
    if (const auto *rt = root_val.get("root"); rt && rt->kind == JsonValue::Kind::String) {
        rel_root = rt->str_val;
    }
    out.root = join_path(manifest_dir, rel_root);

    std::string default_profile = "b8-core";
    if (const auto *pr = root_val.get("profile"); pr && pr->kind == JsonValue::Kind::String) {
        default_profile = pr->str_val;
    }

    if (const auto *targets = root_val.get("targets")) {
        if (targets->kind == JsonValue::Kind::Object && !targets->obj_val.empty()) {
            for (const auto &[tname, tobj] : targets->obj_val) {
                ProjectTarget t;
                if (!parse_target_obj(tname, tobj, default_profile, t, err)) {
                    err = manifest_path + ": " + err;
                    return false;
                }
                out.targets.push_back(std::move(t));
            }
        } else if (targets->kind == JsonValue::Kind::Array && !targets->arr_val.empty()) {
            for (const auto &tobj : targets->arr_val) {
                const auto *tn = tobj.get("name");
                if (!tn || tn->kind != JsonValue::Kind::String || tn->str_val.empty()) {
                    err = manifest_path + ": each target in 'targets' array must have a 'name' string";
                    return false;
                }
                ProjectTarget t;
                if (!parse_target_obj(tn->str_val, tobj, default_profile, t, err)) {
                    err = manifest_path + ": " + err;
                    return false;
                }
                out.targets.push_back(std::move(t));
            }
        } else {
            err = manifest_path + ": 'targets' must be a non-empty object or array";
            return false;
        }
        if (const auto *dt = root_val.get("default_target"); dt && dt->kind == JsonValue::Kind::String) {
            out.default_target = dt->str_val;
        } else {
            out.default_target = out.targets.front().name;
        }
    } else if (root_val.get("sources")) {
        ProjectTarget t;
        if (!parse_target_obj("default", root_val, default_profile, t, err)) {
            err = manifest_path + ": " + err;
            return false;
        }
        out.default_target = "default";
        out.targets.push_back(std::move(t));
    } else {
        err = manifest_path + ": manifest must define either 'targets' or 'sources'";
        return false;
    }
    return true;
}

std::optional<std::string> discover_project_manifest(std::string_view file_or_dir) {
    std::string start = normalize_path(file_or_dir);
    if (start.empty() || start == ".") {
        start = normalize_path(platform::current_dir());
    } else if (!platform::is_absolute(start)) {
        start = join_path(platform::current_dir(), start);
    }
    if (platform::kind_of(start) == platform::Kind::file) {
        start = parent_dir(start);
    }
    std::string cur = start;
    for (int depth = 0; depth < 8 && !cur.empty(); depth++) {
        const std::string candidate = join_path(cur, "bag-project.json");
        if (platform::kind_of(candidate) == platform::Kind::file) return candidate;
        const std::string p = parent_dir(cur);
        if (p == cur || p.empty()) break;
        cur = p;
    }
    return std::nullopt;
}

const SourceSegment *ComposedContext::find_segment(std::string_view file) const {
    if (file.empty()) return has_focus_segment && focus_segment_index < segments.size() ? &segments[focus_segment_index] : nullptr;
    for (const SourceSegment &seg : segments) {
        if (same_source_file(file, seg.resolved_path, root_dir) || same_source_file(file, seg.path, root_dir)) {
            return &seg;
        }
    }
    return nullptr;
}

SourceLocation ComposedContext::composed_to_original(std::size_t composed_byte_offset) const {
    SourceLocation loc;
    if (segments.empty()) return loc;
    std::size_t seg_idx = segments.size() - 1;
    for (std::size_t i = 0; i < segments.size(); i++) {
        const std::size_t seg_limit = segments[i].composed_byte_end + (segments[i].injected_trailing_newline ? 1u : 0u);
        if (composed_byte_offset < seg_limit || i + 1 == segments.size()) {
            seg_idx = i;
            break;
        }
    }
    // A module program's flat text: through the elaborator's map (MODULES §5).
    const ModuleMapEntry *mapped = nullptr;
    const ModuleMapEntry *mapped_next = nullptr;
    if (!elaboration.map.empty() && composed_byte_offset < elaboration.flat.size()) {
        const auto after = std::upper_bound(elaboration.map.begin(), elaboration.map.end(), composed_byte_offset,
                                            [](std::size_t at, const ModuleMapEntry &e) { return at < e.flat_offset; });
        if (after != elaboration.map.begin()) {
            mapped = &*(after - 1);
            if (after != elaboration.map.end() && after->file == mapped->file) mapped_next = &*after;
            seg_idx = mapped->file;
        }
    }
    // Before any entry: a whole-program diagnostic such as T009, which belongs to the root (MODULES §7.3).
    const bool before_first = mapped == nullptr && !elaboration.map.empty() && composed_byte_offset < elaboration.flat.size();
    if (before_first) seg_idx = elaboration.files.size() - 1;
    // End of the flat text when no host-service library follows it: the root is last in flat order
    // (MODULES §5.2), so EOF of the flat text is EOF of the root file (MODULES §7.3; W4, D-23).
    const bool at_flat_eof = !elaboration.map.empty() && composed_byte_offset >= elaboration.flat.size() &&
                             segments.size() == elaboration.files.size();
    if (at_flat_eof) {
        seg_idx = elaboration.files.size() - 1;
        for (std::size_t k = 0; k < elaboration.files.size(); k++) {
            if (elaboration.files[k].name == "main") {
                seg_idx = k;
                break;
            }
        }
    }
    const SourceSegment &seg = segments[seg_idx];
    loc.segment_index = seg_idx;
    loc.file = seg.path;
    loc.resolved_path = seg.resolved_path;
    if (before_first) {
        loc.composed_byte_offset = composed_byte_offset;
        loc.byte_offset = 0;
    } else if (at_flat_eof) {
        loc.composed_byte_offset = elaboration.flat.size();
        loc.byte_offset = seg.byte_length;
    } else if (mapped != nullptr) {
        loc.composed_byte_offset = composed_byte_offset;
        loc.byte_offset = mapped->offset + (composed_byte_offset - mapped->flat_offset);
        if (mapped_next != nullptr && loc.byte_offset > mapped_next->offset) loc.byte_offset = mapped_next->offset;
    } else {
        const std::size_t clamped_composed = std::min(composed_byte_offset, seg.composed_byte_end);
        loc.composed_byte_offset = clamped_composed;
        loc.byte_offset = clamped_composed >= seg.composed_byte_start ? (clamped_composed - seg.composed_byte_start) : 0;
    }
    if (loc.byte_offset > seg.byte_length) loc.byte_offset = seg.byte_length;

    const auto it = std::upper_bound(seg.line_offsets.begin(), seg.line_offsets.end(), loc.byte_offset);
    const std::size_t line_idx = it == seg.line_offsets.begin() ? 0 : static_cast<std::size_t>((it - seg.line_offsets.begin()) - 1);
    const std::size_t line_start = seg.line_offsets.empty() ? 0 : seg.line_offsets[line_idx];
    loc.line = line_idx + 1;
    loc.column = (loc.byte_offset - line_start) + 1;
    loc.lsp_line = line_idx;
    loc.lsp_character = count_utf16_units(seg.bytes, line_start, loc.byte_offset);
    loc.composed_line = seg.composed_line_start + line_idx;
    loc.composed_column = loc.column;
    return loc;
}

SourceRange ComposedContext::composed_span_to_original(const Span &span) const {
    SourceRange r;
    if (segments.empty()) return r;
    const SourceLocation start_loc = composed_to_original(span.begin);
    std::size_t end_composed = span.end >= span.begin ? span.end : span.begin;
    SourceLocation end_loc = composed_to_original(end_composed);
    // Keep a single token/node range inside its starting file segment if end landed on segment boundary.
    if (end_loc.segment_index != start_loc.segment_index) {
        const SourceSegment &sseg = segments[start_loc.segment_index];
        end_loc.segment_index = start_loc.segment_index;
        end_loc.file = sseg.path;
        end_loc.resolved_path = sseg.resolved_path;
        end_loc.composed_byte_offset = sseg.composed_byte_end;
        end_loc.byte_offset = sseg.byte_length;
        const auto it = std::upper_bound(sseg.line_offsets.begin(), sseg.line_offsets.end(), end_loc.byte_offset);
        const std::size_t line_idx = it == sseg.line_offsets.begin() ? 0 : static_cast<std::size_t>((it - sseg.line_offsets.begin()) - 1);
        const std::size_t line_start = sseg.line_offsets.empty() ? 0 : sseg.line_offsets[line_idx];
        end_loc.line = line_idx + 1;
        end_loc.column = (end_loc.byte_offset - line_start) + 1;
        end_loc.lsp_line = line_idx;
        end_loc.lsp_character = count_utf16_units(sseg.bytes, line_start, end_loc.byte_offset);
        end_loc.composed_line = sseg.composed_line_start + line_idx;
        end_loc.composed_column = end_loc.column;
    }
    r.segment_index = start_loc.segment_index;
    r.file = start_loc.file;
    r.resolved_path = start_loc.resolved_path;
    r.byte_start = start_loc.byte_offset;
    r.byte_end = end_loc.byte_offset;
    r.start = Pos{start_loc.line, start_loc.column};
    r.end = Pos{end_loc.line, end_loc.column};
    r.lsp_start_line = start_loc.lsp_line;
    r.lsp_start_character = start_loc.lsp_character;
    r.lsp_end_line = end_loc.lsp_line;
    r.lsp_end_character = end_loc.lsp_character;
    r.composed_byte_start = start_loc.composed_byte_offset;
    r.composed_byte_end = end_loc.composed_byte_offset;
    return r;
}

std::size_t ComposedContext::segment_to_composed(const SourceSegment &seg, std::size_t original_byte) const {
    if (elaboration.map.empty() || seg.index >= elaboration.files.size()) return seg.composed_byte_start + original_byte;
    const ModuleMapEntry *best = nullptr;
    const ModuleMapEntry *next = nullptr;
    for (const ModuleMapEntry &e : elaboration.map) {
        if (e.file != seg.index) continue;
        if (e.offset > original_byte) {
            next = &e;
            break;
        }
        best = &e;
    }
    if (best == nullptr) return seg.composed_byte_start;
    std::size_t at = best->flat_offset + (original_byte - best->offset);
    // Inside a replaced name, whose two spellings differ in length: stay inside it.
    if (next != nullptr && at >= next->flat_offset) at = next->flat_offset > best->flat_offset ? next->flat_offset - 1 : best->flat_offset;
    return at;
}

SourceRange ComposedContext::original_span_to_range(const SourceSegment &seg, const Span &span) const {
    SourceRange r;
    r.segment_index = seg.index;
    r.file = seg.path;
    r.resolved_path = seg.resolved_path;
    const auto place = [&](std::size_t byte, Pos &pos, std::size_t &lsp_line, std::size_t &lsp_char) {
        const auto it = std::upper_bound(seg.line_offsets.begin(), seg.line_offsets.end(), byte);
        const std::size_t line_idx = it == seg.line_offsets.begin() ? 0 : static_cast<std::size_t>((it - seg.line_offsets.begin()) - 1);
        const std::size_t line_start = seg.line_offsets.empty() ? 0 : seg.line_offsets[line_idx];
        pos = Pos{line_idx + 1, byte - line_start + 1};
        lsp_line = line_idx;
        lsp_char = count_utf16_units(seg.bytes, line_start, byte);
    };
    r.byte_start = std::min(span.begin, seg.byte_length);
    r.byte_end = std::min(std::max(span.begin, span.end), seg.byte_length);
    place(r.byte_start, r.start, r.lsp_start_line, r.lsp_start_character);
    place(r.byte_end, r.end, r.lsp_end_line, r.lsp_end_character);
    return r;
}

std::optional<SourceLocation> ComposedContext::original_to_composed(
    std::string_view file, std::size_t line_1based, std::size_t col_1based) const {
    const SourceSegment *seg = find_segment(file);
    if (!seg || line_1based == 0 || col_1based == 0) return std::nullopt;
    if (line_1based > seg->line_offsets.size()) return std::nullopt;
    const std::size_t line_idx = line_1based - 1;
    const std::size_t line_start = seg->line_offsets[line_idx];
    const std::size_t line_end = (line_idx + 1 < seg->line_offsets.size())
                                     ? (seg->line_offsets[line_idx + 1] - 1)
                                     : seg->byte_length;
    const std::size_t max_col = (line_end - line_start) + 1;
    if (col_1based > max_col) return std::nullopt;
    const std::size_t orig_byte = line_start + (col_1based - 1);
    return composed_to_original(segment_to_composed(*seg, orig_byte));
}

std::optional<SourceLocation> ComposedContext::lsp_to_original(
    std::string_view file, std::size_t lsp_line_0based, std::size_t lsp_char_0based) const {
    const SourceSegment *seg = find_segment(file);
    if (!seg || lsp_line_0based >= seg->line_offsets.size()) return std::nullopt;
    const std::size_t line_start = seg->line_offsets[lsp_line_0based];
    const std::size_t line_end = (lsp_line_0based + 1 < seg->line_offsets.size())
                                     ? (seg->line_offsets[lsp_line_0based + 1] - 1)
                                     : seg->byte_length;
    const std::size_t orig_byte = utf16_to_byte_offset_in_line(seg->bytes, line_start, line_end, lsp_char_0based);
    return composed_to_original(segment_to_composed(*seg, orig_byte));
}

namespace {

// A manifest is project data, and `--project auto` finds one by walking up from any
// opened file, so its sources may not reach outside its root, by `..` or by a link.
bool inside_root(const std::string &root, const std::string &source) {
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::weakly_canonical(root, ec);
    if (ec) return false;
    const std::filesystem::path full = std::filesystem::weakly_canonical(base / source, ec);
    if (ec) return false;
    const std::filesystem::path rel = full.lexically_relative(base);
    return !rel.empty() && *rel.begin() != "..";
}

// A read that prefers an editor's unsaved buffer.
ModuleReader buffer_reader(const ContextOptions &opts, const std::string &root) {
    return [&opts, root](const std::string &path, std::string &bytes) {
        for (const auto &[ov_path, ov_bytes] : opts.buffer_overrides) {
            if (same_source_file(ov_path, path, root)) {
                bytes = ov_bytes;
                return true;
            }
        }
        return platform::kind_of(path) == platform::Kind::file && platform::read_file(path, bytes);
    };
}

std::vector<std::string> target_search(const ProjectManifest &manifest, const ProjectTarget &t) {
    std::vector<std::string> out;
    for (const std::string &d : t.module_path) out.push_back(join_path(manifest.root, d));
    return out;
}

// The effective module search list of a target: its manifest module_path, then the command line's
// --module-path entries (which also carry an installed tool's lib/), in the order
// build_composed_context uses for the chosen target. Target membership and the chosen target's
// elaboration must search the same list, or a file reached only through the extra list is not
// recognised as a member (CI-R2 WP-B4, LSP-D2).
std::vector<std::string> effective_search(const ProjectManifest &manifest, const ProjectTarget &t, const ContextOptions &opts) {
    std::vector<std::string> out = target_search(manifest, t);
    out.insert(out.end(), opts.module_path.begin(), opts.module_path.end());
    return out;
}

// The path a segment's bytes were read from. ModuleReader opens a relative path against the
// current directory (platform::read_file), so a relative module path (one found through a
// cwd-relative --module-path) resolves there, not against the project root (CI-R2 WP-B4).
std::string read_location(const std::string &path) {
    return platform::is_absolute(path) ? normalize_path(path) : join_path(normalize_path(platform::current_dir()), path);
}

// Whether a module program's target reaches `file`: its entry, or a module it loads.
bool module_target_has(const ProjectManifest &manifest, const ProjectTarget &t, const std::string &file, const ContextOptions &opts) {
    const std::string entry = join_path(manifest.root, t.entry);
    if (same_source_file(file, entry, manifest.root)) return true;
    SourceFile src;
    src.path = entry;
    const ModuleReader reader = buffer_reader(opts, manifest.root);
    if (!reader(entry, src.bytes)) return false;
    const std::string profile = opts.profile_override.empty() ? t.profile : opts.profile_override;
    const Elaboration e = elaborate(src, effective_search(manifest, t, opts), reader, profile == "general");
    for (const ModuleFile &f : e.files) {
        if (same_source_file(file, f.path, manifest.root)) return true;
    }
    return false;
}

bool target_has_file(const ProjectManifest &manifest, const ProjectTarget &t, const std::string &file, const ContextOptions &opts) {
    if (!t.entry.empty()) return module_target_has(manifest, t, file, opts);
    for (const std::string &s : t.sources) {
        if (same_source_file(file, join_path(manifest.root, s), manifest.root)) return true;
    }
    return false;
}

bool manifest_lists(const ProjectManifest &manifest, const std::string &file, const ContextOptions &opts) {
    for (const ProjectTarget &t : manifest.targets) {
        if (target_has_file(manifest, t, file, opts)) return true;
    }
    return false;
}

// The segments of an elaboration, in flat order. Returns the flat text. Each segment covers the
// flat text from its first map entry, after its `// module` line.
std::string module_segments(ComposedContext &ctx, const Elaboration &e, const ContextOptions &opts) {
    for (std::size_t k = 0; k < e.files.size(); k++) {
        const ModuleFile &f = e.files[k];
        SourceSegment seg;
        seg.index = k;
        seg.path = normalize_path(f.path);
        seg.resolved_path = read_location(f.path);
        for (const auto &[ov_path, ov_bytes] : opts.buffer_overrides) {
            (void)ov_bytes;
            if (same_source_file(ov_path, seg.resolved_path, ctx.root_dir) ||
                same_source_file(ov_path, seg.path, ctx.root_dir)) {
                seg.is_override = true;
                break;
            }
        }
        seg.bytes = f.bytes;
        seg.byte_length = seg.bytes.size();
        seg.exceeds_max_source_bytes = seg.byte_length > kMaxSourceBytes;
        seg.sha256 = sha256_hex(seg.bytes);
        seg.line_offsets = build_line_offsets(seg.bytes);
        seg.line_count = seg.line_offsets.size();
        for (const ModuleMapEntry &m : e.map) {
            if (m.file == k) {
                seg.composed_byte_start = m.flat_offset;
                seg.composed_line_start = m.flat_line;
                break;
            }
        }
        seg.composed_byte_end = seg.composed_byte_start;
        for (const ModuleMapEntry &m : e.map) {
            if (m.file == k && m.flat_offset > seg.composed_byte_end) seg.composed_byte_end = m.flat_offset;
        }
        seg.composed_line_end = seg.composed_line_start + (seg.line_count > 0 ? seg.line_count - 1 : 0);
        ctx.segments.push_back(std::move(seg));
    }
    for (std::size_t k = 0; k < ctx.segments.size(); k++) {
        if (k + 1 < ctx.segments.size()) {
            const std::size_t header_len = std::string("// module ").size() + e.files[k + 1].name.size() + 1;
            const std::size_t next_start = ctx.segments[k + 1].composed_byte_start;
            ctx.segments[k].composed_byte_end = next_start >= header_len ? (next_start - header_len) : next_start;
        } else {
            ctx.segments[k].composed_byte_end = e.flat.size();
        }
    }
    return e.flat;
}

// A context holding only what a failed elaboration can show: the file it failed in, and the focus.
void module_error_context(ComposedContext &ctx, const Elaboration &e, const ModuleReader &reader) {
    ctx.module_error = e.error;
    ctx.module_error_path = e.error_path;
    ctx.module_error_module = e.error_module;
    for (const std::string &path : {e.error_path, ctx.focus_file}) {
        if (path.empty() || (!ctx.segments.empty() && same_source_file(path, ctx.segments[0].resolved_path, ctx.root_dir))) continue;
        SourceSegment seg;
        seg.index = ctx.segments.size();
        seg.path = normalize_path(path);
        seg.resolved_path = read_location(path);
        if (!reader(path, seg.bytes)) continue;
        seg.byte_length = seg.bytes.size();
        seg.sha256 = sha256_hex(seg.bytes);
        seg.line_offsets = build_line_offsets(seg.bytes);
        seg.line_count = seg.line_offsets.size();
        ctx.segments.push_back(std::move(seg));
    }
    ctx.composed_source.path = e.error_path;
    ctx.composed_sha256 = sha256_hex(ctx.composed_source.bytes);
    if (!ctx.segments.empty() && !ctx.has_focus_segment) {
        ctx.focus_segment_index = ctx.segments.size() - 1;
        ctx.has_focus_segment = true;
    }
    ctx.ok = true;
}

}  // namespace

ComposedContext build_composed_context(const ContextOptions &opts) {
    ComposedContext ctx;
    if (!opts.profile_override.empty()) ctx.profile = opts.profile_override;
    ctx.focus_file = opts.focus_file.empty() ? "" : normalize_path(opts.focus_file);

    std::string manifest_file = opts.manifest_path;
    const bool explicit_manifest = !manifest_file.empty() && manifest_file != "auto" && manifest_file != "none";
    if (manifest_file == "none") {
        manifest_file.clear();
    } else if ((manifest_file.empty() || manifest_file == "auto") && opts.extra_sources.empty()) {
        const auto found = discover_project_manifest(opts.focus_file.empty() ? "." : opts.focus_file);
        manifest_file = found ? *found : "";
    }
    ctx.syntax_only = opts.syntax_only;

    std::vector<std::pair<std::string, bool>> ordered_files;  // (path, is_sys_lib)
    bool include_sys_lib = true;
    std::string module_entry;                 // a module program: its entry file
    std::vector<std::string> module_search;   // and its search list after the entry's directory

    if (!manifest_file.empty()) {
        ProjectManifest manifest;
        std::string err;
        if (!load_project_manifest(manifest_file, manifest, err)) {
            ctx.error_message = err;
            return ctx;
        }
        // A manifest found by searching upward only speaks for the files it lists. One named with
        // --project was chosen by the user, so a file it does not list is a context error, not a
        // silent fall back to analysing the file alone (CLI-AND-PROJECT-CONTEXT §4.2; W4, D-36).
        if (opts.target_name.empty() && !ctx.focus_file.empty() && !manifest_lists(manifest, ctx.focus_file, opts)) {
            if (explicit_manifest) {
                ctx.error_message = "'" + opts.focus_file + "' is not a source of any target of manifest '" +
                                    manifest.manifest_path + "'";
                return ctx;
            }
            ContextOptions lone = opts;
            lone.manifest_path = "none";
            return build_composed_context(lone);
        }
        ctx.is_project = true;
        ctx.schema_version = manifest.schema_version;
        ctx.project_name = manifest.name;
        ctx.manifest_path = manifest.manifest_path;
        ctx.root_dir = manifest.root;

        const ProjectTarget *chosen = nullptr;
        if (!opts.target_name.empty()) {
            for (const ProjectTarget &t : manifest.targets) {
                if (t.name == opts.target_name) {
                    chosen = &t;
                    break;
                }
            }
            if (!chosen) {
                ctx.error_message = "unknown target '" + opts.target_name + "' in manifest '" + manifest.manifest_path + "'";
                return ctx;
            }
        } else if (!ctx.focus_file.empty()) {
            // Prefer default_target if it contains focus_file, otherwise first target containing focus_file.
            const ProjectTarget *def_target = nullptr;
            for (const ProjectTarget &t : manifest.targets) {
                if (t.name == manifest.default_target) def_target = &t;
            }
            auto target_has_focus = [&](const ProjectTarget &t) { return target_has_file(manifest, t, ctx.focus_file, opts); };
            if (def_target && target_has_focus(*def_target)) {
                chosen = def_target;
            } else {
                for (const ProjectTarget &t : manifest.targets) {
                    if (target_has_focus(t)) {
                        chosen = &t;
                        break;
                    }
                }
                if (!chosen) chosen = def_target ? def_target : &manifest.targets.front();
            }
        } else {
            for (const ProjectTarget &t : manifest.targets) {
                if (t.name == manifest.default_target) {
                    chosen = &t;
                    break;
                }
            }
            if (!chosen) chosen = &manifest.targets.front();
        }

        ctx.target_name = chosen->name;
        ctx.profile = opts.profile_override.empty() ? chosen->profile : opts.profile_override;
        ctx.entrypoint = chosen->entrypoint;
        ctx.entrypoint_required = chosen->entrypoint_required && !chosen->library;
        ctx.library_mode = chosen->library;
        ctx.ffi_allow = chosen->ffi_allow;
        include_sys_lib = chosen->include_sys_library;
        for (const std::string &s : chosen->allow) {
            const unsigned bit = service_bit(s);
            if (bit && !(ctx.allowed_mask & bit)) {
                ctx.allowed_mask |= bit;
                ctx.allowed_services.push_back(s);
            }
        }
        for (const std::string &s : chosen->sources) {
            if (!inside_root(manifest.root, s)) {
                ctx.error_message = "manifest source '" + s + "' is outside the project root '" + manifest.root + "'";
                return ctx;
            }
            ordered_files.emplace_back(s, false);
        }
        if (!chosen->entry.empty()) {
            if (!inside_root(manifest.root, chosen->entry)) {
                ctx.error_message = "manifest entry '" + chosen->entry + "' is outside the project root '" + manifest.root + "'";
                return ctx;
            }
            module_entry = join_path(manifest.root, chosen->entry);
            module_search = target_search(manifest, *chosen);
            for (const std::string &d : chosen->module_path) {
                if (!inside_root(manifest.root, d)) {
                    ctx.error_message = "manifest module path '" + d + "' is outside the project root '" + manifest.root + "'";
                    return ctx;
                }
            }
        }
    } else {
        ctx.is_project = !opts.extra_sources.empty();
        ctx.project_name = ctx.is_project ? "cli-composition" : "single-file";
        ctx.target_name = "default";
        ctx.entrypoint_optional = opts.extra_sources.empty() && !opts.require_main_override.has_value();
        if (!ctx.is_project && !opts.focus_file.empty()) {
            const std::string base_dir = normalize_path(platform::current_dir());
            const std::string resolved_focus = platform::is_absolute(opts.focus_file)
                ? normalize_path(opts.focus_file)
                : join_path(base_dir, opts.focus_file);
            const std::string pdir = parent_dir(resolved_focus);
            ctx.root_dir = pdir.empty() ? base_dir : pdir;
            ctx.focus_file = resolved_focus;
        } else {
            ctx.root_dir = normalize_path(platform::current_dir());
        }
        for (const std::string &s : opts.extra_sources) {
            ordered_files.emplace_back(s, false);
        }
        if (!ctx.focus_file.empty()) {
            bool already = false;
            for (const auto &[p, is_sys] : ordered_files) {
                (void)is_sys;
                if (same_source_file(ctx.focus_file, p, ctx.root_dir)) {
                    already = true;
                    break;
                }
            }
            if (!already) ordered_files.emplace_back(ctx.focus_file, false);
        }
    }
    module_search.insert(module_search.end(), opts.module_path.begin(), opts.module_path.end());

    // A lone file with module syntax: it is its own root. It may really be a module deeper in a
    // tree, so each ancestor directory is searched too, then the repository's lib/, as the
    // package's bagc does. This is what an editor needs with no manifest, not language semantics.
    if (module_entry.empty() && !ctx.is_project && !opts.focus_file.empty()) {
        SourceFile lone_src;
        lone_src.path = platform::is_absolute(ctx.focus_file) ? normalize_path(ctx.focus_file) : join_path(ctx.root_dir, ctx.focus_file);
        if (buffer_reader(opts, ctx.root_dir)(lone_src.path, lone_src.bytes) &&
            elaborate(lone_src, module_search, buffer_reader(opts, ctx.root_dir), ctx.profile == "general").module_mode) {
            module_entry = lone_src.path;
            for (std::string dir = parent_dir(parent_dir(lone_src.path) + "/"); !dir.empty(); ) {
                module_search.push_back(dir);
                const std::string up = parent_dir(dir);
                if (up == dir || module_search.size() > 64) break;
                dir = up;
            }
            const std::string repo_root = find_repo_root(parent_dir(lone_src.path));
            if (!repo_root.empty()) module_search.push_back(join_path(repo_root, "lib"));
        }
    }

    for (const std::string &s : opts.allow_services) {
        const unsigned bit = service_bit(s);
        if (bit && !(ctx.allowed_mask & bit)) {
            ctx.allowed_mask |= bit;
            ctx.allowed_services.push_back(s);
        }
    }
    for (const std::string &sym : opts.ffi_allow) ctx.ffi_allow.push_back(sym);
    if (opts.library_mode) ctx.library_mode = true;
    if (opts.require_main_override.has_value()) {
        ctx.entrypoint_required = *opts.require_main_override;
    }

    std::string flat_text;
    if (!module_entry.empty()) {
        const ModuleReader reader = buffer_reader(opts, ctx.root_dir);
        SourceFile root_src;
        root_src.path = module_entry;
        if (!reader(module_entry, root_src.bytes)) {
            ctx.error_message = "cannot read source file '" + module_entry + "'";
            return ctx;
        }
        ctx.elaboration = elaborate(root_src, module_search, reader, ctx.profile == "general");
        if (ctx.elaboration.error) {
            module_error_context(ctx, ctx.elaboration, reader);
            return ctx;
        }
        if (ctx.elaboration.module_mode) {
            ordered_files.clear();  // the lone file is in the flat text
            flat_text = module_segments(ctx, ctx.elaboration, opts);
            for (const SourceSegment &seg : ctx.segments) {
                if (!ctx.focus_file.empty() && (same_source_file(ctx.focus_file, seg.resolved_path, ctx.root_dir) ||
                                                same_source_file(ctx.focus_file, seg.path, ctx.root_dir))) {
                    ctx.focus_segment_index = seg.index;
                    ctx.has_focus_segment = true;
                }
            }
        } else {
            ordered_files.emplace_back(module_entry, false);  // a manifest's entry with no module syntax
        }
    }

    if (ordered_files.empty() && ctx.segments.empty()) {
        ctx.error_message = "no source files specified for compilation context";
        return ctx;
    }

    // If host services are allowed and include_sys_lib is true, append lib/sys/00-sys.bag
    // and lib/sys/<service>.bag if not already present (matching tools/b9/bagc_native.py).
    if ((ctx.allowed_mask & (kServiceFiles | kServiceClock | kServiceConsole | kServiceWindow)) != 0 && include_sys_lib) {
        const std::string repo_root = find_repo_root(ctx.root_dir);
        if (!repo_root.empty()) {
            std::vector<std::string> sys_files{join_path(repo_root, "lib/sys/00-sys.bag")};
            const char *ordered_services[] = {"files", "clock", "console", "window"};
            for (const char *srv : ordered_services) {
                if (ctx.allowed_mask & service_bit(srv)) {
                    sys_files.push_back(join_path(repo_root, std::string("lib/sys/") + srv + ".bag"));
                }
            }
            for (const std::string &sf : sys_files) {
                bool present = false;
                for (const auto &[existing, is_sys] : ordered_files) {
                    (void)is_sys;
                    if (same_source_file(sf, existing, ctx.root_dir)) {
                        present = true;
                        break;
                    }
                }
                if (!present && platform::kind_of(sf) == platform::Kind::file) {
                    ordered_files.emplace_back(sf, true);
                }
            }
        }
    }

    std::size_t current_line = 1;
    std::string composed_bytes = flat_text;
    for (const char c : composed_bytes) {
        if (c == '\n') current_line++;
    }
    const std::size_t first_index = ctx.segments.size();

    for (std::size_t i = 0; i < ordered_files.size(); i++) {
        const std::string &raw_path = ordered_files[i].first;
        const bool is_sys = ordered_files[i].second;
        const std::string resolved = platform::is_absolute(raw_path) ? normalize_path(raw_path)
                                                                     : join_path(ctx.root_dir, raw_path);
        SourceSegment seg;
        seg.index = first_index + i;
        seg.path = normalize_path(raw_path);
        seg.resolved_path = resolved;
        seg.is_sys_library = is_sys;

        bool found_override = false;
        for (const auto &[ov_path, ov_bytes] : opts.buffer_overrides) {
            if (same_source_file(ov_path, resolved, ctx.root_dir) || same_source_file(ov_path, seg.path, ctx.root_dir)) {
                seg.bytes = ov_bytes;
                seg.is_override = true;
                found_override = true;
                break;
            }
        }
        if (!found_override) {
            if (!platform::read_file(resolved, seg.bytes)) {
                if (!platform::read_file(raw_path, seg.bytes)) {
                    ctx.error_message = "cannot read source file '" + raw_path + "' (resolved: '" + resolved + "')";
                    return ctx;
                }
                seg.resolved_path = normalize_path(raw_path);
            }
        }

        seg.byte_length = seg.bytes.size();
        seg.exceeds_max_source_bytes = seg.byte_length > kMaxSourceBytes;
        seg.sha256 = sha256_hex(seg.bytes);
        seg.line_offsets = build_line_offsets(seg.bytes);
        seg.line_count = seg.line_offsets.size();
        seg.composed_byte_start = composed_bytes.size();
        seg.composed_line_start = current_line;
        composed_bytes.append(seg.bytes);
        seg.composed_byte_end = composed_bytes.size();

        std::size_t newlines = 0;
        for (const char c : seg.bytes) {
            if (c == '\n') newlines++;
        }
        if (!seg.bytes.empty() && seg.bytes.back() != '\n') {
            composed_bytes.push_back('\n');
            seg.injected_trailing_newline = true;
            newlines++;
        }
        seg.composed_line_end = seg.composed_line_start + (seg.line_count > 0 ? seg.line_count - 1 : 0);
        current_line += newlines;

        if (!ctx.focus_file.empty() &&
            (same_source_file(ctx.focus_file, seg.resolved_path, ctx.root_dir) ||
             same_source_file(ctx.focus_file, seg.path, ctx.root_dir))) {
            ctx.focus_segment_index = first_index + i;
            ctx.has_focus_segment = true;
        }

        ctx.segments.push_back(std::move(seg));
    }

    if (!ctx.has_focus_segment && !ctx.segments.empty()) {
        ctx.focus_segment_index = 0;
        ctx.has_focus_segment = true;
        if (ctx.focus_file.empty()) ctx.focus_file = ctx.segments[0].path;
    }

    if (ctx.elaboration.module_mode && !ctx.is_project) ctx.composed_source.path = module_entry;
    else ctx.composed_source.path = ctx.is_project ? (ctx.project_name + ":" + ctx.target_name) : ctx.segments[0].path;
    ctx.composed_source.bytes = std::move(composed_bytes);
    ctx.composed_sha256 = sha256_hex(ctx.composed_source.bytes);
    ctx.ok = true;
    return ctx;
}

}  // namespace bag
