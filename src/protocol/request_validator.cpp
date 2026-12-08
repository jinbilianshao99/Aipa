#include "aipa/protocol/request_validator.hpp"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <set>
#include <string>

namespace aipa {
namespace fs = std::filesystem;
bool is_valid_read_request_id(const std::string_view value) {
    if (value.empty() || value.size() > 64U ||
        !((value.front() >= 'A' && value.front() <= 'Z') ||
          (value.front() >= 'a' && value.front() <= 'z') ||
          (value.front() >= '0' && value.front() <= '9'))) return false;
    return std::all_of(value.begin(), value.end(), [](const unsigned char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
}

namespace {

bool valid_sha256(const std::string& value) {
    return value.size() == 64U && std::all_of(value.begin(), value.end(), [](const unsigned char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

Result<void> validate_relative_path(const std::string& value) {
    if (value.empty() || value.size() > 4096U || value.find('\0') != std::string::npos ||
        value.find('\\') != std::string::npos ||
        std::any_of(value.begin(), value.end(), [](const unsigned char ch) { return ch < 0x20U || ch == 0x7FU; })) {
        return Error{ErrorCode::PathOutsideProject, "Invalid project-relative path: " + value};
    }
    const fs::path path(value);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        return Error{ErrorCode::PathOutsideProject, "Absolute paths are not allowed: " + value};
    }
    for (const auto& component : path) {
        const std::string part = component.string();
        if (part.empty() || part == "." || part == "..") {
            return Error{ErrorCode::PathOutsideProject, "Unsafe path component in request: " + value};
        }
    }
    const auto first = path.begin();
    if (first != path.end() && first->string() == ".aipa") {
        return Error{ErrorCode::FileExcluded, "AIPA internal metadata cannot be requested: " + value};
    }
    return success();
}

} // namespace

Result<void> ReadRequestValidator::validate(const ReadRequest& request,
                                            const ProjectConfig& config,
                                            const ProjectIndex& index) {
    if (request.protocol != "AIPA/1") {
        return Error{ErrorCode::UnsupportedProtocolVersion,
                     "Unsupported protocol version: " + request.protocol};
    }
    if (request.kind != "read") {
        return Error{ErrorCode::InvalidProtocol, "Only kind=read is supported by M3"};
    }
    if (!is_valid_read_request_id(request.request_id)) {
        return Error{ErrorCode::InvalidRequestId,
                     "request_id must start with a letter or digit and contain 1-64 letters, digits, '.', '_' or '-'"};
    }
    if (request.project_id != index.project_id) {
        return Error{ErrorCode::ProjectIdMismatch,
                     "Request project_id does not match the current project"};
    }
    if (request.files.empty()) {
        return Error{ErrorCode::InvalidProtocol, "Read request must contain at least one file"};
    }
    if (request.files.size() > config.reader.max_files) {
        return Error{ErrorCode::InvalidProtocol, "Request exceeds reader.max_files"};
    }

    std::set<std::string, std::less<>> unique_paths;
    std::uint64_t range_count = 0;
    std::uint64_t total_lines = 0;
    for (const ReadFileRequest& file : request.files) {
        auto path_result = validate_relative_path(file.path);
        if (!path_result) return path_result.error();
        if (!unique_paths.insert(file.path).second) {
            return Error{ErrorCode::InvalidProtocol, "A file may appear only once in a read request: " + file.path};
        }
        if (file.expected_sha256.has_value() && !valid_sha256(*file.expected_sha256)) {
            return Error{ErrorCode::InvalidProtocol, "Invalid SHA-256 for file: " + file.path};
        }
        if (file.ranges.empty()) {
            return Error{ErrorCode::InvalidRange, "At least one range is required for file: " + file.path};
        }

        std::uint64_t previous_end = 0;
        for (const ReadRange& range : file.ranges) {
            if (range.start_line == 0U || range.end_line < range.start_line) {
                return Error{ErrorCode::InvalidRange, "Invalid one-based inclusive range for file: " + file.path};
            }
            if (range.start_line <= previous_end) {
                return Error{ErrorCode::InvalidRange,
                             "Ranges must be sorted and non-overlapping for file: " + file.path};
            }
            previous_end = range.end_line;
            const std::uint64_t count = range.end_line - range.start_line + 1U;
            if (count > std::numeric_limits<std::uint64_t>::max() - total_lines) {
                return Error{ErrorCode::InvalidRange, "Total requested line count overflows"};
            }
            total_lines += count;
            ++range_count;
        }
    }
    if (range_count > config.reader.max_ranges) {
        return Error{ErrorCode::InvalidProtocol, "Request exceeds reader.max_ranges"};
    }
    if (total_lines > config.reader.max_total_lines) {
        return Error{ErrorCode::InvalidProtocol, "Request exceeds reader.max_total_lines"};
    }
    return success();
}

} // namespace aipa
