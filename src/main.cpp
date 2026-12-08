#include "aipa/core/version.hpp"
#include "aipa/cli/executor_command.hpp"
#include "aipa/cli/exchange_terminal_io.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"
#include "aipa/application/scan_service.hpp"
#include "aipa/application/context_service.hpp"
#include "aipa/application/exchange_service.hpp"
#include "aipa/context/context_builder.hpp"
#include "aipa/protocol/request_parser.hpp"
#include "aipa/application/read_service.hpp"
#include "aipa/index/hash.hpp"
#include "aipa/exchange/exchange_workspace.hpp"
#include "aipa/response/response_store.hpp"
#include "aipa/protocol/patch_request_parser.hpp"
#include "aipa/protocol/task_plan_request.hpp"
#include "aipa/protocol/markdown_extractor.hpp"
#include "aipa/application/patch_service.hpp"
#include "aipa/reader/safe_file_reader.hpp"
#include "aipa/application/conversation_journal.hpp"
#include "aipa/application/task_state_store.hpp"
#include "aipa/application/task_plan_store.hpp"

#include <filesystem>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>
#include <optional>
#include <set>
#include <iomanip>
#include <string>
#include <string_view>
#include <sstream>

namespace {

void print_usage(std::ostream& out) {
    out << "AIPA " << aipa::core::runtime_version << " - AI Project Assistant\n\n"
        << "Usage:\n"
        << "  aipa                         # open chat in the current initialized project\n"
        << "  aipa init [<path>] [--name <display-name>] [--session <session-name>] [--no-exchange] [--chat]\n"
        << "      # initialize in the current directory, scan, create a session and first AI bundle\n"
        << "  aipa chat [--root <path>] [--session <session-id>]  # interactive terminal workflow\n"
        << "      # shortest loop: /go -> paste to web AI -> copy answer -> /back -> /approve if patch\n"
        << "  aipa info [--root <path>]\n"
        << "  aipa config [--root <path>]\n"
        << "  aipa scan [--root <path>] [--full]\n"
        << "  aipa context build [--root <path>] [--preset overview|source|all-text]\n"
        << "      [--file <path>]... [--directory <path>]... [--kind <kind>]...\n"
        << "      [--max-bytes <n>] [--chunk-bytes <n>] [--max-file-bytes <n>] [--include-instructions]\n"
        << "  aipa request validate <request.md|request.json> [--root <path>]\n"
        << "  aipa request execute <request.md|request.json> [--root <path>]\n"
        << "      [--max-bytes <n>] [--chunk-bytes <n>] [--rerun]\n"
        << "  aipa request history [--root <path>]\n"
        << "  aipa request show <request-id> [--root <path>]\n"
        << "  aipa exchange init [--root <path>]\n"
        << "  aipa exchange new [--name <name>] [--root <path>]\n"
        << "  aipa exchange list|status|history [--root <path>]\n"
        << "  aipa exchange use <session-id> [--root <path>]\n"
        << "  aipa exchange prepare [--preset overview|source|all-text] [--root <path>]\n"
        << "  aipa exchange send [--stdout] [--root <path>]  # default: copy current bundle to clipboard\n"
        << "  aipa exchange receive [--clipboard] [--validate-only] [--root <path>]\n"
        << "      # default: paste complete AI response into stdin, then press Ctrl+D\n"
        << "  aipa exchange validate [request-file] [--root <path>]  # read/patch/plan auto-routed\n"
        << "  aipa exchange execute [request-file] [--root <path>] [--rerun]\n"
        << "      # read, patch and plan requests are auto-routed from pending\n"
        << "  aipa exchange show [turn-or-request-id] [--root <path>]\n"
        << "  aipa fs ls [<directory>] [--root <path>]\n"
        << "  aipa fs read <file> [--root <path>]\n"
        << "  aipa fs mkdir <directory> [--yes] [--root <path>]\n"
        << "  aipa fs create|write <file> [--yes] [--root <path>]  # read content from stdin\n"
        << "  aipa patch validate|preview|apply <patch.md|patch.json> [--yes] [--root <path>]\n"
        << "  aipa patch history|show <patch-id>|recover [patch-id] [--root <path>]\n"
        << "  aipa exchange patch validate|preview|apply <pending-patch.md> [--yes] [--root <path>]\n"
        << "      # explicit patch routing; validate/preview never modify source files\n"
        << "  aipa executor describe\n"
        << "  aipa executor context [--preset overview|source|all-text] [--root <path>]\n"
        << "  aipa executor search|read|preview [--root <path>]  # JSON on stdin\n"
        << "  aipa --version\n"
        << "  aipa --help\n";
}

int report_error(const aipa::Error& error) {
    std::cerr << "AIPA error [" << error.code_name() << "]: " << error.message << '\n';
    return 1;
}

int print_project_info(const aipa::ProjectRoot& project) {
    auto config = aipa::ProjectConfig::load(project.config_path());
    if (!config) return report_error(config.error());

    std::cout << "AIPA Project Information\n"
              << "------------------------\n"
              << "Name:       " << config.value().name << '\n'
              << "Root:       " << project.path().string() << '\n'
              << "Config:     " << project.config_path().string() << '\n'
              << "Metadata:   " << project.metadata_path().string() << '\n'
              << "Config ver: " << config.value().version << '\n'
              << "\nCapabilities: project scanning, conversational AI exchange, read requests, and confirmed patch writes.\n";
    return 0;
}

bool read_option_value(const int argc, char** argv, int& index, std::string& value) {
    if (index + 1 >= argc) return false;
    value = argv[++index];
    return true;
}

std::string bounded_markdown_tail(const std::string& input, const std::size_t max_bytes,
                                  const std::string_view label) {
    if (input.size() <= max_bytes) return input;
    if (max_bytes == 0U) return {};
    std::size_t start = input.size() - max_bytes;
    const auto newline = input.find('\n', start);
    if (newline == std::string::npos || newline + 1U >= input.size()) {
        return "[" + std::string(label) + " omitted: no complete line fits the continuity budget.]\n";
    }
    start = newline + 1U;
    return "[Earlier " + std::string(label) + " omitted; only the most recent complete lines are included.]\n" +
        input.substr(start);
}

int command_chat(const int argc, char** argv);

int command_init(const int argc, char** argv) {
    std::filesystem::path root = std::filesystem::current_path();
    bool root_supplied = false;
    bool no_exchange = false;
    bool launch_chat = false;
    std::string name;
    std::string session_name{"project-work"};

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--name") {
            if (!read_option_value(argc, argv, i, name)) {
                std::cerr << "Option --name requires a value.\n";
                return 2;
            }
        } else if (arg == "--session") {
            if (!read_option_value(argc, argv, i, session_name)) {
                std::cerr << "Option --session requires a value.\n";
                return 2;
            }
        } else if (arg == "--no-exchange") {
            no_exchange = true;
        } else if (arg == "--chat") {
            launch_chat = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else if (!arg.empty() && !arg.starts_with('-') && !root_supplied) {
            root = std::filesystem::path(argv[i]);
            root_supplied = true;
        } else {
            std::cerr << "Unknown init argument: " << arg << '\n';
            return 2;
        }
    }

    if (no_exchange && launch_chat) {
        std::cerr << "Option --chat cannot be combined with --no-exchange.\n";
        return 2;
    }

    std::error_code ec;
    const auto canonical = std::filesystem::canonical(root, ec);
    if (ec || !std::filesystem::is_directory(canonical, ec) || ec) {
        return report_error(aipa::Error{aipa::ErrorCode::InvalidProjectRoot,
            "Initialization target must be an existing directory: " + root.string()});
    }
    const auto config_status = std::filesystem::symlink_status(canonical / "aipa.toml", ec);
    const bool already_initialized = !ec && std::filesystem::exists(config_status);
    aipa::Result<aipa::ProjectRoot> project = already_initialized
        ? aipa::ProjectRoot::open(canonical)
        : aipa::ProjectRoot::initialize(canonical, name);
    if (!project) return report_error(project.error());
    if (already_initialized && !name.empty()) {
        std::cout << "Existing aipa.toml found; preserving its project name and settings.\n";
    }

    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    std::cout << (already_initialized ? "AIPA project already initialized; refreshing project index.\n"
                                     : "AIPA project configuration created.\n")
              << "Project: " << project.value().path().string() << '\n'
              << "Config:  " << project.value().config_path().string() << '\n';

    auto scan = aipa::ScanService::execute(project.value(), config.value());
    if (!scan) return report_error(scan.error());
    const auto& stats = scan.value().index.statistics;
    std::cout << "\nInitial project scan completed.\n"
              << "Project ID:    " << scan.value().index.project_id << '\n'
              << "Files indexed: " << stats.files_indexed << '\n'
              << "Text files:    " << stats.text_files << '\n'
              << "Binary files:  " << stats.binary_files << '\n'
              << "Excluded:      " << stats.files_excluded << '\n';

    if (no_exchange) {
        std::cout << "\nExchange workspace skipped (--no-exchange).\n"
                  << "Next: aipa context build --preset overview\n";
        return 0;
    }

    auto workspace = aipa::ExchangeWorkspace::initialize(
        project.value(), config.value(), scan.value().index.project_id);
    if (!workspace) return report_error(workspace.error());

    if (workspace.value().active_session_id().empty()) {
        auto created = workspace.value().create_session(session_name);
        if (!created) return report_error(created.error());
        std::cout << "\nCreated default conversation session: " << created.value().session_id
                  << " (" << created.value().name << ")\n";
    }

    auto session = workspace.value().active_session();
    if (!session) return report_error(session.error());
    auto status = workspace.value().status();
    if (!status) return report_error(status.error());
    if (!status.value().has_current_bundle) {
        auto prepared = aipa::ExchangeService::prepare_initial_context(
            project.value(), config.value(), workspace.value(), session.value(), "overview", scan.value().index);
        if (!prepared) return report_error(prepared.error());
        std::cout << "Initial AI context prepared: " << prepared.value().directory.string() << '\n';
    } else {
        std::cout << "Existing conversation and current AI bundle preserved.\n"
                  << "The project index was refreshed; run `aipa chat` then `/prepare` to publish an updated overview.\n";
    }
    auto logged = aipa::ConversationJournal::append_event(
        workspace.value().active_session_path(), "AIPA", "project initialization",
        "Project scan completed. Active session: " + session.value().session_id +
        ". Project ID: " + scan.value().index.project_id + ".");
    if (!logged) std::cerr << "Warning: unable to append conversation journal: " << logged.error().message << '\n';

    std::cout << "\nAIPA project is ready.\n"
              << "Workspace: " << workspace.value().path().string() << '\n'
              << "Session:   " << session.value().session_id << " (" << session.value().name << ")\n"
              << "Next:      aipa chat\n";
    if (launch_chat) {
        std::string root_string = canonical.string();
        char executable[] = "aipa";
        char chat_command[] = "chat";
        char root_option[] = "--root";
        char* chat_argv[] = {executable, chat_command, root_option, root_string.data()};
        std::cout << "\nOpening AIPA conversation...\n";
        return command_chat(4, chat_argv);
    }
    return 0;
}

int command_scan(const int argc, char** argv) {
    std::optional<std::string> root;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--root") {
            std::string value;
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--full") {
            // M1 always performs a full scan; retained as an explicit, future-compatible option.
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown scan option: " << arg << '\n';
            return 2;
        }
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());

    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    auto scan = aipa::ScanService::execute(project.value(), config.value());
    if (!scan) return report_error(scan.error());

    const auto& stats = scan.value().index.statistics;
    std::cout << "AIPA scan completed.\n"
              << "Project:            " << scan.value().index.project_name << '\n'
              << "Project ID:         " << scan.value().index.project_id << '\n'
              << "Files indexed:      " << stats.files_indexed << '\n'
              << "Text files:         " << stats.text_files << '\n'
              << "Binary files:       " << stats.binary_files << '\n'
              << "Too large:          " << stats.too_large_files << '\n'
              << "Unsupported:        " << stats.unsupported_files << '\n'
              << "Unreadable:         " << stats.unreadable_files << '\n'
              << "Excluded:           " << stats.files_excluded << '\n'
              << "Skipped directories:" << ' ' << stats.directories_skipped << '\n'
              << "\nGenerated files:\n"
              << "  " << scan.value().json_index_file.string() << '\n'
              << "  " << scan.value().project_map_file.string() << '\n'
              << "  " << scan.value().file_list_file.string() << '\n';
    return 0;
}

int command_project_action(const int argc, char** argv, const bool validate_only) {
    std::optional<std::string> root;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--root") {
            std::string value;
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            return 2;
        }
    }

    aipa::Result<aipa::ProjectRoot> project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());

    if (!validate_only) return print_project_info(project.value());

    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());
    std::cout << "Configuration is valid: " << project.value().config_path().string() << '\n';
    return 0;
}

bool parse_u64_option(const std::string& text, std::uint64_t& value) {
    if (text.empty()) return false;
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || parsed == 0U) return false;
    value = parsed;
    return true;
}

int command_context_build(const int argc, char** argv) {
    std::optional<std::string> root;
    std::optional<std::string> preset_value;
    aipa::ContextBuildOptions options;
    bool preset_explicit = false;
    bool has_selectors = false;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--preset") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --preset requires a value.\n";
                return 2;
            }
            preset_value = value;
            preset_explicit = true;
        } else if (arg == "--file") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --file requires a value.\n";
                return 2;
            }
            options.files.push_back(std::move(value));
            has_selectors = true;
        } else if (arg == "--directory") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --directory requires a value.\n";
                return 2;
            }
            options.directories.push_back(std::move(value));
            has_selectors = true;
        } else if (arg == "--include-instructions") {
            options.include_instructions = true;
        } else if (arg == "--kind") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --kind requires a value.\n";
                return 2;
            }
            auto kind = aipa::parse_file_kind(value);
            if (!kind) return report_error(kind.error());
            options.kinds.push_back(kind.value());
            has_selectors = true;
        } else if (arg == "--max-bytes" || arg == "--chunk-bytes" || arg == "--max-file-bytes") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option " << arg << " requires a value.\n";
                return 2;
            }
            std::uint64_t parsed = 0;
            if (!parse_u64_option(value, parsed)) {
                std::cerr << "Option " << arg << " requires a positive integer.\n";
                return 2;
            }
            if (arg == "--max-bytes") options.max_total_bytes = parsed;
            else if (arg == "--chunk-bytes") options.chunk_bytes = parsed;
            else options.max_file_bytes = parsed;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown context build option: " << arg << '\n';
            return 2;
        }
    }

    if (preset_explicit && has_selectors) {
        std::cerr << "Use either --preset or explicit --file/--directory/--kind selectors.\n";
        return 2;
    }
    if (has_selectors) {
        options.preset.reset();
    } else if (preset_explicit) {
        auto preset = aipa::parse_context_preset(*preset_value);
        if (!preset) return report_error(preset.error());
        options.preset = preset.value();
    } else {
        options.preset = aipa::ContextPreset::Overview;
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());

    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    auto result = aipa::ContextService::execute(project.value(), config.value(), std::move(options));
    if (!result) return report_error(result.error());

    const auto& report = result.value().context;
    std::cout << "AIPA context bundle created.\n"
              << "Project:          " << result.value().scan.index.project_name << '\n'
              << "Bundle ID:        " << report.bundle_id << '\n'
              << "Selected files:   " << report.selected_files << '\n'
              << "Included files:   " << report.included_files << '\n'
              << "Included segments:" << ' ' << report.included_segments << '\n'
              << "Markdown bytes:   " << report.total_markdown_bytes << '\n'
              << "Skipped files:    " << report.skipped_files.size() << '\n'
              << "Bundle directory: " << report.bundle_directory.string() << '\n'
              << "Manifest:         " << report.manifest_file.string() << '\n';
    if (!report.instructions_filename.empty()) {
        std::cout << "AI instructions:  " << (report.bundle_directory / report.instructions_filename).string() << '\n';
    }
    std::cout << "Context parts:\n";
    for (const auto& part : report.parts) {
        std::cout << "  " << part.filename << " (" << part.size_bytes << " bytes)\n";
    }
    if (!report.skipped_files.empty()) {
        std::cout << "Skipped details:\n";
        for (const auto& skipped : report.skipped_files) {
            std::cout << "  " << skipped.path << ": " << skipped.reason << '\n';
        }
    }
    return 0;
}


