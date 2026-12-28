// Parser for B1 (B1-CORE §3) plus B3 (B3-CORE §3), B3-02 and B8 (B8-CORE §3).
// One function per EBNF production.
#include "parser.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <utility>

namespace bag {
namespace {

// Internal control flow only: parse() converts it into a ParseResult.
struct ParseError {
    Diagnostic diag;
};

bool is_cmp_op(const Token &t) {
    return t.kind == TokenKind::Punct &&
           (t.text == "==" || t.text == "!=" || t.text == "<" || t.text == "<=" || t.text == ">" || t.text == ">=");
}

Span join(const Span &a, const Span &b) { return Span{a.begin, b.end, a.start}; }

// B1-CORE §3.8 nesting limits, extended by B3-CORE §3.7.
constexpr int kMaxExprDepth = 256;
constexpr int kMaxBlockLevel = 128;
constexpr std::size_t kMaxParams = 127;          // parameters per function and arguments per call
constexpr std::size_t kMaxArrayElements = 65536;  // B3-CORE §3.7, §4.5
constexpr std::size_t kMaxMembers = 1023;         // B8-CORE §3.7: fields per struct, variants per enum
constexpr std::size_t kMaxPatterns = 65536;       // B8-CORE §3.7: patterns per match

class Parser {
public:
    explicit Parser(const std::vector<Token> &tokens, bool general) : toks_(tokens), general_(general) {
        // B8-CORE §3.1: type names, from every `struct`/`enum`/`error` keyword
        // followed by an IDENT anywhere in the token stream, plus `Alloc`.
        // The first declaration of a name decides its kind here; a repeat is
        // the checker's T002.
        type_names_.emplace("Alloc", Type::Kind::Error);
        for (std::size_t k = 0; k + 1 < toks_.size(); k++) {
            const Token &t = toks_[k];
            if (t.kind != TokenKind::Keyword || toks_[k + 1].kind != TokenKind::Ident) continue;
            if (t.text == "fn" && toks_[k + 1].text == "extent") user_extent_ = true;
            const Type::Kind kind = t.text == "struct" ? Type::Kind::Struct
                                    : t.text == "enum" ? Type::Kind::Enum
                                    : t.text == "error" ? Type::Kind::Error
                                                        : Type::Kind::Scalar;
            if (kind != Type::Kind::Scalar) type_names_.emplace(toks_[k + 1].text, kind);
        }
    }

    // program = { item } EOF ; item = function | extern_item | error_decl | struct_decl | enum_decl
    Program program() {
        Program p;
        while (peek().kind != TokenKind::Eof) {
            if (at_keyword("error")) {
                p.order.emplace_back(ItemKind::Error, p.errors.size());
                p.errors.push_back(error_decl());
            } else if (at_keyword("struct")) {
                p.order.emplace_back(ItemKind::Struct, p.structs.size());
                p.structs.push_back(struct_decl());
            } else if (at_keyword("enum")) {
                p.order.emplace_back(ItemKind::Enum, p.enums.size());
                p.enums.push_back(enum_decl());
            } else if (at_keyword("extern")) {
                parse_extern_item(p);
            } else {
                p.order.emplace_back(ItemKind::Function, p.functions.size());
                p.functions.push_back(function());
            }
        }
        return p;
    }

    ParseAnalysisResult program_for_analysis() {
        ParseAnalysisResult out;
        while (peek().kind != TokenKind::Eof) {
            const std::size_t item_start = i_;
            try {
                if (at_keyword("error")) {
                    ErrorDecl d = error_decl();
                    out.program.order.emplace_back(ItemKind::Error, out.program.errors.size());
                    out.program.errors.push_back(std::move(d));
                } else if (at_keyword("struct")) {
                    StructDecl d = struct_decl();
                    out.program.order.emplace_back(ItemKind::Struct, out.program.structs.size());
                    out.program.structs.push_back(std::move(d));
                } else if (at_keyword("enum")) {
                    EnumDecl d = enum_decl();
                    out.program.order.emplace_back(ItemKind::Enum, out.program.enums.size());
                    out.program.enums.push_back(std::move(d));
                } else if (at_keyword("extern")) {
                    parse_extern_item(out.program);
                } else {
                    Function f = function();
                    out.program.order.emplace_back(ItemKind::Function, out.program.functions.size());
                    out.program.functions.push_back(std::move(f));
                }
            } catch (const ParseError &e) {
                if (!out.error) out.error = e.diag;
                out.errors.push_back(e.diag);
                expr_nest_ = 0;
                block_level_ = 0;
                recover_next_item(item_start);
            }
        }
        return out;
    }

private:
    const std::vector<Token> &toks_;
    bool general_;              // ADR-0026 (proposed)
    bool user_extent_ = false;  // the program declares its own `extent`, which then wins
    std::size_t i_ = 0;
    int expr_nest_ = 0;    // recursion through parentheses, unary operators, calls, brackets
    int block_level_ = 0;  // §3.8 block nesting level of the block being parsed
    std::map<std::string_view, Type::Kind> type_names_;  // B8-CORE §3.1

    void recover_next_item(std::size_t item_start) {
        int braces = 0;
        for (std::size_t k = item_start; k < i_ && k < toks_.size(); k++) {
            if (toks_[k].kind == TokenKind::Punct && toks_[k].text == "{") braces++;
            else if (toks_[k].kind == TokenKind::Punct && toks_[k].text == "}" && braces > 0) braces--;
        }
        if (i_ == item_start && peek().kind != TokenKind::Eof) next();
        while (peek().kind != TokenKind::Eof) {
            if (braces == 0 && (at_keyword("fn") || at_keyword("struct") || at_keyword("enum") || at_keyword("error") || at_keyword("extern"))) {
                return;
            }
            const Token &t = next();
            if (t.kind == TokenKind::Punct && t.text == "{") {
                braces++;
            } else if (t.kind == TokenKind::Punct && t.text == "}") {
                if (braces > 0) {
                    braces--;
                    if (braces == 0) return;
                }
            }
        }
    }

