// B3-02 §5: the ownership-state rules (T020–T022), checked after every other
// static rule has passed (§5.8). See ownership.cpp.
#pragma once

#include <optional>

#include "ast.hpp"
#include "checker.hpp"
#include "diag.hpp"

namespace bag {

std::optional<Diagnostic> check_ownership(const Program &program, const TypeTable &types);
std::optional<Diagnostic> check_function_ownership(const Function &f, const TypeTable &types);

}  // namespace bag
