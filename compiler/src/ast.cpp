// Helpers for the AST's types and literals (B3-CORE §2.2, §4.1, B8-CORE §2.3).
#include "ast.hpp"

#include "token.hpp"

namespace bag {

const char *scalar_name(Scalar s) {
    switch (s) {
    case Scalar::I64: return "i64";
    case Scalar::U8: return "u8";
    case Scalar::U16: return "u16";
    case Scalar::U32: return "u32";
    case Scalar::U64: return "u64";
    case Scalar::Size: return "size";
    case Scalar::Bool: return "bool";
    }
    return "?";
}

std::string type_name(const Type &t) {
    switch (t.kind) {
    case Type::Kind::Scalar: return scalar_name(t.scalar);
    case Type::Kind::Error:
    case Type::Kind::Struct:
    case Type::Kind::Enum: return std::string(t.error);
    case Type::Kind::Array: return "[" + std::to_string(t.len) + "]" + type_name(t.element());
    case Type::Kind::Slice: return std::string(t.is_mut ? "[]mut " : "[]") + type_name(t.element());
    case Type::Kind::Own: return std::string("own []") + type_name(t.element());
    }
    return "?";
}

const ErrorDecl &builtin_alloc_error() {
    static const ErrorDecl decl = [] {
        ErrorDecl d;
        d.name = "Alloc";
        d.variants.push_back(Variant{"EXHAUSTED", Span{}, "1", Span{}});
        return d;
    }();
    return decl;
}

const std::vector<Function> &builtin_io_functions() {
    static const std::vector<Function> fns = [] {
        std::vector<Function> v;
        auto add = [&](std::string_view name, std::string_view param, bool is_mut) {
            Function f;
            f.name = name;
            Type t = Type::sequence_of(Type::Kind::Slice, Type::of(Scalar::U8));
            t.is_mut = is_mut;
            f.params.push_back(Param{param, Span{}, t});
            f.return_type = Type::I64;
            v.push_back(std::move(f));
        };
        add("read_stdin", "buf", true);
        add("write_stdout", "bytes", false);
        add("write_stderr", "bytes", false);
        return v;
    }();
    return fns;
}

const std::vector<HostPrimitive> &host_primitives() {
    static const std::vector<HostPrimitive> prims = [] {
        std::vector<HostPrimitive> v;
        const Type bytes = Type::sequence_of(Type::Kind::Slice, Type::of(Scalar::U8));
        Type mut_bytes = bytes;
        mut_bytes.is_mut = true;
        auto add = [&](std::string_view name, unsigned service, std::vector<std::pair<std::string_view, Type>> params) {
            Function f;
            f.name = name;
            for (auto &[n, t] : params) f.params.push_back(Param{n, Span{}, t});
            f.return_type = Type::I64;
            v.push_back(HostPrimitive{std::move(f), service});
        };
        add("sys_file_size", kServiceFiles, {{"path", bytes}});
        add("sys_file_read", kServiceFiles, {{"path", bytes}, {"offset", Type::I64}, {"buf", mut_bytes}});
        add("sys_file_write", kServiceFiles, {{"path", bytes}, {"bytes", bytes}, {"mode", Type::I64}});
        add("sys_clock_ns", kServiceClock, {});
        add("sys_sleep_until_ns", kServiceClock, {{"t", Type::I64}});
        add("sys_console_raw", kServiceConsole, {{"on", Type::I64}});
        add("sys_console_poll", kServiceConsole, {{"buf", mut_bytes}});
        const Type pixels = Type::sequence_of(Type::Kind::Slice, Type::of(Scalar::U32));  // B-04
        add("sys_window_open", kServiceWindow, {{"width", Type::I64}, {"height", Type::I64}, {"title", bytes}});
        add("sys_window_present", kServiceWindow, {{"pixels", pixels}});
        add("sys_window_poll", kServiceWindow, {{"buf", mut_bytes}});
        add("sys_window_close", kServiceWindow, {});
        return v;
    }();
    return prims;
}

const HostPrimitive *host_primitive(std::string_view name) {
    for (const HostPrimitive &p : host_primitives())
        if (p.f.name == name) return &p;
    return nullptr;
}

unsigned host_service_of(std::string_view name) {
    if (const HostPrimitive *p = host_primitive(name)) return p->service;
    if (name == "file_size" || name == "file_read" || name == "file_write") return kServiceFiles;
    if (name == "clock_ns" || name == "sleep_until_ns") return kServiceClock;
    if (name == "console_raw" || name == "console_poll") return kServiceConsole;
    if (name == "window_open" || name == "window_present" || name == "window_poll" || name == "window_close")
        return kServiceWindow;
    return 0;
}

const char *host_service_name(unsigned service) {
    return service == kServiceFiles ? "files" : service == kServiceClock ? "clock" : service == kServiceConsole ? "console" : "window";
}

bool is_host_call(std::string_view name, unsigned allowed) {
    const HostPrimitive *p = host_primitive(name);
    return p && (allowed & p->service);
}

bool block_can_complete(const Block &b) { return b.empty() || can_complete(*b.back()); }

bool can_complete(const Stmt &s) {
    switch (s.kind) {
    case Stmt::Kind::Return:
    case Stmt::Kind::Fail:
    case Stmt::Kind::Break:
    case Stmt::Kind::Continue: return false;
    case Stmt::Kind::Nested: return block_can_complete(s.body);
    case Stmt::Kind::If: return !s.else_branch || block_can_complete(s.body) || can_complete(*s.else_branch);
    case Stmt::Kind::Match:
        for (const Arm &a : s.arms)
            if (block_can_complete(a.body)) return true;
        return s.arms.empty();  // rejected as T026 anyway
    case Stmt::Kind::Loop: return has_break(s.body);
    default: return true;  // let, let-else, assignments, calls, drop, for, while
    }
}

namespace {
bool breaks_out(const Stmt &s) {  // a `break` in s belonging to the enclosing loop
    switch (s.kind) {
    case Stmt::Kind::Break: return true;
    case Stmt::Kind::Nested:
    case Stmt::Kind::LetElse: return has_break(s.body);
    case Stmt::Kind::If: return has_break(s.body) || (s.else_branch && breaks_out(*s.else_branch));
    case Stmt::Kind::Match:
        for (const Arm &a : s.arms)
            if (has_break(a.body)) return true;
        return false;
    default: return false;  // nested loops own their breaks
    }
}
}  // namespace

bool has_break(const Block &body) {
    for (const auto &s : body)
        if (breaks_out(*s)) return true;
    return false;
}

bool is_io_builtin(std::string_view name) {
    return name == "read_stdin" || name == "write_stdout" || name == "write_stderr";
}

std::optional<std::uint64_t> literal_value(std::string_view text) {
    if (!text.empty() && text[0] == '\'') return static_cast<unsigned char>(literal_bytes(text)[0]);  // B8 §2.3
    const bool hex = text.size() > 2 && text[0] == '0' && text[1] == 'x';
    const std::uint64_t base = hex ? 16 : 10;
    std::uint64_t v = 0;
    for (std::size_t i = hex ? 2 : 0; i < text.size(); i++) {
        const char c = text[i];
        const std::uint64_t d = (c >= '0' && c <= '9') ? static_cast<std::uint64_t>(c - '0')
                                : (c >= 'a' && c <= 'f') ? static_cast<std::uint64_t>(c - 'a' + 10)
                                                         : static_cast<std::uint64_t>(c - 'A' + 10);
        if (v > (UINT64_MAX - d) / base) return std::nullopt;  // v * base + d would exceed 2^64 - 1
        v = v * base + d;
    }
    return v;
}

}  // namespace bag
