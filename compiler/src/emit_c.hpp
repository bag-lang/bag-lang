// B2 C backend (ADR-0013 §7–§11): validated IR -> readable ISO C11.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "ir.hpp"

namespace bag {

// `source_name` appears in the header comment only. The module must have
// passed ir::validate(). Output is deterministic: equal input, equal bytes.
std::string emit_c(const ir::Module &m, const std::string &source_name, bool general_profile = false,
                   std::optional<std::uint64_t> allocation_budget_bytes = std::nullopt,
                   std::optional<std::uint64_t> call_budget = std::nullopt,
                   const std::string &library_prefix = std::string());

}  // namespace bag
