#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"

namespace aipa {

class ProjectScanner {
public:
    [[nodiscard]] static Result<ProjectIndex> scan(
        const ProjectRoot& project,
        const ProjectConfig& config);
};

} // namespace aipa