    [[nodiscard]] bool is_type_name(std::string_view n) const { return type_names_.count(n) != 0; }
    // The type an IDENT names, as far as the parser can tell (B8-CORE §3.1).
    [[nodiscard]] Type named_type(const Token &name) const {
        const auto it = type_names_.find(name.text);
        const Type::Kind k = it == type_names_.end() ? Type::Kind::Error : it->second;
        return Type::named(k, name.text, name.span);
    }

    // Entry guard: bounds parser recursion before it can exhaust the stack. The
    // nesting it counts never exceeds the depth E of the finished expression,
    // so it cannot reject anything §3.8 allows.
    struct Nest {
        int &n;
        Nest(int &counter, const Parser &p, const Token &at, int limit, const char *what) : n(counter) {
            ++n;
            check_host_stack();
            if (!p.general_ && n > limit) p.fail("P004", at, std::string(what) + " exceeds the implementation limit (B1-CORE section 3.8)");
        }
        ~Nest() { n--; }
        Nest(const Nest &) = delete;
        Nest &operator=(const Nest &) = delete;
    };
    void check_depth(const Expr &e) const {
        if (!general_ && e.depth > kMaxExprDepth)
            throw ParseError{Diagnostic{"P004", e.span, "expression nesting exceeds the implementation limit of 256 (B1-CORE section 3.8)"}};
    }

    [[nodiscard]] const Token &peek(std::size_t off = 0) const {
        const std::size_t j = i_ + off;
        return j < toks_.size() ? toks_[j] : toks_.back();  // back() is Eof
    }
    const Token &next() {
        const Token &t = toks_[i_];
        if (t.kind != TokenKind::Eof) i_++;
        return t;
    }
    [[nodiscard]] bool at_punct(std::string_view p, std::size_t off = 0) const {
        return peek(off).kind == TokenKind::Punct && peek(off).text == p;
    }
    [[nodiscard]] bool at_keyword(std::string_view k, std::size_t off = 0) const {
        return peek(off).kind == TokenKind::Keyword && peek(off).text == k;
    }

    [[noreturn]] void fail(const char *code, const Token &at, std::string message) const {
        throw ParseError{Diagnostic{code, at.span, std::move(message)}};
    }
    [[noreturn]] void fail_at(const char *code, const Span &at, std::string message) const {
        throw ParseError{Diagnostic{code, at, std::move(message)}};
    }
    [[noreturn]] void unexpected(const char *wanted) const {
        const Token &t = peek();
        if (t.kind == TokenKind::Eof) fail("P001", t, std::string("expected ") + wanted + ", found end of file");
        fail("P001", t, std::string("expected ") + wanted + ", found '" + std::string(t.text) + "'");
    }
    // §3.7: a reserved keyword where IDENT is accepted is P003.
    void reject_reserved_here() const {
        const Token &t = peek();
        if (t.kind == TokenKind::Keyword && is_reserved_keyword(t.text))
            fail("P003", t, "'" + std::string(t.text) + "' is reserved for a later stage");
    }

    const Token &expect_punct(std::string_view p) {
        if (!at_punct(p)) unexpected(("'" + std::string(p) + "'").c_str());
        return next();
    }
    const Token &expect_keyword(std::string_view k) {
        if (!at_keyword(k)) unexpected(("'" + std::string(k) + "'").c_str());
        return next();
    }
    const Token &expect_ident() {
        reject_reserved_here();
        if (peek().kind != TokenKind::Ident) unexpected("identifier");
        return next();
    }
    const Token &expect_int() {
        if (peek().kind != TokenKind::Int) unexpected("integer literal");
        return next();
    }

