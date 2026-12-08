#pragma once

#include <string>
#include <string_view>

namespace aipa {

// Self-contained SHA-256 implementation. It avoids an additional runtime
// dependency and is used for stable file identity/version checks.
[[nodiscard]] std::string sha256(std::string_view data);

} // namespace aipa
