#pragma once

#include "aipa/core/result.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace aipa {

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;
    using Storage = std::variant<std::monostate, bool, std::uint64_t, std::string, Array, Object>;

    Storage value;

    [[nodiscard]] const Object* object() const noexcept;
    [[nodiscard]] const Array* array() const noexcept;
    [[nodiscard]] const std::string* string() const noexcept;
    [[nodiscard]] const std::uint64_t* unsigned_integer() const noexcept;
    [[nodiscard]] const bool* boolean() const noexcept;
};

// Escape string content for JSON; replace invalid UTF-8 bytes with U+FFFD.
[[nodiscard]] std::string escape_json_string(std::string_view value);

[[nodiscard]] Result<JsonValue> parse_json(std::string_view input,
                                           std::size_t max_depth = 64U);

} // namespace aipa
