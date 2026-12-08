#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"

#include <filesystem>

namespace aipa {

struct ScanReport {
    ProjectIndex index;
    std::filesystem::path json_index_file;
    std::filesystem::path project_map_file;
    std::filesystem::path file_list_file;
};

class ScanService {
public:
    [[nodiscard]] static Result<ScanReport> execute(
        const ProjectRoot& project,
        const ProjectConfig& config);
};

} // namespace aipa
