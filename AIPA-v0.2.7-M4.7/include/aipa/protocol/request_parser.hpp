#pragma once

#include "aipa/core/result.hpp"
#include "aipa/protocol/read_request.hpp"

#include <string_view>

namespace aipa {

class ReadRequestParser {
public:
    [[nodiscard]] static Result<ReadRequest> parse_markdown(std::string_view input);
    [[nodiscard]] static Result<ReadRequest> parse_json(std::string_view input);
};

} // namespace aipa
