#pragma once

#include "aipa/core/result.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace aipa {

struct ExchangeSessionInfo {
    std::string session_id;
    std::string name;
    std::string created_at;
    std::string updated_at;
    std::string status{"active"};
    std::uint64_t next_turn{1};
    std::string current_turn;
};

struct ExchangeStatusInfo {
    ExchangeSessionInfo session;
    std::uint64_t pending_requests{0};
    bool has_current_bundle{false};
    std::filesystem::path current_directory;
};

class ExchangeWorkspace {
public:
    [[nodiscard]] static Result<ExchangeWorkspace> initialize(
        const ProjectRoot& project, const ProjectConfig& config, std::string project_id);
    [[nodiscard]] static Result<ExchangeWorkspace> open(
        const ProjectRoot& project, const ProjectConfig& config);

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return root_; }
    [[nodiscard]] const std::string& project_id() const noexcept { return project_id_; }
    [[nodiscard]] const std::string& active_session_id() const noexcept { return active_session_id_; }
    [[nodiscard]] std::uint64_t max_bundle_bytes() const noexcept { return config_.max_bundle_bytes; }
    [[nodiscard]] bool keep_history() const noexcept { return config_.keep_history; }
    [[nodiscard]] std::filesystem::path session_path(const std::string& session_id) const;
    [[nodiscard]] std::filesystem::path active_session_path() const;

    [[nodiscard]] Result<ExchangeSessionInfo> active_session() const;
    [[nodiscard]] Result<std::vector<ExchangeSessionInfo>> list_sessions() const;
    [[nodiscard]] Result<ExchangeSessionInfo> create_session(const std::string& name);
    [[nodiscard]] Result<void> use_session(const std::string& session_id);
    [[nodiscard]] Result<ExchangeStatusInfo> status() const;

private:
    ExchangeWorkspace(std::filesystem::path root, std::string project_id,
                      std::string active_session_id, const ExchangeConfig config)
        : root_(std::move(root)), project_id_(std::move(project_id)),
          active_session_id_(std::move(active_session_id)), config_(config) {}

    std::filesystem::path root_;
    std::string project_id_;
    std::string active_session_id_;
    ExchangeConfig config_;
};

class ExchangePackageBuilder {
public:
    // Files are copied into an isolated staging directory, checksummed and
    // published by directory rename. `files` contains (source, safe basename).
    [[nodiscard]] static Result<std::filesystem::path> publish(
        const ExchangeWorkspace& workspace,
        const ExchangeSessionInfo& session,
        const std::vector<std::pair<std::filesystem::path, std::string>>& files,
        const std::string& bundle_kind,
        const std::string& project_id,
        const std::string& source_request_id = {});
};

} // namespace aipa
