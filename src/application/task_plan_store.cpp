#include "aipa/application/task_plan_store.hpp"

#include "aipa/index/hash.hpp"
#include "aipa/protocol/json_value.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <ctime>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace aipa {
namespace {

class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { if (value_ >= 0) (void)::close(value_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value_ >= 0) (void)::close(value_); value_ = other.value_; other.value_ = -1; }
        return *this;
    }
    int get() const noexcept { return value_; }
private:
    int value_;
};

Error io_error(std::string_view action) {
    return Error{ErrorCode::IoError, std::string(action) + ": " + std::strerror(errno)};
}

bool safe_session_id(std::string_view value) {
    return !value.empty() && value.size() <= 96U && std::all_of(value.begin(), value.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
}

bool safe_task_id(std::string_view value) {
    return value.size() == 10U && value.substr(0U, 5U) == "task-" &&
        std::all_of(value.begin() + 5, value.end(), [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
}

bool safe_plan_token(std::string_view value, std::size_t maximum) {
    return !value.empty() && value.size() <= maximum &&
        std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        });
}

std::string now_utc() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    (void)::gmtime_r(&now, &tm);
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string escape_json(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8U);
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20U) { out += "\\u00"; out.push_back(hex[ch >> 4U]); out.push_back(hex[ch & 0x0fU]); }
            else out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string serialize_strings(const std::vector<std::string>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += ',';
        out += "\"" + escape_json(values[i]) + "\"";
    }
    out += ']';
    return out;
}

std::string serialize_task(const PlannedTask& task) {
    return "{\"id\":\"" + escape_json(task.id) + "\",\"title\":\"" + escape_json(task.title) +
        "\",\"status\":\"" + std::string(TaskPlanStore::status_name(task.status)) +
        "\",\"depends_on\":" + serialize_strings(task.depends_on) +
        ",\"note\":\"" + escape_json(task.note) + "\",\"created_at\":\"" + escape_json(task.created_at) +
        "\",\"updated_at\":\"" + escape_json(task.updated_at) + "\"}";
}

std::string serialize_history_event(const TaskPlanHistoryEvent& event) {
    return "{\"revision\":" + std::to_string(event.revision) +
        ",\"timestamp\":\"" + escape_json(event.timestamp) +
        "\",\"action\":\"" + escape_json(event.action) +
        "\",\"plan_id\":\"" + escape_json(event.plan_id) +
        "\",\"detail\":\"" + escape_json(event.detail) + "\"}";
}

std::string serialize_without_checksum_v1(const TaskPlan& plan) {
    std::string out = "{\"schema_version\":1,\"session_id\":\"" + escape_json(plan.session_id) + "\",\"revision\":" +
        std::to_string(plan.revision) + ",\"tasks\":[";
    for (std::size_t i = 0; i < plan.tasks.size(); ++i) {
        if (i) out += ',';
        out += serialize_task(plan.tasks[i]);
    }
    out += "],\"imported_plan_ids\":" + serialize_strings(plan.imported_plan_ids) +
        ",\"updated_at\":\"" + escape_json(plan.updated_at) + "\"}";
    return out;
}

std::string serialize_without_checksum(const TaskPlan& plan) {
    std::string out = "{\"schema_version\":2,\"session_id\":\"" + escape_json(plan.session_id) + "\",\"revision\":" +
        std::to_string(plan.revision) + ",\"tasks\":[";
    for (std::size_t i = 0; i < plan.tasks.size(); ++i) {
        if (i) out += ',';
        out += serialize_task(plan.tasks[i]);
    }
    out += "],\"imported_plan_ids\":" + serialize_strings(plan.imported_plan_ids) + ",\"history\":[";
    for (std::size_t i = 0; i < plan.history.size(); ++i) {
        if (i) out += ',';
        out += serialize_history_event(plan.history[i]);
    }
    out += "],\"updated_at\":\"" + escape_json(plan.updated_at) + "\"}";
    return out;
}

std::string serialize(TaskPlan& plan) {
    plan.schema_version = 2U;
    const std::string canonical = serialize_without_checksum(plan);
    plan.checksum = sha256(canonical);
    std::string out = canonical;
    out.pop_back();
    out += ",\"checksum\":\"" + plan.checksum + "\"}\n";
    return out;
}

const JsonValue* member(const JsonValue::Object& object, std::string_view key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

Result<std::string> string_field(const JsonValue::Object& object, std::string_view key) {
    const auto* value = member(object, key);
    if (!value || !value->string()) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan field missing or not a string: " + std::string(key)};
    return *value->string();
}

Result<std::uint64_t> number_field(const JsonValue::Object& object, std::string_view key) {
    const auto* value = member(object, key);
    if (!value || !value->unsigned_integer()) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan field missing or not an unsigned integer: " + std::string(key)};
    return *value->unsigned_integer();
}

bool has_only_keys(const JsonValue::Object& object, std::initializer_list<std::string_view> allowed) {
    for (const auto& [key, ignored] : object) {
        (void)ignored;
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) return false;
    }
    return object.size() == allowed.size();
}

Result<std::vector<std::string>> string_array(const JsonValue::Object& object, std::string_view key, std::size_t maximum) {
    const auto* value = member(object, key);
    if (!value || !value->array() || value->array()->size() > maximum) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan array missing or exceeds limits: " + std::string(key)};
    }
    std::vector<std::string> output;
    for (const auto& item : *value->array()) {
        if (!item.string() || item.string()->empty()) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan array contains an invalid string"};
        output.push_back(*item.string());
    }
    return output;
}

Result<PlannedTaskStatus> parse_status(std::string_view value) {
    if (value == "todo") return PlannedTaskStatus::Todo;
    if (value == "in_progress") return PlannedTaskStatus::InProgress;
    if (value == "blocked") return PlannedTaskStatus::Blocked;
    if (value == "done") return PlannedTaskStatus::Done;
    if (value == "superseded") return PlannedTaskStatus::Superseded;
    return Error{ErrorCode::ExchangeManifestInvalid, "Unknown task-plan status: " + std::string(value)};
}

