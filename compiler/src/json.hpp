// Shared bounded JSON reader for hosted tooling (LSP and project manifests).
// Enforces explicit input-size and nesting-depth bounds so neither bagc lsp
// nor bag-project.json loading can exhaust the 1 MiB stack or unbounded memory.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace bag {

constexpr std::size_t kMaxJsonBytes = 16 * 1024 * 1024;
constexpr int kMaxJsonDepth = 128;

struct JsonLimits {
    std::size_t max_bytes = kMaxJsonBytes;
    int max_depth = kMaxJsonDepth;
};

struct JsonMember;

struct JsonValue {
    enum class Kind { Null, Bool, Int, Float, String, Array, Object };

    Kind kind = Kind::Null;
    bool bool_val = false;
    long long int_val = 0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    // Not std::pair: its constructors' constraints ask whether JsonValue is default constructible, which asks for this
    // very vector's element type before that is complete (Clang 23 with libstdc++ 16 refuses it, R3 PL-04).
    std::vector<JsonMember> obj_val;

    // First-match lookup for object members, preserving existing LSP/manifest semantics.
    [[nodiscard]] const JsonValue *get(std::string_view key) const;
    [[nodiscard]] std::string get_str(std::string_view key, std::string_view def = "") const;
    [[nodiscard]] long long get_int(std::string_view key, long long def = 0) const;
};

struct JsonMember {
    std::string key;
    JsonValue value;
};

// Parses a complete RFC 8259 JSON document within `limits`.
// Returns true on success; on failure returns false and writes a diagnostic into `err` if non-null.
bool parse_json(std::string_view src, JsonValue &out, std::string *err = nullptr, JsonLimits limits = {});

}  // namespace bag