    // ADR-0026 D3: `size` is a type only in the general profile, and only in a type's
    // position, unless the program declares its own type of that name. It is not a keyword.
    [[nodiscard]] bool at_size() const {
        return general_ && peek().kind == TokenKind::Ident && peek().text == "size" && !type_names_.count("size");
    }
    [[nodiscard]] bool at_scalar() const {
        if (at_size()) return true;
        static const char *names[] = {"i64", "u8", "u16", "u32", "u64", "bool"};
        for (const char *n : names)
            if (at_keyword(n)) return true;
        return false;
    }
    Scalar scalar() {  // scalar = "i64" | "u8" | "u16" | "u32" | "u64" | "bool"
        if (at_size()) {
            next();
            return Scalar::Size;
        }
        static const std::pair<const char *, Scalar> names[] = {{"i64", Scalar::I64}, {"u8", Scalar::U8},
                                                                {"u16", Scalar::U16}, {"u32", Scalar::U32},
                                                                {"u64", Scalar::U64}, {"bool", Scalar::Bool}};
        for (const auto &[n, s] : names)
            if (at_keyword(n)) {
                next();
                return s;
            }
        unexpected("type");
    }
    Type value_type() {  // value_type = scalar | IDENT (B8-CORE §3)
        if (at_scalar()) return Type::of(scalar());
        return named_type(expect_ident());
    }
    Type elem_type() { return value_type(); }  // elem_type = scalar | IDENT; T003 for error types is static
    // Array lengths above the B3 limit are kept (saturated) for the checker's T018.
    static std::uint32_t array_len(std::string_view text) {
        const auto v = literal_value(text);
        return (!v || *v > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<std::uint32_t>(*v);
    }

    // extern_item = "extern" STR ( struct_decl | extern_fn ) (B5 proposed, A2.1)
    void parse_extern_item(Program &p) {
        const Token &ext_kw = expect_keyword("extern");
        if (peek().kind != TokenKind::Str) unexpected("ABI string literal \"C\"");
        const Token &abi = next();
        if (literal_bytes(abi.text) != "C")
            fail("F001", abi, "unsupported foreign ABI " + std::string(abi.text) + "; only \"C\" is supported");
        if (at_keyword("struct")) {
            StructDecl d = struct_decl(true, ext_kw.span);
            p.order.emplace_back(ItemKind::Struct, p.structs.size());
            p.structs.push_back(std::move(d));
        } else if (at_keyword("fn")) {
            Function f = function(true, ext_kw.span);
            p.order.emplace_back(ItemKind::Function, p.functions.size());
            p.functions.push_back(std::move(f));
        } else {
            unexpected("'struct' or 'fn' after 'extern \"C\"'");
        }
    }

    // struct_decl = "struct" IDENT "{" field { "," field } "}" (B8-CORE §3)
    StructDecl struct_decl(bool is_extern_c = false, Span start_span = {}) {
        const Token &keyword = expect_keyword("struct");
        StructDecl d;
        d.is_extern_c = is_extern_c;
        const Token &name = expect_ident();
        d.name = name.text;
        d.name_span = name.span;
        expect_punct("{");
        for (;;) {
            if (!general_ && d.fields.size() == kMaxMembers) fail("P004", peek(), "more than 1023 fields (B8-CORE section 3.7)");
            const Token &f = expect_ident();  // §3.5: a trailing comma or an empty struct fails here
            expect_punct(":");
            d.fields.push_back(Field{f.text, f.span, value_type()});
            if (!at_punct(",")) break;
            next();
        }
        d.span = join(is_extern_c ? start_span : keyword.span, expect_punct("}").span);
        return d;
    }

    // enum_decl = "enum" IDENT "{" IDENT { "," IDENT } "}" (B8-CORE §3)
    EnumDecl enum_decl() {
        const Token &keyword = expect_keyword("enum");
        EnumDecl d;
        const Token &name = expect_ident();
        d.name = name.text;
        d.name_span = name.span;
        expect_punct("{");
        for (;;) {
            if (!general_ && d.variants.size() == kMaxMembers) fail("P004", peek(), "more than 1023 variants (B8-CORE section 3.7)");
            const Token &v = expect_ident();
            d.variants.emplace_back(v.text, v.span);
            if (!at_punct(",")) break;
            next();
        }
        d.span = join(keyword.span, expect_punct("}").span);
        return d;
    }

    ErrorDecl error_decl() {  // error_decl = "error" IDENT "{" variant { "," variant } "}"
        const Token &keyword = expect_keyword("error");
        ErrorDecl d;
        const Token &name = expect_ident();
        d.name = name.text;
        d.name_span = name.span;
        expect_punct("{");
        d.variants.push_back(variant());
        while (at_punct(",")) {
            next();
            d.variants.push_back(variant());  // §3.5: a trailing comma fails here
        }
        d.span = join(keyword.span, expect_punct("}").span);
        return d;
    }

    Variant variant() {  // variant = IDENT "=" INT
        Variant v;
        const Token &name = expect_ident();
        v.name = name.text;
        v.span = name.span;
        expect_punct("=");
        const Token &value = expect_int();
        v.value = value.text;
        v.value_span = value.span;
        return v;
    }

    // function = "fn" IDENT "(" [ param { "," param } ] ")" "->" scalar [ "!" IDENT ] [ "as" STR ] ( ";" | block )
    Function function(bool is_extern_c = false, Span start_span = {}) {
        const Token &keyword = expect_keyword("fn");
        Function f;
        const Token &name = expect_ident();
        f.name = name.text;
        f.name_span = name.span;
        expect_punct("(");
        if (!at_punct(")")) {
            f.params.push_back(param());
            while (at_punct(",")) {
                next();
                if (!general_ && f.params.size() == kMaxParams) fail("P004", peek(), "more than 127 parameters (B1-CORE section 3.8)");
                f.params.push_back(param());  // §3.6: a trailing comma fails here
            }
        }
        expect_punct(")");
        expect_punct("->");
        f.return_type = at_keyword("own") ? owned() : value_type();
        if (at_punct("!")) {
            next();
            const Token &e = expect_ident();
            f.error = e.text;
            f.error_span = e.span;
        }
        if (is_extern_c) {
            if (at_keyword("as")) {
                next();
                if (peek().kind != TokenKind::Str) unexpected("external symbol string literal");
                const Token &sym = next();
                f.extern_name = sym.text;
                f.extern_name_span = sym.span;
            }
            if (at_punct(";")) {
                const Token &semi = next();
                f.extern_kind = ExternKind::Import;
                f.body_span = semi.span;
                f.span = join(start_span, semi.span);
                return f;
            }
            f.extern_kind = ExternKind::Export;
            f.body = block(&f.body_span);
            f.span = join(start_span, f.body_span);
            return f;
        }
        f.body = block(&f.body_span);
        f.span = join(keyword.span, f.body_span);
        return f;
    }

    // owned = "own" "[" "]" elem_type (B3-02 §3, B8-CORE §3)
    Type owned() {
        expect_keyword("own");
        expect_punct("[");
        expect_punct("]");
        return Type::sequence_of(Type::Kind::Own, elem_type());
    }

    // param = IDENT ":" ( value_type | "[" "]" [ "mut" ] elem_type | owned )
    Param param() {
        const Token &name = expect_ident();
        expect_punct(":");
        Type t;
        if (at_keyword("own")) {
            t = owned();
        } else if (at_punct("[")) {
            next();
            expect_punct("]");
            bool is_mut = false;
            if (at_keyword("mut")) {
                next();
                is_mut = true;
            }
            t = Type::sequence_of(Type::Kind::Slice, elem_type());
            t.is_mut = is_mut;
        } else {
            t = value_type();
        }
        return Param{name.text, name.span, t};
    }

    Type let_type() {  // let_type = value_type | "[" INT "]" elem_type | owned
        if (at_keyword("own")) return owned();
        if (at_punct("[")) {
            next();
            const std::uint32_t len = array_len(expect_int().text);
            expect_punct("]");
            Type t = Type::sequence_of(Type::Kind::Array, elem_type());
            t.len = len;
            return t;
        }
        return value_type();
    }

    Block block(Span *span_out = nullptr) {  // block = "{" { statement } "}"
        const Nest level(block_level_, *this, peek(), kMaxBlockLevel, "block nesting");
        const Token &open = expect_punct("{");
        Block b;
        while (!at_punct("}")) {
            if (peek().kind == TokenKind::Eof) unexpected("'}'");
            b.push_back(statement());
        }
        const Token &close = next();
        if (span_out) *span_out = join(open.span, close.span);
        return b;
    }

    std::unique_ptr<Stmt> statement() {
        if (at_keyword("let")) return let_stmt();
        if (at_keyword("if")) return if_stmt();
        if (at_keyword("for")) return for_stmt();
        if (at_keyword("return")) return return_stmt();
        if (at_keyword("fail")) return fail_stmt();
        if (at_keyword("try")) return call_stmt();
        if (at_keyword("drop")) return drop_stmt();
        // B8-CORE §2.1: at the start of a statement these keywords begin their own statements.
        if (at_keyword("while")) return while_stmt();
        if (at_keyword("loop")) return loop_stmt();
        if (at_keyword("break") || at_keyword("continue")) return jump_stmt();
        if (at_keyword("match")) return match_stmt();
        if (at_punct("{")) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Nested;
            s->body = block(&s->span);
            return s;
        }
        reject_reserved_here();
        if (peek().kind == TokenKind::Ident) {
            if (at_punct("=", 1) || at_punct("[", 1) || at_punct(".", 1)) return assign_stmt();
            if (at_punct("(", 1)) return call_stmt();
            next();
            unexpected("'=', '[', '.' or '(' after identifier at start of statement");  // §3.5
        }
        unexpected("statement");
    }

