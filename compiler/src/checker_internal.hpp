// Narrow internal phase facade used by check_analysis.cpp to drive item-by-item
// analysis without exposing Checker's private state or internal rule methods (A3.5).
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string_view>

#include "ast.hpp"
#include "check_observer.hpp"
#include "checker.hpp"
#include "diag.hpp"

namespace bag {

class CheckerSession {
public:
    CheckerSession(const Program &program, TypeTable *types, CheckObserver *observer, CheckRecovery *recovery);
    ~CheckerSession();
    CheckerSession(const CheckerSession &) = delete;
    CheckerSession &operator=(const CheckerSession &) = delete;

    void register_builtins();
    std::optional<Diagnostic> register_item(ItemKind kind, std::size_t index);
    std::optional<Diagnostic> check_error_decl(const ErrorDecl &d);
    std::optional<Diagnostic> check_enum_decl(const EnumDecl &d);
    std::optional<Diagnostic> check_struct_decl(const StructDecl &d);
    std::optional<Diagnostic> check_struct_size(const StructDecl &d);
    std::optional<Diagnostic> check_extern_struct(const StructDecl &d);
    std::optional<Diagnostic> check_function(const Function &f);
    std::optional<Diagnostic> check_main();
    [[nodiscard]] const std::map<std::string_view, std::uint64_t> &struct_sizes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace bag
