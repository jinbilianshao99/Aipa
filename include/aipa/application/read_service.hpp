#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"
#include "aipa/protocol/read_request.hpp"
#include "aipa/reader/read_result.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace aipa {

struct ReadExecutionOptions {
    std::uint64_t max_output_bytes{0};
    std::uint64_t chunk_bytes{0};
};

struct ReadServiceReport {
    ReadExecutionResult execution;
    std::filesystem::path response_directory;
    std::uint64_t markdown_bytes{0};
    bool already_executed{false};
};

class ReadService {
public:
    [[nodiscard]] static Result<void> validate(
        const ReadRequest& request,
        const ProjectConfig& config,
        const ProjectIndex& index);

    [[nodiscard]] static Result<ReadServiceReport> execute(
        const ProjectRoot& project,
        const ProjectConfig& config,
        const ProjectIndex& index,
        const ReadRequest& request,
        std::string_view original_request,
        ReadExecutionOptions options = {},
        std::string_view attempt_id = {});
};

} // namespace aipa
