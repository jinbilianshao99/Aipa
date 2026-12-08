#include "aipa/application/read_service.hpp"

#include "aipa/index/hash.hpp"
#include "aipa/protocol/request_validator.hpp"
#include "aipa/reader/safe_file_reader.hpp"
#include "aipa/response/response_builder.hpp"
#include "aipa/response/response_store.hpp"
#include "aipa/performance/bounded_executor.hpp"

#include <algorithm>
#include <numeric>
#include <exception>
#include <cctype>
#include <limits>
#include <optional>
#include <vector>
#include <string>

namespace aipa {
namespace {

std::string status_for_error(const Error& error) {
    switch (error.code) {
    case ErrorCode::FileNotFound: return "FILE_NOT_FOUND";
    case ErrorCode::FileExcluded: return "FILE_EXCLUDED";
    case ErrorCode::FileTooLarge: return "FILE_TOO_LARGE";
    case ErrorCode::UnsupportedEncoding: return "UNSUPPORTED_ENCODING";
    case ErrorCode::PathOutsideProject: return "PATH_INVALID";
    case ErrorCode::SymlinkNotAllowed: return "SYMLINK_NOT_ALLOWED";
    case ErrorCode::HashMismatch: return "HASH_MISMATCH";
    case ErrorCode::FileChangedDuringRead: return "FILE_CHANGED_DURING_READ";
    case ErrorCode::IoError: return "IO_ERROR";
    default: return std::string(error.code_name());
    }
}

const FileEntry* find_entry(const ProjectIndex& index, const std::string& path) {
    const auto it = std::lower_bound(index.files.begin(), index.files.end(), path,
        [](const FileEntry& entry, const std::string& value) { return entry.relative_path < value; });
    if (it == index.files.end() || it->relative_path != path) return nullptr;
    return &*it;
}

} // namespace

Result<void> ReadService::validate(const ReadRequest& request,
                                   const ProjectConfig& config,
                                   const ProjectIndex& index) {
    return ReadRequestValidator::validate(request, config, index);
}

Result<ReadServiceReport> ReadService::execute(const ProjectRoot& project,
                                               const ProjectConfig& config,
                                               const ProjectIndex& index,
                                               const ReadRequest& request,
                                               const std::string_view original_request,
                                               ReadExecutionOptions options,
                                                const std::string_view attempt_id) {
    const std::string request_digest = sha256(original_request);
    const auto reused = [&request, &request_digest](const std::filesystem::path& directory) {
        ReadServiceReport report;
        report.execution.request_id = request.request_id;
        report.execution.project_id = request.project_id;
        report.execution.status = "ALREADY_EXECUTED";
        report.execution.request_sha256 = request_digest;
        report.response_directory = directory;
        report.already_executed = true;
        return report;
    };
    // Idempotency is deliberately checked before index validation/reads. The
    // caller still owns any project refresh policy, while this fast path never
    // opens source files for an already-persisted request.
    // A rerun creates a distinct attempt and must re-read the current source, so
    // the immutable-response fast path applies only to ordinary executions.
    auto existing = attempt_id.empty()
        ? ResponseStore::find_existing(project, request.request_id, request_digest)
        : Result<std::optional<std::filesystem::path>>{std::optional<std::filesystem::path>{}};
    if (!existing) return existing.error();
    if (existing.value().has_value()) return reused(*existing.value());

    auto valid = validate(request, config, index);
    if (!valid) return valid.error();

    std::uint64_t max_output_bytes = options.max_output_bytes == 0U
        ? config.reader.max_output_bytes
        : std::min(options.max_output_bytes, config.reader.max_output_bytes);
    const std::uint64_t chunk_bytes = options.chunk_bytes == 0U
        ? config.reader.max_chunk_bytes
        : std::min(options.chunk_bytes, config.reader.max_chunk_bytes);
    if (request.budget.max_output_bytes.has_value()) {
        max_output_bytes = std::min(max_output_bytes, *request.budget.max_output_bytes);
    }
    if (max_output_bytes == 0U || chunk_bytes == 0U) {
        return Error{ErrorCode::InvalidArgument, "Effective read output limits must be positive"};
    }
    if (config.reader.workers == 0U || config.reader.workers > BoundedExecutor::kMaxWorkers) {
        return Error{ErrorCode::WorkerCountInvalid, "reader.workers must be in the range [1, 4]"};
    }

    ReadExecutionResult execution;
    execution.request_id = request.request_id;
    execution.project_id = request.project_id;
    execution.request_sha256 = request_digest;
    execution.requested_files = static_cast<std::uint64_t>(request.files.size());
    for (const auto& file : request.files) {
        execution.requested_ranges += static_cast<std::uint64_t>(file.ranges.size());
    }

    struct PlannedFile {
        const ReadFileRequest* requested{};
        const FileEntry* entry{};
        std::uint64_t read_limit{0};
        std::uint64_t actual_bytes_read{0};
        ReadFileResult result;
        bool needs_read{false};
    };

    std::vector<PlannedFile> planned(request.files.size());
    std::uint64_t reserved_read_bytes = 0U;
    for (std::size_t i = 0; i < request.files.size(); ++i) {
        const ReadFileRequest& requested_file = request.files[i];
        PlannedFile& item = planned[i];
        item.requested = &requested_file;
        item.result.path = requested_file.path;
        item.entry = find_entry(index, requested_file.path);

        if (item.entry == nullptr) {
            item.result.status = "FILE_NOT_INDEXED";
            item.result.message = "The requested path is not present in the current project index; run aipa scan.";
            continue;
        }
        if (item.entry->status == ScanStatus::Binary || !item.entry->is_text) {
            item.result.status = "BINARY_FILE";
            item.result.message = "The indexed file is not eligible UTF-8 text.";
            continue;
        }
        if (item.entry->status != ScanStatus::Scanned) {
            item.result.status = item.entry->status == ScanStatus::TooLarge ? "FILE_TOO_LARGE" :
                item.entry->status == ScanStatus::UnsupportedEncoding ? "UNSUPPORTED_ENCODING" : "FILE_UNREADABLE";
            item.result.message = "The file did not pass scanner eligibility checks.";
            continue;
        }
        if (item.entry->size_bytes > config.reader.max_file_bytes) {
            item.result.status = "FILE_TOO_LARGE";
            item.result.message = "File exceeds reader.max_file_bytes.";
            continue;
        }
        const std::uint64_t remaining = config.reader.max_total_read_bytes -
            std::min(config.reader.max_total_read_bytes, reserved_read_bytes);
        if (item.entry->size_bytes > remaining) {
            item.result.status = "READ_BUDGET_EXCEEDED";
            item.result.message = "Reading this file would exceed reader.max_total_read_bytes.";
            continue;
        }

        // Reserve the indexed byte size, not the entire remaining budget. This
        // makes parallel reads deterministic and guarantees that even a file
        // which grows after indexing cannot consume another task's budget.
        item.read_limit = item.entry->size_bytes;
        reserved_read_bytes += item.entry->size_bytes;
        item.needs_read = true;
    }

    try {
        BoundedExecutor::parallel_for(planned.size(),
            static_cast<std::size_t>(config.reader.workers), [&](const std::size_t i) {
                PlannedFile& item = planned[i];
                if (!item.needs_read) return;

                auto snapshot = SafeFileReader::read(project, *item.entry, item.read_limit);
                if (!snapshot) {
                    item.result.status = snapshot.error().code == ErrorCode::FileTooLarge &&
                                         item.read_limit < config.reader.max_file_bytes
                        ? "READ_BUDGET_EXCEEDED" : status_for_error(snapshot.error());
                    item.result.message = snapshot.error().message;
                    return;
                }

                item.actual_bytes_read = snapshot.value().raw_size_bytes;
                item.result.sha256 = snapshot.value().sha256;
                item.result.file_line_count = static_cast<std::uint64_t>(snapshot.value().lines.size());
                item.result.raw_size_bytes = snapshot.value().raw_size_bytes;

                if (item.requested->expected_sha256.has_value()) {
                    std::string expected = *item.requested->expected_sha256;
                    std::transform(expected.begin(), expected.end(), expected.begin(), [](const unsigned char ch) {
                        return static_cast<char>(std::tolower(ch));
                    });
                    if (expected != snapshot.value().sha256) {
                        item.result.status = "HASH_MISMATCH";
                        item.result.message = "Current file SHA-256 does not match expected_sha256.";
                        item.result.sha256.clear();
                        item.result.file_line_count = 0U;
                        item.result.raw_size_bytes = 0U;
                        return;
                    }
                }

                for (const ReadRange& range : item.requested->ranges) {
                    if (range.end_line > snapshot.value().lines.size()) {
                        item.result.status = "INVALID_RANGE";
                        item.result.message = "One or more requested end_line values exceed the current file line count.";
                        item.result.sha256.clear();
                        item.result.file_line_count = 0U;
                        item.result.raw_size_bytes = 0U;
                        item.result.ranges.clear();
                        return;
                    }
                }

                item.result.ranges.reserve(item.requested->ranges.size());
                for (const ReadRange& range : item.requested->ranges) {
                    ReadRangeContent content;
                    content.requested_range = range;
                    const std::size_t first = static_cast<std::size_t>(range.start_line - 1U);
                    const std::size_t last = static_cast<std::size_t>(range.end_line);
                    content.lines.assign(snapshot.value().lines.begin() + static_cast<std::ptrdiff_t>(first),
                                         snapshot.value().lines.begin() + static_cast<std::ptrdiff_t>(last));
                    item.result.ranges.push_back(std::move(content));
                }
                item.result.status = "SUCCESS";
            });
    } catch (const std::exception& error) {
        return Error{ErrorCode::InternalError, std::string("Parallel read worker failed: ") + error.what()};
    } catch (...) {
        return Error{ErrorCode::InternalError, "Parallel read worker failed with an unknown exception"};
    }

    // Merge worker results in original request order. This keeps output stable
    // for workers=1/2/4 regardless of actual completion order.
    execution.files.reserve(planned.size());
    for (auto& item : planned) {
        execution.raw_bytes_read += item.actual_bytes_read;
        if (item.result.status == "SUCCESS") {
            ++execution.successful_files;
            execution.returned_lines += static_cast<std::uint64_t>(std::accumulate(
                item.result.ranges.begin(), item.result.ranges.end(), std::size_t{0},
                [](const std::size_t total, const ReadRangeContent& range) {
                    return total + range.lines.size();
                }));
        } else {
            ++execution.failed_files;
        }
        execution.files.push_back(std::move(item.result));
    }
    if (execution.raw_bytes_read > config.reader.max_total_read_bytes) {
        return Error{ErrorCode::TotalReadBudgetExceeded,
                     "Actual source snapshots exceeded reader.max_total_read_bytes; no response was published."};
    }

    if (execution.failed_files == 0U) execution.status = "SUCCESS";
    else if (execution.successful_files > 0U) execution.status = "PARTIAL";
    else execution.status = "FAILED";

    auto documents = ResponseBuilder::build(execution, chunk_bytes, max_output_bytes);
    if (!documents) return documents.error();
    auto output_directory = attempt_id.empty()
        ? ResponseStore::save(project, request.request_id, original_request, documents.value())
        : ResponseStore::save_attempt(project, request.request_id, std::string(attempt_id),
                                      original_request, documents.value());
    if (!output_directory) {
        if (attempt_id.empty() && output_directory.error().code == ErrorCode::DuplicateRequestId) {
            auto published = ResponseStore::find_existing(project, request.request_id, request_digest);
            if (!published) return published.error();
            if (published.value()) return reused(*published.value());
        }
        return output_directory.error();
    }

    ReadServiceReport report;
    report.execution = std::move(execution);
    report.response_directory = std::move(output_directory).value();
    report.markdown_bytes = documents.value().total_markdown_bytes;
    return report;
}

} // namespace aipa
