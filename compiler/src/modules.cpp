// docs/spec/MODULES.md. Each rule cites the section it implements.
#include "modules.hpp"

#include <map>
#include <memory>
#include <string_view>
#include <utility>

#include "lexer.hpp"
#include "platform.hpp"

namespace bag {
namespace {

constexpr std::size_t kMaxModules = 4096;  // current implementation resource cap, §3.5, M009

struct ModuleError {
    Diagnostic diag;
    std::string module, path;
};

bool is_kw(const Token &t, std::string_view k) { return t.kind == TokenKind::Keyword && t.text == k; }
bool is_punct(const Token &t, std::string_view p) { return t.kind == TokenKind::Punct && t.text == p; }
bool adjacent_colons(const std::vector<Token> &ts, std::size_t i) {
    return i + 1 < ts.size() && is_punct(ts[i], ":") && is_punct(ts[i + 1], ":") && ts[i].span.end == ts[i + 1].span.begin;
}
bool is_item_kw(const Token &t) { return is_kw(t, "fn") || is_kw(t, "struct") || is_kw(t, "enum") || is_kw(t, "error"); }

// §1: at brace depth 0, and first in the file or after `;` or `}`.
bool item_start(const std::vector<Token> &ts, std::size_t i, int depth) {
    return depth == 0 && (i == 0 || is_punct(ts[i - 1], ";") || is_punct(ts[i - 1], "}"));
}

// §1.
bool in_module_mode(const std::vector<Token> &ts) {
    int depth = 0;
    for (std::size_t i = 0; i < ts.size(); i++) {
        const Token &t = ts[i];
        if (is_punct(t, "{")) depth++;
        else if (is_punct(t, "}")) depth--;
        else if ((is_kw(t, "use") || is_kw(t, "pub")) && item_start(ts, i, depth)) return true;
        else if (adjacent_colons(ts, i)) return true;
    }
    return false;
}

// §3.1.
bool valid_segment(std::string_view s) {
    if (s.empty() || s[0] < 'a' || s[0] > 'z' || s.back() == '_' || s.find("__") != std::string_view::npos) return false;
    for (const char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

struct Item {
    bool is_pub;
};

struct UseDecl {
    std::string target;  // the module's name, "a::b"
    std::string alias;
    Span path_span;
};

struct Module {
    std::string name, path;
    std::string bytes;           // owned: tokens hold views into it
    SourceFile src;              // the same bytes, for the lexer
    std::vector<Token> tokens;   // ends with Eof
    std::size_t body = 0;        // the first token after the `use` declarations
    std::vector<UseDecl> uses;
    std::map<std::string, std::string> aliases;  // alias to module name
    std::map<std::string, Item> items;
    bool root = false;
};

class Elaborator {
public:
    Elaborator(const SourceFile &root, const std::vector<std::string> &search, const ModuleReader &reader, bool general)
        : reader_(reader), general_(general) {
        // §3.2: the entry file's directory first. `\` is a separator only on Windows.
        std::size_t cut = root.path.find_last_of('/');
#ifdef _WIN32
        const std::size_t back = root.path.find_last_of('\\');
        if (back != std::string::npos && (cut == std::string::npos || back > cut)) cut = back;
#endif
        search_.push_back(cut == std::string::npos ? std::string() : root.path.substr(0, cut + 1));
        for (const std::string &d : search) {
            if (d.empty()) continue;
            const char last = d.back();
            search_.push_back(last == '/' || last == '\\' ? d : d + "/");
        }
    }

    // §3.5, depth first with an explicit stack: 4 096 nested modules must fit the 1 MiB stack.
    void load_root(const SourceFile &root) {
        std::vector<std::pair<std::size_t, std::size_t>> stack;  // a module, and its next `use`
        load("main", root.path, root.bytes, true);
        stack.emplace_back(0, 0);
        while (!stack.empty()) {
            const std::size_t me = stack.back().first;
            const Module &m = *mods_[me];
            if (stack.back().second == m.uses.size()) {
                order_.push_back(me);
                stack.pop_back();
                continue;
            }
            const UseDecl &u = m.uses[stack.back().second++];
            if (index_.count(u.target) != 0) continue;
            load_used(m, u);
            stack.emplace_back(mods_.size() - 1, 0);
        }
    }

    Elaboration finish() {
        Elaboration e;
        e.module_mode = true;
        for (const std::size_t m : order_) rewrite(*mods_[m], e);
        return e;
    }

private:
    ModuleReader reader_;
    bool general_;
    std::vector<std::string> search_;
    std::vector<std::unique_ptr<Module>> mods_;
    std::map<std::string, std::size_t> index_;  // module name to mods_
    std::vector<std::size_t> order_;            // post-order, §5.2

    [[noreturn]] static void fail(const Module &m, const char *code, const Span &at, std::string message) {
        throw ModuleError{Diagnostic{code, at, std::move(message)}, m.name, m.path};
    }

    void load(const std::string &name, const std::string &path, const std::string &bytes, bool is_root) {
        const std::size_t me = mods_.size();
        auto owned = std::make_unique<Module>();
        Module &m = *owned;
        m.name = name;
        m.path = path;
        m.src.path = path;
        m.src.bytes = bytes;
        m.root = is_root;
        mods_.push_back(std::move(owned));
        index_.emplace(name, me);
        LexResult lexed = lex(m.src, general_);
        if (lexed.error) throw ModuleError{*lexed.error, m.name, m.path};
        m.tokens = std::move(lexed.tokens);
        scan(m);
    }

    void load_used(const Module &from, const UseDecl &u) {
        if (mods_.size() >= kMaxModules) fail(from, "M009", u.path_span, "more than 4096 modules");
        std::string rel = u.target;
        for (std::size_t at; (at = rel.find("::")) != std::string::npos;) rel.replace(at, 2, "/");
        rel += ".bag";
        for (const std::string &dir : search_) {
            std::string bytes;
            const std::string path = dir + rel;
            const bool found = reader_ ? reader_(path, bytes)
                                       : platform::kind_of(path) == platform::Kind::file && platform::read_file(path, bytes);
            if (!found) continue;
            load(u.target, path, bytes, false);
            return;
        }
        fail(from, "M001", u.path_span, "module '" + u.target + "' not found: no " + rel + " in the search list");
    }

    // §7.2: a file's `use` declarations and items, in token order.
    void scan(Module &m) {
        const std::vector<Token> &ts = m.tokens;
        std::size_t i = 0;
        while (is_kw(ts[i], "use")) i = use_decl(m, i);
        m.body = i;
        int depth = 0;
        for (; ts[i].kind != TokenKind::Eof; i++) {
            const Token &t = ts[i];
            if (t.kind == TokenKind::Ident && t.text.find("__") != std::string_view::npos)
                fail(m, "M006", t.span, "'__' is reserved in an identifier of a module program");
            if (is_punct(t, "{")) depth++;
            else if (is_punct(t, "}")) depth--;
            else if (is_kw(t, "use") && item_start(ts, i, depth)) fail(m, "P001", t.span, "'use' after the first item");
            else if (is_kw(t, "pub") && item_start(ts, i, depth) && !is_item_kw(ts[i + 1]) && !is_kw(ts[i + 1], "extern"))
                fail(m, "P001", ts[i + 1].span, "expected an item after 'pub'");
            if (depth == 0 && is_item_kw(t) && ts[i + 1].kind == TokenKind::Ident) {
                const Token &n = ts[i + 1];
                const std::string name(n.text);
                if (name == "main" && !m.root) fail(m, "M007", n.span, "only the root may declare 'main'");
                if (name == "Alloc" || name == "read_stdin" || name == "write_stdout" || name == "write_stderr")
                    fail(m, "T002", n.span, "'" + name + "' is a built-in name");
                const bool pub_direct = i > 0 && is_kw(ts[i - 1], "pub");
                const bool pub_extern = i >= 3 && is_kw(ts[i - 3], "pub") && is_kw(ts[i - 2], "extern") && ts[i - 1].kind == TokenKind::Str;
                m.items.emplace(name, Item{pub_direct || pub_extern});
            }
        }
    }

    std::size_t use_decl(Module &m, std::size_t i) {
        const std::vector<Token> &ts = m.tokens;
        std::size_t at = i + 1;
        const Span path_start = ts[at].span;
        std::string target;
        std::string last;
        for (;;) {
            if (ts[at].kind == TokenKind::Keyword && is_reserved_keyword(ts[at].text))
                fail(m, "P003", ts[at].span, "'" + std::string(ts[at].text) + "' is reserved for a later stage");
            if (ts[at].kind != TokenKind::Ident) fail(m, "P001", ts[at].span, "expected a module name");
            last = std::string(ts[at].text);
            if (!valid_segment(ts[at].text) || (target.empty() && last == "main"))
                fail(m, "M006", ts[at].span, "'" + last + "' is not a valid module name");
            target += target.empty() ? last : "::" + last;
            at++;
            if (!adjacent_colons(ts, at)) break;
            at += 2;
        }
        std::string alias = last;
        if (is_kw(ts[at], "as")) {
            at++;
            if (ts[at].kind == TokenKind::Keyword && is_reserved_keyword(ts[at].text))
                fail(m, "P003", ts[at].span, "'" + std::string(ts[at].text) + "' is reserved for a later stage");
            if (ts[at].kind != TokenKind::Ident) fail(m, "P001", ts[at].span, "expected an alias");
            if (ts[at].text.find("__") != std::string_view::npos)
                fail(m, "M006", ts[at].span, "'__' is reserved in an identifier of a module program");
            alias = std::string(ts[at].text);
            at++;
        }
        if (!is_punct(ts[at], ";")) fail(m, "P001", ts[at].span, "expected ';'");
        if (!m.root && target == m.name) fail(m, "M008", path_start, "a module may not use itself");
        for (const UseDecl &u : m.uses)
            if (u.target == target) fail(m, "M002", path_start, "module '" + target + "' is used twice");
        if (!m.aliases.emplace(alias, target).second) fail(m, "M002", path_start, "duplicate alias '" + alias + "'");
        m.uses.push_back(UseDecl{target, alias, path_start});
        return at + 1;
    }

    static std::string mangled(const Module &m, std::string_view item) {
        if (m.root) return item == "main" ? std::string("main") : "main__" + std::string(item);
        std::string prefix = m.name;
        for (std::size_t at; (at = prefix.find("::")) != std::string::npos;) prefix.replace(at, 2, "__");
        return prefix + "__" + std::string(item);
    }

    // §5.2, §5.3: one module's text into the flat text.
    void rewrite(const Module &m, Elaboration &e) {
        enum class Ctx { Top, Head, FnSig, FnBody, StructBody, VariantBody };
        const std::vector<Token> &ts = m.tokens;
        const std::string &src = m.src.bytes;
        const std::size_t file = e.files.size();
        e.files.push_back(ModuleFile{m.name, m.path, src});
        e.flat += "// module " + m.name + "\n";

        // Running flat and source positions, advanced as bytes are copied.
        std::size_t flat_line = 1, flat_col = 1;
        for (const char c : e.flat) {
            if (c == '\n') {
                flat_line++;
                flat_col = 1;
            } else {
                flat_col++;
            }
        }
        std::size_t cursor = 0, src_line = 1, src_col = 1;
        auto note = [&] { e.map.push_back(ModuleMapEntry{flat_line, flat_col, file, src_line, src_col, e.flat.size(), cursor}); };
        auto copy_to = [&](std::size_t end) {
            for (; cursor < end; cursor++) {
                const char c = src[cursor];
                e.flat += c;
                if (c == '\n') {
                    flat_line++;
                    flat_col = 1;
                    src_line++;
                    src_col = 1;
                } else {
                    flat_col++;
                    src_col++;
                }
            }
        };
        // The source positions of the skipped bytes still count.
        auto skip_to = [&](std::size_t end) {
            for (; cursor < end; cursor++) {
                if (src[cursor] == '\n') {
                    src_line++;
                    src_col = 1;
                } else {
                    src_col++;
                }
            }
        };
        auto replace = [&](std::size_t begin, std::size_t end, const std::string &text) {
            copy_to(begin);
            note();
            e.flat += text;
            flat_col += text.size();
            skip_to(end);
            note();
        };
        note();

        // The `use` declarations go; the bytes after them stay (§5.2).
        for (std::size_t k = 0; k < m.body; k++) {
            if (is_kw(ts[k], "use")) {
                std::size_t semi = k;
                while (!is_punct(ts[semi], ";")) semi++;
                replace(ts[k].span.begin, ts[semi].span.end, "");
                k = semi;
            }
        }

        Ctx ctx = Ctx::Top;
        Ctx after_head = Ctx::FnBody;
        int depth = 0;
        const Token *implicit_c_name = nullptr;
        for (std::size_t i = m.body; ts[i].kind != TokenKind::Eof; i++) {
            const Token &t = ts[i];
            if (adjacent_colons(ts, i)) fail(m, "P001", t.span, "'::' needs an alias and an item");
            if (ctx == Ctx::Top) {
                if (is_kw(t, "pub") && item_start(ts, i, depth)) {
                    replace(t.span.begin, t.span.end, "");
                    continue;
                }
                if (is_kw(t, "fn")) {
                    ctx = Ctx::FnSig;
                    if (i >= m.body + 2 && is_kw(ts[i - 2], "extern") && ts[i + 1].kind == TokenKind::Ident) {
                        implicit_c_name = &ts[i + 1];
                    }
                } else if (is_kw(t, "struct")) {
                    ctx = Ctx::Head;
                    after_head = Ctx::StructBody;
                } else if (is_kw(t, "enum") || is_kw(t, "error")) {
                    ctx = Ctx::Head;
                    after_head = Ctx::VariantBody;
                }
            }
            if (depth == 0 && ctx == Ctx::FnSig) {
                if (is_kw(t, "as")) implicit_c_name = nullptr;
                if (implicit_c_name && (is_punct(t, ";") || is_punct(t, "{"))) {
                    replace(t.span.begin, t.span.begin, " as \"" + std::string(implicit_c_name->text) + "\"");
                    implicit_c_name = nullptr;
                }
            }
            if (is_punct(t, ";") && depth == 0 && ctx == Ctx::FnSig) {
                ctx = Ctx::Top;
                continue;
            }
            if (is_punct(t, "{")) {
                if (depth == 0) {
                    if (ctx == Ctx::FnSig) ctx = Ctx::FnBody;
                    else if (ctx == Ctx::Head) ctx = after_head;
                }
                depth++;
                continue;
            }
            if (is_punct(t, "}")) {
                depth--;
                if (depth == 0) ctx = Ctx::Top;
                continue;
            }
            if (t.kind != TokenKind::Ident) continue;
            const bool after_dot = i > 0 && is_punct(ts[i - 1], ".");
            if (adjacent_colons(ts, i + 1)) {
                i = qualified(m, ctx == Ctx::VariantBody, ctx == Ctx::FnBody, i, replace);
                continue;
            }
            if (after_dot || m.items.count(std::string(t.text)) == 0) continue;
            const bool before_colon = is_punct(ts[i + 1], ":");
            if (ctx == Ctx::VariantBody) continue;
            if (ctx == Ctx::StructBody && before_colon) continue;
            if (ctx == Ctx::FnBody && before_colon && !(is_kw(ts[i - 1], "let") || is_kw(ts[i - 1], "mut"))) continue;
            replace(t.span.begin, t.span.end, mangled(m, t.text));
        }
        copy_to(src.size());
        if (!src.empty() && src.back() != '\n') {
            e.flat += '\n';
        }
    }

    // §2: `alias::name` stands only where an item is referred to. Whether ts[i] (the alias) is instead
    // a binding's name (after `let`, `for`, `else`, or a `mut` that is not `[]mut`), or, at a statement
    // start in a function body, an assignment's place (followed by `=`, `[`, or `.` IDENT `=`). Either
    // is P001 (W4, D-24). Same rule as selfhost/modules/10-mode.bag m_not_reference.
    static bool not_reference(const std::vector<Token> &ts, std::size_t i, bool in_body) {
        if (i == 0) return false;
        const Token &prev = ts[i - 1];
        if (is_kw(prev, "let") || is_kw(prev, "for") || is_kw(prev, "else")) return true;
        if (is_kw(prev, "mut") && !(i >= 2 && is_punct(ts[i - 2], "]"))) return true;
        if (!in_body || !(is_punct(prev, ";") || is_punct(prev, "{") || is_punct(prev, "}"))) return false;
        const Token &next = ts[i + 4];
        if (is_punct(next, "=") || is_punct(next, "[")) return true;
        return is_punct(next, ".") && ts[i + 5].kind == TokenKind::Ident && is_punct(ts[i + 6], "=");
    }

    // alias::item at token i, returning the index of the item token (§2, §4.2). Grammar first, then
    // names: a misplaced `::` is P001 whatever it names (W4, D-24).
    template <typename Replace>
    std::size_t qualified(const Module &m, bool in_variants, bool in_body, std::size_t i, Replace &replace) {
        const std::vector<Token> &ts = m.tokens;
        const Token &alias = ts[i];
        const Token &member = ts[i + 3];
        const Token &colon = ts[i + 1];
        if (in_variants || (i > 0 && (is_punct(ts[i - 1], ".") || is_item_kw(ts[i - 1]))) || not_reference(ts, i, false))
            fail(m, "P001", colon.span, "'::' cannot be used here");
        if (member.kind != TokenKind::Ident) fail(m, "P001", member.span, "expected an item name after '::'");
        if (is_punct(ts[i + 4], ":")) fail(m, "P001", ts[i + 4].span, "'::' cannot be used here");
        if (not_reference(ts, i, in_body)) fail(m, "P001", colon.span, "'::' cannot be used here");
        const auto found = m.aliases.find(std::string(alias.text));
        if (found == m.aliases.end()) fail(m, "M003", alias.span, "'" + std::string(alias.text) + "' is not an alias of this file");
        const Module &target = *mods_[index_.at(found->second)];
        const auto item = target.items.find(std::string(member.text));
        if (item == target.items.end())
            fail(m, "M004", member.span, "module '" + target.name + "' has no item '" + std::string(member.text) + "'");
        if (!item->second.is_pub)
            fail(m, "M005", member.span, "'" + std::string(member.text) + "' is private to module '" + target.name + "'");
        replace(alias.span.begin, member.span.end, mangled(target, member.text));
        return i + 3;
    }
};

}  // namespace

Elaboration elaborate(const SourceFile &root, const std::vector<std::string> &search, const ModuleReader &reader,
                      bool general) {
    Elaboration out;
    {
        const LexResult lexed = lex(root, general);
        // A lexical error is reported by the ordinary pipeline, unchanged.
        if (lexed.error || !in_module_mode(lexed.tokens)) return out;
    }
    try {
        Elaborator el(root, search, reader, general);
        el.load_root(root);
        out = el.finish();
    } catch (const ModuleError &err) {
        out.module_mode = true;
        out.error = err.diag;
        out.error_module = err.module;
        out.error_path = err.path;
    }
    return out;
}

std::optional<ModuleLocation> locate(const Elaboration &e, std::size_t line, std::size_t col) {
    const ModuleMapEntry *best = nullptr;
    for (const ModuleMapEntry &m : e.map) {
        if (m.flat_line > line || (m.flat_line == line && m.flat_col > col)) break;
        best = &m;
    }
    if (best == nullptr) return std::nullopt;
    std::size_t flat_lines = 1;
    for (const char c : e.flat)
        if (c == '\n') flat_lines++;
    if (line == flat_lines && col == 1) {
        // The end of the flat text, which ends with LF (§5.2). The root is last (§5.2), so this is the
        // end of the root file, reported where it is in that file: just past its last byte, or at the
        // start of the line after its last LF (§7.3; W4, D-23).
        for (const ModuleFile &f : e.files) {
            if (f.name != "main") continue;
            std::size_t l = 1, c = 1;
            for (const char ch : f.bytes) {
                if (ch == '\n') {
                    l++;
                    c = 1;
                } else {
                    c++;
                }
            }
            return ModuleLocation{f.name, f.path, l, c};
        }
    }
    // Past the elaborated text: a library appended after it.
    if (line >= flat_lines) return std::nullopt;
    const ModuleFile &f = e.files[best->file];
    std::size_t l = best->line + (line - best->flat_line);
    std::size_t c = best->flat_line == line ? best->col + (col - best->flat_col) : col;
    return ModuleLocation{f.name, f.path, l, c};
}

std::string demangle_message(const std::string &message) {
    auto is_ident = [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_';
    };
    std::string out = message;
    // Only strip `main__` when it starts a mangled identifier (not inside another word or literal `'__'`).
    for (std::size_t pos = 0; (pos = out.find("main__", pos)) != std::string::npos;) {
        const bool before_ident = pos > 0 && is_ident(out[pos - 1]);
        const bool after_ident = pos + 6 < out.size() && is_ident(out[pos + 6]);
        if (!before_ident && after_ident) {
            out.erase(pos, 6);
        } else {
            pos += 6;
        }
    }
    // Only rewrite `__` to `::` when flanked by identifier characters (never a standalone `'__'`, D-13).
    for (std::size_t pos = 0; (pos = out.find("__", pos)) != std::string::npos;) {
        const bool before_ident = pos > 0 && is_ident(out[pos - 1]);
        const bool after_ident = pos + 2 < out.size() && is_ident(out[pos + 2]);
        if (before_ident && after_ident) {
            out.replace(pos, 2, "::");
            pos += 2;
        } else {
            pos += 2;
        }
    }
    return out;
}

std::string module_map_text(const Elaboration &e) {
    std::string out;
    for (std::size_t k = 0; k < e.files.size(); k++)
        out += "file " + std::to_string(k) + " " + e.files[k].name + " " + e.files[k].path + "\n";
    for (const ModuleMapEntry &m : e.map)
        out += std::to_string(m.flat_line) + ":" + std::to_string(m.flat_col) + " " + std::to_string(m.file) + " " +
               std::to_string(m.line) + ":" + std::to_string(m.col) + "\n";
    return out;
}

}  // namespace bag
