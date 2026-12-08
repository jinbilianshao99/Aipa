#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/protocol/read_request.hpp"

namespace aipa {

[[nodiscard]] bool is_valid_read_request_id(std::string_view value);

class ReadRequestValidator {
public:
    [[nodiscard]] static Result<void> validate(
        const ReadRequest& request,
        const ProjectConfig& config,
        const ProjectIndex& index);
};

} // namespace aipa
