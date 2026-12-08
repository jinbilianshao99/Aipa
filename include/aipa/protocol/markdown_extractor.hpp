#pragma once

#include "aipa/core/result.hpp"

#include <string>
#include <string_view>

namespace aipa {

class MarkdownExtractor {
public:
    [[nodiscard]] static Result<std::string> extract_aipa_request(std::string_view markdown);
    [[nodiscard]] static Result<std::string> extract_aipa_patch(std::string_view markdown);
    [[nodiscard]] static Result<std::string> extract_aipa_plan(std::string_view markdown);
};

} // namespace aipa
