#pragma once

#include "aipa/core/result.hpp"
#include "aipa/exchange/exchange_workspace.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"

#include <filesystem>
#include <string>

namespace aipa {

struct ExchangePackageReport {
    std::filesystem::path directory;
    std::uint64_t file_count{0};
    std::string project_id;
};

// Application-level orchestration for the exchange workspace. Protocol parsing,
// reading, context construction and response formatting remain delegated to
// their existing M2/M3 services.
class ExchangeService {
public:
    [[nodiscard]] static Result<ExchangeWorkspace> initialize(
        const ProjectRoot& project, const ProjectConfig& config);

    [[nodiscard]] static Result<ExchangePackageReport> prepare_initial_context(
        const ProjectRoot& project, const ProjectConfig& config,
        const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
        const std::string& preset_name);
    [[nodiscard]] static Result<ExchangePackageReport> prepare_initial_context(
        const ProjectRoot& project, const ProjectConfig& config,
        const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
        const std::string& preset_name, const ProjectIndex& scanned_index);

    [[nodiscard]] static Result<ExchangePackageReport> publish_read_response(
        const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
        const std::filesystem::path& response_directory, const std::string& request_id);
};

} // namespace aipa