std::string read_file_bounded(const std::filesystem::path& path, const std::uint64_t limit,
                              bool& ok, std::string& error_message) {
    ok = false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        error_message = errno == ELOOP
            ? "Request input must not be a symbolic link."
            : "Unable to open request input: " + path.string();
        return {};
    }
    struct FdGuard {
        int value;
        ~FdGuard() { if (value >= 0) (void)::close(value); }
    } guard{fd};

    struct stat before{};
    if (::fstat(fd, &before) != 0 || !S_ISREG(before.st_mode)) {
        error_message = "Request input must be an existing regular file.";
        return {};
    }
    if (before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) > limit) {
        error_message = "Request file exceeds reader.max_request_bytes (" + std::to_string(limit) + " bytes).";
        return {};
    }

    std::string data;
    data.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t count = ::read(fd, buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            error_message = "Error while reading request input: " + path.string();
            return {};
        }
        const auto amount = static_cast<std::size_t>(count);
        if (data.size() > limit || amount > limit - data.size()) {
            error_message = "Request file grew beyond reader.max_request_bytes while reading.";
            return {};
        }
        data.append(buffer.data(), amount);
    }
    struct stat after{};
    if (::fstat(fd, &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || after.st_size < 0 ||
        static_cast<std::uint64_t>(after.st_size) != data.size()) {
        error_message = "Request input changed while being read.";
        return {};
    }
    ok = true;
    return data;
}

int command_request(const int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Expected request subcommand: validate, execute, history, or show.\n";
        return 2;
    }
    const std::string_view action{argv[2]};
    std::optional<std::string> root;
    std::optional<std::string> input_path;
    std::optional<std::string> request_id;
    aipa::ReadExecutionOptions execution_options;
    bool rerun = false;

    int option_start = 3;
    if (action == "validate" || action == "execute") {
        if (argc < 4) {
            std::cerr << "Missing request file.\n";
            return 2;
        }
        input_path = argv[3];
        option_start = 4;
    } else if (action == "show") {
        if (argc < 4) {
            std::cerr << "Missing request ID.\n";
            return 2;
        }
        request_id = argv[3];
        option_start = 4;
    } else if (action != "history") {
        std::cerr << "Unknown request action: " << action << '\n';
        return 2;
    }

    for (int i = option_start; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--rerun") {
            if (action != "execute") {
                std::cerr << "Option --rerun is only valid for request execute.\n";
                return 2;
            }
            rerun = true;
        } else if (arg == "--max-bytes" || arg == "--chunk-bytes") {
            if (action != "execute") {
                std::cerr << "Option " << arg << " is only valid for request execute.\n";
                return 2;
            }
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option " << arg << " requires a value.\n";
                return 2;
            }
            std::uint64_t parsed = 0;
            if (!parse_u64_option(value, parsed)) {
                std::cerr << "Option " << arg << " requires a positive integer.\n";
                return 2;
            }
            if (arg == "--max-bytes") execution_options.max_output_bytes = parsed;
            else execution_options.chunk_bytes = parsed;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown request option: " << arg << '\n';
            return 2;
        }
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());
    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    if (action == "history" || action == "show") {
        const std::filesystem::path metadata = project.value().metadata_path();
        std::error_code ec;
        const auto metadata_status = std::filesystem::symlink_status(metadata, ec);
        if (ec || !std::filesystem::is_directory(metadata_status) || std::filesystem::is_symlink(metadata_status)) {
            std::cerr << "AIPA metadata directory is missing or unsafe.\n";
            return 1;
        }
        const std::filesystem::path responses = metadata / "responses";
        const auto status = std::filesystem::symlink_status(responses, ec);
        if (ec || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status)) {
            std::cerr << "AIPA response directory is missing or unsafe.\n";
            return 1;
        }
        if (action == "show") {
            const std::string id = *request_id;
            if (id.empty() || id.size() > 64U ||
                !((id.front() >= 'A' && id.front() <= 'Z') ||
                  (id.front() >= 'a' && id.front() <= 'z') ||
                  (id.front() >= '0' && id.front() <= '9')) ||
                !std::all_of(id.begin(), id.end(), [](const unsigned char ch) {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                           (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
                })) {
                std::cerr << "Invalid request ID.\n";
                return 2;
            }
            const auto directory = responses / id;
            const auto dir_status = std::filesystem::symlink_status(directory, ec);
            if (ec || !std::filesystem::is_directory(dir_status) || std::filesystem::is_symlink(dir_status)) {
                std::cerr << "Request response not found: " << id << '\n';
                return 1;
            }
            const auto manifest_status = std::filesystem::symlink_status(directory / "manifest.json", ec);
            const auto summary_status = std::filesystem::symlink_status(directory / "summary.md", ec);
            if (ec || !std::filesystem::is_regular_file(manifest_status) ||
                std::filesystem::is_symlink(manifest_status) || !std::filesystem::is_regular_file(summary_status) ||
                std::filesystem::is_symlink(summary_status)) {
                std::cerr << "Request response bundle is incomplete or unsafe: " << id << '\n';
                return 1;
            }
            std::cout << "Request ID: " << id << '\n'
                      << "Response:   " << directory.string() << '\n'
                      << "Summary:    " << (directory / "summary.md").string() << '\n'
                      << "Manifest:   " << (directory / "manifest.json").string() << '\n';
            return 0;
        }
        std::vector<std::string> ids;
        for (std::filesystem::directory_iterator it(responses, ec), end; !ec && it != end; it.increment(ec)) {
            const auto item_status = it->symlink_status(ec);
            if (ec) break;
            const std::string candidate = it->path().filename().string();
            const bool valid_candidate = !candidate.empty() && candidate.size() <= 64U &&
                ((candidate.front() >= 'A' && candidate.front() <= 'Z') ||
                 (candidate.front() >= 'a' && candidate.front() <= 'z') ||
                 (candidate.front() >= '0' && candidate.front() <= '9')) &&
                std::all_of(candidate.begin(), candidate.end(), [](const unsigned char ch) {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                           (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
                });
            if (valid_candidate && std::filesystem::is_directory(item_status) && !std::filesystem::is_symlink(item_status)) {
                const auto manifest_status = std::filesystem::symlink_status(it->path() / "manifest.json", ec);
                if (!ec && std::filesystem::is_regular_file(manifest_status) && !std::filesystem::is_symlink(manifest_status)) {
                    ids.push_back(candidate);
                }
            }
        }
        if (ec) {
            std::cerr << "Unable to list request history: " << ec.message() << '\n';
            return 1;
        }
        std::sort(ids.begin(), ids.end());
        if (ids.empty()) {
            std::cout << "No read requests have been executed.\n";
            return 0;
        }
        std::cout << "AIPA request history\n";
        for (const auto& id : ids) std::cout << "  " << id << '\n';
        return 0;
    }

    bool read_ok = false;
    std::string read_error;
    const std::string raw_request = read_file_bounded(*input_path,
        config.value().reader.max_request_bytes, read_ok, read_error);
    if (!read_ok) {
        std::cerr << "AIPA request input error: " << read_error << '\n';
        return 1;
    }
    auto request = aipa::ReadRequestParser::parse_markdown(raw_request);
    if (!request) return report_error(request.error());

    // Fast idempotency path: identical already-persisted executions reuse their
    // immutable response without rescanning or reopening any source file.
    if (!rerun && action == "execute") {
        const std::string digest = aipa::sha256(raw_request);
        auto existing = aipa::ResponseStore::find_existing(project.value(), request.value().request_id, digest);
        if (!existing) return report_error(existing.error());
        if (existing.value().has_value()) {
            std::cout << "This request was already executed; the existing response will be reused.\n"
                      << "Response: " << existing.value()->string() << '\n';
            return 0;
        }
    }

    // Refresh M1 metadata immediately before validation/execution so this request
    // is checked against the current indexed project state.
    auto scan = aipa::ScanService::execute(project.value(), config.value());
    if (!scan) return report_error(scan.error());

    auto valid = aipa::ReadService::validate(request.value(), config.value(), scan.value().index);
    if (!valid) return report_error(valid.error());

    if (action == "validate") {
        std::uint64_t ranges = 0;
        for (const auto& file : request.value().files) ranges += static_cast<std::uint64_t>(file.ranges.size());
        std::cout << "AIPA read request validation passed.\n"
                  << "Request ID: " << request.value().request_id << '\n'
                  << "Protocol:   " << request.value().protocol << '\n'
                  << "Project ID: " << request.value().project_id << '\n'
                  << "Files:      " << request.value().files.size() << '\n'
                  << "Ranges:     " << ranges << '\n';
        return 0;
    }

    const std::string request_attempt = rerun
        ? "r" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
        : std::string{};
    auto report = aipa::ReadService::execute(project.value(), config.value(), scan.value().index,
        request.value(), raw_request, execution_options, request_attempt);
    if (!report) return report_error(report.error());
    if (report.value().already_executed && !rerun) {
        std::cout << "This request was already executed; the existing response will be reused.\n"
                  << "Response: " << report.value().response_directory.string() << '\n';
        return 0;
    }

    const auto& result = report.value().execution;
    std::cout << "AIPA read request completed.\n"
              << "Request ID:       " << result.request_id << '\n'
              << "Status:           " << result.status << '\n'
              << "Requested files:  " << result.requested_files << '\n'
              << "Successful files: " << result.successful_files << '\n'
              << "Failed files:     " << result.failed_files << '\n'
              << "Returned lines:   " << result.returned_lines << '\n'
              << "Raw bytes read:   " << result.raw_bytes_read << '\n'
              << "Markdown bytes:   " << report.value().markdown_bytes << '\n'
              << "Response:         " << report.value().response_directory.string() << '\n'
              << "Summary:          " << (report.value().response_directory / "summary.md").string() << '\n'
              << "Manifest:         " << (report.value().response_directory / "manifest.json").string() << '\n';
    return 0;
}


bool is_request_extension(const std::filesystem::path& path) {
    return path.extension() == ".md" || path.extension() == ".json";
}

bool is_real_directory(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    return !ec && std::filesystem::is_directory(status) && !std::filesystem::is_symlink(status);
}

bool same_file_snapshot(const struct stat& left, const struct stat& right) {
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino &&
           left.st_size == right.st_size && left.st_mtim.tv_sec == right.st_mtim.tv_sec &&
           left.st_mtim.tv_nsec == right.st_mtim.tv_nsec && left.st_ctim.tv_sec == right.st_ctim.tv_sec &&
           left.st_ctim.tv_nsec == right.st_ctim.tv_nsec;
}

bool read_fd_limited_for_exchange(const int fd, const std::uint64_t limit,
                                  std::string& output, std::string& error,
                                  struct stat* observed_snapshot = nullptr) {
    struct stat before{};
    if (::fstat(fd, &before) != 0 || !S_ISREG(before.st_mode)) {
        error = "Request is not a regular file.";
        return false;
    }
    if (before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) > limit) {
        error = "Request exceeds reader.max_request_bytes.";
        return false;
    }
    output.clear();
    output.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t count = ::read(fd, buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            error = std::strerror(errno);
            return false;
        }
        const auto amount = static_cast<std::size_t>(count);
        if (output.size() > limit || amount > limit - output.size()) {
            error = "Request grew beyond reader.max_request_bytes.";
            return false;
        }
        output.append(buffer.data(), amount);
    }
    struct stat after{};
    if (::fstat(fd, &after) != 0 || !same_file_snapshot(before, after) ||
        after.st_size < 0 || static_cast<std::uint64_t>(after.st_size) != output.size()) {
        error = "Request changed while it was being read.";
        return false;
    }
    if (observed_snapshot != nullptr) *observed_snapshot = after;
    return true;
}

class SessionExecutionLock {
public:
    SessionExecutionLock() = default;
    explicit SessionExecutionLock(const int fd) : fd_(fd) {}
    ~SessionExecutionLock() { if (fd_ >= 0) (void)::close(fd_); }
    SessionExecutionLock(const SessionExecutionLock&) = delete;
    SessionExecutionLock& operator=(const SessionExecutionLock&) = delete;
    SessionExecutionLock(SessionExecutionLock&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    SessionExecutionLock& operator=(SessionExecutionLock&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) (void)::close(fd_);
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    static std::optional<SessionExecutionLock> acquire(const std::filesystem::path& session_dir,
                                                        std::string& error) {
        const auto path = session_dir / ".execute.lock";
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) { error = std::strerror(errno); return std::nullopt; }
        struct stat status{};
        if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
            error = "Session execution lock is not a regular file.";
            (void)::close(fd);
            return std::nullopt;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
                error = std::strerror(errno);
                (void)::close(fd);
                return std::nullopt;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                error = "EXCHANGE_LOCKED: another request is executing in this session.";
                (void)::close(fd);
                return std::nullopt;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return SessionExecutionLock(fd);
    }
private:
    int fd_{-1};
};

bool is_safe_request_filename(const std::string& name);

