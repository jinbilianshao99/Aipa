#include "aipa/protocol/patch_request_parser.hpp"

#include "aipa/protocol/json_value.hpp"
#include "aipa/protocol/markdown_extractor.hpp"

#include <set>
#include <utility>

namespace aipa {
namespace {

Error patch_protocol_error(std::string message) {
    return Error{ErrorCode::InvalidProtocol, std::move(message)};
}

const JsonValue* member(const JsonValue::Object& object, const std::string_view key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

Result<const JsonValue::Object*> require_object(const JsonValue& value, const std::string& field) {
    const auto* object = value.object();
    if (object == nullptr) return patch_protocol_error("Field '" + field + "' must be an object");
    return object;
}

Result<const JsonValue::Array*> require_array(const JsonValue& value, const std::string& field) {
    const auto* array = value.array();
    if (array == nullptr) return patch_protocol_error("Field '" + field + "' must be an array");
    return array;
}

Result<std::string> require_string(const JsonValue::Object& object, const std::string_view key,
                                   const bool allow_empty = false) {
    const JsonValue* value = member(object, key);
    if (value == nullptr || value->string() == nullptr || (!allow_empty && value->string()->empty())) {
        return patch_protocol_error("Missing or invalid required string field '" + std::string(key) + "'");
    }
    return *value->string();
}

Result<void> reject_unknown_keys(const JsonValue::Object& object,
                                 const std::set<std::string, std::less<>>& allowed,
                                 const std::string& context) {
    for (const auto& [key, value] : object) {
        (void)value;
        if (!allowed.contains(key)) return patch_protocol_error("Unknown field '" + key + "' in " + context);
    }
    return success();
}

} // namespace

Result<PatchRequest> PatchRequestParser::parse_markdown(const std::string_view input) {
    auto json = MarkdownExtractor::extract_aipa_patch(input);
    if (!json) {
        // A read-shaped request is a positive routing signal for the exchange
        // dispatcher. Preserve it so a patch parse failure is not misreported
        // as an unrecognized document.
        if (json.error().code == ErrorCode::InvalidProtocol &&
            (json.error().message.find("aipa-request") != std::string::npos ||
             json.error().message.find("operations") != std::string::npos)) {
            return Error{ErrorCode::InvalidProtocol, "READ_REQUEST: " + json.error().message};
        }
        return json.error();
    }
    auto parsed = parse_json(json.value());
    if (!parsed && parsed.error().code == ErrorCode::InvalidProtocol &&
        (parsed.error().message.find("Unknown field 'files'") != std::string::npos ||
         parsed.error().message.find("Unknown field 'request_id'") != std::string::npos)) {
        return Error{ErrorCode::InvalidProtocol, "READ_REQUEST: " + parsed.error().message};
    }
    return parsed;
}

Result<PatchRequest> PatchRequestParser::parse_json(const std::string_view input) {
    auto parsed = aipa::parse_json(input);
    if (!parsed) return parsed.error();
    auto root = require_object(parsed.value(), "root");
    if (!root) return root.error();
    const auto& object = *root.value();
    auto keys = reject_unknown_keys(object,
        {"protocol", "kind", "patch_id", "project_id", "summary", "operations"}, "root object");
    if (!keys) return keys.error();

    PatchRequest request;
    auto protocol = require_string(object, "protocol");
    if (!protocol) return protocol.error();
    request.protocol = std::move(protocol).value();
    auto kind = require_string(object, "kind");
    if (!kind) return kind.error();
    request.kind = std::move(kind).value();
    auto patch_id = require_string(object, "patch_id");
    if (!patch_id) return patch_id.error();
    request.patch_id = std::move(patch_id).value();
    auto project_id = require_string(object, "project_id");
    if (!project_id) return project_id.error();
    request.project_id = std::move(project_id).value();
    if (const JsonValue* summary_value = member(object, "summary"); summary_value != nullptr) {
        if (summary_value->string() == nullptr) return patch_protocol_error("Field 'summary' must be a string");
        request.summary = *summary_value->string();
    }

    const JsonValue* operations_value = member(object, "operations");
    if (operations_value == nullptr) return patch_protocol_error("Missing required field 'operations'");
    auto operations = require_array(*operations_value, "operations");
    if (!operations) return operations.error();
    if (operations.value()->empty()) return patch_protocol_error("operations must contain at least one operation");

    request.operations.reserve(operations.value()->size());
    for (const JsonValue& value : *operations.value()) {
        auto object_result = require_object(value, "operations[]");
        if (!object_result) return object_result.error();
        const auto& operation_object = *object_result.value();
        auto op = require_string(operation_object, "op");
        if (!op) return op.error();
        auto path = require_string(operation_object, "path");
        if (!path) return path.error();

        PatchOperation operation;
        operation.path = std::move(path).value();
        if (op.value() == "replace") {
            auto allowed = reject_unknown_keys(operation_object,
                {"op", "path", "expected_sha256", "expected_text", "replacement"}, "replace operation");
            if (!allowed) return allowed.error();
            operation.kind = PatchOperationKind::Replace;
            auto hash = require_string(operation_object, "expected_sha256");
            if (!hash) return hash.error();
            operation.expected_sha256 = std::move(hash).value();
            auto old_text = require_string(operation_object, "expected_text");
            if (!old_text) return old_text.error();
            operation.expected_text = std::move(old_text).value();
            auto replacement = require_string(operation_object, "replacement", true);
            if (!replacement) return replacement.error();
            operation.replacement = std::move(replacement).value();
        } else if (op.value() == "insert_after") {
            auto allowed = reject_unknown_keys(operation_object,
                {"op", "path", "expected_sha256", "anchor", "content"}, "insert_after operation");
            if (!allowed) return allowed.error();
            operation.kind = PatchOperationKind::InsertAfter;
            auto hash = require_string(operation_object, "expected_sha256");
            if (!hash) return hash.error();
            operation.expected_sha256 = std::move(hash).value();
            auto anchor = require_string(operation_object, "anchor");
            if (!anchor) return anchor.error();
            operation.anchor = std::move(anchor).value();
            auto content = require_string(operation_object, "content", true);
            if (!content) return content.error();
            operation.content = std::move(content).value();
        } else if (op.value() == "create_file") {
            auto allowed = reject_unknown_keys(operation_object,
                {"op", "path", "expected_absent", "content"}, "create_file operation");
            if (!allowed) return allowed.error();
            operation.kind = PatchOperationKind::CreateFile;
            const JsonValue* absent = member(operation_object, "expected_absent");
            if (absent == nullptr || absent->boolean() == nullptr || !*absent->boolean()) {
                return patch_protocol_error("create_file requires expected_absent: true");
            }
            auto content = require_string(operation_object, "content", true);
            if (!content) return content.error();
            operation.content = std::move(content).value();
        } else if (op.value() == "write_file") {
            auto allowed = reject_unknown_keys(operation_object,
                {"op", "path", "expected_sha256", "content"}, "write_file operation");
            if (!allowed) return allowed.error();
            operation.kind = PatchOperationKind::WriteFile;
            auto hash = require_string(operation_object, "expected_sha256");
            if (!hash) return hash.error();
            operation.expected_sha256 = std::move(hash).value();
            auto content = require_string(operation_object, "content", true);
            if (!content) return content.error();
            operation.content = std::move(content).value();
        } else if (op.value() == "create_directory") {
            auto allowed = reject_unknown_keys(operation_object,
                {"op", "path", "expected_absent"}, "create_directory operation");
            if (!allowed) return allowed.error();
            operation.kind = PatchOperationKind::CreateDirectory;
            const JsonValue* absent = member(operation_object, "expected_absent");
            if (absent == nullptr || absent->boolean() == nullptr || !*absent->boolean()) {
                return patch_protocol_error("create_directory requires expected_absent: true");
            }
        } else {
            return patch_protocol_error("Unsupported patch operation '" + op.value() + "'");
        }
        request.operations.push_back(std::move(operation));
    }
    return request;
}

} // namespace aipa