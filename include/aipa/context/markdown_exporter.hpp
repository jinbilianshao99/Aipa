#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"

#include <filesystem>

namespace aipa {

class MarkdownExporter {
public:
    [[nodiscard]] static Result<void> write_project_map(
        const ProjectIndex& index,
        const std::filesystem::path& output_file);

    [[nodiscard]] static Result<void> write_file_list(
        const ProjectIndex& index,
        const std::filesystem::path& output_file);
};

} // namespace aipa