    // let_stmt = "let" [ "mut" ] IDENT [ ":" let_type ] "=" expr ( ";" | "else" IDENT block )
    std::unique_ptr<Stmt> let_stmt() {
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Let;
        const Token &kw = next();
        if (at_keyword("mut")) {
            next();
            s->is_mut = true;
        }
        const Token &name = expect_ident();
        s->name = name.text;
        s->name_span = name.span;
        if (at_punct(":")) {
            next();
            s->annotation = let_type();
        }
        expect_punct("=");
        s->expr = expr();
        if (at_keyword("else")) {  // B3-CORE §3.2, B3-02 §3.1: the initialiser must be a bare call or alloc
            if ((s->expr->kind != Expr::Kind::Call && s->expr->kind != Expr::Kind::Alloc) || s->expr->parens)
                unexpected("';' (only a bare call or 'alloc' may be followed by 'else')");
            next();
            s->kind = Stmt::Kind::LetElse;
            const Token &e = expect_ident();
            s->err_name = e.text;
            s->err_span = e.span;
            Span body_span;
            s->body = block(&body_span);
            s->span = join(kw.span, body_span);
            return s;
        }
        s->span = join(kw.span, expect_punct(";").span);
        return s;
    }

    // assign_stmt = place "=" expr ";" ; place = IDENT [ "[" expr "]" ] { "." IDENT } (B8-CORE §3.2)
    std::unique_ptr<Stmt> assign_stmt() {
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Assign;
        const Token &name = next();
        s->name = name.text;
        s->name_span = name.span;
        if (at_punct("[")) {
            const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
            next();
            s->kind = Stmt::Kind::AssignIndex;
            s->expr = expr();
            expect_punct("]");
        }
        while (at_punct(".")) {
            next();
            const Token &f = expect_ident();
            s->path.emplace_back(f.text, f.span);
        }
        expect_punct("=");
        (s->kind == Stmt::Kind::AssignIndex ? s->expr2 : s->expr) = expr();
        s->span = join(name.span, expect_punct(";").span);  // §3.3: `x = y = 1;` fails here
        return s;
    }

    std::unique_ptr<Stmt> call_stmt() {  // call_stmt = [ "try" ] call ";"
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::CallStmt;
        if (at_keyword("try") && at_keyword("alloc", 1)) {  // B3-02 §3: an alloc is not a call statement
            next();
            unexpected("a call after 'try' in a call statement");
        }
        s->expr = at_keyword("try") ? try_call() : call();
        s->span = join(s->expr->span, expect_punct(";").span);
        return s;
    }

    std::unique_ptr<Stmt> if_stmt() {  // "if" expr block [ "else" ( if_stmt | block ) ]
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::If;
        const Token &kw = next();
        s->expr = expr();
        Span then_span;
        s->body = block(&then_span);
        s->span = join(kw.span, then_span);
        if (at_keyword("else")) {
            next();
            if (at_keyword("if")) {
                // §3.8: an `else if` is nested in the else branch, one level deeper.
                const Nest level(block_level_, *this, peek(), kMaxBlockLevel, "block nesting");
                s->else_branch = if_stmt();
            } else {
                auto b = std::make_unique<Stmt>();
                b->kind = Stmt::Kind::Nested;
                b->body = block(&b->span);
                s->else_branch = std::move(b);
            }
            s->span = join(kw.span, s->else_branch->span);
        }
        return s;
    }

    std::unique_ptr<Stmt> for_stmt() {  // for_stmt = "for" IDENT "in" expr ".." expr block
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::For;
        const Token &kw = next();
        const Token &name = expect_ident();
        s->name = name.text;
        s->name_span = name.span;
        expect_keyword("in");
        s->expr = expr();
        expect_punct("..");
        s->expr2 = expr();
        Span body_span;
        s->body = block(&body_span);
        s->span = join(kw.span, body_span);
        return s;
    }

    std::unique_ptr<Stmt> while_stmt() {  // while_stmt = "while" expr block (B8-CORE §3)
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::While;
        const Token &kw = next();
        s->expr = expr();
        Span body_span;
        s->body = block(&body_span);
        s->span = join(kw.span, body_span);
        return s;
    }

    std::unique_ptr<Stmt> loop_stmt() {  // loop_stmt = "loop" block
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Loop;
        const Token &kw = next();
        Span body_span;
        s->body = block(&body_span);
        s->span = join(kw.span, body_span);
        return s;
    }

    std::unique_ptr<Stmt> jump_stmt() {  // "break" ";" | "continue" ";"
        auto s = std::make_unique<Stmt>();
        const Token &kw = next();
        s->kind = kw.text == "break" ? Stmt::Kind::Break : Stmt::Kind::Continue;
        s->span = join(kw.span, expect_punct(";").span);
        return s;
    }

    // match_stmt = "match" expr "{" { arm } [ "else" "=>" block ] "}"
    // arm = pattern { "|" pattern } "=>" block (B8-CORE §3, §3.4)
    std::unique_ptr<Stmt> match_stmt() {
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Match;
        const Token &kw = next();
        s->expr = expr();
        expect_punct("{");
        std::size_t patterns = 0;
        while (!at_punct("}")) {
            Arm arm;
            arm.span = peek().span;
            if (at_keyword("else")) {
                next();
                arm.is_else = true;
            } else {
                for (;;) {
                    if (patterns++ == kMaxPatterns && !general_) fail("P004", peek(), "more than 65536 patterns (B8-CORE section 3.7)");
                    arm.patterns.push_back(pattern());
                    if (!at_punct("|")) break;
                    next();
                }
            }
            expect_punct("=>");
            {
                // B8-CORE §3.7: an arm block is one level deeper than the match.
                arm.body = block(&arm.body_span);
            }
            const bool was_else = arm.is_else;
            s->arms.push_back(std::move(arm));
            if (was_else && !at_punct("}")) unexpected("'}' (the else arm must be last)");  // §3.4
        }
        s->span = join(kw.span, expect_punct("}").span);
        return s;
    }

