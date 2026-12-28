// SHA-256 (FIPS 180-4), dependency-free, for build manifests (B2-03).
#pragma once

#include <string>
#include <string_view>

namespace bag {

// Lower-case hex digest of `data`.
std::string sha256_hex(std::string_view data);

}  // namespace bag