Result<TaskPlan> parse_plan(std::string_view text, std::string_view expected_session) {
    auto parsed = parse_json(text);
    if (!parsed || !parsed.value().object()) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan JSON is invalid"};
    const auto& object = *parsed.value().object();
    auto schema = number_field(object, "schema_version");
    if (!schema || (schema.value() != 1U && schema.value() != 2U))
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan schema version is unsupported"};
    const bool legacy = schema.value() == 1U;
    if (legacy) {
        if (!has_only_keys(object, {"schema_version", "session_id", "revision", "tasks", "imported_plan_ids", "updated_at", "checksum"}))
            return Error{ErrorCode::ExchangeManifestInvalid, "Legacy task plan contains missing or unknown root fields"};
    } else if (!has_only_keys(object, {"schema_version", "session_id", "revision", "tasks", "imported_plan_ids", "history", "updated_at", "checksum"})) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan contains missing or unknown root fields"};
    }
    auto session = string_field(object, "session_id");
    auto revision = number_field(object, "revision");
    auto updated = string_field(object, "updated_at");
    auto checksum = string_field(object, "checksum");
    auto imported = string_array(object, "imported_plan_ids", TaskPlanStore::max_tasks);
    const auto* tasks_value = member(object, "tasks");
    if (!session || !revision || !updated || !checksum || !imported || !tasks_value || !tasks_value->array())
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan root fields are malformed"};
    if (session.value() != expected_session || tasks_value->array()->size() > TaskPlanStore::max_tasks)
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan session identity or task count is invalid"};

    TaskPlan plan;
    plan.schema_version = 2U; // schema 1 is transparently upgraded in memory.
    plan.session_id = session.value();
    plan.revision = revision.value();
    plan.updated_at = updated.value();
    plan.checksum = checksum.value();
    plan.imported_plan_ids = imported.value();
    std::set<std::string> imported_ids;
    for (const auto& id : plan.imported_plan_ids) {
        if (!safe_plan_token(id, 64U) || !imported_ids.insert(id).second)
            return Error{ErrorCode::ExchangeManifestInvalid, "Task plan imported_plan_ids contains an invalid or duplicate ID"};
    }
    std::set<std::string> ids;
    for (const auto& value : *tasks_value->array()) {
        if (!value.object()) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan item is not an object"};
        const auto& item = *value.object();
        if (!has_only_keys(item, {"id", "title", "status", "depends_on", "note", "created_at", "updated_at"}))
            return Error{ErrorCode::ExchangeManifestInvalid, "Task plan item contains missing or unknown fields"};
        auto id = string_field(item, "id"); auto title = string_field(item, "title");
        auto status_text = string_field(item, "status"); auto note = string_field(item, "note");
        auto created = string_field(item, "created_at"); auto item_updated = string_field(item, "updated_at");
        auto dependencies = string_array(item, "depends_on", TaskPlanStore::max_dependencies);
        if (!id || !title || !status_text || !note || !created || !item_updated || !dependencies ||
            !safe_task_id(id.value()) || title.value().empty() || title.value().size() > TaskPlanStore::max_title_bytes ||
            note.value().size() > TaskPlanStore::max_note_bytes || !ids.insert(id.value()).second)
            return Error{ErrorCode::ExchangeManifestInvalid, "Task plan item data is invalid"};
        auto status = parse_status(status_text.value());
        if (!status || (legacy && status.value() == PlannedTaskStatus::Superseded))
            return Error{ErrorCode::ExchangeManifestInvalid, "Task plan item status is invalid for its schema"};
        plan.tasks.push_back(PlannedTask{id.value(), title.value(), status.value(), dependencies.value(),
            note.value(), created.value(), item_updated.value()});
    }

    if (!legacy) {
        const auto* history_value = member(object, "history");
        if (!history_value || !history_value->array() || history_value->array()->size() > TaskPlanStore::max_history_events)
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan history is missing or exceeds its limit"};
        std::uint64_t previous_revision = 0;
        for (const auto& value : *history_value->array()) {
            if (!value.object()) return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan history item is not an object"};
            const auto& item = *value.object();
            if (!has_only_keys(item, {"revision", "timestamp", "action", "plan_id", "detail"}))
                return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan history item contains unknown or missing fields"};
            auto event_revision = number_field(item, "revision");
            auto timestamp = string_field(item, "timestamp");
            auto action = string_field(item, "action");
            auto plan_id = string_field(item, "plan_id");
            auto detail = string_field(item, "detail");
            if (!event_revision || !timestamp || !action || !plan_id || !detail ||
                event_revision.value() == 0U || event_revision.value() > plan.revision ||
                event_revision.value() <= previous_revision || action.value().empty() || action.value().size() > 64U ||
                plan_id.value().size() > 64U || detail.value().size() > 16384U)
                return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan history item is invalid"};
            previous_revision = event_revision.value();
            plan.history.push_back(TaskPlanHistoryEvent{event_revision.value(), timestamp.value(), action.value(), plan_id.value(), detail.value()});
        }
    }

    const std::string canonical = legacy ? serialize_without_checksum_v1(plan) : serialize_without_checksum(plan);
    if (sha256(canonical) != plan.checksum) return Error{ErrorCode::ExchangeManifestInvalid, "Task plan checksum mismatch"};
    std::map<std::string, const PlannedTask*, std::less<>> by_id;
    for (const auto& task : plan.tasks) by_id.emplace(task.id, &task);
    for (const auto& task : plan.tasks) {
        std::set<std::string> unique;
        for (const auto& dep : task.depends_on) {
            if (!by_id.contains(dep) || dep == task.id || !unique.insert(dep).second)
                return Error{ErrorCode::ExchangeManifestInvalid, "Task plan dependency reference is invalid"};
        }
    }
    std::map<std::string, int, std::less<>> marks;
    const auto visit = [&](const auto& self, const std::string& id) -> bool {
        if (marks[id] == 1) return false;
        if (marks[id] == 2) return true;
        marks[id] = 1;
        const auto* task = by_id.at(id);
        for (const auto& dep : task->depends_on) if (!self(self, dep)) return false;
        marks[id] = 2;
        return true;
    };
    for (const auto& task : plan.tasks) if (!visit(visit, task.id))
        return Error{ErrorCode::ExchangeManifestInvalid, "Task plan dependency cycle detected"};
    return plan;
}

Result<Fd> open_session(const std::filesystem::path& path) {
    Fd fd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (fd.get() < 0) return io_error("Unable to open task-plan session directory");
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISDIR(st.st_mode)) return Error{ErrorCode::SymlinkNotAllowed, "Task-plan session is not a real directory"};
    return fd;
}