    // pattern = IDENT "." IDENT | INT | CHAR | "-" INT (B8-CORE §3)
    std::unique_ptr<Expr> pattern() {
        const Token &t = peek();
        if (t.kind == TokenKind::Int || t.kind == TokenKind::Char) return primary();
        if (at_punct("-")) {
            const Token &op = next();
            if (peek().kind != TokenKind::Int) unexpected("integer literal after '-' in a pattern");
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Unary;
            e->text = op.text;
            e->kids.push_back(primary());
            e->span = join(op.span, e->kids[0]->span);
            e->depth = 2;
            return e;
        }
        reject_reserved_here();
        if (t.kind != TokenKind::Ident || !at_punct(".", 1)) unexpected("pattern");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Variant;
        const Token &type = next();
        e->text = type.text;
        e->name_span = type.span;
        next();
        const Token &member = expect_ident();
        e->member = member.text;
        e->member_span = member.span;
        e->span = join(type.span, member.span);
        return e;
    }

    std::unique_ptr<Stmt> return_stmt() {  // "return" expr ";"
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Return;
        const Token &kw = next();
        s->expr = expr();
        s->span = join(kw.span, expect_punct(";").span);
        return s;
    }

    std::unique_ptr<Stmt> drop_stmt() {  // drop_stmt = "drop" IDENT ";" (B3-02 §3)
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Drop;
        const Token &kw = next();
        const Token &name = expect_ident();
        s->name = name.text;
        s->name_span = name.span;
        s->span = join(kw.span, expect_punct(";").span);
        return s;
    }

    std::unique_ptr<Stmt> fail_stmt() {  // "fail" expr ";"
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Fail;
        const Token &kw = next();
        s->expr = expr();
        s->span = join(kw.span, expect_punct(";").span);
        return s;
    }

    std::unique_ptr<Expr> binary(std::string_view op, std::unique_ptr<Expr> l, std::unique_ptr<Expr> r) const {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Binary;
        e->text = op;
        e->span = join(l->span, r->span);
        e->depth = 1 + std::max(l->depth, r->depth);
        e->kids.push_back(std::move(l));
        e->kids.push_back(std::move(r));
        check_depth(*e);  // left-deep chains are built by loops, not recursion
        return e;
    }

    int binary_precedence() const {
        if (at_punct("||")) return 1;
        if (at_punct("&&")) return 2;
        if (is_cmp_op(peek())) return 3;
        if (at_punct("|")) return 4;
        if (at_punct("^")) return 5;
        if (at_punct("&")) return 6;
        if (at_punct("<<") || at_punct(">>")) return 7;
        if (at_punct("+") || at_punct("-")) return 8;
        if (at_punct("*") || at_punct("/") || at_punct("%")) return 9;
        return 0;
    }

    std::unique_ptr<Expr> expr() { return binary_expr(1); }

    // Precedence climbing keeps left-associative chains iterative and uses at
    // most one parser frame per precedence level. This matters on hosts such as
    // MSVC where recursive descent through every precedence production can
    // exhaust bagc's intentionally bounded 1 MiB process stack before Nest can
    // report P004 for a deeply nested call expression.
    std::unique_ptr<Expr> binary_expr(int min_precedence) {
        auto e = cast_expr();
        bool saw_comparison = false;
        for (;;) {
            const int precedence = binary_precedence();
            if (precedence < min_precedence) return e;
            if (precedence == 3 && saw_comparison)
                fail("P002", peek(), "comparisons cannot be chained; add parentheses");
            const std::string_view op = next().text;
            auto rhs = binary_expr(precedence + 1);  // all binary operators are left-associative
            e = binary(op, std::move(e), std::move(rhs));
            if (precedence == 3) saw_comparison = true;
        }
    }

    std::unique_ptr<Expr> cast_expr() {  // cast_expr = unary { "as" scalar }
        auto e = unary();
        while (at_keyword("as")) {
            next();
            auto c = std::make_unique<Expr>();
            c->kind = Expr::Kind::Cast;
            c->cast_to = scalar();
            c->span = join(e->span, toks_[i_ - 1].span);
            c->depth = 1 + e->depth;
            c->kids.push_back(std::move(e));
            check_depth(*c);
            e = std::move(c);
        }
        return e;
    }

    std::unique_ptr<Expr> unary() {  // ( "-" | "!" | "~" ) unary | postfix
        if (at_punct("-") || at_punct("!") || at_punct("~")) {
            const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
            const Token &op = next();
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Unary;
            e->text = op.text;
            e->kids.push_back(unary());
            e->span = join(op.span, e->kids[0]->span);
            e->depth = 1 + e->kids[0]->depth;
            check_depth(*e);
            return e;
        }
        return postfix();
    }

