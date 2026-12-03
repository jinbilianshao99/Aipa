#include "aipa/protocol/task_plan_request.hpp"

#include "aipa/protocol/json_value.hpp"
#include "aipa/protocol/markdown_extractor.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace aipa {
namespace {

const JsonValue* member(const JsonValue::Object& object, std::string_view key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

Result<std::string> string_field(const JsonValue::Object& object, std::string_view key) {
    const auto* value = member(object, key);
    if (!value || !value->string()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: missing or invalid string field '" + std::string(key) + "'"};
    return *value->string();
}

Result<std::vector<std::string>> string_array(const JsonValue::Object& object, std::string_view key) {
    const auto* value = member(object, key);
    if (!value || !value->array()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: missing or invalid array field '" + std::string(key) + "'"};
    if (value->array()->size() > 32U) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: too many dependencies in one task"};
    std::vector<std::string> result;
    for (const auto& entry : *value->array()) {
        if (!entry.string() || entry.string()->empty()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: dependency key must be a non-empty string"};
        result.push_back(*entry.string());
    }
    return result;
}

bool allowed_keys(const JsonValue::Object& object, std::initializer_list<std::string_view> allowed) {
    for (const auto& [key, value] : object) {
        (void)value;
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) return false;
    }
    return true;
}

bool safe_token(std::string_view value, std::size_t maximum) {
    if (value.empty() || value.size() > maximum) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    });
}

} // namespace

Result<TaskPlanProposal> TaskPlanRequestParser::parse_markdown(std::string_view markdown) {
    auto body = MarkdownExtractor::extract_aipa_plan(markdown);
    if (!body) {
        const auto& message = body.error().message;
        if (message.starts_with("No fenced aipa-plan code block") ||
            message.starts_with("No fenced aipa-plan block")) return body.error();
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: " + message};
    }
    auto parsed = parse_json(body.value());
    if (!parsed || !parsed.value().object()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: invalid JSON object"};
    const auto& object = *parsed.value().object();
    if (!allowed_keys(object, {"protocol", "kind", "plan_id", "project_id", "summary", "tasks"}) || object.size() != 6U)
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: unknown or missing root fields"};
    auto protocol = string_field(object, "protocol");
    auto kind = string_field(object, "kind");
    auto plan_id = string_field(object, "plan_id");
    auto project_id = string_field(object, "project_id");
    auto summary = string_field(object, "summary");
    const auto* tasks_value = member(object, "tasks");
    if (!protocol || !kind || !plan_id || !project_id || !summary || !tasks_value || !tasks_value->array())
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: malformed root fields"};
    if (protocol.value() != "AIPA/1" || kind.value() != "plan")
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: expected protocol=AIPA/1 and kind=plan"};
    if (!safe_token(plan_id.value(), 64U) || !safe_token(project_id.value(), 128U) || summary.value().empty() || summary.value().size() > 8192U)
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: invalid plan_id, project_id, or summary"};
    if (tasks_value->array()->empty() || tasks_value->array()->size() > 128U)
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: tasks must contain 1 to 128 entries"};

    TaskPlanProposal proposal{protocol.value(), kind.value(), plan_id.value(), project_id.value(), summary.value(), {}};
    std::set<std::string> keys;
    for (const auto& task_value : *tasks_value->array()) {
        if (!task_value.object()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: task entry must be an object"};
        const auto& task = *task_value.object();
        if (!allowed_keys(task, {"key", "title", "depends_on", "note"}) ||
            (task.size() != 3U && task.size() != 4U))
            return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: task contains unknown or missing fields"};
        auto key = string_field(task, "key");
        auto title = string_field(task, "title");
        auto deps = string_array(task, "depends_on");
        std::string note;
        if (const auto* note_value = member(task, "note")) {
            if (!note_value->string()) return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: task note must be a string"};
            note = *note_value->string();
        }
        if (!key || !title || !deps || !safe_token(key.value(), 32U) || title.value().empty() ||
            title.value().size() > 4096U || note.size() > 8192U || !keys.insert(key.value()).second)
            return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: invalid or duplicate task key/title/note"};
        std::set<std::string> unique_deps;
        for (const auto& dep : deps.value()) {
            if (!safe_token(dep, 32U) || !unique_deps.insert(dep).second)
                return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: invalid or duplicate dependency key"};
        }
        proposal.tasks.push_back(ProposedPlanTask{key.value(), title.value(), deps.value(), note});
    }
    for (const auto& task : proposal.tasks) {
        for (const auto& dep : task.depends_on) {
            if (!keys.contains(dep) || dep == task.key)
                return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: dependency references an unknown task or itself"};
        }
    }
    std::map<std::string, const ProposedPlanTask*, std::less<>> by_key;
    for (const auto& task : proposal.tasks) by_key.emplace(task.key, &task);
    std::map<std::string, int, std::less<>> marks;
    const auto visit = [&](const auto& self, const std::string& key) -> bool {
        if (marks[key] == 1) return false;
        if (marks[key] == 2) return true;
        marks[key] = 1;
        for (const auto& dep : by_key.at(key)->depends_on) if (!self(self, dep)) return false;
        marks[key] = 2;
        return true;
    };
    for (const auto& task : proposal.tasks) if (!visit(visit, task.key))
        return Error{ErrorCode::InvalidProtocol, "PLAN_REQUEST: dependency cycle detected"};
    return proposal;
}

} // namespace aipa
