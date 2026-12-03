#include "aipa/application/scan_service.hpp"

#include "aipa/context/markdown_exporter.hpp"
#include "aipa/index/project_index_store.hpp"
#include "aipa/scanner/scanner.hpp"

#include <array>
#include <system_error>

namespace aipa {
namespace fs = std::filesystem;

namespace {

Result<void> ensure_output_directory(const fs::path& directory) {
    std::error_code ec;
    const auto status = fs::symlink_status(directory, ec);
    if (!ec && fs::exists(status)) {
        if (fs::is_symlink(status)) {
            return Error{ErrorCode::SymlinkNotAllowed,
                         "AIPA output directory must not be a symbolic link: " + directory.string()};
        }
        if (!fs::is_directory(status)) {
            return Error{ErrorCode::IoError,
                         "AIPA output path exists but is not a directory: " + directory.string()};
        }
        return success();
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return Error{ErrorCode::IoError,
                     "Unable to inspect AIPA output directory " + directory.string() + ": " + ec.message()};
    }

    ec.clear();
    if (!fs::create_directory(directory, ec) || ec) {
        // Another AIPA process may have created the same directory concurrently.
        ec.clear();
        const auto created_status = fs::symlink_status(directory, ec);
        if (ec || fs::is_symlink(created_status) || !fs::is_directory(created_status)) {
            return Error{ErrorCode::IoError,
                         "Unable to create AIPA output directory " + directory.string() +
                         (ec ? ": " + ec.message() : std::string{})};
        }
        return success();
    }

    fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) {
        return Error{ErrorCode::IoError,
                     "Unable to restrict permissions on AIPA output directory " + directory.string() +
                     ": " + ec.message()};
    }
    return success();
}

} // namespace

Result<ScanReport> ScanService::execute(const ProjectRoot& project, const ProjectConfig& config) {
    const fs::path metadata = project.metadata_path();
    // A project may have a valid aipa.toml but no .aipa directory (for example,
    // when metadata was cleaned or the project was upgraded manually). Scanning
    // is the common entry point for context/read/exchange, so repair the known
    // fixed metadata layout here instead of failing before exchange init can run.
    // Check/create each component separately; never follow a symlink.
    const std::array<fs::path, 10> output_directories{
        metadata,
        metadata / "index",
        metadata / "exports",
        metadata / "contexts",
        metadata / "requests",
        metadata / "responses",
        metadata / "patches",
        metadata / "backups",
        metadata / "transactions",
        metadata / "logs"
    };
    for (const auto& directory : output_directories) {
        auto ensured = ensure_output_directory(directory);
        if (!ensured) return ensured.error();
    }

    auto index = ProjectScanner::scan(project, config);
    if (!index) return index.error();

    ScanReport report;
    report.index = std::move(index).value();
    report.json_index_file = metadata / "index" / "project-index.json";
    report.project_map_file = metadata / "exports" / "project-map.md";
    report.file_list_file = metadata / "exports" / "file-list.md";

    auto json_result = ProjectIndexStore::save_json(report.index, report.json_index_file);
    if (!json_result) return json_result.error();

    auto map_result = MarkdownExporter::write_project_map(report.index, report.project_map_file);
    if (!map_result) return map_result.error();

    auto list_result = MarkdownExporter::write_file_list(report.index, report.file_list_file);
    if (!list_result) return list_result.error();

    return report;
}

} // namespace aipa