    // postfix = primary { "[" index "]" | "." IDENT } ; index = ".." | expr [ ".." expr ]
    std::unique_ptr<Expr> postfix() {
        auto e = primary();
        while (at_punct("[") || at_punct(".")) {
            if (at_punct(".")) {  // B8-CORE §3.3: field access on any expression
                const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
                next();
                const Token &f = expect_ident();
                auto x = std::make_unique<Expr>();
                x->kind = Expr::Kind::Field;
                x->member = f.text;
                x->member_span = f.span;
                x->span = join(e->span, f.span);
                x->depth = 1 + e->depth;
                x->kids.push_back(std::move(e));
                check_depth(*x);
                e = std::move(x);
                continue;
            }
            const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
            next();
            auto x = std::make_unique<Expr>();
            x->text = e->kind == Expr::Kind::Name ? e->text : std::string_view{};
            int depth = e->depth;
            if (at_punct("..")) {  // a[..]
                next();
                x->kind = Expr::Kind::Slice;
                x->full = true;
                x->kids.push_back(std::move(e));
            } else {
                auto first = expr();
                depth = std::max(depth, first->depth);
                if (at_punct("..")) {
                    next();
                    if (at_punct("]")) unexpected("expression (one-sided slices are not allowed)");  // §3.3
                    auto second = expr();
                    depth = std::max(depth, second->depth);
                    x->kind = Expr::Kind::Slice;
                    x->kids.push_back(std::move(e));
                    x->kids.push_back(std::move(first));
                    x->kids.push_back(std::move(second));
                } else {
                    x->kind = Expr::Kind::Index;
                    x->kids.push_back(std::move(e));
                    x->kids.push_back(std::move(first));
                }
            }
            x->span = join(x->kids[0]->span, expect_punct("]").span);
            x->depth = 1 + depth;
            check_depth(*x);
            e = std::move(x);
        }
        return e;
    }

    // primary = INT | "true" | "false" | IDENT | IDENT "." IDENT | call | "try" call
    //         | "len" "(" expr ")" | array_lit | "(" expr ")"
    std::unique_ptr<Expr> primary() {
        const Token &t = peek();
        if (t.kind == TokenKind::Int || t.kind == TokenKind::Char) {  // B8-CORE §4.8: a CHAR is an integer literal
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Int;
            e->text = t.text;
            e->is_char = t.kind == TokenKind::Char;
            e->span = next().span;
            return e;
        }
        if (t.kind == TokenKind::Str) {  // B8-CORE §4.6
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Str;
            e->text = t.text;
            e->span = next().span;
            return e;
        }
        if (at_keyword("true") || at_keyword("false")) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Bool;
            e->bool_value = t.text == "true";
            e->text = t.text;
            e->span = next().span;
            return e;
        }
        if (at_keyword("try")) return try_call();
        if (at_keyword("alloc")) return alloc();
        const bool at_extent = general_ && !user_extent_ && peek().kind == TokenKind::Ident && peek().text == "extent" && at_punct("(", 1);
        if (at_keyword("len") || at_extent) {
            const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
            const Token &kw = next();
            expect_punct("(");
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Len;
            e->sized = at_extent;
            e->kids.push_back(expr());
            e->span = join(kw.span, expect_punct(")").span);
            e->depth = 1 + e->kids[0]->depth;
            check_depth(*e);
            return e;
        }
        if (at_punct("[")) return array_lit();
        if (at_punct("(")) {
            const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
            const Token &open = next();
            auto e = expr();
            const Token &close = expect_punct(")");
            e->span = join(open.span, close.span);
            e->depth += 1;  // §3.8: parentheses count
            e->parens = true;
            check_depth(*e);
            return e;
        }
        reject_reserved_here();
        if (t.kind == TokenKind::Ident) {
            if (at_punct("(", 1)) return call();
            if (at_punct("{", 1) && is_type_name(t.text)) return struct_lit();  // B8-CORE §3.1
            if (at_punct(".", 1) && is_type_name(t.text)) {  // E.NAME (B3-CORE §5.1, B8-CORE §3.1)
                auto e = std::make_unique<Expr>();
                e->kind = Expr::Kind::Variant;
                const Token &type = next();
                e->text = type.text;
                e->name_span = type.span;
                next();
                const Token &member = expect_ident();
                e->member = member.text;
                e->member_span = member.span;
                e->span = join(type.span, member.span);
                return e;
            }
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Name;
            e->text = t.text;
            e->span = next().span;
            e->name_span = e->span;
            return e;
        }
        unexpected("expression");
    }

    // struct_lit = IDENT "{" [ field_init { "," field_init } ] "}" ; field_init = IDENT ":" expr
    std::unique_ptr<Expr> struct_lit() {
        const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::StructLit;
        const Token &name = next();
        e->text = name.text;
        e->name_span = name.span;
        expect_punct("{");
        int depth = 0;
        if (!at_punct("}")) {
            for (;;) {
                const Token &f = expect_ident();  // §3.5: a trailing comma fails here
                expect_punct(":");
                e->fields.emplace_back(f.text, f.span);
                e->kids.push_back(expr());
                depth = std::max(depth, e->kids.back()->depth);
                if (!at_punct(",")) break;
                next();
            }
        }
        e->span = join(name.span, expect_punct("}").span);
        e->depth = 1 + depth;
        check_depth(*e);
        return e;
    }

    // array_lit = "[" expr ( ";" INT | { "," expr } ) "]"
    std::unique_ptr<Expr> array_lit() {
        const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
        const Token &open = next();
        auto e = std::make_unique<Expr>();
        e->kids.push_back(expr());
        int depth = e->kids[0]->depth;
        if (at_punct(";")) {
            next();
            e->kind = Expr::Kind::ArrayRep;
            const Token &n = expect_int();
            e->count = n.text;
            e->count_span = n.span;
        } else {
            e->kind = Expr::Kind::ArrayList;
            while (at_punct(",")) {
                next();
                if (!general_ && e->kids.size() == kMaxArrayElements)
                    fail("P004", peek(), "more than 65536 array elements (B3-CORE section 3.7)");
                e->kids.push_back(expr());  // §3.5: a trailing comma fails here
                depth = std::max(depth, e->kids.back()->depth);
            }
        }
        e->span = join(open.span, expect_punct("]").span);
        e->depth = 1 + depth;
        check_depth(*e);
        return e;
    }

    // alloc = "alloc" "[" expr ";" expr "]" (B3-02 §3, §3.3)
    std::unique_ptr<Expr> alloc() {
        const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
        const Token &kw = next();
        expect_punct("[");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Alloc;
        e->kids.push_back(expr());
        expect_punct(";");
        e->kids.push_back(expr());
        e->span = join(kw.span, expect_punct("]").span);
        e->depth = 1 + std::max(e->kids[0]->depth, e->kids[1]->depth);
        check_depth(*e);
        return e;
    }

