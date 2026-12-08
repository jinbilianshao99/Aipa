#pragma once

#include "aipa/core/result.hpp"
#include "aipa/protocol/task_plan_request.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aipa {

enum class PlannedTaskStatus { Todo, InProgress, Blocked, Done, Superseded };

struct PlannedTask {
    std::string id;
    std::string title;
    PlannedTaskStatus status{PlannedTaskStatus::Todo};
    std::vector<std::string> depends_on;
    std::string note;
    std::string created_at;
    std::string updated_at;
};

struct TaskPlanHistoryEvent {
    std::uint64_t revision{0};
    std::string timestamp;
    std::string action;
    std::string plan_id;
    std::string detail;
};

struct TaskPlan {
    std::uint32_t schema_version{2};
    std::string session_id;
    std::uint64_t revision{0};
    std::vector<PlannedTask> tasks;
    std::vector<std::string> imported_plan_ids;
    std::string updated_at;
    std::string checksum;
    std::vector<TaskPlanHistoryEvent> history;
};

struct TaskPlanReview {
    TaskPlanProposal proposal;
    // proposal task key -> stable local task ID. A mapping is never inferred or
    // applied automatically; it is persisted only after an explicit user choice.
    std::vector<std::pair<std::string, std::string>> reuse;
    // Explicitly selected unfinished local tasks to supersede at commit time.
    std::vector<std::string> supersede;
};

// Durable, per-session task DAG. It never executes commands and never modifies
// project files; it only records plan items and dependency/status metadata.
class TaskPlanStore {
public:
    static constexpr std::uint64_t max_plan_bytes = 1024ULL * 1024ULL;
    static constexpr std::size_t max_tasks = 128U;
    static constexpr std::size_t max_title_bytes = 4096U;
    static constexpr std::size_t max_note_bytes = 8192U;
    static constexpr std::size_t max_dependencies = 32U;
    static constexpr std::size_t max_history_events = 2048U;

    [[nodiscard]] static Result<TaskPlan> load_or_create(
        const std::filesystem::path& session_directory, std::string_view session_id);
    [[nodiscard]] static Result<TaskPlan> load(
        const std::filesystem::path& session_directory, std::string_view session_id);
    [[nodiscard]] static Result<PlannedTask> add_task(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view title, std::string_view note = {});
    // Legacy additive import retained for compatibility with M4.6 workflows.
    [[nodiscard]] static Result<TaskPlan> import_proposal(
        const std::filesystem::path& session_directory, std::string_view session_id,
        const TaskPlanProposal& proposal);
    // M4.6.1 review/commit workflow. Review files are stored with no-follow,
    // lock-protected atomic writes inside the current session directory.
    [[nodiscard]] static Result<TaskPlanReview> stage_proposal(
        const std::filesystem::path& session_directory, std::string_view session_id,
        const TaskPlanProposal& proposal);
    [[nodiscard]] static Result<TaskPlanReview> set_reuse(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view plan_id, std::string_view proposal_key, std::string_view task_id);
    [[nodiscard]] static Result<TaskPlanReview> add_supersede(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view plan_id, std::string_view task_id);
    [[nodiscard]] static Result<TaskPlanReview> load_review(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view plan_id);
    [[nodiscard]] static Result<TaskPlan> commit_review(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view plan_id);
    [[nodiscard]] static Result<std::string> render_review(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view plan_id);
    [[nodiscard]] static Result<std::string> render_history(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::size_t limit = 50U);
    [[nodiscard]] static Result<TaskPlan> add_dependency(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view task_id, std::string_view dependency_id);
    [[nodiscard]] static Result<TaskPlan> set_status(
        const std::filesystem::path& session_directory, std::string_view session_id,
        std::string_view task_id, PlannedTaskStatus status, std::string_view note = {});
    [[nodiscard]] static Result<std::vector<PlannedTask>> ready_tasks(
        const std::filesystem::path& session_directory, std::string_view session_id);
    [[nodiscard]] static Result<std::string> render_markdown(
        const std::filesystem::path& session_directory, std::string_view session_id);
    [[nodiscard]] static std::string_view status_name(PlannedTaskStatus status) noexcept;
};

} // namespace aipa
