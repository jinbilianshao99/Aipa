#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"
#include "aipa/protocol/patch_request.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>


namespace aipa {

struct PatchFilePlan {
    std::string path;
    PatchOperationKind operation{PatchOperationKind::Replace};
    bool existed{false};
    bool is_directory{false};
    std::uint32_t mode{0644U};
    std::string before_sha256;
    std::string after_sha256;
    std::string before_content;
    std::string after_content;
};

struct PatchPlan {
    std::string patch_id;
    std::string project_id;
    std::string request_sha256;
    std::string summary;
    std::vector<PatchFilePlan> files;
    std::string diff;
};

struct PatchApplyReport {
    std::string patch_id;
    std::filesystem::path archive_directory;
    std::filesystem::path backup_directory;
    std::uint64_t files_changed{0};
    bool backups_created{false};
};

class PatchService {
public:
    [[nodiscard]] static Result<PatchPlan> prepare(
        const ProjectRoot& project, const ProjectConfig& config,
        const ProjectIndex& index, const PatchRequest& request,
        std::string_view original_request);

    [[nodiscard]] static Result<std::filesystem::path> save_preview(
        const ProjectRoot& project, const ProjectConfig& config,
        const PatchPlan& plan, std::string_view original_request);

    [[nodiscard]] static Result<PatchApplyReport> apply(
        const ProjectRoot& project, const ProjectConfig& config,
        const ProjectIndex& index, const PatchRequest& request,
        std::string_view original_request, bool explicitly_confirmed);

    [[nodiscard]] static Result<std::uint64_t> recover(
        const ProjectRoot& project, const ProjectConfig& config,
        const std::string& patch_id = {});

#if defined(AIPA_BUILD_TESTING)
    enum class TestFaultPoint {
        after_journal,
        after_backup,
        after_first_commit,
        before_commit_marker,
        before_result_publish,
    };

    enum class TestFaultAction {
        none,
        interrupt,
        externally_modify_target,
    };

    struct TestFaultInjection {
        TestFaultPoint point{TestFaultPoint::after_journal};
        TestFaultAction action{TestFaultAction::none};
        std::string externally_modified_content;
    };

    [[nodiscard]] static ErrorCode set_test_fault_injection(TestFaultInjection injection);
    [[nodiscard]] static TestFaultInjection test_fault_injection();
    static void clear_test_fault_injection();
#endif
};

#if defined(AIPA_BUILD_TESTING)
[[nodiscard]] inline std::string_view to_string(PatchService::TestFaultPoint point) noexcept {
    switch (point) {
        case PatchService::TestFaultPoint::after_journal: return "after_journal";
        case PatchService::TestFaultPoint::after_backup: return "after_backup";
        case PatchService::TestFaultPoint::after_first_commit: return "after_first_commit";
        case PatchService::TestFaultPoint::before_commit_marker: return "before_commit_marker";
        case PatchService::TestFaultPoint::before_result_publish: return "before_result_publish";
    }
    return "unknown";
}
#endif

} // namespace aipa