bool move_request_to_processed(const std::filesystem::path& source,
                               const std::filesystem::path& pending_directory,
                               const std::filesystem::path& processed_directory,
                               const std::string& destination_name,
                               const std::string& expected_sha256,
                               const std::uint64_t max_bytes,
                               std::string& error) {
    if (!is_real_directory(pending_directory) || !is_real_directory(processed_directory)) {
        error = "Pending or processed directory is missing or is a symbolic link.";
        return false;
    }
    const std::string source_name = source.filename().string();
    if (!is_safe_request_filename(source_name) || !is_safe_request_filename(destination_name)) {
        error = "Unsafe request filename.";
        return false;
    }
    const int pending_fd = ::open(pending_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (pending_fd < 0) { error = std::strerror(errno); return false; }
    struct PendingGuard { int fd; ~PendingGuard() { if (fd >= 0) (void)::close(fd); } } pending_guard{pending_fd};
    const int processed_fd = ::open(processed_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (processed_fd < 0) { error = std::strerror(errno); return false; }
    struct ProcessedGuard { int fd; ~ProcessedGuard() { if (fd >= 0) (void)::close(fd); } } processed_guard{processed_fd};

    struct stat source_status{};
    if (::fstatat(pending_fd, source_name.c_str(), &source_status, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(source_status.st_mode)) {
        error = "Pending request was replaced or is not a regular file.";
        return false;
    }
    const int source_fd = ::openat(pending_fd, source_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (source_fd < 0) { error = std::strerror(errno); return false; }
    std::string source_content;
    struct stat opened_snapshot{};
    const bool source_ok = read_fd_limited_for_exchange(source_fd, max_bytes, source_content, error, &opened_snapshot);
    (void)::close(source_fd);
    if (!source_ok) return false;
    if (!same_file_snapshot(source_status, opened_snapshot)) {
        error = "Pending request was replaced before it could be archived.";
        return false;
    }
    if (aipa::sha256(source_content) != expected_sha256) {
        error = "Pending request content changed after it was validated.";
        return false;
    }

    struct stat destination_status{};
    if (::fstatat(processed_fd, destination_name.c_str(), &destination_status, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(destination_status.st_mode)) {
            error = "Processed request destination exists and is not a regular file.";
            return false;
        }
        const int existing_fd = ::openat(processed_fd, destination_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (existing_fd < 0) { error = std::strerror(errno); return false; }
        std::string existing_content;
        const bool existing_ok = read_fd_limited_for_exchange(existing_fd, max_bytes, existing_content, error);
        (void)::close(existing_fd);
        if (!existing_ok || aipa::sha256(existing_content) != expected_sha256) {
            error = "Processed request destination already exists with different content.";
            return false;
        }
        struct stat current_source_status{};
        if (::fstatat(pending_fd, source_name.c_str(), &current_source_status, AT_SYMLINK_NOFOLLOW) != 0 ||
            !same_file_snapshot(opened_snapshot, current_source_status)) {
            error = "Pending request changed before it could be removed from the inbox.";
            return false;
        }
        if (::unlinkat(pending_fd, source_name.c_str(), 0) != 0) { error = std::strerror(errno); return false; }
        return true;
    }
    if (errno != ENOENT) { error = std::strerror(errno); return false; }
    struct stat current_source_status{};
    if (::fstatat(pending_fd, source_name.c_str(), &current_source_status, AT_SYMLINK_NOFOLLOW) != 0 ||
        !same_file_snapshot(opened_snapshot, current_source_status)) {
        error = "Pending request changed before it could be archived.";
        return false;
    }
    const long renamed = ::syscall(SYS_renameat2, pending_fd, source_name.c_str(),
        processed_fd, destination_name.c_str(), RENAME_NOREPLACE);
    if (renamed != 0) { error = std::strerror(errno); return false; }
    (void)::fsync(processed_fd);
    (void)::fsync(pending_fd);
    return true;
}

bool is_safe_request_filename(const std::string& name) {
    if (name.empty() || name.size() > 160U || name == "." || name == "..") return false;
    return std::all_of(name.begin(), name.end(), [](const unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
}

struct PendingRequestClassification {
    enum class Type { Read, Patch, Plan, Unknown, Mixed };

    Type type{Type::Unknown};
    std::string error;
    std::optional<aipa::ReadRequest> read_request;
    std::optional<aipa::PatchRequest> patch_request;
    std::optional<aipa::TaskPlanProposal> plan_request;
};

PendingRequestClassification classify_pending_request(const std::string_view raw,
                                                     const std::string_view expected_project_id) {
    PendingRequestClassification result;
    auto read = aipa::ReadRequestParser::parse_markdown(raw);
    auto patch = aipa::PatchRequestParser::parse_markdown(raw);
    auto plan = aipa::TaskPlanRequestParser::parse_markdown(raw);
    const bool read_ok = read.has_value();
    const bool patch_ok = patch.has_value();
    const bool plan_ok = plan.has_value();
    const unsigned valid_count = static_cast<unsigned>(read_ok) + static_cast<unsigned>(patch_ok) + static_cast<unsigned>(plan_ok);
    if (valid_count > 1U) {
        result.type = PendingRequestClassification::Type::Mixed;
        if (read_ok && patch_ok && !plan_ok) {
            result.error = "AI response contains both aipa-request and aipa-patch blocks; submit exactly one protocol request at a time";
        } else {
            result.error = "MULTIPLE_AIPA_BLOCKS: one response must contain exactly one AIPA protocol block";
        }
        return result;
    }
    if (read_ok) {
        if (read.value().kind != "read" || read.value().project_id != expected_project_id) {
            result.error = "Invalid read request routing: expected kind=read and matching project_id";
            return result;
        }
        result.type = PendingRequestClassification::Type::Read;
        result.read_request = std::move(read).value();
        return result;
    }
    if (patch_ok) {
        if (patch.value().kind != "patch" || patch.value().project_id != expected_project_id) {
            result.error = "Invalid patch request routing: expected kind=patch and matching project_id";
            return result;
        }
        result.type = PendingRequestClassification::Type::Patch;
        result.patch_request = std::move(patch).value();
        return result;
    }
    if (plan_ok) {
        if (plan.value().kind != "plan" || plan.value().protocol != "AIPA/1" ||
            plan.value().project_id != expected_project_id) {
            result.error = "Invalid task-plan routing: expected kind=plan and matching project_id";
            return result;
        }
        result.type = PendingRequestClassification::Type::Plan;
        result.plan_request = std::move(plan).value();
        return result;
    }
    const bool read_signal = !read_ok && read.error().message.starts_with("READ_REQUEST:");
    const bool patch_signal = !patch_ok && patch.error().message.starts_with("PATCH_REQUEST:");
    const bool plan_signal = !plan_ok && plan.error().message.starts_with("PLAN_REQUEST:");
    const unsigned signal_count = static_cast<unsigned>(read_signal) + static_cast<unsigned>(patch_signal) + static_cast<unsigned>(plan_signal);
    if (signal_count > 1U) {
        result.type = PendingRequestClassification::Type::Mixed;
        result.error = "MULTIPLE_AIPA_BLOCKS: response contains more than one AIPA protocol type";
        return result;
    }
    if (read_signal) {
        result.type = PendingRequestClassification::Type::Read;
        result.error = read.error().message;
        return result;
    }
    if (patch_signal) {
        result.type = PendingRequestClassification::Type::Patch;
        result.error = patch.error().message;
        return result;
    }
    if (plan_signal) {
        result.type = PendingRequestClassification::Type::Plan;
        result.error = plan.error().message;
        return result;
    }
    result.type = PendingRequestClassification::Type::Unknown;
    result.error = "UNRECOGNIZED_RESPONSE: no valid AIPA/1 read, patch, or task-plan block was found; " +
        read.error().message + "; " + patch.error().message + "; " + plan.error().message;
    return result;
}

std::vector<std::filesystem::path> pending_request_files(const std::filesystem::path& directory,
                                                          std::string& error) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (std::filesystem::is_regular_file(status) && !std::filesystem::is_symlink(status) &&
            is_request_extension(it->path())) {
            files.push_back(it->path());
        }
    }
    if (ec) error = ec.message();
    std::sort(files.begin(), files.end());
    return files;
}

bool write_exclusive_text(const std::filesystem::path& path, const std::string_view content,
                          std::string& error) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        error = std::strerror(errno);
        return false;
    }
    struct Guard { int fd; ~Guard() { if (fd >= 0) (void)::close(fd); } } guard{fd};
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t count = ::write(fd, content.data() + offset, content.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            error = std::strerror(errno);
            return false;
        }
        if (count == 0) { error = "short write"; return false; }
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(fd) != 0) { error = std::strerror(errno); return false; }
    return true;
}

std::optional<std::filesystem::path> resolve_exchange_request(
    const std::filesystem::path& pending_directory,
    const std::optional<std::string>& supplied,
    const std::uint64_t max_bytes,
    std::string& error) {
    if (!is_real_directory(pending_directory)) {
        error = "Pending request directory is missing or unsafe.";
        return std::nullopt;
    }
    if (!supplied.has_value()) {
        const auto files = pending_request_files(pending_directory, error);
        if (!error.empty()) return std::nullopt;
        if (files.empty()) {
            error = "No pending request found in from-ai/pending.";
            return std::nullopt;
        }
        if (files.size() > 1U) {
            error = "PENDING_REQUEST_AMBIGUOUS: multiple pending requests; specify one filename:\n";
            for (const auto& file : files) error += "  " + file.filename().string() + "\n";
            return std::nullopt;
        }
        return files.front();
    }

    const std::filesystem::path input(*supplied);
    if (!input.has_parent_path() && !input.is_absolute()) {
        const std::string filename = input.filename().string();
        if (!is_safe_request_filename(filename) || !is_request_extension(input)) {
            error = "Request filename must be a simple .md or .json filename.";
            return std::nullopt;
        }
        const std::filesystem::path target = pending_directory / filename;
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(target, ec);
        if (ec || !std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status)) {
            error = "Pending request not found: " + target.string();
            return std::nullopt;
        }
        return target;
    }

    // Explicit paths are imported into the workspace first. The input is
    // bounded, must be a regular non-symlink file, and is copied with O_EXCL.
    bool ok = false;
    std::string read_error;
    const std::string content = read_file_bounded(input, max_bytes, ok, read_error);
    if (!ok) { error = read_error; return std::nullopt; }
    const std::string filename = input.filename().string();
    if (!is_safe_request_filename(filename) || !is_request_extension(input)) {
        error = "Imported request must have a safe .md or .json filename.";
        return std::nullopt;
    }
    const std::filesystem::path target = pending_directory / filename;
    std::string write_error;
    if (!write_exclusive_text(target, content, write_error)) {
        error = "Unable to import request into pending directory: " + write_error;
        return std::nullopt;
    }
    return target;
}


int command_fs(const int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: aipa fs ls|read|mkdir|create|write <path> [--yes] [--root <project>]\n";
        return 2;
    }
    const std::string_view action{argv[2]};
    std::optional<std::string> target_path;
    std::optional<std::string> root;
    bool assume_yes = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--yes") {
            assume_yes = true;
        } else if (!arg.starts_with('-') && !target_path.has_value()) {
            target_path = std::string(arg);
        } else {
            std::cerr << "Unknown fs argument: " << arg << '\n';
            return 2;
        }
    }

    const bool needs_path = action != "ls";
    const bool is_mutation = action == "mkdir" || action == "create" || action == "write";
    if (action != "ls" && action != "read" && action != "mkdir" && action != "create" && action != "write") {
        std::cerr << "Unknown fs action: " << action << '\n';
        return 2;
    }
    if (needs_path && !target_path.has_value()) {
        std::cerr << "Missing project-relative path.\n";
        return 2;
    }
    if (!is_mutation && assume_yes) {
        std::cerr << "--yes is valid only for mkdir/create/write.\n";
        return 2;
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());
    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());
    auto scan = aipa::ScanService::execute(project.value(), config.value());
    if (!scan) return report_error(scan.error());

    if (action == "ls") {
        std::string relative = target_path.value_or("");
        if (relative == ".") relative.clear();
        if (relative.starts_with('/') || relative.find("..") != std::string::npos ||
            relative.find('\\') != std::string::npos || relative == ".aipa" ||
            relative.starts_with(".aipa/") || relative == ".git" || relative.starts_with(".git/")) {
            return report_error(aipa::Error{aipa::ErrorCode::PathOutsideProject,
                "Directory listing requires a safe project-relative path"});
        }
        std::filesystem::path directory = project.value().path();
        if (!relative.empty()) directory /= relative;
        std::filesystem::path cursor = project.value().path();
        for (const auto& component : std::filesystem::path(relative)) {
            cursor /= component;
            std::error_code status_error;
            const auto status = std::filesystem::symlink_status(cursor, status_error);
            if (status_error || std::filesystem::is_symlink(status) || !std::filesystem::is_directory(status)) {
                return report_error(aipa::Error{aipa::ErrorCode::PathOutsideProject,
                    "Directory is missing, not a directory, or traverses a symbolic link: " + relative});
            }
        }
        std::error_code ec;
        std::vector<std::pair<std::string, char>> entries;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name == ".aipa" || name == ".git" || (!name.empty() && name.front() == '.')) continue;
            const auto status = it->symlink_status(ec);
            if (ec) break;
            const char kind = std::filesystem::is_symlink(status) ? 'L' :
                (std::filesystem::is_directory(status) ? 'D' :
                 (std::filesystem::is_regular_file(status) ? 'F' : '?'));
            entries.emplace_back(name, kind);
        }
        if (ec) return report_error(aipa::Error{aipa::ErrorCode::IoError, "Unable to list directory: " + ec.message()});
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) return a.second == 'D' || (a.second == 'F' && b.second == 'L');
            return a.first < b.first;
        });
        std::cout << (relative.empty() ? "." : relative) << "/\n";
        for (const auto& [name, kind] : entries) {
            std::cout << (kind == 'D' ? "[DIR]  " : kind == 'F' ? "[FILE] " : kind == 'L' ? "[LINK] " : "[OTHER]")
                      << name << (kind == 'D' ? "/" : "") << '\n';
        }
        return 0;
    }

    const std::string path = *target_path;
    if (path.empty() || path.size() > 1024U || path.front() == '/' ||
        path.find('\\') != std::string::npos || path.find(':') != std::string::npos ||
        path.find("..") != std::string::npos || path == "." || path.starts_with(".aipa/") ||
        path == ".aipa" || path == ".git" || path.starts_with(".git/") ||
        path == "aipa.toml" || path.starts_with("./") || path.find("//") != std::string::npos) {
        return report_error(aipa::Error{aipa::ErrorCode::PathOutsideProject,
            "Filesystem path must be a safe project-relative path"});
    }

    if (action == "read") {
        const auto found = std::find_if(scan.value().index.files.begin(), scan.value().index.files.end(),
            [&](const aipa::FileEntry& entry) { return entry.relative_path == path; });
        if (found == scan.value().index.files.end()) {
            return report_error(aipa::Error{aipa::ErrorCode::FileNotFound,
                "File is not present in the current project index: " + path + ". Run `aipa scan --full` if needed."});
        }
        auto snapshot = aipa::SafeFileReader::read(project.value(), *found, config.value().reader.max_file_bytes);
        if (!snapshot) return report_error(snapshot.error());
        std::cout << "# " << snapshot.value().relative_path << "\n"
                  << "# SHA-256: " << snapshot.value().sha256 << "\n"
                  << "# Bytes: " << snapshot.value().raw_size_bytes << "\n\n";
        for (std::size_t i = 0; i < snapshot.value().lines.size(); ++i) {
            std::cout << std::setw(6) << (i + 1U) << "  " << snapshot.value().lines[i] << '\n';
        }
        return 0;
    }

    std::string content;
    const bool content_from_terminal = (action == "create" || action == "write") && ::isatty(STDIN_FILENO) != 0;
    if (action == "create" || action == "write") {
        if (content_from_terminal) {
            std::cout << "Enter file content; finish with Ctrl+D (EOF):\n" << std::flush;
        }
        std::array<char, 16384> buffer{};
        while (std::cin) {
            std::cin.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = static_cast<std::size_t>(std::cin.gcount());
            if (count > config.value().writer.limits.max_single_file_bytes -
                            std::min<std::uint64_t>(content.size(), config.value().writer.limits.max_single_file_bytes)) {
                return report_error(aipa::Error{aipa::ErrorCode::FileTooLarge,
                    "Input exceeds writer.limits.max_single_file_bytes"});
            }
            content.append(buffer.data(), count);
        }
        if (!std::cin.eof()) return report_error(aipa::Error{aipa::ErrorCode::IoError, "Unable to read file content from stdin"});
    }

    aipa::PatchRequest request;
    request.protocol = "AIPA/1";
    request.kind = "patch";
    request.project_id = scan.value().index.project_id;
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    request.patch_id = "local-fs-" + std::to_string(timestamp);
    request.summary = "Local filesystem operation: " + std::string(action) + " " + path;
    aipa::PatchOperation operation;
    operation.path = path;
    if (action == "mkdir") {
        operation.kind = aipa::PatchOperationKind::CreateDirectory;
    } else if (action == "create") {
        operation.kind = aipa::PatchOperationKind::CreateFile;
        operation.content = content;
    } else {
        const auto found = std::find_if(scan.value().index.files.begin(), scan.value().index.files.end(),
            [&](const aipa::FileEntry& entry) { return entry.relative_path == path; });
        if (found == scan.value().index.files.end()) {
            return report_error(aipa::Error{aipa::ErrorCode::FileNotFound,
                "Cannot write an existing file unless it is indexed: " + path});
        }
        if (found->status != aipa::ScanStatus::Scanned || !found->is_text) {
            return report_error(aipa::Error{aipa::ErrorCode::FileExcluded,
                "Only indexed UTF-8 text files can be modified by `aipa fs write`: " + path});
        }
        operation.kind = aipa::PatchOperationKind::WriteFile;
        operation.expected_sha256 = found->sha256;
        operation.content = content;
    }
    request.operations.push_back(std::move(operation));
    const std::string original_request = "AIPA-LOCAL-FS/1\n" + request.patch_id + "\n" +
        request.summary + "\n" + path + "\n" + content;

    auto plan = aipa::PatchService::prepare(project.value(), config.value(), scan.value().index,
        request, original_request);
    if (!plan) return report_error(plan.error());
    std::cout << plan.value().diff;

    bool confirmed = !config.value().writer.require_confirmation;
    if (config.value().writer.require_confirmation) {
        if (assume_yes) {
            confirmed = true;
        } else {
            if (::isatty(STDIN_FILENO) == 0) {
                return report_error(aipa::Error{aipa::ErrorCode::ConfirmationRequired,
                    "Non-interactive filesystem writes require explicit --yes"});
            }
            std::cout << "\nThis operation will modify the local project. Type APPLY " << request.patch_id
                      << " to confirm: " << std::flush;
            std::string confirmation;
            if (content_from_terminal) {
                // File content has already been read through stdin up to Ctrl+D.
                // Re-open the controlling terminal for the separate approval step.
                std::ifstream tty("/dev/tty");
                if (tty) std::getline(tty, confirmation);
            } else {
                std::getline(std::cin, confirmation);
            }
            confirmed = confirmation == "APPLY " + request.patch_id;
            if (!confirmed) return report_error(aipa::Error{aipa::ErrorCode::ConfirmationRequired,
                "Filesystem operation was not applied because confirmation did not match"});
        }
    }

    auto fresh_scan = aipa::ScanService::execute(project.value(), config.value());
    if (!fresh_scan) return report_error(fresh_scan.error());
    auto applied = aipa::PatchService::apply(project.value(), config.value(), fresh_scan.value().index,
        request, original_request, confirmed);
    if (!applied) return report_error(applied.error());
    std::cout << "AIPA local filesystem operation completed.\n"
              << "Operation ID: " << applied.value().patch_id << '\n'
              << "Entries changed: " << applied.value().files_changed << '\n'
              << "Backup: " << (applied.value().backups_created ? applied.value().backup_directory.string() : "not required") << '\n';
    return 0;
}

