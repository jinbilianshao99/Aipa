#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"

#include <filesystem>

namespace aipa {

class ProjectIndexStore {
public:
    [[nodiscard]] static Result<void> save_json(
        const ProjectIndex& index,
        const std::filesystem::path& output_file);
};

} // namespace aipa
