#include "aipa/application/exchange_service.hpp"

#include "aipa/application/context_service.hpp"
#include "aipa/application/scan_service.hpp"
#include "aipa/context/context_builder.hpp"
#include "aipa/index/hash.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace aipa {
namespace fs = std::filesystem;

Result<ExchangeWorkspace> ExchangeService::initialize(
    const ProjectRoot& project, const ProjectConfig& config) {
    auto scan = ScanService::execute(project, config);
    if (!scan) return scan.error();
    return ExchangeWorkspace::initialize(project, config, scan.value().index.project_id);
}

Result<ExchangePackageReport> ExchangeService::prepare_initial_context(
    const ProjectRoot& project, const ProjectConfig& config,
    const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
    const std::string& preset_name) {
    auto preset = parse_context_preset(preset_name);
    if (!preset) return preset.error();
    if (config.exchange.max_bundle_bytes <= 4096U) {
        return Error{ErrorCode::ExchangePackageTooLarge,
                     "[exchange].max_bundle_bytes must exceed 4096 bytes for package metadata"};
    }

    ContextBuildOptions options;
    options.preset = preset.value();
    options.include_instructions = true;
    options.max_total_bytes = config.exchange.max_bundle_bytes - 4096U;
    options.chunk_bytes = std::min<std::uint64_t>(options.max_total_bytes, config.reader.max_chunk_bytes);
    auto context = ContextService::execute(project, config, std::move(options));
    if (!context) return context.error();

    std::vector<std::pair<fs::path, std::string>> files;
    files.reserve(context.value().context.parts.size() + 1U);
    for (const auto& part : context.value().context.parts) {
        files.emplace_back(context.value().context.bundle_directory / part.filename, part.filename);
    }
    if (!context.value().context.instructions_filename.empty()) {
        const auto filename = context.value().context.instructions_filename;
        files.emplace_back(context.value().context.bundle_directory / filename, filename);
    }
    auto published = ExchangePackageBuilder::publish(workspace, session, files,
        "initial_context", context.value().scan.index.project_id);
    if (!published) return published.error();

    ExchangePackageReport report;
    report.directory = std::move(published).value();
    report.file_count = static_cast<std::uint64_t>(files.size() + 2U); // README + manifest.
    report.project_id = context.value().scan.index.project_id;
    return report;
}

Result<ExchangePackageReport> ExchangeService::prepare_initial_context(
    const ProjectRoot& project, const ProjectConfig& config,
    const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
    const std::string& preset_name, const ProjectIndex& scanned_index) {
    auto preset = parse_context_preset(preset_name);
    if (!preset) return preset.error();
    if (config.exchange.max_bundle_bytes <= 4096U) {
        return Error{ErrorCode::ExchangePackageTooLarge,
                     "[exchange].max_bundle_bytes must exceed 4096 bytes for package metadata"};
    }

    ContextBuildOptions options;
    options.preset = preset.value();
    options.include_instructions = true;
    options.max_total_bytes = config.exchange.max_bundle_bytes - 4096U;
    options.chunk_bytes = std::min<std::uint64_t>(options.max_total_bytes, config.reader.max_chunk_bytes);
    options.max_file_bytes = config.context.max_file_bytes;
    options.include_line_numbers = config.context.include_line_numbers;
    options.include_hash = config.context.include_hash;
    auto context = ContextBuilder::execute(project, scanned_index, options);
    if (!context) return context.error();

    std::vector<std::pair<fs::path, std::string>> files;
    files.reserve(context.value().parts.size() + 1U);
    for (const auto& part : context.value().parts) {
        files.emplace_back(context.value().bundle_directory / part.filename, part.filename);
    }
    if (!context.value().instructions_filename.empty()) {
        const auto filename = context.value().instructions_filename;
        files.emplace_back(context.value().bundle_directory / filename, filename);
    }
    auto published = ExchangePackageBuilder::publish(workspace, session, files,
        "initial_context", scanned_index.project_id);
    if (!published) return published.error();

    ExchangePackageReport report;
    report.directory = std::move(published).value();
    report.file_count = static_cast<std::uint64_t>(files.size() + 2U);
    report.project_id = scanned_index.project_id;
    return report;
}

Result<ExchangePackageReport> ExchangeService::publish_read_response(
    const ExchangeWorkspace& workspace, const ExchangeSessionInfo& session,
    const fs::path& response_directory, const std::string& request_id) {
    std::error_code ec;
    const fs::file_status directory_status = fs::symlink_status(response_directory, ec);
    if (ec || !fs::is_directory(directory_status) || fs::is_symlink(directory_status)) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Persisted response directory is missing or unsafe"};
    }
    const fs::path summary = response_directory / "summary.md";
    const auto summary_status = fs::symlink_status(summary, ec);
    if (ec || !fs::is_regular_file(summary_status) || fs::is_symlink(summary_status)) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Persisted response summary is missing or unsafe"};
    }

    std::vector<std::pair<fs::path, std::string>> files;
    files.emplace_back(summary, "summary.md");
    for (fs::directory_iterator it(response_directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        const std::string filename = it->path().filename().string();
        if (filename.rfind("response-", 0U) == 0U && it->path().extension() == ".md" &&
            fs::is_regular_file(status) && !fs::is_symlink(status)) {
            files.emplace_back(it->path(), filename);
        }
    }
    if (ec) return Error{ErrorCode::IoError, "Unable to enumerate persisted response parts: " + ec.message()};
    std::sort(files.begin() + 1, files.end(), [](const auto& left, const auto& right) {
        return left.second < right.second;
    });

    auto published = ExchangePackageBuilder::publish(workspace, session, files,
        "read_response", workspace.project_id(), request_id);
    if (!published) return published.error();

    ExchangePackageReport report;
    report.directory = std::move(published).value();
    report.file_count = static_cast<std::uint64_t>(files.size() + 2U);
    report.project_id = workspace.project_id();
    return report;
}

} // namespace aipa