int command_patch(const int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Expected patch action: validate, preview, apply, history, show, or recover.\n";
        return 2;
    }
    const std::string_view action{argv[2]};
    std::optional<std::string> input;
    std::optional<std::string> patch_id;
    std::optional<std::string> root;
    bool assume_yes = false;
    bool allow_piped_confirmation = false;
    bool exchange_mode = false;

    int option_start = 3;
    if (action == "validate" || action == "preview" || action == "apply") {
        if (argc < 4) { std::cerr << "Missing patch request file.\n"; return 2; }
        input = argv[3];
        option_start = 4;
    } else if (action == "show") {
        if (argc < 4) { std::cerr << "Missing patch ID.\n"; return 2; }
        patch_id = argv[3];
        option_start = 4;
    } else if (action == "recover") {
        if (argc >= 4 && !std::string_view{argv[3]}.starts_with("--")) {
            patch_id = argv[3];
            option_start = 4;
        }
    } else if (action != "history") {
        std::cerr << "Unknown patch action: " << action << '\n';
        return 2;
    }

    for (int i = option_start; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) { std::cerr << "Option --root requires a value.\n"; return 2; }
            root = std::move(value);
        } else if (arg == "--yes") {
            if (action != "apply") { std::cerr << "Option --yes is only valid for patch apply.\n"; return 2; }
            assume_yes = true;
        } else if (arg == "--allow-piped-confirmation") {
            if (action != "apply") { std::cerr << "Option --allow-piped-confirmation is only valid for patch apply.\n"; return 2; }
            allow_piped_confirmation = true;
        } else if (arg == "--exchange") {
            if (action != "validate" && action != "preview" && action != "apply") {
                std::cerr << "Option --exchange is only valid for patch request actions.\n"; return 2;
            }
            exchange_mode = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown patch option: " << arg << '\n';
            return 2;
        }
    }

    if (allow_piped_confirmation && !exchange_mode) {
        std::cerr << "Option --allow-piped-confirmation is reserved for the interactive Exchange approval flow.\n";
        return 2;
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());
    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    std::optional<aipa::ExchangeWorkspace> workspace;
    aipa::ExchangeSessionInfo session;
    std::filesystem::path pending_directory;
    std::filesystem::path processed_directory;
    if (exchange_mode) {
        auto opened = aipa::ExchangeWorkspace::open(project.value(), config.value());
        if (!opened) return report_error(opened.error());
        workspace = std::move(opened).value();
        auto active = workspace->active_session();
        if (!active) return report_error(active.error());
        session = std::move(active).value();
        pending_directory = workspace->active_session_path() / "from-ai" / "pending";
        processed_directory = workspace->active_session_path() / "from-ai" / "processed";
        if (!is_real_directory(pending_directory) || !is_real_directory(processed_directory)) {
            return report_error(aipa::Error{aipa::ErrorCode::SymlinkNotAllowed,
                "Exchange pending/processed directories are missing or unsafe"});
        }
    }

    if (action == "recover") {
        auto recovered = aipa::PatchService::recover(project.value(), config.value(), patch_id.value_or(""));
        if (!recovered) return report_error(recovered.error());
        std::cout << "AIPA patch recovery completed. Transactions rolled back: " << recovered.value() << '\n';
        return 0;
    }

    const std::filesystem::path patches_directory = project.value().metadata_path() / "patches";
    if (action == "history") {
        if (!is_real_directory(patches_directory)) {
            std::cout << "No patches have been recorded.\n";
            return 0;
        }
        std::error_code ec;
        std::vector<std::string> ids;
        for (std::filesystem::directory_iterator it(patches_directory, ec), end; !ec && it != end; it.increment(ec)) {
            const auto status = it->symlink_status(ec);
            if (ec) break;
            const std::string id = it->path().filename().string();
            if (std::filesystem::is_directory(status) && !std::filesystem::is_symlink(status) &&
                !id.empty() && id.size() <= 64U &&
                std::all_of(id.begin(), id.end(), [](const unsigned char ch) {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                           (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
                })) ids.push_back(id);
        }
        if (ec) return report_error(aipa::Error{aipa::ErrorCode::IoError, "Unable to list patches: " + ec.message()});
        std::sort(ids.begin(), ids.end());
        if (ids.empty()) { std::cout << "No patches have been recorded.\n"; return 0; }
        std::cout << "AIPA patch history\n";
        for (const auto& id : ids) {
            const auto result = patches_directory / id / "apply-result.txt";
            std::cout << "  " << id << (std::filesystem::is_regular_file(result) ? "  committed" : "  previewed") << '\n';
        }
        return 0;
    }
    if (action == "show") {
        const std::string id = patch_id.value_or("");
        if (id.empty() || id.size() > 64U || !std::all_of(id.begin(), id.end(), [](const unsigned char ch) {
                return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                       (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
            })) {
            return report_error(aipa::Error{aipa::ErrorCode::InvalidRequestId, "Invalid patch ID"});
        }
        const auto archive = patches_directory / id;
        if (!is_real_directory(archive)) return report_error(aipa::Error{aipa::ErrorCode::FileNotFound, "Patch not found: " + id});
        std::cout << "Patch ID:    " << id << '\n'
                  << "Archive:     " << archive.string() << '\n'
                  << "Request:     " << (archive / "request.md").string() << '\n'
                  << "Diff:        " << (archive / "preview.diff").string() << '\n'
                  << "Manifest:    " << (archive / "manifest.json").string() << '\n';
        const auto result_file = archive / "apply-result.txt";
        if (std::filesystem::is_regular_file(result_file)) std::cout << "Apply result: " << result_file.string() << '\n';
        return 0;
    }

    std::optional<std::filesystem::path> request_path;
    if (exchange_mode) {
        std::string resolution_error;
        request_path = resolve_exchange_request(pending_directory, input,
            config.value().reader.max_request_bytes, resolution_error);
        if (!request_path) {
            std::cerr << resolution_error << '\n';
            return resolution_error.find("PENDING_REQUEST_AMBIGUOUS") != std::string::npos ? 2 : 1;
        }
    } else {
        request_path = std::filesystem::path(*input);
    }

    bool read_ok = false;
    std::string read_error;
    const std::string raw_request = read_file_bounded(*request_path,
        config.value().reader.max_request_bytes, read_ok, read_error);
    if (!read_ok) {
        return report_error(aipa::Error{aipa::ErrorCode::IoError, read_error});
    }
    auto request = aipa::PatchRequestParser::parse_markdown(raw_request);
    if (!request) return report_error(request.error());

    auto scan = aipa::ScanService::execute(project.value(), config.value());
    if (!scan) return report_error(scan.error());
    auto plan = aipa::PatchService::prepare(project.value(), config.value(), scan.value().index,
        request.value(), raw_request);
    if (!plan) return report_error(plan.error());

    if (action == "validate") {
        std::cout << "AIPA patch validation passed.\n"
                  << "Patch ID:  " << plan.value().patch_id << '\n'
                  << "Project:   " << plan.value().project_id << '\n'
                  << "Files:     " << plan.value().files.size() << '\n'
                  << "Request SHA256: " << plan.value().request_sha256 << '\n';
        return 0;
    }

    if (action == "preview") {
        auto saved = aipa::PatchService::save_preview(project.value(), config.value(), plan.value(), raw_request);
        if (!saved) return report_error(saved.error());
        std::cout << plan.value().diff
                  << "Preview archive: " << saved.value().string() << '\n';
        return 0;
    }

    if (action == "apply") {
        if (exchange_mode) {
            constexpr std::uint64_t result_bundle_overhead = 16U * 1024U;
            const std::uint64_t max_bundle = config.value().exchange.max_bundle_bytes;
            if (max_bundle <= result_bundle_overhead ||
                plan.value().diff.size() > max_bundle - result_bundle_overhead) {
                return report_error(aipa::Error{aipa::ErrorCode::ExchangePackageTooLarge,
                    "Patch diff is too large to publish safely as an exchange result bundle; split the patch into smaller requests"});
            }
        }
        auto saved = aipa::PatchService::save_preview(project.value(), config.value(), plan.value(), raw_request);
        if (!saved) return report_error(saved.error());
        std::cout << plan.value().diff;
        bool confirmed = !config.value().writer.require_confirmation;
        if (config.value().writer.require_confirmation) {
            if (assume_yes) {
                confirmed = true;
            } else {
                if (::isatty(STDIN_FILENO) == 0 && !allow_piped_confirmation) {
                    return report_error(aipa::Error{aipa::ErrorCode::ConfirmationRequired,
                        "Non-interactive patch apply requires the explicit --yes option"});
                }
                std::cout << "\nThis operation will modify project files. Type APPLY " << plan.value().patch_id
                          << " to confirm: " << std::flush;
                std::string confirmation;
                std::getline(std::cin, confirmation);
                confirmed = confirmation == "APPLY " + plan.value().patch_id;
                if (!confirmed) return report_error(aipa::Error{aipa::ErrorCode::ConfirmationRequired,
                    "Patch was not applied because the confirmation text did not match"});
            }
        }
        auto fresh_scan = aipa::ScanService::execute(project.value(), config.value());
        if (!fresh_scan) return report_error(fresh_scan.error());
        auto applied = aipa::PatchService::apply(project.value(), config.value(), fresh_scan.value().index,
            request.value(), raw_request, confirmed);
        if (!applied) return report_error(applied.error());
        std::cout << "AIPA patch applied successfully.\n"
                  << "Patch ID: " << applied.value().patch_id << '\n'
                  << "Files changed: " << applied.value().files_changed << '\n'
                  << "Archive: " << applied.value().archive_directory.string() << '\n'
                  << "Backups: " << (applied.value().backups_created ? applied.value().backup_directory.string() : "disabled") << '\n';
        if (exchange_mode) {
            const auto archive = applied.value().archive_directory;
            auto published = aipa::ExchangePackageBuilder::publish(*workspace, session,
                {{archive / "apply-result.md", "apply-result.md"},
                 {archive / "preview.diff", "preview.diff"},
                 {archive / "manifest.json", "patch-manifest.json"}},
                "patch_result", workspace->project_id(), applied.value().patch_id);
            if (!published) return report_error(published.error());
            const std::string processed_name = applied.value().patch_id + request_path->extension().string();
            std::string move_error;
            if (!move_request_to_processed(*request_path, pending_directory, processed_directory,
                    processed_name, aipa::sha256(raw_request), config.value().reader.max_request_bytes, move_error)) {
                return report_error(aipa::Error{aipa::ErrorCode::IoError,
                    "Patch was applied and result published, but pending request could not be archived: " + move_error});
            }
            std::cout << "Exchange upload: " << published.value().string() << '\n'
                      << "Processed request: " << (processed_directory / processed_name).string() << '\n';
        }
        return 0;
    }

    std::cerr << "Unknown patch action: " << action << '\n';
    return 2;
}

int command_exchange(const int argc, char** argv);

int process_exchange_response_text(const aipa::ProjectRoot& project,
                                   const aipa::ProjectConfig& config,
                                   const aipa::ExchangeWorkspace& workspace,
                                   const std::string& incoming,
                                   const bool validate_only) {
    auto classification = classify_pending_request(incoming, workspace.project_id());
    if (classification.type == PendingRequestClassification::Type::Mixed) {
        return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol,
            classification.error.empty() ? "AI response must contain exactly one AIPA protocol block" : classification.error});
    }
    if (classification.type == PendingRequestClassification::Type::Unknown) {
        return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol,
            "No valid AIPA/1 block was found: " + classification.error});
    }
    if (!classification.error.empty()) {
        return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol, classification.error});
    }

    const bool is_patch = classification.type == PendingRequestClassification::Type::Patch;
    const bool is_plan = classification.type == PendingRequestClassification::Type::Plan;
    std::string request_id;
    std::string json_body;
    const std::string fence_language = is_patch ? "aipa-patch" : (is_plan ? "aipa-plan" : "aipa-request");
    if (is_patch) {
        if (!classification.patch_request.has_value()) return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol, "Patch request could not be parsed"});
        request_id = classification.patch_request->patch_id;
        auto extracted = aipa::MarkdownExtractor::extract_aipa_patch(incoming);
        if (!extracted) return report_error(extracted.error());
        json_body = std::move(extracted).value();
    } else if (is_plan) {
        if (!classification.plan_request.has_value()) return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol, "Task plan could not be parsed"});
        request_id = classification.plan_request->plan_id;
        auto extracted = aipa::MarkdownExtractor::extract_aipa_plan(incoming);
        if (!extracted) return report_error(extracted.error());
        json_body = std::move(extracted).value();
    } else {
        if (!classification.read_request.has_value()) return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol, "Read request could not be parsed"});
        request_id = classification.read_request->request_id;
        auto extracted = aipa::MarkdownExtractor::extract_aipa_request(incoming);
        if (!extracted) return report_error(extracted.error());
        json_body = std::move(extracted).value();
    }
    if (!is_safe_request_filename(request_id) || request_id.size() > 64U) {
        return report_error(aipa::Error{aipa::ErrorCode::InvalidRequestId,
            "Request/plan ID contains characters that cannot be used for a safe inbox filename"});
    }
    std::string normalized = "```" + fence_language + "\n" + json_body;
    if (normalized.empty() || normalized.back() != '\n') normalized.push_back('\n');
    normalized += "```\n";
    if (normalized.size() > config.reader.max_request_bytes) {
        return report_error(aipa::Error{aipa::ErrorCode::RequestTooLarge,
            "Extracted AIPA protocol block exceeds reader.max_request_bytes"});
    }
    const auto session_directory = workspace.active_session_path();
    const auto pending_directory = session_directory / "from-ai" / "pending";
    const auto processed_directory = session_directory / "from-ai" / "processed";
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string type_label = is_patch ? "patch" : (is_plan ? "plan" : "read");
    const std::string filename = "received-" + std::to_string(timestamp) + "-" + type_label + "-" + request_id + ".md";
    const auto pending_path = pending_directory / filename;
    std::string write_error;
    if (!write_exclusive_text(pending_path, normalized, write_error)) {
        return report_error(aipa::Error{aipa::ErrorCode::IoError,
            "Unable to save received AI request into pending: " + write_error});
    }
    std::cout << (is_plan ? "Received AIPA PLAN proposal.\n" :
                  (is_patch ? "Received AIPA PATCH request.\n" : "Received AIPA READ request.\n"))
              << "ID:        " << request_id << '\n'
              << "Saved as:  " << pending_path.string() << '\n';

    if (is_plan) {
        if (validate_only) {
            std::cout << "Task plan validated and left in pending (no tasks imported).\n";
            return 0;
        }
        auto imported = aipa::TaskPlanStore::import_proposal(session_directory,
            workspace.active_session_id(), *classification.plan_request);
        if (!imported) {
            std::cerr << "Task plan import failed; original AI response remains in from-ai/pending.\n";
            return report_error(imported.error());
        }
        const std::string processed_name = "plan-" + request_id + ".md";
        std::string move_error;
        if (!move_request_to_processed(pending_path, pending_directory, processed_directory,
                processed_name, aipa::sha256(normalized), config.reader.max_request_bytes, move_error)) {
            return report_error(aipa::Error{aipa::ErrorCode::IoError,
                "Task plan was imported, but its original request could not be archived: " + move_error});
        }
        (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "task plan imported",
            "Imported AI plan " + request_id + " with " + std::to_string(classification.plan_request->tasks.size()) + " tasks.");
        std::cout << "Task plan imported into the active session.\n"
                  << "Tasks: " << classification.plan_request->tasks.size() << '\n'
                  << "Revision: " << imported.value().revision << '\n'
                  << "Processed: " << (processed_directory / processed_name).string() << '\n'
                  << "Next: run /plan to inspect the dependency graph and /next to see ready work.\n";
        return 0;
    }

    if (validate_only) {
        std::cout << "Request imported and validated without execution.\n";
        return 0;
    }
    std::vector<std::string> nested;
    if (is_patch) {
        nested = {"aipa", "exchange", "patch", "preview", filename, "--root", project.path().string()};
    } else {
        nested = {"aipa", "exchange", "execute", filename, "--root", project.path().string()};
    }
    std::vector<char*> nested_argv;
    nested_argv.reserve(nested.size());
    for (auto& item : nested) nested_argv.push_back(item.data());
    const int nested_result = command_exchange(static_cast<int>(nested_argv.size()), nested_argv.data());
    if (nested_result != 0) {
        std::cerr << "The received request remains in from-ai/pending for inspection.\n";
        return nested_result;
    }
    if (is_patch) {
        std::cout << "\nPatch was previewed only; project files were not modified.\n"
                  << "Review the diff, then use /approve to apply explicitly.\n";
    } else {
        std::cout << "\nRead request completed. Next: /go to send the updated context to your web AI.\n";
    }
    return 0;
}

