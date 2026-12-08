#pragma once

#include "aipa/core/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace aipa {

enum class TaskStatus {
    Active,
    Blocked,
    Paused,
    Completed
};

enum class TaskListField {
    Constraint,
    Decision,
    Completed,
    NextAction,
    Verification
};

struct TaskState {
    std::uint32_t schema_version{1};
    std::string session_id;
    std::uint64_t revision{0};
    TaskStatus status{TaskStatus::Active};
    std::string goal;
    std::vector<std::string> constraints;
    std::vector<std::string> decisions;
    std::vector<std::string> completed;
    std::vector<std::string> next_actions;
    std::vector<std::string> verification;
    std::string created_at;
    std::string updated_at;
    std::string checksum;
};

struct TaskCheckpointInfo {
    std::string checkpoint_id;
    std::uint64_t revision{0};
    std::string created_at;
    std::string checksum;
};

class TaskStateStore {
public:
    static constexpr std::uint64_t max_state_bytes = 1024ULL * 1024ULL;
    static constexpr std::size_t max_list_items = 256U;
    static constexpr std::size_t max_item_bytes = 8192U;

    [[nodiscard]] static Result<TaskState> load_or_create(
        const std::filesystem::path& session_directory,
        std::string_view session_id);

    [[nodiscard]] static Result<TaskState> load(
        const std::filesystem::path& session_directory,
        std::string_view session_id);

    [[nodiscard]] static Result<TaskState> set_goal(
        const std::filesystem::path& session_directory,
        std::string_view session_id,
        std::string_view goal);

    [[nodiscard]] static Result<TaskState> set_status(
        const std::filesystem::path& session_directory,
        std::string_view session_id,
        TaskStatus status);

    [[nodiscard]] static Result<TaskState> add_item(
        const std::filesystem::path& session_directory,
        std::string_view session_id,
        TaskListField field,
        std::string_view item);

    [[nodiscard]] static Result<std::string> create_checkpoint(
        const std::filesystem::path& session_directory,
        std::string_view session_id);

    [[nodiscard]] static Result<std::vector<TaskCheckpointInfo>> list_checkpoints(
        const std::filesystem::path& session_directory,
        std::string_view session_id);

    [[nodiscard]] static Result<TaskState> load_checkpoint(
        const std::filesystem::path& session_directory,
        std::string_view session_id,
        std::string_view checkpoint_id);

    // Restores task metadata only (never project files); creates a new revision.
    [[nodiscard]] static Result<TaskState> restore_checkpoint(
        const std::filesystem::path& session_directory,
        std::string_view session_id,
        std::string_view checkpoint_id);

    [[nodiscard]] static Result<std::string> render_markdown(
        const std::filesystem::path& session_directory,
        std::string_view session_id);

    [[nodiscard]] static std::string_view status_name(TaskStatus status) noexcept;
    [[nodiscard]] static std::string_view field_name(TaskListField field) noexcept;
};

} // namespace aipa
