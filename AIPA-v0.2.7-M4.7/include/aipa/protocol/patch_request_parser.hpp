#pragma once

#include "aipa/core/result.hpp"
#include "aipa/protocol/patch_request.hpp"

#include <string_view>

namespace aipa {

class PatchRequestParser {
public:
    [[nodiscard]] static Result<PatchRequest> parse_markdown(std::string_view input);
    [[nodiscard]] static Result<PatchRequest> parse_json(std::string_view input);
};

} // namespace aipa
