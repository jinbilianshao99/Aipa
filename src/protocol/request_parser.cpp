#include "aipa/protocol/request_parser.hpp"

#include "aipa/protocol/json_value.hpp"
#include "aipa/protocol/markdown_extractor.hpp"

#include <set>
#include <string>
#include <utility>

namespace aipa {
namespace {

Error protocol_error(const std::string& message) {
    return Error{ErrorCode::InvalidProtocol, message};
}

const JsonValue* member(const JsonValue::Object& object, const std::string_view key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

Result<const JsonValue::Object*> require_object(const JsonValue& value, const std::string& field) {
    const auto* object = value.object();
    if (object == nullptr) return protocol_error("Field '" + field + "' must be an object");
    return object;
}

Result<const JsonValue::Array*> require_array(const JsonValue& value, const std::string& field) {
    const auto* array = value.array();
    if (array == nullptr) return protocol_error("Field '" + field + "' must be an array");
    return array;
}

Result<std::string> require_string(const JsonValue::Object& object, const std::string_view key) {
    const JsonValue* value = member(object, key);
    if (value == nullptr || value->string() == nullptr || value->string()->empty()) {
        return protocol_error("Missing or invalid required string field '" + std::string(key) + "'");
    }
    return *value->string();
}

Result<std::uint64_t> require_u64(const JsonValue::Object& object, const std::string_view key) {
    const JsonValue* value = member(object, key);
    if (value == nullptr || value->unsigned_integer() == nullptr) {
        return protocol_error("Missing or invalid required integer field '" + std::string(key) + "'");
    }
    return *value->unsigned_integer();
}

Result<void> reject_unknown_keys(const JsonValue::Object& object,
                                 const std::set<std::string, std::less<>>& allowed,
                                 const std::string& context) {
    for (const auto& [key, value] : object) {
        (void)value;
        if (!allowed.contains(key)) return protocol_error("Unknown field '" + key + "' in " + context);
    }
    return success();
}

} // namespace

Result<ReadRequest> ReadRequestParser::parse_markdown(const std::string_view input) {
    auto json = MarkdownExtractor::extract_aipa_request(input);
    if (!json) {
        // A patch-shaped request is a positive routing signal, not an unknown
        // read field; the exchange dispatcher handles those through PatchService.
        if (json.error().code == ErrorCode::InvalidProtocol &&
            (json.error().message.find("aipa-patch") != std::string::npos ||
             json.error().message.find("operations") != std::string::npos)) {
            return Error{ErrorCode::InvalidProtocol, "PATCH_REQUEST: " + json.error().message};
        }
        return json.error();
    }
    auto parsed = parse_json(json.value());
    if (!parsed && parsed.error().code == ErrorCode::InvalidProtocol &&
        (parsed.error().message.find("Unknown field 'operations'") != std::string::npos ||
         parsed.error().message.find("Unknown field 'patch_id'") != std::string::npos)) {
        return Error{ErrorCode::InvalidProtocol, "PATCH_REQUEST: " + parsed.error().message};
    }
    return parsed;
}

Result<ReadRequest> ReadRequestParser::parse_json(const std::string_view input) {
    auto parsed = aipa::parse_json(input);
    if (!parsed) return parsed.error();
    auto root = require_object(parsed.value(), "root");
    if (!root) return root.error();
    const auto& object = *root.value();

    auto root_keys = reject_unknown_keys(object,
        {"protocol", "kind", "request_id", "project_id", "budget", "files"}, "root object");
    if (!root_keys) return root_keys.error();

    ReadRequest request;
    auto protocol = require_string(object, "protocol");
    if (!protocol) return protocol.error();
    request.protocol = std::move(protocol).value();

    auto kind = require_string(object, "kind");
    if (!kind) return kind.error();
    request.kind = std::move(kind).value();

    auto request_id = require_string(object, "request_id");
    if (!request_id) return request_id.error();
    request.request_id = std::move(request_id).value();

    auto project_id = require_string(object, "project_id");
    if (!project_id) return project_id.error();
    request.project_id = std::move(project_id).value();

    if (const JsonValue* budget_value = member(object, "budget"); budget_value != nullptr) {
        auto budget_object = require_object(*budget_value, "budget");
        if (!budget_object) return budget_object.error();
        auto budget_keys = reject_unknown_keys(*budget_object.value(), {"max_output_bytes"}, "budget object");
        if (!budget_keys) return budget_keys.error();
        if (const JsonValue* max_value = member(*budget_object.value(), "max_output_bytes"); max_value != nullptr) {
            if (max_value->unsigned_integer() == nullptr || *max_value->unsigned_integer() == 0U) {
                return protocol_error("budget.max_output_bytes must be a positive integer");
            }
            request.budget.max_output_bytes = *max_value->unsigned_integer();
        }
    }

    const JsonValue* files_value = member(object, "files");
    if (files_value == nullptr) return protocol_error("Missing required field 'files'");
    auto files = require_array(*files_value, "files");
    if (!files) return files.error();

    request.files.reserve(files.value()->size());
    for (std::size_t file_index = 0; file_index < files.value()->size(); ++file_index) {
        const JsonValue& file_value = (*files.value())[file_index];
        auto file_object = require_object(file_value, "files[]");
        if (!file_object) return file_object.error();
        auto file_keys = reject_unknown_keys(*file_object.value(), {"path", "expected_sha256", "ranges"}, "file object");
        if (!file_keys) return file_keys.error();

        ReadFileRequest file;
        auto path = require_string(*file_object.value(), "path");
        if (!path) return path.error();
        file.path = std::move(path).value();

        if (const JsonValue* hash = member(*file_object.value(), "expected_sha256"); hash != nullptr) {
            if (hash->string() == nullptr || hash->string()->size() != 64U) {
                return protocol_error("expected_sha256 must be a 64-character hexadecimal string");
            }
            file.expected_sha256 = *hash->string();
        }

        const JsonValue* ranges_value = member(*file_object.value(), "ranges");
        if (ranges_value == nullptr) return protocol_error("Missing required field 'ranges' in file object");
        auto ranges = require_array(*ranges_value, "ranges");
        if (!ranges) return ranges.error();
        file.ranges.reserve(ranges.value()->size());
        for (const JsonValue& range_value : *ranges.value()) {
            auto range_object = require_object(range_value, "ranges[]");
            if (!range_object) return range_object.error();
            auto range_keys = reject_unknown_keys(*range_object.value(), {"start_line", "end_line"}, "range object");
            if (!range_keys) return range_keys.error();
            auto start = require_u64(*range_object.value(), "start_line");
            if (!start) return start.error();
            auto end = require_u64(*range_object.value(), "end_line");
            if (!end) return end.error();
            file.ranges.push_back(ReadRange{start.value(), end.value()});
        }
        request.files.push_back(std::move(file));
    }
    return request;
}

} // namespace aipa