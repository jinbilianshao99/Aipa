#include "aipa/cli/executor_command.hpp"

#include "aipa/application/context_service.hpp"
#include "aipa/application/patch_service.hpp"
#include "aipa/application/read_service.hpp"
#include "aipa/cli/exchange_terminal_io.hpp"
#include "aipa/core/version.hpp"
#include "aipa/protocol/json_value.hpp"
#include "aipa/protocol/patch_request_parser.hpp"
#include "aipa/protocol/request_parser.hpp"
#include "aipa/reader/safe_file_reader.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <iostream>
#include <optional>
#include <string_view>

namespace aipa {
namespace {

std::string json_string(const std::string_view value) {
    return "\"" + escape_json_string(value) + "\"";
}

int fail(const Error& error, const int exit_code = 1) {
    std::cout << "{\"schema_version\":1,\"ok\":false,\"error\":{\"code\":"
              << json_string(error.code_name()) << ",\"message\":" << json_string(error.message) << "}}\n";
    return exit_code;
}

int invalid(const std::string& message) {
    return fail(Error{ErrorCode::InvalidArgument, message}, 2);
}

std::string artifact_path(const ProjectRoot& project, const std::filesystem::path& path) {
    return json_string(path.lexically_relative(project.path()).generic_string());
}

int build_context(const ProjectRoot& project, const ProjectConfig& config, const ContextPreset preset) {
    ContextBuildOptions options;
    options.preset = preset;
    options.include_instructions = true;
    auto report = ContextService::execute(project, config, options);
    if (!report) return fail(report.error());

    const auto& context = report.value().context;
    std::cout << "{\"schema_version\":1,\"ok\":true,\"operation\":\"context\""
              << ",\"project_id\":" << json_string(report.value().scan.index.project_id)
              << ",\"directory\":" << artifact_path(project, context.bundle_directory)
              << ",\"manifest\":" << artifact_path(project, context.manifest_file)
              << ",\"instructions\":"
              << artifact_path(project, context.bundle_directory / context.instructions_filename)
              << "}\n";
    return std::cout.good() ? 0 : 1;
}

int execute_read(const ProjectRoot& project, const ProjectConfig& config, const std::string_view input) {
    auto request = ReadRequestParser::parse_json(input);
    if (!request) return fail(request.error());
    auto scan = ScanService::execute(project, config);
    if (!scan) return fail(scan.error());
    auto result = ReadService::execute(project, config, scan.value().index, request.value(), input);
    if (!result) return fail(result.error());

    const auto& response = result.value();
    std::cout << "{\"schema_version\":1,\"ok\":true,\"operation\":\"read\""
              << ",\"request_id\":" << json_string(response.execution.request_id)
              << ",\"status\":" << json_string(response.execution.status)
              << ",\"directory\":" << artifact_path(project, response.response_directory)
              << ",\"manifest\":" << artifact_path(project, response.response_directory / "manifest.json")
              << "}\n";
    return std::cout.good() ? 0 : 1;
}

int search_project(const ProjectRoot& project, const ProjectConfig& config, const std::string_view input) {
    auto parsed = parse_json(input);
    if (!parsed) return fail(parsed.error());
    const auto* object = parsed.value().object();
    if (object == nullptr || object->size() != 1U || !object->contains("query")) {
        return fail(Error{ErrorCode::InvalidArgument, "Search expects an object containing only query"});
    }
    const auto* query = object->at("query").string();
    if (query == nullptr || query->empty() || query->size() > 256U ||
        query->find_first_of("\r\n") != std::string::npos || query->find('\0') != std::string::npos) {
        return fail(Error{ErrorCode::InvalidArgument, "Search query must be a non-empty single line of at most 256 bytes"});
    }
    auto scan = ScanService::execute(project, config);
    if (!scan) return fail(scan.error());

    constexpr std::size_t max_matches = 100U;
    constexpr std::size_t max_line_bytes = 512U;
    constexpr std::size_t max_result_bytes = 48U * 1024U;
    std::uint64_t bytes_read = 0;
    std::size_t files_skipped = 0;
    std::size_t matches = 0;
    bool truncated = false;
    std::ostringstream output;
    for (const auto& file : scan.value().index.files) {
        if (file.status != ScanStatus::Scanned || !file.is_text ||
            file.size_bytes > config.reader.max_file_bytes ||
            file.size_bytes > config.reader.max_total_read_bytes - bytes_read) {
            ++files_skipped;
            continue;
        }
        bytes_read += file.size_bytes;
        auto snapshot = SafeFileReader::read(project, file, file.size_bytes);
        if (!snapshot) {
            ++files_skipped;
            continue;
        }
        for (std::size_t i = 0; i < snapshot.value().lines.size(); ++i) {
            const auto& line = snapshot.value().lines[i];
            const auto position = line.find(*query);
            if (position == std::string::npos) continue;
            auto start = position > max_line_bytes / 2U ? position - max_line_bytes / 2U : 0U;
            while (start > 0U && (static_cast<unsigned char>(line[start]) & 0xC0U) == 0x80U) --start;
            auto end = std::min(start + max_line_bytes, line.size());
            while (end < line.size() && (static_cast<unsigned char>(line[end]) & 0xC0U) == 0x80U) --end;
            const auto excerpt = line.substr(start, end - start);
            const std::string match = std::string(matches == 0U ? "" : ",") +
                "{\"path\":" + json_string(file.relative_path) +
                ",\"line\":" + std::to_string(i + 1U) +
                ",\"text\":" + json_string(excerpt) +
                ",\"excerpt_truncated\":" +
                (start != 0U || start + excerpt.size() < line.size() ? "true}" : "false}");
            if (matches == max_matches || static_cast<std::size_t>(output.tellp()) + match.size() > max_result_bytes) {
                truncated = true;
                break;
            }
            output << match;
            ++matches;
        }
        if (truncated) break;
    }
    std::cout << "{\"schema_version\":1,\"ok\":true,\"operation\":\"search\",\"project_id\":"
              << json_string(scan.value().index.project_id) << ",\"matches\":[" << output.str()
              << "],\"truncated\":" << (truncated ? "true" : "false")
              << ",\"files_skipped\":" << files_skipped << "}\n";
    return std::cout.good() ? 0 : 1;
}

int preview_patch(const ProjectRoot& project, const ProjectConfig& config, const std::string_view input) {
    auto request = PatchRequestParser::parse_json(input);
    if (!request) return fail(request.error());
    auto scan = ScanService::execute(project, config);
    if (!scan) return fail(scan.error());
    auto plan = PatchService::prepare(project, config, scan.value().index, request.value(), input);
    if (!plan) return fail(plan.error());
    auto preview = PatchService::save_preview(project, config, plan.value(), input);
    if (!preview) return fail(preview.error());

    const auto& directory = preview.value();
    std::cout << "{\"schema_version\":1,\"ok\":true,\"operation\":\"preview\""
              << ",\"patch_id\":" << json_string(plan.value().patch_id)
              << ",\"status\":\"PREVIEWED\",\"directory\":" << artifact_path(project, directory)
              << ",\"manifest\":" << artifact_path(project, directory / "manifest.json")
              << ",\"diff\":" << artifact_path(project, directory / "preview.diff")
              << ",\"request\":" << artifact_path(project, directory / "request.md")
              << "}\n";
    return std::cout.good() ? 0 : 1;
}

} // namespace

int command_executor(const int argc, char* argv[]) {
    if (argc < 3) return invalid("Expected executor describe, context, search, read, or preview");
    const std::string_view action{argv[2]};
    if (action == "describe") {
        if (argc != 3) return invalid("executor describe takes no options");
        std::cout << "{\"schema_version\":1,\"ok\":true,\"operation\":\"describe\",\"version\":"
                  << json_string(core::runtime_version)
                  << ",\"request_protocol\":\"AIPA/1\",\"operations\":[\"context\",\"search\",\"read\",\"preview\"]}\n";
        return std::cout.good() ? 0 : 1;
    }
    if (action != "context" && action != "search" && action != "read" && action != "preview") {
        return invalid("Unknown executor operation");
    }

    std::optional<std::filesystem::path> root;
    std::optional<ContextPreset> preset;
    for (int i = 3; i < argc; ++i) {
        const std::string_view option{argv[i]};
        if (option == "--root" && !root && i + 1 < argc && argv[i + 1][0] != '\0') {
            root = argv[++i];
        } else if (option == "--preset" && action == "context" && !preset && i + 1 < argc) {
            auto parsed = parse_context_preset(argv[++i]);
            if (!parsed) return fail(parsed.error(), 2);
            preset = parsed.value();
        } else {
            return invalid("Unsupported, repeated, or incomplete executor option: " + std::string(option));
        }
    }

    std::error_code ec;
    const auto directory = root ? *root : std::filesystem::current_path(ec);
    if (ec) return fail(Error{ErrorCode::IoError, "Unable to resolve the current directory: " + ec.message()});
    auto project = root ? ProjectRoot::open(directory) : ProjectRoot::discover(directory);
    if (!project) return fail(project.error());
    auto config = ProjectConfig::load(project.value().config_path());
    if (!config) return fail(config.error());

    if (action == "context") {
        return build_context(project.value(), config.value(), preset.value_or(ContextPreset::Overview));
    }

    auto input = ExchangeTerminalIO::read_stdin(config.value().reader.max_request_bytes,
        "Executor input exceeds reader.max_request_bytes");
    if (!input) return fail(input.error());
    if (action == "search") return search_project(project.value(), config.value(), input.value());
    if (action == "read") return execute_read(project.value(), config.value(), input.value());
    return preview_patch(project.value(), config.value(), input.value());
}

} // namespace aipa