    std::unique_ptr<Expr> try_call() {  // "try" ( call | alloc ) (B3-CORE §3.6, B3-02 §3.2)
        const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
        const Token &kw = next();
        const bool is_alloc = at_keyword("alloc");
        if (!is_alloc && (peek().kind != TokenKind::Ident || !at_punct("(", 1))) {
            reject_reserved_here();
            unexpected("a call after 'try'");
        }
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Try;
        e->kids.push_back(is_alloc ? alloc() : call());
        e->span = join(kw.span, e->kids[0]->span);
        e->depth = 1 + e->kids[0]->depth;
        check_depth(*e);
        return e;
    }

    std::unique_ptr<Expr> call() {  // call = IDENT "(" [ arg { "," arg } ] ")"
        const Nest nest(expr_nest_, *this, peek(), kMaxExprDepth, "expression nesting");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Call;
        const Token &name = expect_ident();
        e->text = name.text;
        e->name_span = name.span;
        expect_punct("(");
        if (!at_punct(")")) {
            e->kids.push_back(arg());
            while (at_punct(",")) {
                next();
                if (!general_ && e->kids.size() == kMaxParams) fail("P004", peek(), "more than 127 arguments (B1-CORE section 3.8)");
                e->kids.push_back(arg());  // §3.6: a trailing comma fails here
            }
        }
        e->span = join(name.span, expect_punct(")").span);
        for (const auto &a : e->kids) e->depth = std::max(e->depth, 1 + a->depth);
        check_depth(*e);
        return e;
    }

    // arg = [ "mut" ] expr; `mut` needs a slice expression (B3-CORE §3.4). Whether
    // its source is a bare name is a static rule (§3.3a, T003), not syntax.
    std::unique_ptr<Expr> arg() {
        if (!at_keyword("mut")) return expr();
        const Token &kw = next();
        auto e = expr();
        if (e->kind != Expr::Kind::Slice || e->parens)
            fail_at("P001", e->span, "'mut' must be followed by a slice expression, such as 'mut a[..]'");
        e->is_mut = true;
        e->span = join(kw.span, e->span);
        return e;
    }
};

std::string dump_type(const Type &t) {
    switch (t.kind) {
    case Type::Kind::Scalar: return scalar_name(t.scalar);
    case Type::Kind::Error:
    case Type::Kind::Struct:
    case Type::Kind::Enum: return std::string(t.error);
    case Type::Kind::Array: return "(array " + std::to_string(t.len) + " " + dump_type(t.element()) + ")";
    case Type::Kind::Slice: return std::string(t.is_mut ? "(slice-mut " : "(slice ") + dump_type(t.element()) + ")";
    case Type::Kind::Own: return "(own " + dump_type(t.element()) + ")";
    }
    return "?";
}

void dump_expr(const Expr &e, std::string &out);

void dump_kids(const char *head, const Expr &e, std::string &out) {
    out += "(";
    out += head;
    for (const auto &k : e.kids) {
        out += " ";
        dump_expr(*k, out);
    }
    out += ")";
}

void dump_expr(const Expr &e, std::string &out) {
    check_host_stack();
    switch (e.kind) {
    case Expr::Kind::Int:
    case Expr::Kind::Bool:
    case Expr::Kind::Name:
    case Expr::Kind::Str:
        out += e.text;
        return;
    case Expr::Kind::Field:
        out += "(field ";
        dump_expr(*e.kids[0], out);
        out += " ";
        out += e.member;
        out += ")";
        return;
    case Expr::Kind::StructLit:
        out += "(struct-lit ";
        out += e.text;
        for (std::size_t k = 0; k < e.kids.size(); k++) {
            out += " (";
            out += e.fields[k].first;
            out += " ";
            dump_expr(*e.kids[k], out);
            out += ")";
        }
        out += ")";
        return;
    case Expr::Kind::Unary:
        out += e.text == "-" ? "(neg " : e.text == "!" ? "(not " : "(bitnot ";
        dump_expr(*e.kids[0], out);
        out += ")";
        return;
    case Expr::Kind::Binary:
        dump_kids(std::string(e.text).c_str(), e, out);
        return;
    case Expr::Kind::Call:
        out += "(call ";
        out += e.text;
        for (const auto &a : e.kids) {
            out += " ";
            dump_expr(*a, out);
        }
        out += ")";
        return;
    case Expr::Kind::Index:
        dump_kids("index", e, out);
        return;
    case Expr::Kind::Slice:
        if (e.is_mut) out += "(mut ";
        if (e.full) {
            out += "(slice ";
            dump_expr(*e.kids[0], out);
            out += " _ _)";
        } else {
            dump_kids("slice", e, out);
        }
        if (e.is_mut) out += ")";
        return;
    case Expr::Kind::Cast:
        out += "(as ";
        dump_expr(*e.kids[0], out);
        out += " ";
        out += scalar_name(e.cast_to);
        out += ")";
        return;
    case Expr::Kind::Alloc:
        dump_kids("alloc", e, out);
        return;
    case Expr::Kind::Try:
        dump_kids("try", e, out);
        return;
    case Expr::Kind::Len:
        dump_kids(e.sized ? "extent" : "len", e, out);
        return;
    case Expr::Kind::Variant:
        out += "(variant ";
        out += e.text;
        out += " ";
        out += e.member;
        out += ")";
        return;
    case Expr::Kind::ArrayRep:
        out += "(array-rep ";
        dump_expr(*e.kids[0], out);
        out += " ";
        out += e.count;
        out += ")";
        return;
    case Expr::Kind::ArrayList:
        dump_kids("array", e, out);
        return;
    }
}

void dump_block(const Block &b, std::string &out);

void dump_stmt(const Stmt &s, std::string &out) {
    switch (s.kind) {
    case Stmt::Kind::Let:
        out += s.is_mut ? "(let-mut " : "(let ";
        out += s.name;
        out += " ";
        out += s.annotation ? dump_type(*s.annotation) : "_";
        out += " ";
        dump_expr(*s.expr, out);
        out += ")";
        return;
    case Stmt::Kind::LetElse:
        out += s.is_mut ? "(let-else-mut " : "(let-else ";
        out += s.name;
        out += " ";
        out += s.annotation ? dump_type(*s.annotation) : "_";
        out += " ";
        dump_expr(*s.expr, out);
        out += " ";
        out += s.err_name;
        out += " ";
        dump_block(s.body, out);
        out += ")";
        return;
    case Stmt::Kind::Assign:
    case Stmt::Kind::AssignIndex:
        if (!s.path.empty()) {  // B8-CORE §3.8: (set-field PLACE V)
            std::string place = std::string(s.name);
            if (s.kind == Stmt::Kind::AssignIndex) {
                place = "(index " + place + " ";
                dump_expr(*s.expr, place);
                place += ")";
            }
            for (const auto &[f, span] : s.path) place = "(field " + place + " " + std::string(f) + ")";
            out += "(set-field " + place + " ";
            dump_expr(s.kind == Stmt::Kind::AssignIndex ? *s.expr2 : *s.expr, out);
            out += ")";
            return;
        }
        if (s.kind == Stmt::Kind::AssignIndex) break;
        out += "(set ";
        out += s.name;
        out += " ";
        dump_expr(*s.expr, out);
        out += ")";
        return;
    default:
        break;
    }
    switch (s.kind) {
    case Stmt::Kind::AssignIndex:
        out += "(set-index ";
        out += s.name;
        out += " ";
        dump_expr(*s.expr, out);
        out += " ";
        dump_expr(*s.expr2, out);
        out += ")";
        return;
    case Stmt::Kind::If:
        out += "(if ";
        dump_expr(*s.expr, out);
        out += " ";
        dump_block(s.body, out);
        if (s.else_branch) {
            out += " ";
            dump_stmt(*s.else_branch, out);
        }
        out += ")";
        return;
    case Stmt::Kind::For:
        out += "(for ";
        out += s.name;
        out += " ";
        dump_expr(*s.expr, out);
        out += " ";
        dump_expr(*s.expr2, out);
        out += " ";
        dump_block(s.body, out);
        out += ")";
        return;
    case Stmt::Kind::Return:
        out += "(return ";
        dump_expr(*s.expr, out);
        out += ")";
        return;
    case Stmt::Kind::Drop:
        out += "(drop ";
        out += s.name;
        out += ")";
        return;
    case Stmt::Kind::Fail:
        out += "(fail ";
        dump_expr(*s.expr, out);
        out += ")";
        return;
    case Stmt::Kind::CallStmt:
        out += "(do ";
        dump_expr(*s.expr, out);
        out += ")";
        return;
    case Stmt::Kind::Nested:
        dump_block(s.body, out);
        return;
    case Stmt::Kind::While:
        out += "(while ";
        dump_expr(*s.expr, out);
        out += " ";
        dump_block(s.body, out);
        out += ")";
        return;
    case Stmt::Kind::Loop:
        out += "(loop ";
        dump_block(s.body, out);
        out += ")";
        return;
    case Stmt::Kind::Break:
        out += "(break)";
        return;
    case Stmt::Kind::Continue:
        out += "(continue)";
        return;
    case Stmt::Kind::Match:
        out += "(match ";
        dump_expr(*s.expr, out);
        for (const Arm &a : s.arms) {
            out += " (arm ";
            if (a.is_else) {
                out += "else";
            } else {
                out += "(";
                for (std::size_t k = 0; k < a.patterns.size(); k++) {
                    if (k) out += " ";
                    dump_expr(*a.patterns[k], out);
                }
                out += ")";
            }
            out += " ";
            dump_block(a.body, out);
            out += ")";
        }
        out += ")";
        return;
    default:
        return;
    }
}

void dump_block(const Block &b, std::string &out) {
    out += "(block";
    for (const auto &s : b) {
        out += " ";
        dump_stmt(*s, out);
    }
    out += ")";
}

void dump_function(const Function &f, std::string &out) {
    if (f.extern_kind == ExternKind::Import) out += "(extern-c-import ";
    else if (f.extern_kind == ExternKind::Export) out += "(extern-c-export ";
    else out += "(fn ";
    out += f.name;
    if (!f.extern_name.empty()) {
        out += " as ";
        out += f.extern_name;
    }
    out += " (";
    for (std::size_t i = 0; i < f.params.size(); i++) {
        if (i) out += " ";
        out += "(";
        out += f.params[i].name;
        out += " ";
        out += dump_type(f.params[i].type);
        out += ")";
    }
    out += ") ";
    if (f.error) {
        out += "(" + dump_type(f.return_type) + " ! " + std::string(*f.error) + ")";
    } else {
        out += dump_type(f.return_type);
    }
    if (f.extern_kind != ExternKind::Import) {
        out += " ";
        dump_block(f.body, out);
    }
    out += ")\n";
}

void dump_error(const ErrorDecl &d, std::string &out) {
    out += "(error ";
    out += d.name;
    for (const Variant &v : d.variants) {
        const auto value = literal_value(v.value);
        out += " (";
        out += v.name;
        out += " ";
        out += value ? std::to_string(*value) : std::string(v.value);  // values print in decimal
        out += ")";
    }
    out += ")\n";
}

}  // namespace