Result<Fd> lock_session(int dirfd, int mode) {
    Fd lock(::openat(dirfd, ".task-plan.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (lock.get() < 0) return io_error("Unable to open task-plan lock");
    struct stat st{};
    if (::fstat(lock.get(), &st) != 0 || !S_ISREG(st.st_mode)) return Error{ErrorCode::SymlinkNotAllowed, "Task-plan lock is not a regular file"};
    if (::flock(lock.get(), mode) != 0) return io_error("Unable to lock task plan");
    return lock;
}

Result<std::string> read_plan(int dirfd) {
    Fd file(::openat(dirfd, "task-plan.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.get() < 0) {
        if (errno == ENOENT) return Error{ErrorCode::FileNotFound, "task-plan.json does not exist"};
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "task-plan.json must not be a symbolic link"};
        return io_error("Unable to open task-plan.json");
    }
    struct stat st{};
    if (::fstat(file.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0)
        return Error{ErrorCode::SymlinkNotAllowed, "task-plan.json is not a regular file"};
    if (static_cast<std::uint64_t>(st.st_size) > TaskPlanStore::max_plan_bytes)
        return Error{ErrorCode::FileTooLarge, "task-plan.json exceeds the size limit"};
    std::string raw(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t offset = 0;
    while (offset < raw.size()) {
        const auto n = ::read(file.get(), raw.data() + offset, raw.size() - offset);
        if (n < 0) { if (errno == EINTR) continue; return io_error("Unable to read task plan"); }
        if (n == 0) break;
        offset += static_cast<std::size_t>(n);
    }
    raw.resize(offset);
    struct stat after{};
    if (::fstat(file.get(), &after) != 0 || offset != static_cast<std::size_t>(st.st_size) ||
        st.st_dev != after.st_dev || st.st_ino != after.st_ino || st.st_size != after.st_size ||
        st.st_mtim.tv_sec != after.st_mtim.tv_sec || st.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
        st.st_ctim.tv_sec != after.st_ctim.tv_sec || st.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
        return Error{ErrorCode::FileChangedDuringRead, "Task plan changed while reading"};
    return raw;
}

Result<void> write_all(int fd, std::string_view value) {
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto n = ::write(fd, value.data() + offset, value.size() - offset);
        if (n < 0) { if (errno == EINTR) continue; return io_error("Unable to write task plan"); }
        if (n == 0) return Error{ErrorCode::IoError, "Task-plan write returned zero bytes"};
        offset += static_cast<std::size_t>(n);
    }
    return success();
}

Result<void> save_plan(int dirfd, TaskPlan& plan) {
    const std::string content = serialize(plan);
    if (content.size() > TaskPlanStore::max_plan_bytes) return Error{ErrorCode::FileTooLarge, "Task plan exceeds the size limit"};
    static std::atomic<std::uint64_t> seq{0};
    const std::string temp = ".task-plan.tmp-" + std::to_string(::getpid()) + "-" + std::to_string(seq.fetch_add(1));
    Fd file(::openat(dirfd, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.get() < 0) return io_error("Unable to create task-plan staging file");
    auto written = write_all(file.get(), content);
    if (!written || ::fsync(file.get()) != 0) { (void)::unlinkat(dirfd, temp.c_str(), 0); return written ? io_error("Unable to sync task plan") : written.error(); }
    if (::renameat(dirfd, temp.c_str(), dirfd, "task-plan.json") != 0) { (void)::unlinkat(dirfd, temp.c_str(), 0); return io_error("Unable to publish task plan"); }
    if (::fsync(dirfd) != 0) return io_error("Unable to sync task-plan directory");
    return success();
}

std::string serialize_proposal(const TaskPlanProposal& proposal) {
    std::string out = "{\"protocol\":\"" + escape_json(proposal.protocol) + "\",\"kind\":\"" +
        escape_json(proposal.kind) + "\",\"plan_id\":\"" + escape_json(proposal.plan_id) +
        "\",\"project_id\":\"" + escape_json(proposal.project_id) + "\",\"summary\":\"" +
        escape_json(proposal.summary) + "\",\"tasks\":[";
    for (std::size_t i = 0; i < proposal.tasks.size(); ++i) {
        if (i) out += ',';
        const auto& task = proposal.tasks[i];
        out += "{\"key\":\"" + escape_json(task.key) + "\",\"title\":\"" + escape_json(task.title) +
            "\",\"depends_on\":" + serialize_strings(task.depends_on) + ",\"note\":\"" +
            escape_json(task.note) + "\"}";
    }
    out += "]}";
    return out;
}

std::string serialize_review_without_checksum(const TaskPlanReview& review) {
    std::string out = "{\"schema_version\":1,\"proposal\":" + serialize_proposal(review.proposal) + ",\"reuse\":[";
    for (std::size_t i = 0; i < review.reuse.size(); ++i) {
        if (i) out += ',';
        out += "{\"key\":\"" + escape_json(review.reuse[i].first) + "\",\"task_id\":\"" +
            escape_json(review.reuse[i].second) + "\"}";
    }
    out += "],\"supersede\":" + serialize_strings(review.supersede) + "}";
    return out;
}

std::string serialize_review(const TaskPlanReview& review) {
    std::string canonical = serialize_review_without_checksum(review);
    const std::string checksum = sha256(canonical);
    canonical.pop_back();
    canonical += ",\"checksum\":\"" + checksum + "\"}\n";
    return canonical;
}

Result<TaskPlanProposal> parse_proposal_value(const JsonValue& value) {
    if (!value.object()) return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal is not an object"};
    const auto& object = *value.object();
    if (!has_only_keys(object, {"protocol", "kind", "plan_id", "project_id", "summary", "tasks"}))
        return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal fields are invalid"};
    auto protocol = string_field(object, "protocol");
    auto kind = string_field(object, "kind");
    auto plan_id = string_field(object, "plan_id");
    auto project_id = string_field(object, "project_id");
    auto summary = string_field(object, "summary");
    const auto* tasks_value = member(object, "tasks");
    if (!protocol || !kind || !plan_id || !project_id || !summary || !tasks_value || !tasks_value->array() ||
        tasks_value->array()->empty() || tasks_value->array()->size() > TaskPlanStore::max_tasks)
        return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal root values are invalid"};
    TaskPlanProposal proposal{protocol.value(), kind.value(), plan_id.value(), project_id.value(), summary.value(), {}};
    for (const auto& entry : *tasks_value->array()) {
        if (!entry.object()) return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal task is not an object"};
        const auto& task = *entry.object();
        if (!has_only_keys(task, {"key", "title", "depends_on", "note"}))
            return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal task fields are invalid"};
        auto key = string_field(task, "key");
        auto title = string_field(task, "title");
        auto note = string_field(task, "note");
        auto dependencies = string_array(task, "depends_on", TaskPlanStore::max_dependencies);
        if (!key || !title || !note || !dependencies)
            return Error{ErrorCode::ExchangeManifestInvalid, "Staged proposal task values are invalid"};
        proposal.tasks.push_back(ProposedPlanTask{key.value(), title.value(), dependencies.value(), note.value()});
    }
    return proposal;
}

Result<TaskPlanReview> parse_review(std::string_view raw, std::string_view expected_plan_id) {
    auto parsed = parse_json(raw);
    if (!parsed || !parsed.value().object()) return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review JSON is invalid"};
    const auto& object = *parsed.value().object();
    if (!has_only_keys(object, {"schema_version", "proposal", "reuse", "supersede", "checksum"}))
        return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review contains unknown or missing fields"};
    auto schema = number_field(object, "schema_version");
    auto checksum = string_field(object, "checksum");
    const auto* proposal_value = member(object, "proposal");
    const auto* reuse_value = member(object, "reuse");
    if (!schema || schema.value() != 1U || !checksum || !proposal_value || !reuse_value || !reuse_value->array() || reuse_value->array()->size() > TaskPlanStore::max_tasks)
        return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review root values are invalid"};
    auto proposal = parse_proposal_value(*proposal_value);
    auto supersede = string_array(object, "supersede", TaskPlanStore::max_tasks);
    if (!proposal || !supersede || proposal.value().plan_id != expected_plan_id)
        return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review identity is invalid"};
    TaskPlanReview review;
    review.proposal = std::move(proposal).value();
    review.supersede = std::move(supersede).value();
    for (const auto& entry : *reuse_value->array()) {
        if (!entry.object()) return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan reuse selection is not an object"};
        const auto& item = *entry.object();
        if (!has_only_keys(item, {"key", "task_id"}))
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan reuse selection fields are invalid"};
        auto key = string_field(item, "key");
        auto task_id = string_field(item, "task_id");
        if (!key || !task_id || !safe_task_id(task_id.value()))
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan reuse selection values are invalid"};
        review.reuse.emplace_back(key.value(), task_id.value());
    }
    std::set<std::string> keys;
    for (const auto& source : review.proposal.tasks) {
        if (!safe_plan_token(source.key, 32U) || source.title.empty() || source.title.size() > TaskPlanStore::max_title_bytes ||
            source.note.size() > TaskPlanStore::max_note_bytes || !keys.insert(source.key).second)
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review proposal contains invalid tasks"};
    }
    std::set<std::string> used_keys;
    std::set<std::string> used_tasks;
    for (const auto& [key, task_id] : review.reuse) {
        if (!keys.contains(key) || !used_keys.insert(key).second || !used_tasks.insert(task_id).second)
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review contains duplicate or unknown reuse mappings"};
    }
    std::set<std::string> superseded;
    for (const auto& id : review.supersede) {
        if (!safe_task_id(id) || !superseded.insert(id).second || used_tasks.contains(id))
            return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review contains invalid supersede selections"};
    }
    const std::string canonical = serialize_review_without_checksum(review);
    if (sha256(canonical) != checksum.value())
        return Error{ErrorCode::ExchangeManifestInvalid, "Task-plan review checksum mismatch"};
    return review;
}

std::string review_filename(std::string_view plan_id) {
    return "plan-review-" + std::string(plan_id) + ".json";
}

Result<std::string> read_named_file(int dirfd, std::string_view filename, std::uint64_t limit) {
    const std::string name(filename);
    Fd file(::openat(dirfd, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.get() < 0) {
        if (errno == ENOENT) return Error{ErrorCode::FileNotFound, "Task-plan review was not found"};
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Task-plan review must not be a symbolic link"};
        return io_error("Unable to open task-plan review");
    }
    struct stat st{};
    if (::fstat(file.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0)
        return Error{ErrorCode::SymlinkNotAllowed, "Task-plan review is not a regular file"};
    if (static_cast<std::uint64_t>(st.st_size) > limit)
        return Error{ErrorCode::FileTooLarge, "Task-plan review exceeds its size limit"};
    std::string raw(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t offset = 0;
    while (offset < raw.size()) {
        const auto n = ::read(file.get(), raw.data() + offset, raw.size() - offset);
        if (n < 0) { if (errno == EINTR) continue; return io_error("Unable to read task-plan review"); }
        if (n == 0) break;
        offset += static_cast<std::size_t>(n);
    }
    struct stat after{};
    if (::fstat(file.get(), &after) != 0 || offset != static_cast<std::size_t>(st.st_size) ||
        st.st_dev != after.st_dev || st.st_ino != after.st_ino || st.st_size != after.st_size ||
        st.st_mtim.tv_sec != after.st_mtim.tv_sec || st.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
        st.st_ctim.tv_sec != after.st_ctim.tv_sec || st.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
        return Error{ErrorCode::FileChangedDuringRead, "Task-plan review changed while reading"};
    return raw;
}

Result<void> save_named_file(int dirfd, std::string_view filename, std::string_view content) {
    static std::atomic<std::uint64_t> seq{0};
    const std::string name(filename);
    const std::string temp = ".plan-review.tmp-" + std::to_string(::getpid()) + "-" + std::to_string(seq.fetch_add(1));
    Fd file(::openat(dirfd, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.get() < 0) return io_error("Unable to create task-plan review staging file");
    auto written = write_all(file.get(), content);
    if (!written || ::fsync(file.get()) != 0) {
        (void)::unlinkat(dirfd, temp.c_str(), 0);
        return written ? io_error("Unable to sync task-plan review") : written.error();
    }
    if (::renameat(dirfd, temp.c_str(), dirfd, name.c_str()) != 0) {
        (void)::unlinkat(dirfd, temp.c_str(), 0);
        return io_error("Unable to publish task-plan review");
    }
    if (::fsync(dirfd) != 0) return io_error("Unable to sync task-plan review directory");
    return success();
}

Result<TaskPlanReview> load_review_unlocked(int dirfd, std::string_view plan_id) {
    if (!safe_plan_token(plan_id, 64U)) return Error{ErrorCode::InvalidArgument, "Invalid plan ID"};
    auto raw = read_named_file(dirfd, review_filename(plan_id), 256ULL * 1024ULL);
    if (!raw) return raw.error();
    return parse_review(raw.value(), plan_id);
}

Result<void> save_review_unlocked(int dirfd, const TaskPlanReview& review) {
    const auto content = serialize_review(review);
    if (content.size() > 256ULL * 1024ULL) return Error{ErrorCode::FileTooLarge, "Task-plan review exceeds its size limit"};
    return save_named_file(dirfd, review_filename(review.proposal.plan_id), content);
}

Result<void> validate_proposal(const TaskPlanProposal& proposal) {
    if (proposal.protocol != "AIPA/1" || proposal.kind != "plan" ||
        !safe_plan_token(proposal.plan_id, 64U) || !safe_plan_token(proposal.project_id, 128U) ||
        proposal.summary.empty() || proposal.summary.size() > 8192U || proposal.tasks.empty() ||
        proposal.tasks.size() > TaskPlanStore::max_tasks)
        return Error{ErrorCode::InvalidArgument, "Task plan proposal metadata is invalid"};
    std::map<std::string, const ProposedPlanTask*, std::less<>> by_key;
    for (const auto& task : proposal.tasks) {
        if (!safe_plan_token(task.key, 32U) || task.title.empty() || task.title.size() > TaskPlanStore::max_title_bytes ||
            task.note.size() > TaskPlanStore::max_note_bytes || task.depends_on.size() > TaskPlanStore::max_dependencies ||
            !by_key.emplace(task.key, &task).second)
            return Error{ErrorCode::InvalidArgument, "AI plan contains invalid or duplicate task data"};
    }
    std::map<std::string, int, std::less<>> marks;
    const auto visit = [&](const auto& self, const std::string& key) -> bool {
        if (marks[key] == 1) return false;
        if (marks[key] == 2) return true;
        marks[key] = 1;
        std::set<std::string> unique;
        for (const auto& dep : by_key.at(key)->depends_on) {
            if (!by_key.contains(dep) || !unique.insert(dep).second || dep == key || !self(self, dep)) return false;
        }
        marks[key] = 2;
        return true;
    };
    for (const auto& [key, task] : by_key) {
        (void)task;
        if (!visit(visit, key)) return Error{ErrorCode::InvalidArgument, "AI plan has invalid dependencies or a cycle"};
    }
    return success();
}

Result<void> record_history(TaskPlan& plan, std::string_view action, std::string_view detail,
                            std::string_view plan_id = {}) {
    if (plan.revision == std::numeric_limits<std::uint64_t>::max())
        return Error{ErrorCode::InvalidArgument, "Task plan revision counter exhausted"};
    if (plan.history.size() >= TaskPlanStore::max_history_events)
        return Error{ErrorCode::InvalidArgument, "Task-plan history reached its limit; export history before continuing"};
    if (action.empty() || action.size() > 64U || plan_id.size() > 64U || detail.size() > 16384U)
        return Error{ErrorCode::InvalidArgument, "Task-plan history event exceeds its field limit"};
    const std::string timestamp = now_utc();
    ++plan.revision;
    plan.updated_at = timestamp;
    plan.history.push_back(TaskPlanHistoryEvent{plan.revision, timestamp, std::string(action),
        std::string(plan_id), std::string(detail)});
    return success();
}

Result<TaskPlan> load_unlocked(int dirfd, std::string_view session_id) {
    auto raw = read_plan(dirfd);
    if (!raw) return raw.error();
    return parse_plan(raw.value(), session_id);
}

bool dependencies_done(const TaskPlan& plan, const PlannedTask& task) {
    for (const auto& dep : task.depends_on) {
        const auto it = std::find_if(plan.tasks.begin(), plan.tasks.end(), [&](const PlannedTask& candidate) { return candidate.id == dep; });
        if (it == plan.tasks.end() || it->status != PlannedTaskStatus::Done) return false;
    }
    return true;
}

Result<void> ensure_acyclic(const TaskPlan& plan) {
    std::map<std::string, const PlannedTask*, std::less<>> by_id;
    for (const auto& task : plan.tasks) by_id.emplace(task.id, &task);
    std::map<std::string, int, std::less<>> marks;
    const auto visit = [&](const auto& self, const std::string& id) -> bool {
        if (marks[id] == 1) return false;
        if (marks[id] == 2) return true;
        marks[id] = 1;
        for (const auto& dep : by_id.at(id)->depends_on) if (!self(self, dep)) return false;
        marks[id] = 2;
        return true;
    };
    for (const auto& task : plan.tasks) if (!visit(visit, task.id)) return Error{ErrorCode::InvalidArgument, "Task dependency would create a cycle"};
    return success();
}

} // namespace

std::string_view TaskPlanStore::status_name(PlannedTaskStatus status) noexcept {
    switch (status) {
    case PlannedTaskStatus::Todo: return "todo";
    case PlannedTaskStatus::InProgress: return "in_progress";
    case PlannedTaskStatus::Blocked: return "blocked";
    case PlannedTaskStatus::Done: return "done";
    case PlannedTaskStatus::Superseded: return "superseded";
    }
    return "todo";
}

Result<TaskPlan> TaskPlanStore::load_or_create(const std::filesystem::path& session_directory, std::string_view session_id) {
    if (!safe_session_id(session_id)) return Error{ErrorCode::InvalidArgument, "Invalid session ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto current = load_unlocked(dir.value().get(), session_id);
    if (current) return current.value();
    if (current.error().code != ErrorCode::FileNotFound) return current.error();
    TaskPlan plan; plan.session_id = std::string(session_id); plan.updated_at = now_utc();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    return plan;
}

Result<TaskPlan> TaskPlanStore::load(const std::filesystem::path& session_directory, std::string_view session_id) {
    if (!safe_session_id(session_id)) return Error{ErrorCode::InvalidArgument, "Invalid session ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_SH); if (!lock) return lock.error();
    return load_unlocked(dir.value().get(), session_id);
}

Result<PlannedTask> TaskPlanStore::add_task(const std::filesystem::path& session_directory, std::string_view session_id,
                                             std::string_view title, std::string_view note) {
    if (title.empty() || title.size() > max_title_bytes || note.size() > max_note_bytes)
        return Error{ErrorCode::InvalidArgument, "Task title or note is empty or exceeds the configured limit"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    if (plan.tasks.size() >= max_tasks) return Error{ErrorCode::InvalidArgument, "Task plan reached its maximum task count"};
    std::uint64_t max_id = 0;
    for (const auto& task : plan.tasks) {
        std::uint64_t number = 0;
        const auto digits = std::string_view(task.id).substr(5U);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (parsed.ec == std::errc{}) max_id = std::max(max_id, number);
    }
    if (max_id >= 999999U) return Error{ErrorCode::InvalidArgument, "Task ID counter exhausted"};
    std::ostringstream id; id << "task-" << std::setw(5) << std::setfill('0') << (max_id + 1U);
    const std::string timestamp = now_utc();
    PlannedTask task{id.str(), std::string(title), PlannedTaskStatus::Todo, {}, std::string(note), timestamp, timestamp};
    plan.tasks.push_back(task);
    auto event = record_history(plan, "task_added", task.id + ": " + task.title);
    if (!event) return event.error();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    return task;
}

Result<TaskPlan> TaskPlanStore::import_proposal(const std::filesystem::path& session_directory,
                                                 std::string_view session_id,
                                                 const TaskPlanProposal& proposal) {
    if (proposal.protocol != "AIPA/1" || proposal.kind != "plan" ||
        !safe_plan_token(proposal.plan_id, 64U) || !safe_plan_token(proposal.project_id, 128U) ||
        proposal.summary.empty() || proposal.summary.size() > 8192U || proposal.tasks.empty() ||
        proposal.tasks.size() > max_tasks) {
        return Error{ErrorCode::InvalidArgument, "Task plan proposal metadata is invalid"};
    }
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    if (std::find(plan.imported_plan_ids.begin(), plan.imported_plan_ids.end(), proposal.plan_id) != plan.imported_plan_ids.end())
        return Error{ErrorCode::DuplicateRequestId, "This AI task plan was already imported into the current session"};
    if (plan.tasks.size() + proposal.tasks.size() > max_tasks)
        return Error{ErrorCode::InvalidArgument, "Import would exceed the task-plan item limit"};

    std::uint64_t max_id = 0;
    for (const auto& task : plan.tasks) {
        std::uint64_t number = 0;
        const auto digits = std::string_view(task.id).substr(5U);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (parsed.ec == std::errc{}) max_id = std::max(max_id, number);
    }
    if (max_id + proposal.tasks.size() > 99999U)
        return Error{ErrorCode::InvalidArgument, "Task ID counter exhausted"};

    std::map<std::string, std::string, std::less<>> key_to_id;
    for (std::size_t i = 0; i < proposal.tasks.size(); ++i) {
        const auto& source = proposal.tasks[i];
        if (source.key.empty() || source.key.size() > 32U || !std::all_of(source.key.begin(), source.key.end(), [](unsigned char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'; }) || source.title.empty() ||
            source.title.size() > max_title_bytes || source.note.size() > max_note_bytes ||
            !key_to_id.emplace(source.key, std::string{}).second || source.depends_on.size() > max_dependencies) {
            return Error{ErrorCode::InvalidArgument, "AI plan contains invalid or duplicate task data"};
        }
    }
    for (std::size_t i = 0; i < proposal.tasks.size(); ++i) {
        std::ostringstream id;
        id << "task-" << std::setw(5) << std::setfill('0') << (++max_id);
        key_to_id[proposal.tasks[i].key] = id.str();
    }
    const std::string timestamp = now_utc();
    for (const auto& source : proposal.tasks) {
        PlannedTask task;
        task.id = key_to_id.at(source.key);
        task.title = source.title;
        task.status = PlannedTaskStatus::Todo;
        task.note = source.note;
        task.created_at = timestamp;
        task.updated_at = timestamp;
        std::set<std::string> unique;
        for (const auto& dependency_key : source.depends_on) {
            const auto dependency = key_to_id.find(dependency_key);
            if (dependency == key_to_id.end() || dependency->second == task.id || !unique.insert(dependency_key).second)
                return Error{ErrorCode::InvalidArgument, "AI plan has an unknown, duplicate, or self dependency"};
            task.depends_on.push_back(dependency->second);
        }
        plan.tasks.push_back(std::move(task));
    }
    auto acyclic = ensure_acyclic(plan); if (!acyclic) return acyclic.error();
    plan.imported_plan_ids.push_back(proposal.plan_id);
    auto event = record_history(plan, "plan_imported",
        "Imported " + std::to_string(proposal.tasks.size()) + " new tasks", proposal.plan_id);
    if (!event) return event.error();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    return plan;
}

Result<TaskPlanReview> TaskPlanStore::stage_proposal(const std::filesystem::path& session_directory,
                                                               std::string_view session_id,
                                                               const TaskPlanProposal& proposal) {
    auto valid = validate_proposal(proposal);
    if (!valid) return valid.error();
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    if (std::find(plan.imported_plan_ids.begin(), plan.imported_plan_ids.end(), proposal.plan_id) != plan.imported_plan_ids.end())
        return Error{ErrorCode::DuplicateRequestId, "This AI task plan was already committed into the current session"};
    const std::string filename = review_filename(proposal.plan_id);
    struct stat existing{};
    if (::fstatat(dir.value().get(), filename.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0)
        return Error{ErrorCode::DuplicateRequestId, "A review for this plan ID already exists"};
    if (errno != ENOENT) return io_error("Unable to inspect task-plan review path");

    TaskPlanReview review;
    review.proposal = proposal;
    auto review_saved = save_review_unlocked(dir.value().get(), review);
    if (!review_saved) return review_saved.error();
    auto event = record_history(plan, "plan_review_staged",
        "Staged proposal with " + std::to_string(proposal.tasks.size()) + " proposed tasks", proposal.plan_id);
    if (!event) { (void)::unlinkat(dir.value().get(), filename.c_str(), 0); return event.error(); }
    auto plan_saved = save_plan(dir.value().get(), plan);
    if (!plan_saved) { (void)::unlinkat(dir.value().get(), filename.c_str(), 0); return plan_saved.error(); }
    return review;
}

Result<TaskPlanReview> TaskPlanStore::load_review(const std::filesystem::path& session_directory,
                                                   std::string_view session_id,
                                                   std::string_view plan_id) {
    if (!safe_session_id(session_id) || !safe_plan_token(plan_id, 64U))
        return Error{ErrorCode::InvalidArgument, "Invalid session or plan ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_SH); if (!lock) return lock.error();
    auto plan = load_unlocked(dir.value().get(), session_id); if (!plan) return plan.error();
    return load_review_unlocked(dir.value().get(), plan_id);
}

Result<TaskPlanReview> TaskPlanStore::set_reuse(const std::filesystem::path& session_directory,
                                                 std::string_view session_id,
                                                 std::string_view plan_id,
                                                 std::string_view proposal_key,
                                                 std::string_view task_id) {
    if (!safe_task_id(task_id)) return Error{ErrorCode::InvalidArgument, "Invalid local task ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto plan = load_unlocked(dir.value().get(), session_id); if (!plan) return plan.error();
    auto review_result = load_review_unlocked(dir.value().get(), plan_id); if (!review_result) return review_result.error();
    TaskPlanReview review = review_result.value();
    const auto source = std::find_if(review.proposal.tasks.begin(), review.proposal.tasks.end(),
        [&](const ProposedPlanTask& task) { return task.key == proposal_key; });
    if (source == review.proposal.tasks.end()) return Error{ErrorCode::FileNotFound, "Proposal task key was not found"};
    const auto local = std::find_if(plan.value().tasks.begin(), plan.value().tasks.end(),
        [&](const PlannedTask& task) { return task.id == task_id; });
    if (local == plan.value().tasks.end()) return Error{ErrorCode::FileNotFound, "Local task ID was not found"};
    if (local->status == PlannedTaskStatus::Done || local->status == PlannedTaskStatus::Superseded)
        return Error{ErrorCode::InvalidArgument, "Completed or superseded tasks cannot be reused"};
    if (std::find(review.supersede.begin(), review.supersede.end(), task_id) != review.supersede.end())
        return Error{ErrorCode::InvalidArgument, "A task cannot be both reused and superseded"};
    for (const auto& [key, mapped_id] : review.reuse) {
        if (key != proposal_key && mapped_id == task_id)
            return Error{ErrorCode::InvalidArgument, "A local task can only be reused for one proposal key"};
    }
    const auto existing = std::find_if(review.reuse.begin(), review.reuse.end(),
        [&](const auto& mapping) { return mapping.first == proposal_key; });
    if (existing == review.reuse.end()) review.reuse.emplace_back(std::string(proposal_key), std::string(task_id));
    else existing->second = std::string(task_id);
    auto saved = save_review_unlocked(dir.value().get(), review); if (!saved) return saved.error();
    return review;
}

Result<TaskPlanReview> TaskPlanStore::add_supersede(const std::filesystem::path& session_directory,
                                                     std::string_view session_id,
                                                     std::string_view plan_id,
                                                     std::string_view task_id) {
    if (!safe_task_id(task_id)) return Error{ErrorCode::InvalidArgument, "Invalid local task ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto plan = load_unlocked(dir.value().get(), session_id); if (!plan) return plan.error();
    auto review_result = load_review_unlocked(dir.value().get(), plan_id); if (!review_result) return review_result.error();
    TaskPlanReview review = review_result.value();
    const auto local = std::find_if(plan.value().tasks.begin(), plan.value().tasks.end(),
        [&](const PlannedTask& task) { return task.id == task_id; });
    if (local == plan.value().tasks.end()) return Error{ErrorCode::FileNotFound, "Local task ID was not found"};
    if (local->status == PlannedTaskStatus::Done)
        return Error{ErrorCode::InvalidArgument, "Completed tasks are immutable and cannot be superseded"};
    if (local->status == PlannedTaskStatus::Superseded)
        return Error{ErrorCode::InvalidArgument, "Task is already superseded"};
    if (std::any_of(review.reuse.begin(), review.reuse.end(), [&](const auto& mapping) { return mapping.second == task_id; }))
        return Error{ErrorCode::InvalidArgument, "A reused task cannot also be superseded"};
    if (std::find(review.supersede.begin(), review.supersede.end(), task_id) == review.supersede.end())
        review.supersede.emplace_back(task_id);
    auto saved = save_review_unlocked(dir.value().get(), review); if (!saved) return saved.error();
    return review;
}

Result<TaskPlan> TaskPlanStore::commit_review(const std::filesystem::path& session_directory,
                                               std::string_view session_id,
                                               std::string_view plan_id) {
    if (!safe_plan_token(plan_id, 64U)) return Error{ErrorCode::InvalidArgument, "Invalid plan ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    auto review_result = load_review_unlocked(dir.value().get(), plan_id); if (!review_result) return review_result.error();
    const TaskPlanReview& review = review_result.value();
    const TaskPlanProposal& proposal = review.proposal;
    auto valid = validate_proposal(proposal); if (!valid) return valid.error();
    if (std::find(plan.imported_plan_ids.begin(), plan.imported_plan_ids.end(), plan_id) != plan.imported_plan_ids.end())
        return Error{ErrorCode::DuplicateRequestId, "This proposal was already committed"};

    std::map<std::string, std::string, std::less<>> key_to_id;
    std::set<std::string> reused_ids;
    for (const auto& [key, id] : review.reuse) {
        const auto source = std::find_if(proposal.tasks.begin(), proposal.tasks.end(),
            [&](const ProposedPlanTask& item) { return item.key == key; });
        const auto local = std::find_if(plan.tasks.begin(), plan.tasks.end(),
            [&](const PlannedTask& item) { return item.id == id; });
        if (source == proposal.tasks.end() || local == plan.tasks.end() ||
            local->status == PlannedTaskStatus::Done || local->status == PlannedTaskStatus::Superseded ||
            !key_to_id.emplace(key, id).second || !reused_ids.insert(id).second)
            return Error{ErrorCode::InvalidArgument, "A reuse mapping is stale, duplicated, or targets an immutable task"};
    }

    std::set<std::string> superseded_ids;
    for (const auto& id : review.supersede) {
        const auto local = std::find_if(plan.tasks.begin(), plan.tasks.end(),
            [&](const PlannedTask& item) { return item.id == id; });
        if (local == plan.tasks.end() || local->status == PlannedTaskStatus::Done ||
            local->status == PlannedTaskStatus::Superseded || reused_ids.contains(id) ||
            !superseded_ids.insert(id).second)
            return Error{ErrorCode::InvalidArgument, "A supersede selection is stale, duplicated, completed, or reused"};
    }

    // Do not strand any still-active task behind a prerequisite that is about to
    // become superseded. The dependent must also be selected for superseding.
    for (const auto& task : plan.tasks) {
        if (task.status == PlannedTaskStatus::Done || task.status == PlannedTaskStatus::Superseded ||
            superseded_ids.contains(task.id)) continue;
        for (const auto& dependency : task.depends_on) {
            if (superseded_ids.contains(dependency))
                return Error{ErrorCode::InvalidArgument, "Cannot supersede a prerequisite while an active dependent remains; supersede the dependent too"};
        }
    }

    std::size_t new_task_count = 0;
    for (const auto& task : proposal.tasks) if (!key_to_id.contains(task.key)) ++new_task_count;
    if (plan.tasks.size() + new_task_count > max_tasks)
        return Error{ErrorCode::InvalidArgument, "Re-plan would exceed the task-plan item limit"};
    std::uint64_t max_id = 0;
    for (const auto& task : plan.tasks) {
        std::uint64_t number = 0;
        const auto digits = std::string_view(task.id).substr(5U);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (parsed.ec == std::errc{}) max_id = std::max(max_id, number);
    }
    if (max_id + new_task_count > 99999U) return Error{ErrorCode::InvalidArgument, "Task ID counter exhausted"};
    for (const auto& source : proposal.tasks) {
        if (key_to_id.contains(source.key)) continue;
        std::ostringstream id;
        id << "task-" << std::setw(5) << std::setfill('0') << (++max_id);
        key_to_id.emplace(source.key, id.str());
    }

    const std::string timestamp = now_utc();
    for (const auto& source : proposal.tasks) {
        if (std::any_of(review.reuse.begin(), review.reuse.end(), [&](const auto& mapping) { return mapping.first == source.key; }))
            continue; // Reused work keeps its existing local ID, state, title and dependency edges.
        PlannedTask task;
        task.id = key_to_id.at(source.key);
        task.title = source.title;
        task.status = PlannedTaskStatus::Todo;
        task.note = source.note;
        task.created_at = timestamp;
        task.updated_at = timestamp;
        std::set<std::string> unique;
        for (const auto& dependency_key : source.depends_on) {
            const auto dependency = key_to_id.find(dependency_key);
            if (dependency == key_to_id.end() || dependency->second == task.id || !unique.insert(dependency_key).second)
                return Error{ErrorCode::InvalidArgument, "Re-plan dependency mapping is invalid"};
            task.depends_on.push_back(dependency->second);
        }
        plan.tasks.push_back(std::move(task));
    }
    for (auto& task : plan.tasks) {
        if (superseded_ids.contains(task.id)) {
            task.status = PlannedTaskStatus::Superseded;
            task.updated_at = timestamp;
        }
    }
    auto acyclic = ensure_acyclic(plan); if (!acyclic) return acyclic.error();
    plan.imported_plan_ids.emplace_back(plan_id);

    std::ostringstream detail;
    detail << "Committed re-plan: " << new_task_count << " new, " << review.reuse.size()
           << " reused, " << superseded_ids.size() << " superseded";
    if (!review.reuse.empty()) {
        detail << "; reuse=";
        for (std::size_t i = 0; i < review.reuse.size(); ++i) {
            if (i) detail << ',';
            detail << review.reuse[i].first << ':' << review.reuse[i].second;
        }
    }
    if (!superseded_ids.empty()) {
        detail << "; supersede=";
        for (const auto& id : superseded_ids) detail << id << ',';
    }
    auto event = record_history(plan, "plan_committed", detail.str(), plan_id);
    if (!event) return event.error();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    const std::string filename = review_filename(plan_id);
    if (::unlinkat(dir.value().get(), filename.c_str(), 0) != 0 && errno != ENOENT)
        return io_error("Plan committed but its review file could not be removed");
    if (::fsync(dir.value().get()) != 0) return io_error("Plan committed but review-directory cleanup could not be synced");
    return plan;
}

Result<std::string> TaskPlanStore::render_review(const std::filesystem::path& session_directory,
                                                  std::string_view session_id,
                                                  std::string_view plan_id) {
    // Hold one shared lock while reading both the graph and review record. Using
    // separate load() calls here could otherwise render a mixed revision if a
    // concurrent commit or supersede selection lands between the two reads.
    if (!safe_session_id(session_id) || !safe_plan_token(plan_id, 64U))
        return Error{ErrorCode::InvalidArgument, "Invalid session or plan ID"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_SH); if (!lock) return lock.error();
    auto plan = load_unlocked(dir.value().get(), session_id); if (!plan) return plan.error();
    auto review = load_review_unlocked(dir.value().get(), plan_id); if (!review) return review.error();
    std::ostringstream out;
    out << "## Plan review: " << review.value().proposal.plan_id << "\n\n"
        << "- Current revision: " << plan.value().revision << "\n"
        << "- Summary: " << review.value().proposal.summary << "\n"
        << "- Proposed tasks: " << review.value().proposal.tasks.size() << "\n"
        << "- Explicit reuse mappings: " << review.value().reuse.size() << "\n"
        << "- Selected supersedes: " << review.value().supersede.size() << "\n\n"
        << "### Proposed task comparison\n\n";
    for (const auto& source : review.value().proposal.tasks) {
        out << "- **" << source.key << "** — " << source.title << "\n";
        const auto mapping = std::find_if(review.value().reuse.begin(), review.value().reuse.end(),
            [&](const auto& item) { return item.first == source.key; });
        if (mapping != review.value().reuse.end()) {
            out << "  - Reuse selected: " << mapping->second << " (existing task remains unchanged)\n";
        } else {
            std::vector<const PlannedTask*> matches;
            for (const auto& local : plan.value().tasks) {
                if (local.status != PlannedTaskStatus::Done && local.status != PlannedTaskStatus::Superseded && local.title == source.title)
                    matches.push_back(&local);
            }
            if (matches.empty()) out << "  - Exact-title matches: none; commit will create a new local task\n";
            else {
                out << "  - Exact-title reuse candidates (suggestions only; not selected): ";
                for (std::size_t i = 0; i < matches.size(); ++i) {
                    if (i) out << ", ";
                    out << matches[i]->id << " [" << status_name(matches[i]->status) << "]";
                }
                out << "\n";
            }
        }
    }
    out << "\n### Selected tasks to supersede\n\n";
    if (review.value().supersede.empty()) out << "- None\n";
    for (const auto& id : review.value().supersede) {
        const auto local = std::find_if(plan.value().tasks.begin(), plan.value().tasks.end(),
            [&](const PlannedTask& task) { return task.id == id; });
        out << "- " << id << (local == plan.value().tasks.end() ? " [missing]" : " — " + local->title) << "\n";
    }
    out << "\nNo task changes are applied by review. Run `/plan reuse " << plan_id
        << " <proposal-key> <task-id>` or `/plan supersede " << plan_id
        << " <task-id>` to record explicit choices. The reviewed graph is applied only by `/plan commit "
        << plan_id << "`.\n";
    return out.str();
}

Result<std::string> TaskPlanStore::render_history(const std::filesystem::path& session_directory,
                                                   std::string_view session_id,
                                                   std::size_t limit) {
    auto loaded = load(session_directory, session_id); if (!loaded) return loaded.error();
    const auto& history = loaded.value().history;
    std::ostringstream out;
    out << "## Task-plan history\n\n- Current revision: " << loaded.value().revision
        << "\n- Recorded events: " << history.size() << "\n\n";
    const std::size_t begin = history.size() > limit ? history.size() - limit : 0U;
    for (std::size_t i = begin; i < history.size(); ++i) {
        const auto& event = history[i];
        out << "- r" << event.revision << " | " << event.timestamp << " | " << event.action;
        if (!event.plan_id.empty()) out << " | plan=" << event.plan_id;
        out << "\n  " << event.detail << "\n";
    }
    if (history.empty()) out << "No task-plan changes have been recorded.\n";
    return out.str();
}

Result<TaskPlan> TaskPlanStore::add_dependency(const std::filesystem::path& session_directory, std::string_view session_id,
                                                std::string_view task_id, std::string_view dependency_id) {
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    auto task = std::find_if(plan.tasks.begin(), plan.tasks.end(), [&](const PlannedTask& t) { return t.id == task_id; });
    auto dep = std::find_if(plan.tasks.begin(), plan.tasks.end(), [&](const PlannedTask& t) { return t.id == dependency_id; });
    if (task == plan.tasks.end() || dep == plan.tasks.end()) return Error{ErrorCode::FileNotFound, "Task or dependency ID was not found"};
    if (task_id == dependency_id) return Error{ErrorCode::InvalidArgument, "A task cannot depend on itself"};
    if (task->status != PlannedTaskStatus::Todo) return Error{ErrorCode::InvalidArgument, "Dependencies can only be changed while the task is todo"};
    if (task->depends_on.size() >= max_dependencies) return Error{ErrorCode::InvalidArgument, "Task reached its dependency limit"};
    if (std::find(task->depends_on.begin(), task->depends_on.end(), dependency_id) != task->depends_on.end())
        return Error{ErrorCode::InvalidArgument, "Dependency already exists"};
    task->depends_on.emplace_back(dependency_id);
    auto acyclic = ensure_acyclic(plan); if (!acyclic) { task->depends_on.pop_back(); return acyclic.error(); }
    const std::string timestamp = now_utc(); task->updated_at = timestamp;
    auto event = record_history(plan, "dependency_added", std::string(task_id) + " depends on " + std::string(dependency_id));
    if (!event) return event.error();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    return plan;
}

Result<TaskPlan> TaskPlanStore::set_status(const std::filesystem::path& session_directory, std::string_view session_id,
                                            std::string_view task_id, PlannedTaskStatus status, std::string_view note) {
    if (note.size() > max_note_bytes) return Error{ErrorCode::InvalidArgument, "Task note exceeds the configured limit"};
    auto dir = open_session(session_directory); if (!dir) return dir.error();
    auto lock = lock_session(dir.value().get(), LOCK_EX); if (!lock) return lock.error();
    auto loaded = load_unlocked(dir.value().get(), session_id); if (!loaded) return loaded.error();
    TaskPlan plan = loaded.value();
    auto task = std::find_if(plan.tasks.begin(), plan.tasks.end(), [&](const PlannedTask& t) { return t.id == task_id; });
    if (task == plan.tasks.end()) return Error{ErrorCode::FileNotFound, "Task ID was not found"};
    if (status == PlannedTaskStatus::Superseded) return Error{ErrorCode::InvalidArgument, "Use the reviewed plan supersede workflow; tasks cannot be superseded directly"};
    if (task->status == PlannedTaskStatus::Superseded && status != PlannedTaskStatus::Superseded)
        return Error{ErrorCode::InvalidArgument, "Superseded tasks are immutable historical records"};
    if (task->status == PlannedTaskStatus::Done && status != PlannedTaskStatus::Done)
        return Error{ErrorCode::InvalidArgument, "Completed tasks are immutable; create a follow-up task instead"};
    if ((status == PlannedTaskStatus::InProgress || status == PlannedTaskStatus::Done) && !dependencies_done(plan, *task))
        return Error{ErrorCode::InvalidArgument, "Task dependencies are not complete; this task is not ready"};
    if (status == PlannedTaskStatus::Blocked && note.empty())
        return Error{ErrorCode::InvalidArgument, "Blocking a task requires a reason"};
    if (status == PlannedTaskStatus::Todo && task->status == PlannedTaskStatus::InProgress && note.empty())
        return Error{ErrorCode::InvalidArgument, "Returning an in-progress task to todo requires a reason"};
    task->status = status;
    if (!note.empty()) task->note = std::string(note);
    const std::string timestamp = now_utc(); task->updated_at = timestamp;
    auto event = record_history(plan, "status_changed", std::string(task_id) + " -> " +
        std::string(status_name(status)) + (note.empty() ? std::string{} : ": " + std::string(note)));
    if (!event) return event.error();
    auto saved = save_plan(dir.value().get(), plan); if (!saved) return saved.error();
    return plan;
}

Result<std::vector<PlannedTask>> TaskPlanStore::ready_tasks(const std::filesystem::path& session_directory, std::string_view session_id) {
    auto plan = load(session_directory, session_id); if (!plan) return plan.error();
    std::vector<PlannedTask> ready;
    for (const auto& task : plan.value().tasks)
        if (task.status == PlannedTaskStatus::Todo && dependencies_done(plan.value(), task)) ready.push_back(task);
    return ready;
}

Result<std::string> TaskPlanStore::render_markdown(const std::filesystem::path& session_directory, std::string_view session_id) {
    auto loaded = load(session_directory, session_id); if (!loaded) return loaded.error();
    const auto& plan = loaded.value();
    std::ostringstream out;
    out << "## Structured task plan\n\n- Revision: " << plan.revision << "\n- Task count: " << plan.tasks.size() << "\n\n";
    if (plan.tasks.empty()) out << "No task plan items yet. The human may ask the AI to propose a task breakdown.\n";
    for (const auto& task : plan.tasks) {
        out << "### " << task.id << " — " << task.title << "\n\n"
            << "- Status: " << status_name(task.status) << "\n";
        if (!task.depends_on.empty()) {
            out << "- Depends on: ";
            for (std::size_t i = 0; i < task.depends_on.size(); ++i) { if (i) out << ", "; out << task.depends_on[i]; }
            out << "\n";
        }
        if (!task.note.empty()) out << "- Note: " << task.note << "\n";
        out << '\n';
    }
    auto ready = ready_tasks(session_directory, session_id);
    if (!ready) return ready.error();
    out << "### Ready tasks\n\n";
    if (ready.value().empty()) out << "- None. Tasks may be blocked by dependencies or there may be no todo items.\n";
    else for (const auto& task : ready.value()) out << "- " << task.id << ": " << task.title << '\n';
    out << "\n_This plan is workflow metadata only. It does not authorize command execution or file changes._\n";
    return out.str();
}

} // namespace aipa