int command_exchange(const int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Expected exchange action: init, new, list, use, status, prepare, send, receive, validate, execute, history, or show.\n";
        return 2;
    }
    const std::string_view action{argv[2]};
    if (action == "patch") {
        if (argc < 5) {
            std::cerr << "Usage: aipa exchange patch validate|preview|apply <patch-file> [--yes] [--root <path>]\n";
            return 2;
        }
        std::vector<std::string> arguments{"aipa", "patch", argv[3], argv[4], "--exchange"};
        for (int argument_index = 5; argument_index < argc; ++argument_index) arguments.emplace_back(argv[argument_index]);
        std::vector<char*> pointers;
        pointers.reserve(arguments.size());
        for (auto& argument : arguments) pointers.push_back(argument.data());
        return command_patch(static_cast<int>(pointers.size()), pointers.data());
    }
    std::optional<std::string> root;
    std::optional<std::string> name;
    std::optional<std::string> input;
    std::optional<std::string> session_id;
    std::optional<std::string> show_id;
    std::string preset_name{"overview"};
    bool rerun = false;
    bool use_clipboard = false;
    bool stdout_output = false;
    bool validate_only = false;

    int i = 3;
    if (action == "new") {
        // --name is parsed below; no positional argument is accepted.
    } else if (action == "use") {
        if (i >= argc || std::string_view{argv[i]}.starts_with("--")) {
            std::cerr << "Missing session ID.\n";
            return 2;
        }
        session_id = argv[i++];
    } else if (action == "validate" || action == "execute") {
        if (i < argc && !std::string_view{argv[i]}.starts_with("--")) input = argv[i++];
    } else if (action == "show") {
        if (i < argc && !std::string_view{argv[i]}.starts_with("--")) show_id = argv[i++];
    }

    for (; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) { std::cerr << "Option --root requires a value.\n"; return 2; }
            root = std::move(value);
        } else if (arg == "--clipboard") {
            if (action != "receive") { std::cerr << "Option --clipboard is only valid for exchange receive.\n"; return 2; }
            use_clipboard = true;
        } else if (arg == "--stdout") {
            if (action != "send") { std::cerr << "Option --stdout is only valid for exchange send.\n"; return 2; }
            stdout_output = true;
        } else if (arg == "--validate-only") {
            if (action != "receive") { std::cerr << "Option --validate-only is only valid for exchange receive.\n"; return 2; }
            validate_only = true;
        } else if (arg == "--name") {
            if (action != "new" || !read_option_value(argc, argv, i, value)) { std::cerr << "Option --name requires a value and is only valid for exchange new.\n"; return 2; }
            name = std::move(value);
        } else if (arg == "--preset") {
            if (action != "prepare" || !read_option_value(argc, argv, i, value)) { std::cerr << "Option --preset is only valid for exchange prepare.\n"; return 2; }
            preset_name = std::move(value);
        } else if (arg == "--rerun") {
            if (action != "execute") {
                std::cerr << "Option --rerun is only valid for exchange execute.\n";
                return 2;
            }
            rerun = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown exchange option: " << arg << '\n';
            return 2;
        }
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());
    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());

    if (action == "init") {
        auto workspace = aipa::ExchangeService::initialize(project.value(), config.value());
        if (!workspace) return report_error(workspace.error());
        std::cout << "AIPA exchange workspace initialized.\n"
                  << "Directory: " << workspace.value().path().string() << "\n"
                  << "Project ID: " << workspace.value().project_id() << '\n'
                  << "Next: aipa exchange new --name \"your-task\"\n";
        return 0;
    }

    auto workspace = aipa::ExchangeWorkspace::open(project.value(), config.value());
    if (!workspace) return report_error(workspace.error());

    if (action == "send") {
        const auto session_directory = workspace.value().active_session_path();
        auto notes = aipa::ConversationJournal::read_user_notes(session_directory);
        if (!notes) return report_error(notes.error());
        auto recent = aipa::ConversationJournal::read_recent_log(session_directory, 24U * 1024U);
        if (!recent) return report_error(recent.error());
        auto state_ready = aipa::TaskStateStore::load_or_create(session_directory, workspace.value().active_session_id());
        if (!state_ready) return report_error(state_ready.error());
        auto task_state_markdown = aipa::TaskStateStore::render_markdown(session_directory, workspace.value().active_session_id());
        if (!task_state_markdown) return report_error(task_state_markdown.error());
        std::string continuity;
        const std::string bounded_task_state = bounded_markdown_tail(
            task_state_markdown.value(), 24U * 1024U, "older structured task state entries");
        continuity += bounded_task_state + "\n";
        auto plan_ready = aipa::TaskPlanStore::load_or_create(session_directory, workspace.value().active_session_id());
        if (!plan_ready) return report_error(plan_ready.error());
        auto plan_markdown = aipa::TaskPlanStore::render_markdown(session_directory, workspace.value().active_session_id());
        if (!plan_markdown) return report_error(plan_markdown.error());
        continuity += bounded_markdown_tail(plan_markdown.value(), 24U * 1024U, "older task-plan entries") + "\n";
        constexpr std::size_t continuity_section_limit = 24U * 1024U;
        const std::string bounded_notes = bounded_markdown_tail(
            notes.value(), continuity_section_limit, "older task notes");
        if (!bounded_notes.empty()) {
            continuity += "## Human task notes (recent; older notes remain in session-context.md)\n\n" +
                bounded_notes + "\n";
        }
        if (!recent.value().empty()) {
            continuity += "## Recent conversation record (older history remains in conversation.md and conversation-archive/)\n\n" +
                recent.value();
        }
        continuity = bounded_markdown_tail(std::move(continuity), 64U * 1024U,
            "older notes, task state and conversation continuity");
        const auto current = session_directory / "to-ai" / "current";
        const std::uint64_t aggregate_limit = config.value().exchange.max_bundle_bytes + 64U * 1024U;
        auto upload = aipa::ExchangeTerminalIO::build_upload_text(current, aggregate_limit, continuity);
        if (!upload) return report_error(upload.error());
        if (stdout_output) {
            std::cout << upload.value();
            return std::cout.good() ? 0 : 1;
        }
        auto copied = aipa::ExchangeTerminalIO::write_clipboard(upload.value());
        if (!copied) return report_error(copied.error());
        std::cout << "AIPA upload bundle copied to system clipboard.\n"
                  << "Bytes:   " << upload.value().size() << '\n'
                  << "Session: " << workspace.value().active_session_id() << '\n'
                  << "Next: paste it into Gemini or ChatGPT with Ctrl+V.\n";
        return 0;
    }

    if (action == "receive") {
        if (::isatty(STDIN_FILENO) != 0 && !use_clipboard) {
            std::cout << "Paste the complete AI response below. Press Ctrl+D on a new line when finished.\n> " << std::flush;
        }
        auto incoming = use_clipboard
            ? aipa::ExchangeTerminalIO::read_clipboard(config.value().exchange.max_incoming_bytes)
            : aipa::ExchangeTerminalIO::read_stdin(config.value().exchange.max_incoming_bytes);
        if (!incoming) return report_error(incoming.error());
        return process_exchange_response_text(project.value(), config.value(), workspace.value(),
                                              incoming.value(), validate_only);
    }

    if (action == "new") {
        auto created = workspace.value().create_session(name.value_or("untitled"));
        if (!created) return report_error(created.error());
        std::cout << "Exchange session created and activated.\n"
                  << "Session: " << created.value().session_id << "\n"
                  << "Name:    " << created.value().name << '\n'
                  << "Path:    " << workspace.value().session_path(created.value().session_id).string() << '\n';
        return 0;
    }
    if (action == "list") {
        auto sessions = workspace.value().list_sessions();
        if (!sessions) return report_error(sessions.error());
        if (sessions.value().empty()) { std::cout << "No exchange sessions.\n"; return 0; }
        std::cout << "AIPA exchange sessions\n";
        for (const auto& session : sessions.value()) {
            std::cout << (session.session_id == workspace.value().active_session_id() ? "* " : "  ")
                      << session.session_id << "  " << session.name << "  " << session.status << '\n';
        }
        return 0;
    }
    if (action == "use") {
        auto used = workspace.value().use_session(*session_id);
        if (!used) return report_error(used.error());
        std::cout << "Active exchange session: " << *session_id << '\n';
        return 0;
    }
    if (action == "status") {
        auto status = workspace.value().status();
        if (!status) return report_error(status.error());
        std::cout << "AIPA exchange status\n"
                  << "Workspace:        " << workspace.value().path().string() << '\n'
                  << "Project ID:       " << workspace.value().project_id() << '\n'
                  << "Active session:   " << status.value().session.session_id << '\n'
                  << "Session name:     " << status.value().session.name << '\n'
                  << "Current turn:     " << (status.value().session.current_turn.empty() ? "(none)" : status.value().session.current_turn) << '\n'
                  << "Pending requests: " << status.value().pending_requests << '\n'
                  << "Current bundle:   " << (status.value().has_current_bundle ? "present" : "not prepared") << '\n'
                  << "Upload directory: " << status.value().current_directory.string() << '\n';
        return 0;
    }
    if (action == "history") {
        auto session = workspace.value().active_session();
        if (!session) return report_error(session.error());
        const auto history_dir = workspace.value().active_session_path() / "to-ai" / "history";
        std::error_code ec;
        std::vector<std::string> turns;
        for (std::filesystem::directory_iterator it(history_dir, ec), end; !ec && it != end; it.increment(ec)) {
            const auto st = it->symlink_status(ec);
            if (ec) break;
            if (std::filesystem::is_directory(st) && !std::filesystem::is_symlink(st)) turns.push_back(it->path().filename().string());
        }
        if (ec) return report_error(aipa::Error{aipa::ErrorCode::IoError, "Unable to read exchange history: " + ec.message()});
        std::sort(turns.begin(), turns.end());
        std::cout << "Exchange history for " << session.value().session_id << '\n';
        if (!session.value().current_turn.empty()) std::cout << "  current  " << session.value().current_turn << '\n';
        for (const auto& turn : turns) std::cout << "  archived " << turn << '\n';
        return 0;
    }
    if (action == "show") {
        auto session = workspace.value().active_session();
        if (!session) return report_error(session.error());
        if (!show_id.has_value()) {
            std::cout << "Session: " << session.value().session_id << "\n"
                      << "Current turn: " << (session.value().current_turn.empty() ? "(none)" : session.value().current_turn) << '\n'
                      << "Current: " << (workspace.value().active_session_path() / "to-ai" / "current").string() << '\n';
            return 0;
        }
        if (!is_safe_request_filename(*show_id)) {
            std::cerr << "Invalid turn or request ID.\n";
            return 2;
        }
        const auto session_path = workspace.value().active_session_path();
        const auto current = session_path / "to-ai" / "current";
        const auto current_candidate = session_path / "to-ai" / "history" / *show_id;
        if (*show_id == session.value().current_turn && is_real_directory(current)) {
            std::cout << "Current turn: " << current.string() << '\n';
            return 0;
        }
        if (is_real_directory(current_candidate)) {
            std::cout << "Archived turn: " << current_candidate.string() << '\n';
            return 0;
        }

        const auto response_dir = project.value().metadata_path() / "responses";
        auto response_candidate = response_dir / *show_id;
        if (!is_real_directory(response_candidate) && is_real_directory(response_dir)) {
            std::error_code response_ec;
            for (std::filesystem::directory_iterator it(response_dir, response_ec), end;
                 !response_ec && it != end; it.increment(response_ec)) {
                const auto st = it->symlink_status(response_ec);
                if (response_ec) break;
                const std::string entry_name = it->path().filename().string();
                if (std::filesystem::is_directory(st) && !std::filesystem::is_symlink(st) &&
                    entry_name.starts_with(*show_id + "-")) {
                    response_candidate = it->path();
                    break;
                }
            }
        }
        if (is_real_directory(response_candidate)) {
            std::cout << "Persisted read response: " << response_candidate.string() << '\n';
            return 0;
        }
        const auto processed_dir = session_path / "from-ai" / "processed";
        if (is_real_directory(processed_dir)) {
            std::error_code ec;
            for (std::filesystem::directory_iterator it(processed_dir, ec), end; !ec && it != end; it.increment(ec)) {
                const auto st = it->symlink_status(ec);
                if (ec) break;
                if (std::filesystem::is_regular_file(st) && !std::filesystem::is_symlink(st) &&
                    it->path().stem().string() == *show_id) {
                    std::cout << "Processed request: " << it->path().string() << '\n';
                    if (is_real_directory(response_candidate)) {
                        std::cout << "Read response: " << response_candidate.string() << '\n';
                    }
                    return 0;
                }
            }
            if (ec) return report_error(aipa::Error{aipa::ErrorCode::IoError,
                "Unable to inspect processed requests: " + ec.message()});
        }
        std::cerr << "Turn or request not found in active session: " << *show_id << '\n';
        return 1;
    }

    auto session = workspace.value().active_session();
    if (!session) return report_error(session.error());
    const auto session_dir = workspace.value().active_session_path();
    std::optional<SessionExecutionLock> execution_lock;
    if (action == "execute") {
        std::string lock_error;
        execution_lock = SessionExecutionLock::acquire(session_dir, lock_error);
        if (!execution_lock.has_value()) {
            return report_error(aipa::Error{aipa::ErrorCode::ExchangeLocked, lock_error});
        }
        session = workspace.value().active_session();
        if (!session) return report_error(session.error());
    }
    const auto pending_dir = session_dir / "from-ai" / "pending";
    const auto processed_dir = session_dir / "from-ai" / "processed";
    if ((action == "validate" || action == "execute") &&
        (!is_real_directory(pending_dir) || (action == "execute" && !is_real_directory(processed_dir)))) {
        return report_error(aipa::Error{aipa::ErrorCode::SymlinkNotAllowed,
            "Exchange pending/processed directories are missing or unsafe"});
    }

    if (action == "prepare") {
        auto prepared = aipa::ExchangeService::prepare_initial_context(project.value(), config.value(),
            workspace.value(), session.value(), preset_name);
        if (!prepared) return report_error(prepared.error());
        std::cout << "Initial AI context bundle prepared.\n"
                  << "Upload directory: " << prepared.value().directory.string() << '\n'
                  << "Files: " << prepared.value().file_count << " (including README and manifest)\n";
        return 0;
    }

    if (action == "validate" && !input.has_value()) {
        struct PendingValidation {
            std::filesystem::path file;
            std::string request_id;
            aipa::ReadRequest request;
        };
        std::string enumerate_error;
        const auto pending_files = pending_request_files(pending_dir, enumerate_error);
        if (!enumerate_error.empty()) {
            std::cerr << enumerate_error << '\n';
            return 1;
        }
        if (pending_files.empty()) {
            std::cerr << "No pending request found in from-ai/pending.\n";
            return 1;
        }
        std::vector<PendingValidation> uncached;
        bool all_valid = true;
        for (const auto& file : pending_files) {
            bool read_ok = false;
            std::string read_error;
            const std::string raw = read_file_bounded(file, config.value().reader.max_request_bytes, read_ok, read_error);
            if (!read_ok) {
                all_valid = false;
                std::cout << "[INVALID] " << file.filename().string() << ": " << read_error << '\n';
                continue;
            }
            auto classification = classify_pending_request(raw, workspace.value().project_id());
            if (classification.type == PendingRequestClassification::Type::Plan) {
                if (!classification.plan_request.has_value()) {
                    all_valid = false;
                    std::cout << "[INVALID:plan] " << file.filename().string() << ": " << classification.error << '\n';
                    continue;
                }
                std::cout << "[VALID:plan] " << file.filename().string() << " -> "
                          << classification.plan_request->plan_id << " ("
                          << classification.plan_request->tasks.size() << " tasks)\n";
                continue;
            }
            if (classification.type == PendingRequestClassification::Type::Patch) {
                if (!classification.patch_request.has_value()) {
                    all_valid = false;
                    std::cout << "[INVALID:patch] " << file.filename().string() << ": " << classification.error << '\n';
                    continue;
                }
                auto scan = aipa::ScanService::execute(project.value(), config.value());
                if (!scan) return report_error(scan.error());
                auto plan = aipa::PatchService::prepare(project.value(), config.value(), scan.value().index,
                    classification.patch_request.value(), raw);
                if (!plan) {
                    all_valid = false;
                    std::cout << "[INVALID:patch] " << file.filename().string() << ": "
                              << plan.error().code_name() << ": " << plan.error().message << '\n';
                    continue;
                }
                std::cout << "[VALID:patch] " << file.filename().string() << " -> "
                          << plan.value().patch_id << '\n';
                continue;
            }
            if (classification.type == PendingRequestClassification::Type::Mixed) {
                all_valid = false;
                std::cout << "[INVALID:mixed] " << file.filename().string() << ": "
                          << classification.error << '\n';
                continue;
            }
            if (classification.type != PendingRequestClassification::Type::Read || !classification.read_request.has_value()) {
                all_valid = false;
                std::cout << "[INVALID:unknown] " << file.filename().string() << ": "
                          << classification.error << '\n';
                continue;
            }
            const auto request = std::move(classification).read_request.value();
            auto cached = aipa::ResponseStore::find_existing(project.value(), request.request_id, aipa::sha256(raw));
            if (!cached) {
                all_valid = false;
                std::cout << "[INVALID] " << file.filename().string() << ": " << cached.error().code_name()
                          << ": " << cached.error().message << '\n';
                continue;
            }
            if (cached.value().has_value()) {
                std::cout << "[VALID, ALREADY EXECUTED] " << file.filename().string()
                          << " -> " << request.request_id << '\n';
                continue;
            }
            uncached.push_back(PendingValidation{file, request.request_id, request});
        }

        if (!uncached.empty()) {
            auto scan = aipa::ScanService::execute(project.value(), config.value());
            if (!scan) return report_error(scan.error());
            for (const auto& candidate : uncached) {
                auto validated = aipa::ReadService::validate(candidate.request, config.value(), scan.value().index);
                if (!validated) {
                    all_valid = false;
                    std::cout << "[INVALID] " << candidate.file.filename().string() << ": "
                              << validated.error().code_name() << ": " << validated.error().message << '\n';
                    continue;
                }
                std::cout << "[VALID] " << candidate.file.filename().string() << " -> "
                          << candidate.request_id << '\n';
            }
        }
        std::cout << (all_valid ? "All pending requests are valid.\n" : "One or more pending requests are invalid.\n");
        return all_valid ? 0 : 1;
    }

    if (action == "validate" || action == "execute") {
        std::string resolve_error;
        auto request_file = resolve_exchange_request(pending_dir, input,
            config.value().reader.max_request_bytes, resolve_error);
        if (!request_file) {
            std::cerr << resolve_error << '\n';
            return resolve_error.find("PENDING_REQUEST_AMBIGUOUS") != std::string::npos ? 2 : 1;
        }
        bool read_ok = false;
        std::string read_error;
        const std::string raw_request = read_file_bounded(*request_file,
            config.value().reader.max_request_bytes, read_ok, read_error);
        if (!read_ok) { std::cerr << read_error << '\n'; return 1; }
        auto classification = classify_pending_request(raw_request, workspace.value().project_id());
        if (classification.type == PendingRequestClassification::Type::Plan) {
            if (!classification.plan_request.has_value() || !classification.error.empty()) {
                return report_error(aipa::Error{aipa::ErrorCode::InvalidProtocol,
                    classification.error.empty() ? "Task plan could not be parsed" : classification.error});
            }
            if (action == "validate") {
                std::cout << "Task plan is valid.\n"
                          << "Plan ID: " << classification.plan_request->plan_id << '\n'
                          << "Tasks:   " << classification.plan_request->tasks.size() << '\n'
                          << "No task metadata was changed.\n";
                return 0;
            }
            if (rerun) {
                return report_error(aipa::Error{aipa::ErrorCode::InvalidArgument,
                    "Option --rerun is not supported for task-plan imports."});
            }
            auto imported = aipa::TaskPlanStore::import_proposal(session_dir, session.value().session_id,
                *classification.plan_request);
            if (!imported) return report_error(imported.error());
            const std::string processed_name = "plan-" + classification.plan_request->plan_id + ".md";
            std::string move_error;
            if (!move_request_to_processed(*request_file, pending_dir, processed_dir, processed_name,
                    aipa::sha256(raw_request), config.value().reader.max_request_bytes, move_error)) {
                return report_error(aipa::Error{aipa::ErrorCode::IoError,
                    "Task plan was imported but its request could not be archived: " + move_error});
            }
            (void)aipa::ConversationJournal::append_event(session_dir, "AIPA", "task plan imported",
                "Imported plan " + classification.plan_request->plan_id + " with " +
                std::to_string(classification.plan_request->tasks.size()) + " tasks.");
            std::cout << "Task plan imported.\n"
                      << "Plan ID:   " << classification.plan_request->plan_id << '\n'
                      << "Tasks:     " << classification.plan_request->tasks.size() << '\n'
                      << "Revision:  " << imported.value().revision << '\n'
                      << "Processed: " << (processed_dir / processed_name).string() << '\n';
            return 0;
        }
        if (classification.type == PendingRequestClassification::Type::Patch) {
            std::vector<std::string> arguments{"aipa", "patch", action == "validate" ? "validate" : "apply",
                request_file->filename().string(), "--exchange"};
            std::vector<char*> pointers;
            pointers.reserve(arguments.size());
            for (auto& argument : arguments) pointers.push_back(argument.data());
            if (rerun) {
                std::cerr << "Option --rerun is not supported for patch requests.\n";
                return 2;
            }
            return command_patch(static_cast<int>(pointers.size()), pointers.data());
        }
        if (classification.type == PendingRequestClassification::Type::Mixed) {
            std::cerr << "AMBIGUOUS_REQUEST_TYPE: request contains multiple AIPA protocol blocks (read, patch, or plan).\n";
            return 2;
        }
        if (classification.type != PendingRequestClassification::Type::Read || !classification.read_request.has_value()) {
            std::cerr << "UNRECOGNIZED_REQUEST_TYPE: " << classification.error << '\n';
            return 2;
        }
        auto request = std::move(classification).read_request.value();
        const std::string digest = aipa::sha256(raw_request);
        if (!rerun) {
            auto cached = aipa::ResponseStore::find_existing(project.value(), request.request_id, digest);
            if (!cached) return report_error(cached.error());
            if (cached.value().has_value()) {
                if (action == "validate") {
                    std::cout << "Request is valid and already has a persisted result.\n"
                              << "Request ID: " << request.request_id << '\n'
                              << "Response: " << cached.value()->string() << '\n';
                    return 0;
                }
                auto published = aipa::ExchangeService::publish_read_response(workspace.value(), session.value(),
                    *cached.value(), request.request_id);
                if (!published) return report_error(published.error());
                std::cout << "AIPA exchange request completed.\n"
                          << "Request ID: " << request.request_id << '\n'
                          << "Execution:  reused existing result\n"
                          << "Upload:     " << published.value().directory.string() << '\n';
                return 0;
            }
        }
        auto scan = aipa::ScanService::execute(project.value(), config.value());
        if (!scan) return report_error(scan.error());
        auto valid = aipa::ReadService::validate(request, config.value(), scan.value().index);
        if (!valid) return report_error(valid.error());
        if (action == "validate") {
            std::cout << "AIPA exchange request validation passed.\n"
                      << "Request ID: " << request.request_id << '\n'
                      << "Files: " << request.files.size() << '\n';
            return 0;
        }
        const std::string exchange_attempt = rerun
            ? "r" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
            : std::string{};
        auto executed = aipa::ReadService::execute(project.value(), config.value(), scan.value().index,
            request, raw_request, {}, exchange_attempt);
        if (!executed) return report_error(executed.error());
        if (executed.value().already_executed && !rerun) {
            auto published = aipa::ExchangeService::publish_read_response(workspace.value(), session.value(),
                executed.value().response_directory, request.request_id);
            if (!published) return report_error(published.error());
            std::cout << "AIPA exchange request completed.\n"
                      << "Request ID: " << request.request_id << '\n'
                      << "Execution:  reused existing result\n"
                      << "Upload:     " << published.value().directory.string() << '\n';
            return 0;
        }
        if (rerun) {
            auto published = aipa::ExchangeService::publish_read_response(workspace.value(), session.value(),
                executed.value().response_directory, request.request_id);
            if (!published) return report_error(published.error());
            std::cout << "AIPA exchange request rerun completed.\n"
                      << "Request ID: " << request.request_id << '\n'
                      << "Attempt:    " << exchange_attempt << '\n'
                      << "Response:   " << executed.value().response_directory.string() << '\n'
                      << "Upload:     " << published.value().directory.string() << '\n';
            return 0;
        }
        auto published = aipa::ExchangeService::publish_read_response(workspace.value(), session.value(),
            executed.value().response_directory, request.request_id);
        if (!published) return report_error(published.error());
        const std::string processed_name = request.request_id + request_file->extension().string();
        std::string move_error;
        if (!move_request_to_processed(*request_file, pending_dir, processed_dir, processed_name,
            digest, config.value().reader.max_request_bytes, move_error)) {
            return report_error(aipa::Error{aipa::ErrorCode::IoError,
                "Response was published, but request could not be safely moved to processed: " + move_error});
        }
        std::cout << "AIPA exchange request completed.\n"
                  << "Request ID: " << request.request_id << '\n'
                  << "Execution:  executed\n"
                  << "Upload:     " << published.value().directory.string() << '\n'
                  << "Processed:  " << (processed_dir / processed_name).string() << '\n';
        return 0;
    }

    std::cerr << "Unknown exchange action: " << action << '\n';
    return 2;
}