ParseResult parse(const std::vector<Token> &tokens, bool general) {
    ParseResult r;
    try {
        r.program = Parser(tokens, general).program();
    } catch (const ParseError &e) {
        r.error = e.diag;
    }
    return r;
}

ParseAnalysisResult parse_for_analysis(const std::vector<Token> &tokens, bool general) {
    ParseAnalysisResult r = Parser(tokens, general).program_for_analysis();
    r.program.general = general;
    return r;
}

std::string dump(const Program &program) {
    std::string out;
    for (const auto &[kind, i] : program.order) {
        switch (kind) {
        case ItemKind::Error: dump_error(program.errors[i], out); break;
        case ItemKind::Function: dump_function(program.functions[i], out); break;
        case ItemKind::Struct: {  // B8-CORE §3.8
            const StructDecl &d = program.structs[i];
            out += (d.is_extern_c ? "(extern-c-struct " : "(struct ") + std::string(d.name);
            for (const Field &f : d.fields) out += " (" + std::string(f.name) + " " + dump_type(f.type) + ")";
            out += ")\n";
            break;
        }
        case ItemKind::Enum: {
            const EnumDecl &d = program.enums[i];
            out += "(enum " + std::string(d.name);
            for (const auto &[v, span] : d.variants) out += " " + std::string(v);
            out += ")\n";
            break;
        }
        }
    }
    return out;
}

}  // namespace bag
