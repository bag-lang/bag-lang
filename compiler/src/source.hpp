// Source text and positions (B1-CORE §1, §2.8).
#pragma once

#include <cstddef>
#include <string>

namespace bag {

// 1-based line and byte column (B1-CORE §2.8: columns count bytes).
struct Pos {
    std::size_t line = 1;
    std::size_t col = 1;
};

// A token or diagnostic location: first byte and one-past-last byte offset,
// plus the line/column of the first byte.
struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;
    Pos start;
};

struct SourceFile {
    std::string path;
    std::string bytes;
};

}  // namespace bag