int command_chat(const int argc, char** argv) {
    std::optional<std::string> root;
    std::optional<std::string> requested_session;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        std::string value;
        if (arg == "--root") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --root requires a value.\n";
                return 2;
            }
            root = std::move(value);
        } else if (arg == "--session") {
            if (!read_option_value(argc, argv, i, value)) {
                std::cerr << "Option --session requires a value.\n";
                return 2;
            }
            requested_session = std::move(value);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        } else {
            std::cerr << "Unknown chat option: " << arg << '\n';
            return 2;
        }
    }

    auto project = root.has_value()
        ? aipa::ProjectRoot::open(*root)
        : aipa::ProjectRoot::discover(std::filesystem::current_path());
    if (!project) return report_error(project.error());
    auto config = aipa::ProjectConfig::load(project.value().config_path());
    if (!config) return report_error(config.error());
    auto opened = aipa::ExchangeWorkspace::open(project.value(), config.value());
    if (!opened) return report_error(opened.error());
    aipa::ExchangeWorkspace workspace = std::move(opened).value();

    if (requested_session.has_value()) {
        auto used = workspace.use_session(*requested_session);
        if (!used) return report_error(used.error());
    } else if (workspace.active_session_id().empty()) {
        auto created = workspace.create_session("project-work");
        if (!created) return report_error(created.error());
        std::cout << "Created default session: " << created.value().session_id << '\n';
    }

    auto session = workspace.active_session();
    if (!session) return report_error(session.error());
    auto initial_status = workspace.status();
    if (!initial_status) return report_error(initial_status.error());
    if (!initial_status.value().has_current_bundle) {
        auto scan = aipa::ScanService::execute(project.value(), config.value());
        if (!scan) return report_error(scan.error());
        auto prepared = aipa::ExchangeService::prepare_initial_context(
            project.value(), config.value(), workspace, session.value(), "overview", scan.value().index);
        if (!prepared) return report_error(prepared.error());
    }
    std::filesystem::path session_directory = workspace.active_session_path();
    auto task_state_ready = aipa::TaskStateStore::load_or_create(session_directory, session.value().session_id);
    if (!task_state_ready) return report_error(task_state_ready.error());
    auto task_plan_ready = aipa::TaskPlanStore::load_or_create(session_directory, session.value().session_id);
    if (!task_plan_ready) return report_error(task_plan_ready.error());
    auto started = aipa::ConversationJournal::append_event(
        session_directory, "AIPA", "chat started",
        "Terminal conversation opened for project " + config.value().name +
        " in session " + session.value().session_id + ".");
    if (!started) return report_error(started.error());

    std::cout << "\nAIPA Terminal Conversation\n"
              << "Project:  " << config.value().name << '\n'
              << "Root:     " << project.value().path().string() << '\n'
              << "Session:  " << session.value().session_id << " (" << session.value().name << ")\n"
              << "History:  " << (session_directory / "conversation.md").string() << "\n\n"
              << "You are the bridge between this terminal and your web AI (Gemini/ChatGPT).\n"
              << "Type ordinary text to record task context. AIPA never connects to or controls the web AI.\n"
              << "Quick loop: /go -> paste into web AI -> copy its answer -> /back -> /approve (only for patches).\n"
              << "Commands: /go, /back [--paste], /approve [file], /next, /help, /quit\n"
              << "Planning: /plan, /plan ready, /plan import, /plan add, /plan dep, /plan start, /plan done, /plan block\n"
              << "Advanced: /send, /receive, /apply, /scan, /prepare, /task, /checkpoint, /status, /history\n\n";

    std::string line;
    while (true) {
        session = workspace.active_session();
        if (!session) return report_error(session.error());
        std::cout << "aipa[" << session.value().name << "]> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        if (line.empty()) continue;

        if (line.front() != '/') {
            auto noted = aipa::ConversationJournal::append_user_note(session_directory, line);
            if (!noted) {
                std::cerr << "Unable to save note: " << noted.error().message << '\n';
            } else {
                std::cout << "Saved task note. It will be included in the next /send.\n";
            }
            continue;
        }

        std::istringstream command_stream(line.substr(1));
        std::string command;
        command_stream >> command;
        std::string arguments;
        std::getline(command_stream, arguments);
        const auto first = arguments.find_first_not_of(" \t");
        if (first == std::string::npos) arguments.clear();
        else arguments.erase(0, first);

        // Short aliases keep the everyday human-in-the-loop workflow to three actions.
        std::string go_prompt;
        if (command == "go") {
            command = "send";
            go_prompt = arguments; // `/go <task>` records the prompt and sends it in one step.
            arguments.clear();
        } else if (command == "back") {
            command = "receive";
        }

        if (command == "quit" || command == "exit" || command == "q") {
            (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "chat ended", "Terminal conversation closed.");
            std::cout << "Conversation saved. Goodbye.\n";
            return 0;
        }
        if (command == "help" || command == "?") {
            std::cout << "Fast workflow: /go -> paste to web AI -> copy answer -> /back -> /approve (patch only)\n\n"
                      << "/go                   shortcut for /send: copy current context to clipboard\n"
                      << "/back                 shortcut for /receive: import and route clipboard answer\n"
                      << "/back --paste         paste a multi-line answer; finish with :end\n"
                      << "/approve [file]       choose the only pending patch (or specify one), then confirm apply\n"
                      << "/next                 show the recommended next action\n"
                      << "/plan                 show the AI-proposed task breakdown and dependency graph\n"
                      << "/plan add <title>     add a task manually\n"
                      << "/plan dep <id> <id>  add a prerequisite dependency\n"
                      << "/plan start|done <id> update task progress\n"
                      << "/plan block|todo <id> <reason> change blocked/todo state\n"
                      << "/plan review <pending-file> stage a proposal for a safe re-plan review\n"
                      << "/plan diff <plan-id> show comparison and explicit review choices\n"
                      << "/plan reuse <plan-id> <proposal-key> <task-id> explicitly reuse existing work\n"
                      << "/plan supersede <plan-id> <task-id> select unfinished work for replacement\n"
                      << "/plan commit <plan-id> apply the reviewed task graph\n"
                      << "/plan history show recorded plan revisions and events\n"
                      << "/send                 copy verified current bundle + notes/history to clipboard\n"
                      << "/send --stdout        print upload payload instead of clipboard\n"
                      << "/receive              read response from system clipboard and route it\n"
                      << "/receive --paste      paste multiple lines; finish with a line containing :end\n"
                      << "/receive --validate-only  import and validate without running read/preview\n"
                      << "/apply <file>         review and apply one pending patch; asks for confirmation\n"
                      << "/scan                 rescan the project and refresh its index\n"
                      << "/prepare              generate a fresh overview handoff bundle\n"
                      << "/status /history      show active session status/history\n"
                      << "/log /notes           display recent conversation history or free-form notes\n"
                      << "/task                 show structured task state\n"
                      << "/task goal <text>     set the task goal\n"
                      << "/task status <state>  set active|blocked|paused|completed\n"
                      << "/task constraint|decision|done|next|verify <text>  append task state\n"
                      << "/checkpoint           save an immutable task checkpoint\n"
                      << "/checkpoint list|show <id>|restore <id>  inspect or restore task metadata snapshots\n"
                      << "/archives             list rotated conversation archives\n"
                      << "/integrity            verify task-state and archived journal checksums\n"
                      << "/note <text>          save a free-form task note; plain text works too\n"
                      << "/new <name>           create and switch to another task session\n"
                      << "/use <session-id>     switch session\n"
                      << "/quit                 close the terminal conversation\n";
            continue;
        }
        if (command == "note") {
            if (arguments.empty()) {
                std::cout << "Task note: " << std::flush;
                if (!std::getline(std::cin, arguments)) break;
            }
            auto noted = aipa::ConversationJournal::append_user_note(session_directory, arguments);
            if (!noted) std::cerr << "Unable to save note: " << noted.error().message << '\n';
            else std::cout << "Saved task note.\n";
            continue;
        }
        if (command == "log") {
            auto log = aipa::ConversationJournal::read_recent_log(session_directory, 128U * 1024U);
            if (!log) std::cerr << log.error().message << '\n';
            else std::cout << (log.value().empty() ? "No conversation history yet.\n" : log.value() + "\n");
            continue;
        }
        if (command == "notes") {
            auto notes = aipa::ConversationJournal::read_user_notes(session_directory);
            if (!notes) std::cerr << notes.error().message << '\n';
            else std::cout << (notes.value().empty() ? "No task notes yet.\n" : notes.value() + "\n");
            continue;
        }
        if (command == "task") {
            auto active = workspace.active_session();
            if (!active) { std::cerr << active.error().message << '\n'; continue; }
            const auto separator = arguments.find_first_of(" \t");
            const std::string subcommand = separator == std::string::npos ? arguments : arguments.substr(0U, separator);
            std::string value;
            if (separator != std::string::npos) {
                const auto value_start = arguments.find_first_not_of(" \t", separator);
                if (value_start != std::string::npos) value = arguments.substr(value_start);
            }
            if (arguments.empty()) {
                auto rendered = aipa::TaskStateStore::render_markdown(session_directory, active.value().session_id);
                if (!rendered) std::cerr << rendered.error().message << '\n';
                else std::cout << rendered.value() << '\n';
                continue;
            }
            aipa::Result<aipa::TaskState> updated{aipa::Error{aipa::ErrorCode::InvalidArgument, "Invalid task command"}};
            if (subcommand == "goal" && !value.empty()) {
                updated = aipa::TaskStateStore::set_goal(session_directory, active.value().session_id, value);
            } else if (subcommand == "status") {
                if (value == "active") updated = aipa::TaskStateStore::set_status(session_directory, active.value().session_id, aipa::TaskStatus::Active);
                else if (value == "blocked") updated = aipa::TaskStateStore::set_status(session_directory, active.value().session_id, aipa::TaskStatus::Blocked);
                else if (value == "paused") updated = aipa::TaskStateStore::set_status(session_directory, active.value().session_id, aipa::TaskStatus::Paused);
                else if (value == "completed") updated = aipa::TaskStateStore::set_status(session_directory, active.value().session_id, aipa::TaskStatus::Completed);
                else std::cerr << "Usage: /task status active|blocked|paused|completed\n";
            } else if (subcommand == "constraint" && !value.empty()) {
                updated = aipa::TaskStateStore::add_item(session_directory, active.value().session_id, aipa::TaskListField::Constraint, value);
            } else if (subcommand == "decision" && !value.empty()) {
                updated = aipa::TaskStateStore::add_item(session_directory, active.value().session_id, aipa::TaskListField::Decision, value);
            } else if ((subcommand == "done" || subcommand == "completed") && !value.empty()) {
                updated = aipa::TaskStateStore::add_item(session_directory, active.value().session_id, aipa::TaskListField::Completed, value);
            } else if (subcommand == "next" && !value.empty()) {
                updated = aipa::TaskStateStore::add_item(session_directory, active.value().session_id, aipa::TaskListField::NextAction, value);
            } else if ((subcommand == "verify" || subcommand == "verification") && !value.empty()) {
                updated = aipa::TaskStateStore::add_item(session_directory, active.value().session_id, aipa::TaskListField::Verification, value);
            } else {
                std::cerr << "Usage: /task [goal <text>|status <state>|constraint <text>|decision <text>|done <text>|next <text>|verify <text>]\n";
                continue;
            }
            if (!updated) std::cerr << updated.error().message << '\n';
            else {
                const std::string event = "Task state updated: " + subcommand + (value.empty() ? std::string{} : " — " + value);
                auto logged = aipa::ConversationJournal::append_event(session_directory, "AIPA", "task state", event);
                if (!logged) std::cerr << "Warning: " << logged.error().message << '\n';
                std::cout << "Task state saved (revision " << updated.value().revision << ").\n";
            }
            continue;
        }
        if (command == "plan") {
            auto active = workspace.active_session();
            if (!active) { std::cerr << active.error().message << '\n'; continue; }
            const auto separator = arguments.find_first_of(" \t");
            const std::string subcommand = separator == std::string::npos ? arguments : arguments.substr(0U, separator);
            std::string value;
            if (separator != std::string::npos) {
                const auto value_start = arguments.find_first_not_of(" \t", separator);
                if (value_start != std::string::npos) value = arguments.substr(value_start);
            }
            auto print_plan = [&]() {
                auto rendered = aipa::TaskPlanStore::render_markdown(session_directory, active.value().session_id);
                if (!rendered) std::cerr << rendered.error().message << '\n';
                else std::cout << rendered.value() << '\n';
            };
            if (arguments.empty() || subcommand == "list" || subcommand == "ready") {
                print_plan();
                continue;
            }
            if (subcommand == "import" && !value.empty()) {
                const std::filesystem::path filename(value);
                if (filename.has_parent_path() || filename.is_absolute() ||
                    filename.filename().string() != value || !is_safe_request_filename(value) ||
                    filename.extension() != ".md") {
                    std::cerr << "Usage: /plan import <pending-plan.md>\n";
                    continue;
                }
                std::vector<std::string> nested{"aipa", "exchange", "execute", value,
                    "--root", project.value().path().string()};
                std::vector<char*> pointers;
                pointers.reserve(nested.size());
                for (auto& item : nested) pointers.push_back(item.data());
                const int result = command_exchange(static_cast<int>(pointers.size()), pointers.data());
                if (result == 0) print_plan();
                continue;
            }
            if (subcommand == "review" && !value.empty()) {
                const std::filesystem::path filename(value);
                if (filename.has_parent_path() || filename.is_absolute() ||
                    filename.filename().string() != value || !is_safe_request_filename(value) ||
                    filename.extension() != ".md") {
                    std::cerr << "Usage: /plan review <pending-plan.md>\n";
                    continue;
                }
                bool read_ok = false;
                std::string read_error;
                const auto pending_path = session_directory / "from-ai" / "pending" / filename;
                const std::string raw = read_file_bounded(pending_path, config.value().reader.max_request_bytes, read_ok, read_error);
                if (!read_ok) { std::cerr << read_error << '\n'; continue; }
                auto proposal = aipa::TaskPlanRequestParser::parse_markdown(raw);
                if (!proposal) { std::cerr << proposal.error().message << '\n'; continue; }
                if (proposal.value().project_id != workspace.project_id()) {
                    std::cerr << "Plan proposal project_id does not match the active project.\n";
                    continue;
                }
                auto staged = aipa::TaskPlanStore::stage_proposal(session_directory, active.value().session_id, proposal.value());
                if (!staged) { std::cerr << staged.error().message << '\n'; continue; }
                (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan review staged",
                    "Staged plan " + proposal.value().plan_id + " from " + filename.string());
                std::cout << "Plan proposal staged for review. No task was changed.\n";
                auto rendered = aipa::TaskPlanStore::render_review(session_directory, active.value().session_id, proposal.value().plan_id);
                if (!rendered) std::cerr << rendered.error().message << '\n';
                else std::cout << rendered.value() << '\n';
                continue;
            }
            if (subcommand == "diff" && !value.empty()) {
                if (value.find_first_of(" \t") != std::string::npos) {
                    std::cerr << "Usage: /plan diff <plan-id>\n";
                    continue;
                }
                auto rendered = aipa::TaskPlanStore::render_review(session_directory, active.value().session_id, value);
                if (!rendered) std::cerr << rendered.error().message << '\n';
                else std::cout << rendered.value() << '\n';
                continue;
            }
            if (subcommand == "reuse") {
                std::istringstream args(value);
                std::string plan_id, key, task_id, extra;
                args >> plan_id >> key >> task_id;
                if (plan_id.empty() || key.empty() || task_id.empty() || (args >> extra)) {
                    std::cerr << "Usage: /plan reuse <plan-id> <proposal-key> <task-id>\n";
                    continue;
                }
                auto updated = aipa::TaskPlanStore::set_reuse(session_directory, active.value().session_id,
                    plan_id, key, task_id);
                if (!updated) std::cerr << updated.error().message << '\n';
                else {
                    std::cout << "Explicit reuse selection saved: " << key << " -> " << task_id << ".\n";
                    auto rendered = aipa::TaskPlanStore::render_review(session_directory, active.value().session_id, plan_id);
                    if (rendered) std::cout << rendered.value() << '\n';
                }
                continue;
            }
            if (subcommand == "supersede") {
                std::istringstream args(value);
                std::string plan_id, task_id, extra;
                args >> plan_id >> task_id;
                if (plan_id.empty() || task_id.empty() || (args >> extra)) {
                    std::cerr << "Usage: /plan supersede <plan-id> <task-id>\n";
                    continue;
                }
                auto updated = aipa::TaskPlanStore::add_supersede(session_directory, active.value().session_id,
                    plan_id, task_id);
                if (!updated) std::cerr << updated.error().message << '\n';
                else {
                    std::cout << "Supersede selection saved for " << task_id << ". It is not superseded until commit.\n";
                    auto rendered = aipa::TaskPlanStore::render_review(session_directory, active.value().session_id, plan_id);
                    if (rendered) std::cout << rendered.value() << '\n';
                }
                continue;
            }
            if (subcommand == "commit" && !value.empty()) {
                if (value.find_first_of(" \t") != std::string::npos) {
                    std::cerr << "Usage: /plan commit <plan-id>\n";
                    continue;
                }
                auto committed = aipa::TaskPlanStore::commit_review(session_directory, active.value().session_id, value);
                if (!committed) std::cerr << committed.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan committed",
                        "Committed reviewed plan " + value + " at task-plan revision " + std::to_string(committed.value().revision));
                    std::cout << "Reviewed plan committed. New tasks: " << committed.value().tasks.size()
                              << "; revision: " << committed.value().revision << ".\n";
                    print_plan();
                }
                continue;
            }
            if (subcommand == "history") {
                auto rendered = aipa::TaskPlanStore::render_history(session_directory, active.value().session_id);
                if (!rendered) std::cerr << rendered.error().message << '\n';
                else std::cout << rendered.value() << '\n';
                continue;
            }
            if (subcommand == "add" && !value.empty()) {
                auto added = aipa::TaskPlanStore::add_task(session_directory, active.value().session_id, value);
                if (!added) std::cerr << added.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan task added",
                        added.value().id + ": " + added.value().title);
                    std::cout << "Added " << added.value().id << ": " << added.value().title << '\n';
                    print_plan();
                }
                continue;
            }
            if (subcommand == "dep") {
                std::istringstream args(value);
                std::string task_id, dependency_id, extra;
                args >> task_id >> dependency_id;
                if (task_id.empty() || dependency_id.empty() || (args >> extra)) {
                    std::cerr << "Usage: /plan dep <task-id> <dependency-id>\n";
                    continue;
                }
                auto updated = aipa::TaskPlanStore::add_dependency(session_directory, active.value().session_id, task_id, dependency_id);
                if (!updated) std::cerr << updated.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan dependency added",
                        task_id + " depends on " + dependency_id);
                    std::cout << "Dependency recorded.\n";
                    print_plan();
                }
                continue;
            }
            if (subcommand == "start" || subcommand == "done") {
                if (value.empty() || value.find_first_of(" \t") != std::string::npos) {
                    std::cerr << "Usage: /plan " << subcommand << " <task-id>\n";
                    continue;
                }
                const auto status = subcommand == "start" ? aipa::PlannedTaskStatus::InProgress : aipa::PlannedTaskStatus::Done;
                auto updated = aipa::TaskPlanStore::set_status(session_directory, active.value().session_id, value, status);
                if (!updated) std::cerr << updated.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan task status",
                        value + " -> " + std::string(aipa::TaskPlanStore::status_name(status)));
                    std::cout << value << " is now " << aipa::TaskPlanStore::status_name(status) << ".\n";
                    print_plan();
                }
                continue;
            }
            if (subcommand == "block" || subcommand == "todo") {
                const auto split = value.find_first_of(" \t");
                if (split == std::string::npos) {
                    std::cerr << "Usage: /plan " << subcommand << " <task-id> <reason>\n";
                    continue;
                }
                const std::string task_id = value.substr(0U, split);
                const auto note_begin = value.find_first_not_of(" \t", split);
                if (note_begin == std::string::npos) {
                    std::cerr << "A reason is required.\n";
                    continue;
                }
                const std::string reason = value.substr(note_begin);
                const auto status = subcommand == "block" ? aipa::PlannedTaskStatus::Blocked : aipa::PlannedTaskStatus::Todo;
                auto updated = aipa::TaskPlanStore::set_status(session_directory, active.value().session_id, task_id, status, reason);
                if (!updated) std::cerr << updated.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "USER", "plan task status",
                        task_id + " -> " + std::string(aipa::TaskPlanStore::status_name(status)) + ": " + reason);
                    print_plan();
                }
                continue;
            }
            std::cerr << "Usage: /plan [list|ready|import <file>|review <file>|diff <plan-id>|reuse <plan-id> <key> <task-id>|supersede <plan-id> <task-id>|commit <plan-id>|history|add <title>|dep <task-id> <dependency-id>|start <id>|done <id>|block <id> <reason>|todo <id> <reason>]\n";
            continue;
        }
        if (command == "checkpoint") {
            auto active = workspace.active_session();
            if (!active) { std::cerr << active.error().message << '\n'; continue; }
            if (arguments.empty() || arguments == "save") {
                auto saved = aipa::TaskStateStore::create_checkpoint(session_directory, active.value().session_id);
                if (!saved) std::cerr << saved.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "task checkpoint", "Created " + saved.value());
                    std::cout << "Checkpoint saved: " << saved.value() << '\n';
                }
            } else if (arguments == "list") {
                auto checkpoints = aipa::TaskStateStore::list_checkpoints(session_directory, active.value().session_id);
                if (!checkpoints) std::cerr << checkpoints.error().message << '\n';
                else if (checkpoints.value().empty()) std::cout << "No task checkpoints yet.\n";
                else for (const auto& item : checkpoints.value()) {
                    std::cout << item.checkpoint_id << "  revision=" << item.revision
                              << "  updated=" << item.created_at << "  sha256=" << item.checksum << '\n';
                }
            } else if (arguments.rfind("show ", 0U) == 0U) {
                const std::string id = arguments.substr(5U);
                auto checkpoint = aipa::TaskStateStore::load_checkpoint(session_directory, active.value().session_id, id);
                if (!checkpoint) std::cerr << checkpoint.error().message << '\n';
                else {
                    const auto print_items = [](const std::string_view label, const std::vector<std::string>& items) {
                        std::cout << label << ":\n";
                        if (items.empty()) std::cout << "  - None\n";
                        else for (const auto& item : items) std::cout << "  - " << item << '\n';
                    };
                    std::cout << "Checkpoint " << id << "\nStatus: " << aipa::TaskStateStore::status_name(checkpoint.value().status)
                              << "\nGoal: " << checkpoint.value().goal << "\nRevision: " << checkpoint.value().revision << '\n';
                    print_items("Constraints", checkpoint.value().constraints);
                    print_items("Decisions", checkpoint.value().decisions);
                    print_items("Completed", checkpoint.value().completed);
                    print_items("Next actions", checkpoint.value().next_actions);
                    print_items("Verification", checkpoint.value().verification);
                }
            } else if (arguments.rfind("restore ", 0U) == 0U) {
                const std::string id = arguments.substr(8U);
                std::cout << "This restores task metadata only; it does not change project files.\n"
                          << "Type RESTORE " << id << " to confirm: " << std::flush;
                std::string confirmation;
                if (!std::getline(std::cin, confirmation) || confirmation != "RESTORE " + id) {
                    std::cout << "Checkpoint restore cancelled.\n";
                    continue;
                }
                auto restored = aipa::TaskStateStore::restore_checkpoint(session_directory, active.value().session_id, id);
                if (!restored) std::cerr << restored.error().message << '\n';
                else {
                    (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "task checkpoint restored",
                        "Restored task metadata from " + id + " as revision " + std::to_string(restored.value().revision) + ".");
                    std::cout << "Task metadata restored as revision " << restored.value().revision << ".\n";
                }
            } else {
                std::cerr << "Usage: /checkpoint [save|list|show <checkpoint-id>|restore <checkpoint-id>]\n";
            }
            continue;
        }
        if (command == "archives") {
            auto archives = aipa::ConversationJournal::list_archives(session_directory);
            if (!archives) std::cerr << archives.error().message << '\n';
            else if (archives.value().empty()) std::cout << "No archived conversation logs.\n";
            else for (const auto& archive : archives.value()) {
                std::cout << archive.filename << "  " << archive.size_bytes << " bytes  sha256="
                          << (archive.checksum_valid ? "valid" : "INVALID/MISSING") << '\n';
            }
            continue;
        }
        if (command == "integrity") {
            auto active = workspace.active_session();
            if (!active) { std::cerr << active.error().message << '\n'; continue; }
            auto state = aipa::TaskStateStore::load(session_directory, active.value().session_id);
            auto task_plan = aipa::TaskPlanStore::load(session_directory, active.value().session_id);
            auto checkpoints = aipa::TaskStateStore::list_checkpoints(session_directory, active.value().session_id);
            auto journal = aipa::ConversationJournal::verify_integrity(session_directory);
            if (!state) std::cerr << "Task state: INVALID — " << state.error().message << '\n';
            else std::cout << "Task state: valid (revision " << state.value().revision << ")\n";
            if (!task_plan) std::cerr << "Task plan: INVALID — " << task_plan.error().message << '\n';
            else std::cout << "Task plan: valid (revision " << task_plan.value().revision << ", " << task_plan.value().tasks.size() << " tasks)\n";
            if (!checkpoints) std::cerr << "Checkpoints: INVALID — " << checkpoints.error().message << '\n';
            else std::cout << "Checkpoints: " << checkpoints.value().size() << " verified\n";
            if (!journal) std::cerr << "Journal: ERROR — " << journal.error().message << '\n';
            else {
                std::cout << "Current journal: " << journal.value().current_size_bytes << " bytes; sha256="
                          << journal.value().current_sha256 << '\n'
                          << "Archives: " << journal.value().archive_count << ", "
                          << journal.value().archive_size_bytes << " bytes\n";
                for (const auto& issue : journal.value().issues) std::cerr << "Integrity issue: " << issue << '\n';
                if (journal.value().ok()) std::cout << "Archive checksums: valid\n";
            }
            continue;
        }
        if (command == "new") {
            const std::string new_name = arguments.empty() ? "untitled" : arguments;
            auto created = workspace.create_session(new_name);
            if (!created) std::cerr << created.error().message << '\n';
            else {
                session_directory = workspace.active_session_path();
                auto active_task_state = aipa::TaskStateStore::load_or_create(session_directory, created.value().session_id);
                if (!active_task_state) { std::cerr << active_task_state.error().message << '\n'; continue; }
                auto active_task_plan = aipa::TaskPlanStore::load_or_create(session_directory, created.value().session_id);
                if (!active_task_plan) { std::cerr << active_task_plan.error().message << '\n'; continue; }
                auto scan = aipa::ScanService::execute(project.value(), config.value());
                if (!scan) { std::cerr << scan.error().message << '\n'; continue; }
                auto active = workspace.active_session();
                if (!active) { std::cerr << active.error().message << '\n'; continue; }
                auto prepared = aipa::ExchangeService::prepare_initial_context(
                    project.value(), config.value(), workspace, active.value(), "overview", scan.value().index);
                if (!prepared) { std::cerr << prepared.error().message << '\n'; continue; }
                (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "chat started",
                    "New session created: " + created.value().session_id + ". Initial project context prepared.");
                std::cout << "Switched to session " << created.value().session_id
                          << "; initial overview prepared.\n";
            }
            continue;
        }
        if (command == "use") {
            if (arguments.empty()) { std::cerr << "Usage: /use <session-id>\n"; continue; }
            auto used = workspace.use_session(arguments);
            if (!used) std::cerr << used.error().message << '\n';
            else {
                session_directory = workspace.active_session_path();
                auto active_session = workspace.active_session();
                if (!active_session) { std::cerr << active_session.error().message << '\n'; continue; }
                auto active_task_state = aipa::TaskStateStore::load_or_create(session_directory, active_session.value().session_id);
                if (!active_task_state) { std::cerr << active_task_state.error().message << '\n'; continue; }
                auto active_task_plan = aipa::TaskPlanStore::load_or_create(session_directory, active_session.value().session_id);
                if (!active_task_plan) { std::cerr << active_task_plan.error().message << '\n'; continue; }
                auto used_status = workspace.status();
                if (!used_status) { std::cerr << used_status.error().message << '\n'; continue; }
                if (!used_status.value().has_current_bundle) {
                    auto scan = aipa::ScanService::execute(project.value(), config.value());
                    if (!scan) { std::cerr << scan.error().message << '\n'; continue; }
                    auto active = workspace.active_session();
                    if (!active) { std::cerr << active.error().message << '\n'; continue; }
                    auto prepared = aipa::ExchangeService::prepare_initial_context(
                        project.value(), config.value(), workspace, active.value(), "overview", scan.value().index);
                    if (!prepared) { std::cerr << prepared.error().message << '\n'; continue; }
                }
                auto logged_resume = aipa::ConversationJournal::append_event(
                    session_directory, "AIPA", "chat resumed", "Session resumed.");
                if (!logged_resume) std::cerr << "Warning: " << logged_resume.error().message << '\n';
                std::cout << "Switched to " << arguments << ".\n";
            }
            continue;
        }
        if (command == "receive") {
            bool paste_mode = false;
            bool validate_only = false;
            std::istringstream options(arguments);
            std::string option;
            while (options >> option) {
                if (option == "--paste") paste_mode = true;
                else if (option == "--validate-only") validate_only = true;
                else { std::cerr << "Unknown /receive option: " << option << '\n'; paste_mode = false; validate_only = false; break; }
            }
            std::string incoming;
            if (paste_mode) {
                std::cout << "Paste the complete AI answer. Finish with a line containing only :end.\n";
                bool finished = false;
                std::string pasted_line;
                while (std::getline(std::cin, pasted_line)) {
                    if (pasted_line == ":end") { finished = true; break; }
                    const std::uint64_t limit = config.value().exchange.max_incoming_bytes;
                    if (incoming.size() > limit || pasted_line.size() + 1U > limit - incoming.size()) {
                        std::cerr << "AI response exceeds exchange.max_incoming_bytes; nothing was imported.\n";
                        incoming.clear();
                        break;
                    }
                    incoming += pasted_line;
                    incoming.push_back('\n');
                }
                if (!finished || incoming.empty()) {
                    std::cerr << "Paste cancelled or empty; no request was imported.\n";
                    continue;
                }
            } else {
                auto clipboard = aipa::ExchangeTerminalIO::read_clipboard(config.value().exchange.max_incoming_bytes);
                if (!clipboard) { std::cerr << clipboard.error().message << '\n'; continue; }
                incoming = std::move(clipboard).value();
            }
            auto classification = classify_pending_request(incoming, workspace.project_id());
            if (classification.type == PendingRequestClassification::Type::Unknown) {
                const bool contains_protocol_marker = incoming.find("aipa-request") != std::string::npos ||
                    incoming.find("aipa-patch") != std::string::npos ||
                    incoming.find("aipa-plan") != std::string::npos;
                auto saved = aipa::ConversationJournal::append_event(session_directory, "AI",
                    contains_protocol_marker ? "invalid protocol response" : "analysis message", incoming);
                if (!saved) std::cerr << saved.error().message << '\n';
                else if (contains_protocol_marker) {
                    std::cerr << "AI response contains an AIPA protocol marker but is invalid: " << classification.error << '\n';
                } else {
                    std::cout << "Saved AI analysis to conversation.md. No AIPA command was found, so no project action was taken.\n";
                }
                continue;
            }
            auto logged = aipa::ConversationJournal::append_event(session_directory, "AI", "response", incoming);
            if (!logged) { std::cerr << logged.error().message << '\n'; continue; }
            const int result = process_exchange_response_text(project.value(), config.value(), workspace, incoming, validate_only);
            auto receive_log = aipa::ConversationJournal::append_event(session_directory, "AIPA", "receive result",
                "Protocol response processing exit code: " + std::to_string(result) + ". Inspect pending/processed and the current upload bundle for details.");
            if (!receive_log) std::cerr << "Warning: unable to record receive result: " << receive_log.error().message << '\n';
            continue;
        }
        if (command == "send") {
            if (!go_prompt.empty()) {
                auto noted = aipa::ConversationJournal::append_user_note(session_directory, go_prompt);
                if (!noted) {
                    std::cerr << "Unable to save /go task prompt: " << noted.error().message << '\n';
                    continue;
                }
                std::cout << "Task prompt saved and included in this handoff.\n";
            }
            std::vector<std::string> args{"aipa", "exchange", "send"};
            if (arguments == "--stdout") args.emplace_back("--stdout");
            else if (!arguments.empty()) { std::cerr << "Usage: /send [--stdout]\n"; continue; }
            args.emplace_back("--root"); args.push_back(project.value().path().string());
            std::vector<char*> arg_pointers; for (auto& item : args) arg_pointers.push_back(item.data());
            const int result = command_exchange(static_cast<int>(arg_pointers.size()), arg_pointers.data());
            auto send_log = aipa::ConversationJournal::append_event(session_directory, "AIPA", "send bundle",
                "Upload bundle send command exit code: " + std::to_string(result) + ".");
            if (!send_log) std::cerr << "Warning: unable to record send event: " << send_log.error().message << '\n';
            continue;
        }
        if (command == "approve") {
            if (arguments.empty()) {
                const auto pending_directory = session_directory / "from-ai" / "pending";
                std::string enumerate_error;
                const auto files = pending_request_files(pending_directory, enumerate_error);
                if (!enumerate_error.empty()) {
                    std::cerr << "Unable to inspect pending requests: " << enumerate_error << '\n';
                    continue;
                }
                std::vector<std::string> patch_files;
                auto active = workspace.active_session();
                if (!active) { std::cerr << active.error().message << '\n'; continue; }
                for (const auto& file : files) {
                    bool read_ok = false;
                    std::string read_error;
                    const std::string raw = read_file_bounded(file, config.value().reader.max_request_bytes, read_ok, read_error);
                    if (!read_ok) continue;
                    const auto classification = classify_pending_request(raw, workspace.project_id());
                    if (classification.type == PendingRequestClassification::Type::Patch &&
                        classification.patch_request.has_value()) {
                        patch_files.push_back(file.filename().string());
                    }
                }
                if (patch_files.empty()) {
                    std::cout << "No valid pending patch found. Use /back after copying an AI patch response.\n";
                    continue;
                }
                if (patch_files.size() > 1U) {
                    std::cout << "More than one patch is waiting for approval. Choose one explicitly:\n";
                    for (const auto& file : patch_files) std::cout << "  /approve " << file << '\n';
                    continue;
                }
                arguments = patch_files.front();
                std::cout << "Selected pending patch: " << arguments << '\n';
            }
            command = "apply";
        }
        if (command == "apply") {
            if (arguments.empty()) { std::cerr << "Usage: /apply <pending-patch-file> (or use /approve)\n"; continue; }
            std::vector<std::string> args{"aipa", "exchange", "patch", "apply", arguments,
                "--allow-piped-confirmation", "--root", project.value().path().string()};
            std::vector<char*> arg_pointers; for (auto& item : args) arg_pointers.push_back(item.data());
            const int result = command_exchange(static_cast<int>(arg_pointers.size()), arg_pointers.data());
            (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "patch apply",
                "Patch application command exit code: " + std::to_string(result) + ".");
            continue;
        }
        if (command == "next") {
            const auto pending_directory = session_directory / "from-ai" / "pending";
            std::string enumerate_error;
            const auto files = pending_request_files(pending_directory, enumerate_error);
            if (!enumerate_error.empty()) {
                std::cerr << "Unable to inspect pending requests: " << enumerate_error << '\n';
                continue;
            }
            std::size_t patch_count = 0U;
            std::size_t other_count = 0U;
            for (const auto& file : files) {
                bool read_ok = false;
                std::string read_error;
                const std::string raw = read_file_bounded(file, config.value().reader.max_request_bytes, read_ok, read_error);
                if (!read_ok) { ++other_count; continue; }
                const auto classification = classify_pending_request(raw, workspace.project_id());
                if (classification.type == PendingRequestClassification::Type::Patch) ++patch_count;
                else ++other_count;
            }
            if (patch_count == 1U) {
                std::cout << "Next: review the pending patch, then run /approve.\n";
            } else if (patch_count > 1U) {
                std::cout << "Next: choose one patch with /approve <filename>.\n";
            } else if (other_count > 0U) {
                std::cout << "Pending items need inspection. Run /status and inspect from-ai/pending.\n";
            } else {
                auto ready = aipa::TaskPlanStore::ready_tasks(session_directory, workspace.active_session_id());
                if (!ready) std::cerr << "Unable to read task plan: " << ready.error().message << '\n';
                else if (!ready.value().empty()) {
                    std::cout << "Next ready task: " << ready.value().front().id << " — " << ready.value().front().title << '\n'
                              << "Start it with /plan start " << ready.value().front().id << ".\n";
                } else {
                    std::cout << "No ready task. Add or unblock work with /plan, or send a new question with /go.\n";
                }
            }
            continue;
        }
        if (command == "status" || command == "history") {
            std::vector<std::string> args{"aipa", "exchange", command,
                "--root", project.value().path().string()};
            std::vector<char*> arg_pointers; for (auto& item : args) arg_pointers.push_back(item.data());
            (void)command_exchange(static_cast<int>(arg_pointers.size()), arg_pointers.data());
            continue;
        }
        if (command == "scan") {
            std::vector<std::string> args{"aipa", "scan", "--root", project.value().path().string()};
            std::vector<char*> arg_pointers; for (auto& item : args) arg_pointers.push_back(item.data());
            (void)command_scan(static_cast<int>(arg_pointers.size()), arg_pointers.data());
            (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "project scan", "Project index refreshed.");
            continue;
        }
        if (command == "prepare") {
            std::vector<std::string> args{"aipa", "exchange", "prepare", "--preset", "overview",
                "--root", project.value().path().string()};
            std::vector<char*> arg_pointers; for (auto& item : args) arg_pointers.push_back(item.data());
            const int result = command_exchange(static_cast<int>(arg_pointers.size()), arg_pointers.data());
            (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "prepare bundle",
                "Context preparation exit code: " + std::to_string(result) + ".");
            continue;
        }
        std::cerr << "Unknown AIPA command. Use /help. Ordinary text is saved as a task note.\n";
    }

    (void)aipa::ConversationJournal::append_event(session_directory, "AIPA", "chat ended", "Terminal input ended; conversation saved.");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        auto project = aipa::ProjectRoot::discover(std::filesystem::current_path());
        if (project) {
            char executable[] = "aipa";
            char chat_command[] = "chat";
            char* chat_argv[] = {executable, chat_command};
            return command_chat(2, chat_argv);
        }
        std::cout << "No AIPA project found in this directory or its parents.\n"
                  << "For a new project, run: aipa init --chat\n"
                  << "For an existing project, run: cd <project> && aipa\n";
        return 0;
    }
    const std::string_view command{argv[1]};
    if (command == "--version" || command == "-v") {
        std::cout << aipa::core::runtime_version << '\n';
        return 0;
    }
    if (command == "--help" || command == "-h" || command == "help") {
        print_usage(std::cout);
        return 0;
    }
    if (command == "executor") return aipa::command_executor(argc, argv);
    if (command == "init") return command_init(argc, argv);
    if (command == "info") return command_project_action(argc, argv, false);
    if (command == "config") return command_project_action(argc, argv, true);
    if (command == "scan") return command_scan(argc, argv);
    if (command == "request") return command_request(argc, argv);
    if (command == "fs") return command_fs(argc, argv);
    if (command == "patch") return command_patch(argc, argv);
    if (command == "exchange") return command_exchange(argc, argv);
    if (command == "chat") return command_chat(argc, argv);
    if (command == "context") {
        if (argc < 3 || std::string_view{argv[2]} != "build") {
            std::cerr << "Expected: aipa context build [options]\n";
            return 2;
        }
        return command_context_build(argc, argv);
    }
    std::cerr << "Unknown command: " << command << '\n';
    print_usage(std::cerr);
    return 2;
}
