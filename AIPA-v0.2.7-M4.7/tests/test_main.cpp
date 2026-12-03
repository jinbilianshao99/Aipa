#include "aipa/core/error.hpp"
#include "aipa/core/result.hpp"
#include "aipa/project/project_config.hpp"
#include "aipa/project/project_root.hpp"
#include "aipa/index/hash.hpp"
#include "aipa/index/project_index_store.hpp"
#include "aipa/scanner/scanner.hpp"
#include "aipa/context/markdown_exporter.hpp"
#include "aipa/context/context_builder.hpp"
#include "aipa/application/context_service.hpp"
#include "aipa/application/read_service.hpp"
#include "aipa/application/patch_service.hpp"
#include "aipa/application/scan_service.hpp"
#include "aipa/application/conversation_journal.hpp"
#include "aipa/application/task_state_store.hpp"
#include "aipa/application/task_plan_store.hpp"
#include "aipa/protocol/request_parser.hpp"
#include "aipa/protocol/patch_request_parser.hpp"
#include "aipa/protocol/task_plan_request.hpp"
#include "aipa/protocol/request_validator.hpp"
#include "aipa/protocol/json_value.hpp"
#include "aipa/reader/safe_file_reader.hpp"
#include "aipa/response/response_builder.hpp"
#include "aipa/response/response_store.hpp"
#include "aipa/exchange/exchange_workspace.hpp"
#include "aipa/performance/bounded_executor.hpp"

#include <chrono>
#include <atomic>
#include <thread>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(const bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "[FAIL] " << message << '\n';
    } else {
        std::cout << "[PASS] " << message << '\n';
    }
}

fs::path make_temp_dir() {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::temp_directory_path() /
        ("aipa-m2-test-" + std::to_string(ticks));
    fs::create_directories(path);
    return path;
}

void test_result_types() {
    aipa::Result<int> ok{42};
    check(ok.has_value() && ok.value() == 42, "Result<T> stores a value");

    aipa::Result<int> failed{aipa::Error{aipa::ErrorCode::InvalidArgument, "bad input"}};
    check(!failed.has_value() && failed.error().code == aipa::ErrorCode::InvalidArgument,
          "Result<T> stores an error");

    aipa::Result<void> void_ok = aipa::success();
    check(void_ok.has_value(), "Result<void> represents success");
}

void test_project_lifecycle() {
    const fs::path root = make_temp_dir();

    auto initialized = aipa::ProjectRoot::initialize(root, "M0 Test Project");
    check(initialized.has_value(), "ProjectRoot initializes an existing directory");
    if (!initialized) {
        fs::remove_all(root);
        return;
    }

    check(fs::is_regular_file(root / "aipa.toml"), "Initialization creates aipa.toml");
    check(fs::is_directory(root / ".aipa" / "index"), "Initialization creates metadata directories");
    check(fs::is_directory(root / ".aipa" / "transactions"), "Initialization creates transaction directory");

    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    check(config.has_value(), "Generated TOML configuration parses successfully");
    if (config) {
        check(config.value().name == "M0 Test Project", "Project name survives TOML round trip");
        check(config.value().writer.require_confirmation, "Safe writer defaults require confirmation");
        check(!config.value().writer.allow_delete, "Safe writer defaults disable deletion");
    }

    // The internal M0 TOML subset parser supports multi-line string arrays.
    {
        std::ifstream input(root / "aipa.toml");
        const std::string original((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
        const std::string single_line = "directories = [\".git\", \".aipa\", \"build\", \"cmake-build-*\", \"node_modules\", \"dist\", \".cache\"]";
        const std::string multi_line = "directories = [\n  \".git\", \".aipa\",\n  \"build\", \"cmake-build-*\",\n  \"node_modules\", \"dist\", \".cache\",\n]";
        std::string modified = original;
        const std::size_t position = modified.find(single_line);
        check(position != std::string::npos, "Generated config contains the expected ignore array");
        if (position != std::string::npos) {
            modified.replace(position, single_line.size(), multi_line);
            std::ofstream output(root / "aipa.toml", std::ios::trunc);
            output << modified;
        }
    }
    auto multiline_config = aipa::ProjectConfig::load(root / "aipa.toml");
    check(multiline_config.has_value(), "Configuration parser accepts multi-line string arrays");
    if (multiline_config) {
        check(multiline_config.value().scanner.ignore.directories.size() == 7U,
              "Multi-line ignore array preserves all entries");
    }

    const fs::path nested = root / "src" / "module";
    fs::create_directories(nested);
    auto discovered = aipa::ProjectRoot::discover(nested);
    check(discovered.has_value(), "ProjectRoot discovers config from a nested directory");

    auto duplicate = aipa::ProjectRoot::initialize(root, "Duplicate");
    check(!duplicate.has_value() && duplicate.error().code == aipa::ErrorCode::ProjectAlreadyInitialized,
          "Initialization refuses to overwrite an existing project config");

    auto safe_path = initialized.value().resolve_relative("src/module/file.cpp", false);
    check(safe_path.has_value(), "ProjectRoot accepts a contained relative path");

    auto traversal = initialized.value().resolve_relative("../outside.txt", false);
    check(!traversal.has_value() && traversal.error().code == aipa::ErrorCode::PathOutsideProject,
          "ProjectRoot rejects parent-directory traversal");

    const fs::path external = root.parent_path() / (root.filename().string() + "-external");
    {
        std::ofstream output(external);
        output << "external";
    }
    std::error_code symlink_error;
    fs::create_symlink(external, root / "escape-link", symlink_error);
    if (!symlink_error) {
        auto symlink = initialized.value().resolve_relative("escape-link", true);
        check(!symlink.has_value() && symlink.error().code == aipa::ErrorCode::SymlinkNotAllowed,
              "ProjectRoot rejects symlink path components");
    } else {
        std::cout << "[SKIP] Symlink test unavailable: " << symlink_error.message() << '\n';
    }

    fs::remove(external);
    fs::remove_all(root);
}


void write_text(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_sha256() {
    check(aipa::sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "SHA-256 matches the empty-string test vector");
    check(aipa::sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "SHA-256 matches the abc test vector");
    check(aipa::sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "SHA-256 matches a multi-block NIST test vector");
}

void test_project_scanner_and_exports() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Scanner Test");
    check(initialized.has_value(), "Scanner fixture project initializes");
    if (!initialized) {
        fs::remove_all(root);
        return;
    }

    write_text(root / "src" / "main.cpp", "#include <iostream>\nint main() {\n    return 0;\n}\n");
    write_text(root / "README.md", "# Demo\n\nHello.\n");
    write_text(root / "docs" / "guide.md", "line one\nline two");
    write_text(root / ".hidden.txt", "hidden\n");
    write_text(root / ".env", "TOKEN=secret\n");
    write_text(root / "server.pem", "PRIVATE KEY\n");
    write_text(root / "build" / "generated.cpp", "int generated;\n");
    write_text(root / "generated" / "ignored.txt", "ignored\n");
    write_text(root / "drop.tmp", "ignored by gitignore\n");
    write_text(root / "keep.tmp", "explicitly included\n");
    write_text(root / "nested" / "cache" / "ignored.txt", "cache\n");
    write_text(root / ".gitignore", "generated/\n*.tmp\n!keep.tmp\n**/cache/\n");
    write_text(root / "bom.txt", std::string("\xEF\xBB\xBFhello\n", 9U));
    write_text(root / "legacy.txt", std::string("\xFF\xFE", 2U));
    write_text(root / "large.txt", std::string(128U, 'x'));
    {
        const std::string binary{"A\0B\xFF", 4U};
        write_text(root / "asset.bin", binary);
    }
    const fs::path external = root.parent_path() / (root.filename().string() + "-symlink-target.txt");
    write_text(external, "outside project\n");
    std::error_code symlink_error;
    fs::create_symlink(external, root / "external-link.txt", symlink_error);

    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    check(config.has_value(), "Scanner fixture config loads");
    if (!config) {
        fs::remove_all(root);
        return;
    }
    config.value().scanner.max_file_size = 64U;

    auto index = aipa::ProjectScanner::scan(initialized.value(), config.value());
    check(index.has_value(), "ProjectScanner scans a project");
    if (!index) {
        fs::remove_all(root);
        return;
    }

    const auto find_file = [&](const std::string& path) -> const aipa::FileEntry* {
        for (const auto& file : index.value().files) {
            if (file.relative_path == path) return &file;
        }
        return nullptr;
    };

    const auto* main_file = find_file("src/main.cpp");
    check(main_file != nullptr, "Scanner indexes C++ source files");
    if (main_file != nullptr) {
        check(main_file->kind == aipa::FileKind::Source, "C++ source extension is classified");
        check(main_file->is_text && main_file->line_count == 4U, "Text file line count is calculated");
        check(main_file->sha256.size() == 64U, "Text file receives a SHA-256 hash");
    }

    const auto* guide = find_file("docs/guide.md");
    check(guide != nullptr && guide->line_count == 2U,
          "Line counting handles a final line without a trailing newline");
    const auto* binary = find_file("asset.bin");
    check(binary != nullptr && binary->status == aipa::ScanStatus::Binary && !binary->is_text,
          "NUL-containing file is classified as binary");
    const auto* large = find_file("large.txt");
    check(large != nullptr && large->status == aipa::ScanStatus::TooLarge,
          "Files exceeding max_file_size are indexed without content hashing");
    const auto* bom = find_file("bom.txt");
    check(bom != nullptr && bom->encoding == "UTF-8-BOM" && bom->line_count == 1U,
          "UTF-8 BOM is detected and line counts exclude the BOM");
    const auto* legacy = find_file("legacy.txt");
    check(legacy != nullptr && legacy->status == aipa::ScanStatus::UnsupportedEncoding,
          "Invalid UTF-8 text is marked as unsupported encoding");
    check(find_file(".env") == nullptr && find_file("server.pem") == nullptr,
          "Sensitive files are excluded from the index");
    check(find_file(".hidden.txt") == nullptr,
          "Hidden files are excluded by default");
    check(find_file("build/generated.cpp") == nullptr,
          "Default build directories are excluded");
    check(find_file("generated/ignored.txt") == nullptr,
          "Root .gitignore directory rule is applied");
    check(find_file("drop.tmp") == nullptr && find_file("keep.tmp") != nullptr,
          "Root .gitignore negation can re-include a file");
    check(find_file("nested/cache/ignored.txt") == nullptr,
          "Git-style double-star directory rules match nested directories");
    check(find_file("external-link.txt") == nullptr,
          "Scanner excludes symbolic links without reading their targets");
    check(find_file(".aipa/index/project-index.json") == nullptr,
          "AIPA metadata directory is always excluded");

    check(index.value().statistics.text_files >= 3U, "Scan statistics count text files");
    check(index.value().statistics.binary_files == 1U, "Scan statistics count binary files");
    check(index.value().statistics.too_large_files >= 1U, "Scan statistics count oversized files");

    const fs::path metadata = initialized.value().metadata_path();
    auto json = aipa::ProjectIndexStore::save_json(index.value(), metadata / "index" / "project-index.json");
    check(json.has_value() && fs::is_regular_file(metadata / "index" / "project-index.json"),
          "Project index is exported as JSON");
    if (json) {
        std::ifstream json_input(metadata / "index" / "project-index.json");
        const std::string json_text((std::istreambuf_iterator<char>(json_input)),
                                    std::istreambuf_iterator<char>());
        check(json_text.find(root.string()) == std::string::npos,
              "Machine-readable project index does not store the absolute local project path");
    }
    auto map = aipa::MarkdownExporter::write_project_map(index.value(), metadata / "exports" / "project-map.md");
    check(map.has_value() && fs::is_regular_file(metadata / "exports" / "project-map.md"),
          "Project map is exported as Markdown");
    if (map) {
        std::ifstream map_input(metadata / "exports" / "project-map.md");
        const std::string map_text((std::istreambuf_iterator<char>(map_input)),
                                   std::istreambuf_iterator<char>());
        check(map_text.find(root.string()) == std::string::npos,
              "AI-facing project map does not expose the absolute local project path");
    }
    auto list = aipa::MarkdownExporter::write_file_list(index.value(), metadata / "exports" / "file-list.md");
    check(list.has_value() && fs::is_regular_file(metadata / "exports" / "file-list.md"),
          "File list is exported as Markdown");

    fs::remove_all(root);
    fs::remove(external);
}


std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
}

void test_context_builder() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Context Test Project");
    check(initialized.has_value(), "Context fixture project initializes");
    if (!initialized) {
        fs::remove_all(root);
        return;
    }

    write_text(root / "README.md", "# Context fixture\nProject overview.\n");
    write_text(root / "src" / "main.cpp", "#include <iostream>\nint main() {\n    return 0;\n}\n");
    std::string large_source;
    for (int i = 1; i <= 90; ++i) {
        large_source += "// source line " + std::to_string(i) + " with enough text to exercise splitting\n";
    }
    write_text(root / "src" / "large.cpp", large_source);
    write_text(root / "docs" / "guide.md", "Documentation only.\n");

    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    check(config.has_value(), "Context fixture config loads");
    if (!config) {
        fs::remove_all(root);
        return;
    }

    auto scan = aipa::ScanService::execute(initialized.value(), config.value());
    check(scan.has_value(), "Context fixture project scans before context generation");
    if (!scan) {
        fs::remove_all(root);
        return;
    }

    aipa::ContextBuildOptions source_options;
    source_options.preset = aipa::ContextPreset::Source;
    source_options.max_total_bytes = 30'000U;
    source_options.chunk_bytes = 1'800U;
    source_options.max_file_bytes = 100'000U;
    source_options.include_line_numbers = true;
    source_options.include_hash = true;

    auto source_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, source_options);
    check(source_context.has_value(), "Source preset produces a context bundle");
    if (source_context) {
        check(source_context.value().parts.size() > 1U,
              "Large source file is split into multiple context Markdown parts");
        check(source_context.value().included_files == 2U,
              "Source preset includes source and excludes documentation");
        check(fs::is_regular_file(source_context.value().manifest_file),
              "Context bundle writes a manifest.json");
        bool saw_numbered_code = false;
        bool all_parts_within_limit = true;
        for (const auto& part : source_context.value().parts) {
            const fs::path part_path = source_context.value().bundle_directory / part.filename;
            const std::string markdown = read_text(part_path);
            if (markdown.find("0001 | #include") != std::string::npos ||
                markdown.find("0001 | // source line") != std::string::npos) {
                saw_numbered_code = true;
            }
            if (part.size_bytes > source_options.chunk_bytes) all_parts_within_limit = false;
        }
        check(saw_numbered_code, "Context source snippets contain stable one-based line numbers");
        check(all_parts_within_limit, "Every generated Markdown part respects chunk_bytes");
        check(source_context.value().total_markdown_bytes <= source_options.max_total_bytes,
              "Combined Markdown parts respect max_total_bytes");
        if (!source_context.value().parts.empty()) {
            const std::string first_part = read_text(
                source_context.value().bundle_directory / source_context.value().parts.front().filename);
            check(first_part.find(root.string()) == std::string::npos,
                  "AI-facing context Markdown does not expose the absolute local project path");
        }
    }

    aipa::ContextBuildOptions file_options;
    file_options.preset.reset();
    file_options.files = {"README.md"};
    file_options.max_total_bytes = 10'000U;
    file_options.chunk_bytes = 5'000U;
    file_options.max_file_bytes = 100'000U;
    auto selected_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, file_options);
    check(selected_context.has_value() && selected_context.value().included_files == 1U,
          "Explicit --file-style selection includes only the requested file");

    aipa::ContextBuildOptions directory_options;
    directory_options.preset.reset();
    directory_options.directories = {"src"};
    directory_options.max_total_bytes = 30'000U;
    directory_options.chunk_bytes = 3'000U;
    directory_options.max_file_bytes = 100'000U;
    auto directory_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, directory_options);
    check(directory_context.has_value() && directory_context.value().included_files == 2U,
          "Directory selector recursively includes files below the requested directory");

    aipa::ContextBuildOptions trailing_directory_options = directory_options;
    trailing_directory_options.directories = {"src/"};
    auto trailing_directory_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, trailing_directory_options);
    check(trailing_directory_context.has_value() && trailing_directory_context.value().included_files == 2U,
          "Directory selector accepts a trailing slash");

    aipa::ContextBuildOptions kind_options;
    kind_options.preset.reset();
    kind_options.kinds = {aipa::FileKind::Documentation};
    kind_options.max_total_bytes = 10'000U;
    kind_options.chunk_bytes = 5'000U;
    kind_options.max_file_bytes = 100'000U;
    auto kind_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, kind_options);
    check(kind_context.has_value() && kind_context.value().included_files == 2U,
          "File-kind selector can export documentation files");

    aipa::ContextBuildOptions small_file_limit = source_options;
    small_file_limit.max_file_bytes = 100U;
    auto limited_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, small_file_limit);
    check(limited_context.has_value() && limited_context.value().skipped_files.size() == 1U,
          "Per-file byte limit skips oversized context files without truncating them");

    aipa::ContextBuildOptions small_total_limit = source_options;
    small_total_limit.max_total_bytes = 2'000U;
    small_total_limit.chunk_bytes = 1'800U;
    auto budget_limited = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, small_total_limit);
    check(budget_limited.has_value() &&
              budget_limited.value().total_markdown_bytes <= small_total_limit.max_total_bytes &&
              !budget_limited.value().skipped_files.empty(),
          "Combined byte budget stops export explicitly and records omitted content");

    aipa::ContextBuildOptions unsafe_options = file_options;
    unsafe_options.files = {"../outside.txt"};
    auto unsafe_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, unsafe_options);
    check(!unsafe_context.has_value() && unsafe_context.error().code == aipa::ErrorCode::PathOutsideProject,
          "Context selectors reject parent-directory traversal");

    aipa::ContextBuildOptions absolute_options = file_options;
    absolute_options.files = {(root / "README.md").string()};
    auto absolute_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, absolute_options);
    check(!absolute_context.has_value() && absolute_context.error().code == aipa::ErrorCode::PathOutsideProject,
          "Context selectors reject absolute filesystem paths");

    aipa::ContextBuildOptions overview_options;
    overview_options.preset = aipa::ContextPreset::Overview;
    overview_options.max_total_bytes = 16'000U;
    overview_options.chunk_bytes = 8'000U;
    overview_options.max_file_bytes = 100'000U;
    auto overview = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, overview_options);
    check(overview.has_value(), "Overview preset produces project metadata context");
    if (overview) {
        bool contains_inventory = false;
        bool embeds_source = false;
        for (const auto& part : overview.value().parts) {
            const std::string markdown = read_text(overview.value().bundle_directory / part.filename);
            if (markdown.find("## File Inventory") != std::string::npos) contains_inventory = true;
            if (markdown.find("#include <iostream>") != std::string::npos) embeds_source = true;
        }
        check(contains_inventory, "Overview preset includes the project file inventory");
        check(!embeds_source, "Overview preset does not embed source code contents");
    }

    aipa::ContextBuildOptions instruction_options = overview_options;
    instruction_options.include_instructions = true;
    instruction_options.chunk_bytes = 12'000U;
    auto instruction_bundle = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, instruction_options);
    check(instruction_bundle.has_value() &&
              instruction_bundle.value().instructions_filename == "aipa-instructions.md",
          "Context bundle can include a dedicated AIPA protocol instruction file");
    if (instruction_bundle) {
        const std::string instructions = read_text(
            instruction_bundle.value().bundle_directory / instruction_bundle.value().instructions_filename);
        check(instructions.find(scan.value().index.project_id) != std::string::npos &&
                  instructions.find("```aipa-request") != std::string::npos &&
                  instructions.find("```aipa-patch") != std::string::npos &&
                  instructions.find("expected_sha256") != std::string::npos,
              "AIPA instructions contain read and safe patch protocol templates with project identity");
        check(instruction_bundle.value().total_markdown_bytes <= instruction_options.max_total_bytes &&
                  instruction_bundle.value().instructions_size_bytes == instructions.size(),
              "AIPA instructions are included in the context total-byte accounting");
        const std::string manifest = read_text(instruction_bundle.value().manifest_file);
        auto parsed_manifest = aipa::parse_json(manifest);
        check(parsed_manifest.has_value() && manifest.find("aipa-instructions.md") != std::string::npos,
              "Context manifest remains valid JSON and records the companion instructions file");
    }
    aipa::ContextBuildOptions small_instruction_chunk = overview_options;
    small_instruction_chunk.include_instructions = true;
    small_instruction_chunk.chunk_bytes = 1'000U;
    auto rejected_instruction_chunk = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, small_instruction_chunk);
    check(!rejected_instruction_chunk && rejected_instruction_chunk.error().code == aipa::ErrorCode::OutputBudgetExceeded,
          "ContextBuilder refuses to emit an instructions file larger than the configured chunk budget");

    // A stale index must not be used as the source of a new AI context.
    write_text(root / "src" / "main.cpp", "int main() { return 42; }\n");
    auto stale_context = aipa::ContextBuilder::execute(
        initialized.value(), scan.value().index, source_options);
    check(!stale_context.has_value() && stale_context.error().code == aipa::ErrorCode::HashMismatch,
          "Context builder rejects content changed since the index was created");

    // ContextService refreshes the index before building, so it can handle normal edits.
    auto refreshed = aipa::ContextService::execute(initialized.value(), config.value(), file_options);
    check(refreshed.has_value(), "ContextService refreshes the M1 index before building a bundle");

    if (refreshed) {
        const fs::path external_file = root.parent_path() /
            (root.filename().string() + "-context-external.txt");
        write_text(external_file, "must not be read through a symlink\n");
        const fs::path source_file = root / "src" / "main.cpp";
        const fs::path saved_source = root / "src" / "main.cpp.saved";
        std::error_code rename_error;
        fs::rename(source_file, saved_source, rename_error);
        std::error_code symlink_error;
        if (!rename_error) fs::create_symlink(external_file, source_file, symlink_error);
        if (!rename_error && !symlink_error) {
            auto symlink_context = aipa::ContextBuilder::execute(
                initialized.value(), refreshed.value().scan.index, source_options);
            check(!symlink_context.has_value() &&
                      symlink_context.error().code == aipa::ErrorCode::SymlinkNotAllowed,
                  "Context reader refuses a source file replaced by a symbolic link");
            fs::remove(source_file);
            fs::rename(saved_source, source_file);
        } else {
            std::cout << "[SKIP] Context source symlink test unavailable\n";
            if (!rename_error && fs::exists(saved_source)) fs::rename(saved_source, source_file);
        }
        fs::remove(external_file);

        const fs::path contexts_dir = root / ".aipa" / "contexts";
        const fs::path saved_contexts = root / ".aipa" / "contexts.saved";
        const fs::path external_contexts = root.parent_path() /
            (root.filename().string() + "-external-contexts");
        fs::remove_all(external_contexts);
        fs::create_directory(external_contexts);
        std::error_code contexts_rename_error;
        fs::rename(contexts_dir, saved_contexts, contexts_rename_error);
        std::error_code contexts_link_error;
        if (!contexts_rename_error) fs::create_directory_symlink(external_contexts, contexts_dir, contexts_link_error);
        if (!contexts_rename_error && !contexts_link_error) {
            auto output_symlink_context = aipa::ContextBuilder::execute(
                initialized.value(), refreshed.value().scan.index, overview_options);
            check(!output_symlink_context.has_value() && fs::is_empty(external_contexts),
                  "Context writer refuses a symbolic-link output directory");
            fs::remove(contexts_dir);
            fs::rename(saved_contexts, contexts_dir);
        } else {
            std::cout << "[SKIP] Context output symlink test unavailable\n";
            if (!contexts_rename_error && fs::exists(saved_contexts)) fs::rename(saved_contexts, contexts_dir);
        }
        fs::remove_all(external_contexts);
    }

    fs::remove_all(root);
}

void test_invalid_config() {
    const fs::path root = make_temp_dir();
    const fs::path config_path = root / "aipa.toml";
    {
        std::ofstream output(config_path);
        output << "[project]\nname = 123\n";
    }
    auto config = aipa::ProjectConfig::load(config_path);
    check(!config.has_value() && config.error().code == aipa::ErrorCode::InvalidConfig,
          "Configuration loader rejects fields with incorrect types");

    {
        std::ofstream output(config_path, std::ios::trunc);
        output << "[project]\nname = \"Valid name\"\nversion = 1\nroot = \".\"\nunknown_option = true\n";
    }
    auto unknown = aipa::ProjectConfig::load(config_path);
    check(!unknown.has_value() && unknown.error().code == aipa::ErrorCode::InvalidConfig,
          "Configuration loader rejects unknown keys instead of silently ignoring typos");

    {
        std::ofstream output(config_path, std::ios::trunc);
        output << "[project]\nname = \"Legacy M3 project\"\nversion = 1\nroot = \".\"\n"
                  "[reader]\nmax_total_read_bytes = 10485760\n";
    }
    auto legacy = aipa::ProjectConfig::load(config_path);
    check(legacy.has_value() && legacy.value().reader.max_total_read_bytes == 10'485'760U &&
          legacy.value().reader.workers == 2U && legacy.value().exchange.root == ".aipa/chat-exchange",
          "M0-M3 config files without M3.1 keys remain valid and receive the new defaults");

    {
        std::ofstream output(config_path, std::ios::trunc);
        output << "[project]\nname = \"Invalid workers\"\nversion = 1\nroot = \".\"\n"
                  "[reader]\nworkers = 5\n";
    }
    auto invalid_workers = aipa::ProjectConfig::load(config_path);
    check(!invalid_workers.has_value() && invalid_workers.error().code == aipa::ErrorCode::InvalidConfig,
          "Configuration loader rejects worker counts above the supported bound");
    fs::remove_all(root);
}


void test_json_and_protocol_parser() {
    const std::string json = R"JSON({
      "protocol": "AIPA/1",
      "kind": "read",
      "request_id": "read-001",
      "project_id": "aipa-test-project",
      "budget": {"max_output_bytes": 12000},
      "files": [
        {
          "path": "src/main.cpp",
          "expected_sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
          "ranges": [{"start_line": 1, "end_line": 10}, {"start_line": 20, "end_line": 30}]
        }
      ]
    })JSON";
    const std::string markdown = "Please inspect the following source range.\n\n```aipa-request\n" + json + "\n```\n";
    auto parsed = aipa::ReadRequestParser::parse_markdown(markdown);
    check(parsed.has_value(), "Protocol parser extracts aipa-request JSON from surrounding Markdown");
    if (parsed) {
        check(parsed.value().request_id == "read-001" && parsed.value().files.size() == 1U,
              "Protocol parser maps request identity and file list");
        check(parsed.value().files.front().ranges.size() == 2U &&
                  parsed.value().files.front().ranges[1].start_line == 20U,
              "Protocol parser preserves multiple one-based ranges");
        check(parsed.value().budget.max_output_bytes == 12000U,
              "Protocol parser reads an optional output budget");
    }

    const std::string tilde = "~~~aipa-request\n" + json + "\n~~~\n";
    check(aipa::ReadRequestParser::parse_markdown(tilde).has_value(),
          "Protocol parser supports tilde-fenced request blocks");

    const std::string surrounding = "```json\n{\\\"example\\\":true}\n```\n" + markdown;
    check(aipa::ReadRequestParser::parse_markdown(surrounding).has_value(),
          "Protocol parser ignores unrelated fenced code blocks");

    const std::string duplicate_blocks = markdown + "\n" + markdown;
    check(!aipa::ReadRequestParser::parse_markdown(duplicate_blocks).has_value(),
          "Protocol parser rejects multiple aipa-request blocks");
    check(!aipa::ReadRequestParser::parse_markdown("```aipa-request\n{bad json}\n```").has_value(),
          "Protocol parser rejects malformed JSON");
    check(!aipa::parse_json(R"({"x":1,"x":2})").has_value(),
          "JSON parser rejects duplicate object keys");
    check(!aipa::parse_json(R"({"x":1,})").has_value(),
          "JSON parser rejects trailing commas");
    check(!aipa::parse_json(std::string("{\"x\":\"") + static_cast<char>(0xFF) + "\"}").has_value(),
          "JSON parser rejects invalid UTF-8");
    check(!aipa::ReadRequestParser::parse_json(R"({"protocol":"AIPA/1","kind":"read","request_id":"x","project_id":"p","files":[],"typo":true})").has_value(),
          "Request parser rejects unknown protocol fields");
    check(!aipa::ReadRequestParser::parse_json(R"({"protocol":"AIPA/1","kind":"read","request_id":"x","project_id":"p","files":[{"path":"x","ranges":[{"start_line":1,"end_line":2,}]}]})").has_value(),
          "Request parser rejects malformed nested range objects");
}

void test_read_request_validation() {
    aipa::ProjectConfig config = aipa::ProjectConfig::defaults("Validator test");
    aipa::ProjectIndex index;
    index.project_id = "aipa-validator-project";
    aipa::ReadRequest request;
    request.protocol = "AIPA/1";
    request.kind = "read";
    request.request_id = "read-001";
    request.project_id = index.project_id;
    request.files.push_back(aipa::ReadFileRequest{"src/main.cpp", std::nullopt, {{1, 5}, {8, 10}}});

    check(aipa::ReadRequestValidator::validate(request, config, index).has_value(),
          "Request validator accepts a well-formed request with sorted non-overlapping ranges");

    auto invalid = request;
    invalid.protocol = "AIPA/2";
    auto version_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!version_result && version_result.error().code == aipa::ErrorCode::UnsupportedProtocolVersion,
          "Request validator rejects unsupported protocol versions");

    invalid = request;
    invalid.project_id = "another-project";
    auto project_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!project_result && project_result.error().code == aipa::ErrorCode::ProjectIdMismatch,
          "Request validator rejects a project ID mismatch");

    invalid = request;
    invalid.request_id = "../escape";
    auto id_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!id_result && id_result.error().code == aipa::ErrorCode::InvalidRequestId,
          "Request validator rejects path-like request IDs");

    invalid = request;
    invalid.request_id = ".hidden-response";
    auto hidden_id_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!hidden_id_result && hidden_id_result.error().code == aipa::ErrorCode::InvalidRequestId,
          "Request validator rejects hidden or dot-prefixed response identifiers");

    invalid = request;
    invalid.files.front().path = "../../etc/passwd";
    auto traversal_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!traversal_result && traversal_result.error().code == aipa::ErrorCode::PathOutsideProject,
          "Request validator rejects parent-directory traversal");

    invalid = request;
    invalid.files.front().path = ".aipa/backups/secret.txt";
    auto metadata_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!metadata_result && metadata_result.error().code == aipa::ErrorCode::FileExcluded,
          "Request validator denies access to AIPA internal metadata");

    invalid = request;
    invalid.files.front().ranges = {{1, 10}, {10, 20}};
    auto overlap_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!overlap_result && overlap_result.error().code == aipa::ErrorCode::InvalidRange,
          "Request validator rejects overlapping ranges");

    invalid = request;
    invalid.files.front().ranges = {{5, 4}};
    auto range_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!range_result && range_result.error().code == aipa::ErrorCode::InvalidRange,
          "Request validator rejects reversed ranges");

    invalid = request;
    invalid.files.push_back(request.files.front());
    auto duplicate_file_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!duplicate_file_result && duplicate_file_result.error().code == aipa::ErrorCode::InvalidProtocol,
          "Request validator rejects duplicate file entries");

    invalid = request;
    config.reader.max_total_lines = 3U;
    auto total_lines_result = aipa::ReadRequestValidator::validate(invalid, config, index);
    check(!total_lines_result && total_lines_result.error().code == aipa::ErrorCode::InvalidProtocol,
          "Request validator enforces the total requested line limit");
}

void test_read_service_end_to_end() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "M3 Read Test");
    check(initialized.has_value(), "M3 read fixture project initializes");
    if (!initialized) {
        fs::remove_all(root);
        return;
    }

    const std::string source = "#include <iostream>\nint first() { return 1; }\nint second() { return 2; }\nint main() { return first() + second(); }\n";
    write_text(root / "src" / "main.cpp", source);
    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    check(config.has_value(), "M3 read fixture configuration loads");
    if (!config) {
        fs::remove_all(root);
        return;
    }
    config.value().reader.max_output_bytes = 20'000U;
    config.value().reader.max_chunk_bytes = 2'000U;
    config.value().reader.max_file_bytes = 100'000U;
    config.value().reader.max_total_read_bytes = 200'000U;

    auto scan = aipa::ScanService::execute(initialized.value(), config.value());
    check(scan.has_value(), "M3 read fixture is indexed before request execution");
    if (!scan) {
        fs::remove_all(root);
        return;
    }
    const auto index_it = std::find_if(scan.value().index.files.begin(), scan.value().index.files.end(),
        [](const aipa::FileEntry& entry) { return entry.relative_path == "src/main.cpp"; });
    check(index_it != scan.value().index.files.end(), "M3 fixture source appears in the project index");
    if (index_it == scan.value().index.files.end()) {
        fs::remove_all(root);
        return;
    }

    aipa::ReadRequest request;
    request.protocol = "AIPA/1";
    request.kind = "read";
    request.request_id = "read-e2e-001";
    request.project_id = scan.value().index.project_id;
    request.files.push_back(aipa::ReadFileRequest{
        "src/main.cpp", index_it->sha256, {{2, 3}, {4, 4}}
    });

    const std::string raw_request = "Please read the relevant implementation.\n```aipa-request\n{\"protocol\":\"AIPA/1\",\"kind\":\"read\",\"request_id\":\"read-e2e-001\",\"project_id\":\"" +
        request.project_id + "\",\"files\":[{\"path\":\"src/main.cpp\",\"expected_sha256\":\"" + index_it->sha256 +
        "\",\"ranges\":[{\"start_line\":2,\"end_line\":3},{\"start_line\":4,\"end_line\":4}]}]}\n```\n";

    auto parsed = aipa::ReadRequestParser::parse_markdown(raw_request);
    check(parsed.has_value(), "End-to-end AI Markdown request parses successfully");
    if (!parsed) {
        fs::remove_all(root);
        return;
    }
    auto validated = aipa::ReadService::validate(parsed.value(), config.value(), scan.value().index);
    check(validated.has_value(), "End-to-end request passes protocol and project validation");

    auto executed = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        parsed.value(), raw_request, aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(executed.has_value(), "ReadService executes a valid multi-range request");
    if (executed) {
        check(executed.value().execution.status == "SUCCESS" &&
                  executed.value().execution.successful_files == 1U &&
                  executed.value().execution.returned_lines == 3U,
              "ReadService returns the requested line count and success state");
        check(fs::is_regular_file(executed.value().response_directory / "request.md"),
              "Response bundle preserves the original AI request");
        check(fs::is_regular_file(executed.value().response_directory / "summary.md"),
              "Response bundle contains a Markdown summary");
        check(fs::is_regular_file(executed.value().response_directory / "manifest.json"),
              "Response bundle contains a machine-readable manifest");

        std::ifstream manifest_input(executed.value().response_directory / "manifest.json");
        const std::string manifest((std::istreambuf_iterator<char>(manifest_input)), std::istreambuf_iterator<char>());
        auto manifest_json = aipa::parse_json(manifest);
        check(manifest_json.has_value(), "Response manifest is valid JSON");

        bool found_second_line = false;
        bool found_first_line = false;
        for (const auto& item : fs::directory_iterator(executed.value().response_directory)) {
            if (item.path().filename().string().starts_with("response-") && item.path().extension() == ".md") {
                std::ifstream part_input(item.path());
                const std::string text((std::istreambuf_iterator<char>(part_input)), std::istreambuf_iterator<char>());
                if (text.find("0002 | int first()") != std::string::npos) found_second_line = true;
                if (text.find("0004 | int main()") != std::string::npos) found_first_line = true;
            }
        }
        check(found_second_line && found_first_line,
              "Response Markdown preserves original one-based source line numbers");

        auto repeated = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
            parsed.value(), raw_request, aipa::ReadExecutionOptions{10'000U, 1'500U});
        check(repeated.has_value() && repeated.value().already_executed,
              "Identical request ID and content reuse the existing response bundle");

        const std::string changed_request = raw_request + "\nAdditional explanatory text.\n";
        auto duplicate = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
            parsed.value(), changed_request, aipa::ReadExecutionOptions{10'000U, 1'500U});
        check(!duplicate && duplicate.error().code == aipa::ErrorCode::DuplicateRequestId,
              "Reusing a request ID with different input content is rejected");
    }

    auto bad_hash_request = request;
    bad_hash_request.request_id = "read-e2e-bad-hash";
    bad_hash_request.files.front().expected_sha256 = std::string(64U, '0');
    const std::string bad_hash_raw = "```aipa-request\n{\"request_id\":\"read-e2e-bad-hash\"}\n```";
    auto bad_hash = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        bad_hash_request, bad_hash_raw, aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(bad_hash.has_value() && bad_hash.value().execution.status == "FAILED" &&
              bad_hash.value().execution.files.front().status == "HASH_MISMATCH",
          "ReadService refuses a file whose current SHA-256 differs from AI expected_sha256");

    auto missing_request = request;
    missing_request.request_id = "read-e2e-missing";
    missing_request.files.front().path = "src/not-indexed.cpp";
    missing_request.files.front().expected_sha256.reset();
    auto missing = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        missing_request, "request missing file", aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(missing.has_value() && missing.value().execution.files.front().status == "FILE_NOT_INDEXED",
          "ReadService reports unindexed files without opening arbitrary project paths");

    auto partial_request = request;
    partial_request.request_id = "read-e2e-partial";
    partial_request.files.push_back(aipa::ReadFileRequest{"src/not-indexed.cpp", std::nullopt, {{1U, 1U}}});
    auto partial = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        partial_request, "request with one indexed and one missing file", aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(partial.has_value() && partial.value().execution.status == "PARTIAL" &&
              partial.value().execution.successful_files == 1U && partial.value().execution.failed_files == 1U,
          "ReadService preserves successful file content when another requested file fails");

    auto out_of_range_request = request;
    out_of_range_request.request_id = "read-e2e-out-of-range";
    out_of_range_request.files.front().ranges = {{1U, 999U}};
    auto out_of_range = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        out_of_range_request, "request with an out-of-file line range", aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(out_of_range.has_value() && out_of_range.value().execution.files.front().status == "INVALID_RANGE",
          "ReadService rejects end_line values beyond the current file snapshot");

    auto ai_budget_request = request;
    ai_budget_request.request_id = "read-e2e-ai-budget";
    ai_budget_request.budget.max_output_bytes = 700U;
    const std::string ai_budget_raw = raw_request + "\nAI budget test\n";
    auto ai_budget = aipa::ReadService::execute(initialized.value(), config.value(), scan.value().index,
        ai_budget_request, ai_budget_raw, aipa::ReadExecutionOptions{10'000U, 1'500U});
    check(!ai_budget && ai_budget.error().code == aipa::ErrorCode::OutputBudgetExceeded,
          "AI-supplied max_output_bytes can tighten but never exceed the effective local response budget");

    auto tiny_budget = aipa::ResponseBuilder::build(request.request_id.empty()
        ? aipa::ReadExecutionResult{} : (executed ? executed.value().execution : aipa::ReadExecutionResult{}), 256U, 64U);
    check(!tiny_budget && tiny_budget.error().code == aipa::ErrorCode::OutputBudgetExceeded,
          "ResponseBuilder rejects an output budget too small for a complete response");

    aipa::ReadExecutionResult markdown_escape_result;
    markdown_escape_result.request_id = "read-markdown-escape";
    markdown_escape_result.project_id = "aipa-test-project";
    markdown_escape_result.status = "FAILED";
    markdown_escape_result.requested_files = 1U;
    markdown_escape_result.failed_files = 1U;
    markdown_escape_result.files.push_back(aipa::ReadFileResult{
        "src/a|b`c.cpp", "FILE_NOT_FOUND", "A | B ` C", {}, 0U, 0U, {}
    });
    auto escaped_markdown = aipa::ResponseBuilder::build(markdown_escape_result, 4'000U, 8'000U);
    check(escaped_markdown.has_value() &&
              escaped_markdown.value().summary_markdown.find("src/a\\|b\\`c\\.cpp") != std::string::npos,
          "Response summary escapes special characters in AI-supplied file paths");

    auto oversized_summary_result = markdown_escape_result;
    oversized_summary_result.files.front().path = "src/" + std::string(3'000U, 'x') + ".cpp";
    auto oversized_summary = aipa::ResponseBuilder::build(oversized_summary_result, 2'000U, 8'000U);
    check(!oversized_summary && oversized_summary.error().code == aipa::ErrorCode::OutputBudgetExceeded,
          "ResponseBuilder enforces the chunk byte limit for summary.md as well as source chunks");

    aipa::ReadExecutionResult chunk_result;
    chunk_result.request_id = "read-response-chunking";
    chunk_result.project_id = "aipa-test-project";
    chunk_result.status = "SUCCESS";
    chunk_result.requested_files = 1U;
    chunk_result.successful_files = 1U;
    aipa::ReadFileResult chunk_file;
    chunk_file.path = "src/many.cpp";
    chunk_file.status = "SUCCESS";
    chunk_file.sha256 = std::string(64U, 'a');
    chunk_file.file_line_count = 120U;
    aipa::ReadRangeContent chunk_range;
    chunk_range.requested_range = {1U, 120U};
    for (std::uint64_t line = 1U; line <= 120U; ++line) {
        chunk_range.lines.push_back(line == 5U ? "const char* fence = \"```\";" :
            "int generated_line_" + std::to_string(line) + " = " + std::string(60U, 'x') + ";");
    }
    chunk_file.ranges.push_back(std::move(chunk_range));
    chunk_result.files.push_back(std::move(chunk_file));
    chunk_result.returned_lines = 120U;
    auto chunked_response = aipa::ResponseBuilder::build(chunk_result, 4'000U, 40'000U);
    bool all_response_chunks_bounded = chunked_response.has_value() && !chunked_response.value().response_parts.empty();
    if (chunked_response) {
        for (const auto& part : chunked_response.value().response_parts) {
            if (part.size() > 4'000U) all_response_chunks_bounded = false;
        }
        check(chunked_response.value().response_parts.size() > 1U,
              "ResponseBuilder splits large source ranges into multiple Markdown parts");
        check(chunked_response.value().response_parts.front().find("~~~cpp\n") != std::string::npos,
              "ResponseBuilder chooses a safe adaptive fence when source contains triple backticks");
    }
    check(all_response_chunks_bounded,
          "Every generated response part stays within max_chunk_bytes");

    // Exercise the total raw-read limit against a stale index and a file that grew
    // after indexing: the reader must cap the actual snapshot read, not trust the old size.
    write_text(root / "src" / "growing.cpp", "int x;\n");
    auto growth_scan = aipa::ScanService::execute(initialized.value(), config.value());
    const aipa::FileEntry* growth_entry = nullptr;
    if (growth_scan) {
        const auto found = std::find_if(growth_scan.value().index.files.begin(), growth_scan.value().index.files.end(),
            [](const aipa::FileEntry& entry) { return entry.relative_path == "src/growing.cpp"; });
        if (found != growth_scan.value().index.files.end()) growth_entry = &*found;
    }
    check(growth_entry != nullptr,
          "Growth-race fixture is indexed before its file changes");
    if (growth_entry != nullptr) {
        write_text(root / "src" / "growing.cpp", std::string(2'000U, 'x') + "\n");
        auto limited_config = config.value();
        limited_config.reader.max_total_read_bytes = 64U;
        aipa::ReadRequest growth_request;
        growth_request.protocol = "AIPA/1";
        growth_request.kind = "read";
        growth_request.request_id = "read-total-budget-growth";
        growth_request.project_id = growth_scan.value().index.project_id;
        growth_request.files.push_back(aipa::ReadFileRequest{"src/growing.cpp", std::nullopt, {{1U, 1U}}});
        auto growth_result = aipa::ReadService::execute(initialized.value(), limited_config,
            growth_scan.value().index, growth_request, "growth budget fixture");
        check(growth_result.has_value() && growth_result.value().execution.files.front().status == "READ_BUDGET_EXCEEDED",
              "ReadService enforces the total raw-read budget even if a file grows after indexing");
    }

    // Verify the descriptor-relative reader refuses a path swapped to a symlink after scanning.
    const fs::path external = root.parent_path() / (root.filename().string() + "-m3-outside.txt");
    write_text(external, "must not leak\n");
    const fs::path source_path = root / "src" / "main.cpp";
    const fs::path saved_path = root / "src" / "main.cpp.saved";
    std::error_code rename_error;
    fs::rename(source_path, saved_path, rename_error);
    std::error_code link_error;
    if (!rename_error) fs::create_symlink(external, source_path, link_error);
    if (!rename_error && !link_error) {
        auto symlink_read = aipa::SafeFileReader::read(initialized.value(), *index_it, 100'000U);
        check(!symlink_read && symlink_read.error().code == aipa::ErrorCode::SymlinkNotAllowed,
              "SafeFileReader refuses a source path replaced with a symbolic link");
        fs::remove(source_path);
        fs::rename(saved_path, source_path);
    } else {
        std::cout << "[SKIP] M3 symlink test unavailable\n";
        if (!rename_error && fs::exists(saved_path)) fs::rename(saved_path, source_path);
    }
    fs::remove(external);

    fs::remove_all(root);
}


void test_bounded_executor() {
    std::atomic<unsigned int> active{0U};
    std::atomic<unsigned int> peak{0U};
    std::vector<std::size_t> output(80U, static_cast<std::size_t>(-1));
    aipa::BoundedExecutor::parallel_for(output.size(), 4U, [&](const std::size_t index) {
        const unsigned int now = active.fetch_add(1U) + 1U;
        unsigned int observed = peak.load();
        while (now > observed && !peak.compare_exchange_weak(observed, now)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        output[index] = index;
        active.fetch_sub(1U);
    });
    const bool ordered = std::all_of(output.begin(), output.end(), [index = std::size_t{0}](const std::size_t) mutable {
        return index++ < 80U;
    });
    bool exact_order = ordered;
    for (std::size_t i = 0; i < output.size(); ++i) exact_order = exact_order && output[i] == i;
    check(exact_order, "BoundedExecutor stores results by stable input index");
    check(peak.load() <= 4U && peak.load() >= 2U, "BoundedExecutor uses concurrency without exceeding its configured worker bound");

    std::vector<std::size_t> serial(12U, 0U);
    aipa::BoundedExecutor::parallel_for(serial.size(), 1U, [&](const std::size_t index) { serial[index] = index + 1U; });
    check(serial.front() == 1U && serial.back() == 12U, "BoundedExecutor worker=1 remains a deterministic serial mode");
}

void test_exchange_workspace_and_atomic_packages() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Exchange Integration");
    check(initialized.has_value(), "Exchange fixture project initializes");
    if (!initialized) { fs::remove_all(root); return; }
    auto config_result = aipa::ProjectConfig::load(root / "aipa.toml");
    check(config_result.has_value(), "Exchange fixture project configuration loads");
    if (!config_result) { fs::remove_all(root); return; }
    auto config = config_result.value();
    check(config.exchange.enabled && config.exchange.root == ".aipa/chat-exchange" &&
          config.reader.workers == 2U && config.reader.max_total_read_bytes == 16'777'216U,
          "M3.1 defaults enable exchange and configure bounded read workers and a 16 MiB snapshot budget");

    auto workspace_result = aipa::ExchangeWorkspace::initialize(initialized.value(), config, "aipa-exchange-test");
    check(workspace_result.has_value(), "ExchangeWorkspace initializes its single chat-exchange root");
    if (!workspace_result) { fs::remove_all(root); return; }
    auto workspace = std::move(workspace_result).value();
    check(fs::is_regular_file(workspace.path() / "workspace.json") &&
          fs::is_directory(workspace.path() / "sessions"),
          "ExchangeWorkspace writes versioned workspace metadata and a sessions directory");

    auto new_session = workspace.create_session("M3.1 integration");
    check(new_session.has_value(), "ExchangeWorkspace creates and activates a session");
    if (!new_session) { fs::remove_all(root); return; }
    const auto session_dir = workspace.session_path(new_session.value().session_id);
    check(fs::is_directory(session_dir / "to-ai" / "current") &&
          fs::is_directory(session_dir / "to-ai" / "history") &&
          fs::is_directory(session_dir / "from-ai" / "pending") &&
          fs::is_directory(session_dir / "from-ai" / "processed"),
          "Exchange session creates the two-way upload and inbox directory structure");

    auto status = workspace.status();
    check(status.has_value() && status.value().pending_requests == 0U && !status.value().has_current_bundle,
          "Exchange status reads session metadata without a project rescan");
    auto sessions = workspace.list_sessions();
    check(sessions.has_value() && sessions.value().size() == 1U,
          "Exchange session list reads the persisted session index");

    const fs::path source_a = root / "source-a.md";
    const fs::path source_b = root / "source-b.md";
    write_text(source_a, "# First bundle\n\nInitial project context.\n");
    write_text(source_b, "# Second bundle\n\nFresh source response.\n");

    std::vector<std::pair<fs::path, std::string>> first_files{{source_a, "overview.md"}};
    auto first = aipa::ExchangePackageBuilder::publish(workspace, new_session.value(), first_files,
        "initial_context", workspace.project_id());
    check(first.has_value(), "ExchangePackageBuilder atomically publishes the first current bundle");
    check(first && fs::is_regular_file(first.value() / "00-README.md") &&
          fs::is_regular_file(first.value() / "overview.md") &&
          fs::is_regular_file(first.value() / "manifest.json"),
          "Initial upload package contains README, content and integrity manifest");

    auto updated_session = workspace.active_session();
    check(updated_session.has_value() && updated_session.value().current_turn == "turn-0001" &&
          updated_session.value().next_turn == 2U,
          "Successful package publication advances the turn counter atomically");
    if (updated_session) {
        std::vector<std::pair<fs::path, std::string>> second_files{{source_b, "response-001.md"}};
        auto second = aipa::ExchangePackageBuilder::publish(workspace, updated_session.value(), second_files,
            "read_response", workspace.project_id(), "exchange-read-001");
        check(second.has_value(), "ExchangePackageBuilder publishes the next response turn");
        check(second && fs::is_regular_file(second.value() / "response-001.md") &&
              !fs::exists(second.value() / "overview.md"),
              "The new current package contains only the new turn and no stale files");
        check(fs::is_regular_file(session_dir / "to-ai" / "history" / "turn-0001" / "overview.md"),
              "Previous current package is archived as an immutable history turn");

        const fs::path current_bundle = session_dir / "to-ai" / "current";
        const fs::path oversized = root / "oversized.md";
        write_text(oversized, std::string(static_cast<std::size_t>(config.exchange.max_bundle_bytes + 1U), 'x'));
        auto rejected = aipa::ExchangePackageBuilder::publish(workspace, updated_session.value(),
            {{oversized, "oversized.md"}}, "read_response", workspace.project_id(), "oversized-request");
        check(!rejected.has_value(), "Oversized package is rejected before touching the published current bundle");
        check(fs::is_regular_file(current_bundle / "response-001.md") &&
              !fs::exists(session_dir / "to-ai" / "history" / "turn-0002"),
              "Failed staging publication preserves current and does not create a false history turn");
        std::ifstream manifest_input(current_bundle / "manifest.json");
        const std::string manifest_text((std::istreambuf_iterator<char>(manifest_input)),
                                        std::istreambuf_iterator<char>());
        check(manifest_text.find("\"max_bundle_bytes\"") != std::string::npos,
              "Exchange manifest records its effective package size limit");
    }

    auto reopened = aipa::ExchangeWorkspace::open(initialized.value(), config);
    check(reopened.has_value(), "Exchange workspace can be reopened from persisted metadata");
    if (reopened) {
        check(reopened.value().active_session_id() == new_session.value().session_id,
              "Active session pointer survives reopening the workspace");
    }

    // A symlink substituted for the exchange root must never be followed.
    const fs::path outside = root.parent_path() / (root.filename().string() + "-exchange-outside");
    fs::create_directories(outside);
    std::error_code link_error;
    fs::create_directory_symlink(outside, root / ".aipa" / "linked-exchange", link_error);
    if (!link_error) {
        auto unsafe_config = config;
        unsafe_config.exchange.root = ".aipa/linked-exchange";
        auto unsafe = aipa::ExchangeWorkspace::open(initialized.value(), unsafe_config);
        check(!unsafe.has_value(), "ExchangeWorkspace refuses symlinked workspace directory components");
    } else {
        std::cout << "[SKIP] Exchange symlink test unavailable: " << link_error.message() << '\n';
    }
    fs::remove_all(outside);
    fs::remove_all(root);
}


void test_patch_fault_injection_and_recovery(const std::string_view fault_point,
                                             const bool externally_modify_target) {
#if defined(AIPA_BUILD_TESTING)
    using FaultPoint = aipa::PatchService::TestFaultPoint;
    using FaultAction = aipa::PatchService::TestFaultAction;

    FaultPoint point = FaultPoint::after_journal;
    if (fault_point == "after_backup") point = FaultPoint::after_backup;
    else if (fault_point == "after_first_commit") point = FaultPoint::after_first_commit;
    else if (fault_point == "before_commit_marker") point = FaultPoint::before_commit_marker;
    else if (fault_point == "before_result_publish") point = FaultPoint::before_result_publish;
    else if (!fault_point.empty() && fault_point != "after_journal") return;

    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Patch Fault Injection Test");
    check(initialized.has_value(), "Fault-injection fixture project initializes");
    if (!initialized) { fs::remove_all(root); return; }

    const std::string original = "int main() {\n    return 0;\n}\n";
    const std::string patched = "int main() {\n return 1;\n}\n";
    const std::string external = "int main() {\n    return 9;\n}\n";
    write_text(root / "src" / "main.cpp", original);
    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    auto scan = config ? aipa::ScanService::execute(initialized.value(), config.value())
                       : aipa::Result<aipa::ScanReport>{config.error()};
    check(config.has_value() && scan.has_value(), "Fault-injection fixture is indexed");
    if (!config || !scan) { fs::remove_all(root); return; }

    const std::string patch_id = "fault-" + std::string(to_string(point));
    const std::string request_text =
        "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"" + patch_id + "\","
        "\"project_id\":\"" + scan.value().index.project_id + "\","
        "\"operations\":[{\"op\":\"replace\",\"path\":\"src/main.cpp\","
        "\"expected_sha256\":\"" + aipa::sha256(original) + "\","
        "\"expected_text\":\"return 0;\",\"replacement\":\"return 1;\"}]}";
    auto request = aipa::PatchRequestParser::parse_json(request_text);
    check(request.has_value(), "Fault-injection patch request parses");
    if (!request) { fs::remove_all(root); return; }

    aipa::PatchService::TestFaultInjection injection;
    injection.point = point;
    injection.action = externally_modify_target
        ? FaultAction::externally_modify_target : FaultAction::interrupt;
    injection.externally_modified_content = external;
    const auto configured = aipa::PatchService::set_test_fault_injection(injection);
    check(configured == aipa::ErrorCode::InternalError, "Fault injection is armed for a test build");

    auto applied = aipa::PatchService::apply(initialized.value(), config.value(), scan.value().index,
                                             request.value(), request_text, true);
    check(!applied.has_value(), "Injected fault interrupts patch apply");

    const fs::path journal = root / ".aipa" / "transactions" / (patch_id + ".txn");
    const fs::path shadow = root / "src" / (".aipa-test-tmp-" + patch_id + "-0001");
    const fs::path backup = root / ".aipa" / "backups" / patch_id / "0001.before";
    const fs::path transaction_backup = root / ".aipa" / "transactions" / patch_id / "0001.before";
    check(fs::is_regular_file(journal), "Journal is present for " + std::string(to_string(point)));
    check(!fs::exists(shadow),
          "Injected fault leaves no staged file in the target directory");
    const bool transaction_backup_expected =
        point == FaultPoint::after_backup || point == FaultPoint::after_first_commit ||
        point == FaultPoint::before_commit_marker || point == FaultPoint::before_result_publish;
    check(fs::is_regular_file(transaction_backup) == transaction_backup_expected,
          "Transaction rollback backup presence matches the fault stage");
    check(fs::is_regular_file(backup) == transaction_backup_expected,
          "Permanent backup presence matches the fault stage");

    const std::string target_before_recovery = read_text(root / "src" / "main.cpp");
    const bool patched_expected =
        point == FaultPoint::after_first_commit || point == FaultPoint::before_commit_marker ||
        point == FaultPoint::before_result_publish;
    if (externally_modify_target) {
        check(target_before_recovery == external,
              "Fault hook performs an independent external modification");
    } else {
        check((target_before_recovery.find("return 1;") != std::string::npos) == patched_expected,
              "Target content matches the injected fault stage");
    }

    auto recovered = aipa::PatchService::recover(initialized.value(), config.value(), patch_id);
    if (externally_modify_target) {
        check(!recovered.has_value() &&
                  recovered.error().code == aipa::ErrorCode::TransactionRecoveryRequired,
              "Recovery reports recovery_required for an externally modified target");
        check(read_text(root / "src" / "main.cpp") == external,
              "Recovery does not overwrite the externally modified target");
    } else if (point == FaultPoint::before_commit_marker ||
               point == FaultPoint::before_result_publish) {
        check(recovered.has_value() && recovered.value() == 0U,
              "Recovery treats a committed transaction as already complete");
        check(read_text(root / "src" / "main.cpp").find("return 1;") != std::string::npos,
              "Committed target content is preserved by recovery");
    } else {
        check(recovered.has_value() && recovered.value() == 1U,
              "Recovery rolls back an interrupted transaction");
        check(read_text(root / "src" / "main.cpp").find("return 0;") != std::string::npos,
              "Recovery restores the original target content");
        check(!fs::exists(shadow), "Recovery removes the staged shadow file");
        check(fs::exists(journal), "Recovery preserves the journal history");
    }
    aipa::PatchService::clear_test_fault_injection();
    fs::remove_all(root);
#else
    (void)fault_point;
    (void)externally_modify_target;
#endif
}

void test_patch_protocol_and_transactional_writer() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Patch Test");
    check(initialized.has_value(), "Patch fixture project initializes");
    if (!initialized) { fs::remove_all(root); return; }

    const std::string original = "int main() {\n    return 0;\n}\n";
    write_text(root / "src" / "main.cpp", original);
    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    auto scan = config ? aipa::ScanService::execute(initialized.value(), config.value())
                       : aipa::Result<aipa::ScanReport>{config.error()};
    check(scan.has_value(), "Patch fixture project is indexed");
    if (!scan) { fs::remove_all(root); return; }

    const std::string request_text =
        "```aipa-patch\n"
        "{\n"
        "  \"protocol\": \"AIPA/1\",\n"
        "  \"kind\": \"patch\",\n"
        "  \"patch_id\": \"patch-test-001\",\n"
        "  \"project_id\": \"" + scan.value().index.project_id + "\",\n"
        "  \"summary\": \"Change the return value\",\n"
        "  \"operations\": [\n"
        "    {\"op\": \"replace\", \"path\": \"src/main.cpp\", \"expected_sha256\": \"" +
        aipa::sha256(original) + "\", \"expected_text\": \"return 0;\", \"replacement\": \"return 1;\"}\n"
        "  ]\n"
        "}\n"
        "```\n";

    auto parsed = aipa::PatchRequestParser::parse_markdown(request_text);
    check(parsed.has_value(), "Patch parser extracts aipa-patch fenced JSON");
    if (!parsed) { fs::remove_all(root); return; }
    const auto unterminated = aipa::PatchRequestParser::parse_markdown(
        "```aipa-patch\n{\"protocol\":\"AIPA/1\"}\n");
    check(!unterminated && unterminated.error().code == aipa::ErrorCode::InvalidProtocol,
          "Patch parser rejects an unterminated aipa-patch fence");
    const std::string unsupported_operation =
        "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"patch-bad-001\",\"project_id\":\"" +
        scan.value().index.project_id + "\",\"operations\":[{\"op\":\"delete\",\"path\":\"src/main.cpp\"}]}";
    auto unsupported = aipa::PatchRequestParser::parse_json(unsupported_operation);
    check(!unsupported && unsupported.error().code == aipa::ErrorCode::InvalidProtocol,
          "Patch parser rejects unsupported delete operations");
    const std::string unknown_field =
        "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"patch-bad-002\",\"project_id\":\"" +
        scan.value().index.project_id + "\",\"extra\":true,\"operations\":[{\"op\":\"create_file\",\"path\":\"src/new.txt\",\"expected_absent\":true,\"content\":\"x\"}]}";
    auto unknown = aipa::PatchRequestParser::parse_json(unknown_field);
    check(!unknown && unknown.error().code == aipa::ErrorCode::InvalidProtocol,
          "Patch parser rejects unknown fields rather than silently ignoring them");
    const std::string write_file_protocol =
        "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"write-parse-001\",\"project_id\":\"" +
        scan.value().index.project_id +
        "\",\"operations\":[{\"op\":\"write_file\",\"path\":\"src/main.cpp\",\"expected_sha256\":\"" +
        aipa::sha256(original) + "\",\"content\":\"new full content\"}]}";
    auto write_file_parsed = aipa::PatchRequestParser::parse_json(write_file_protocol);
    check(write_file_parsed.has_value() &&
              write_file_parsed.value().operations.front().kind == aipa::PatchOperationKind::WriteFile,
          "Patch parser accepts full-file write proposals with a SHA-256 precondition");
    auto plan = aipa::PatchService::prepare(initialized.value(), config.value(), scan.value().index,
                                            parsed.value(), request_text);
    check(plan.has_value(), "Patch service validates exact replacement against SHA-256 and expected text");
    if (plan) {
        check(plan.value().files.size() == 1U && plan.value().files.front().after_content.find("return 1;") != std::string::npos,
              "Patch preview contains the proposed replacement");
        check(plan.value().diff.find("return 0;") != std::string::npos && plan.value().diff.find("return 1;") != std::string::npos,
              "Patch preview diff shows old and new content");
    }

    auto no_confirmation = aipa::PatchService::apply(initialized.value(), config.value(), scan.value().index,
        parsed.value(), request_text, false);
    check(!no_confirmation && no_confirmation.error().code == aipa::ErrorCode::ConfirmationRequired,
          "Patch writer refuses to modify files without explicit confirmation");

    auto applied = aipa::PatchService::apply(initialized.value(), config.value(), scan.value().index,
        parsed.value(), request_text, true);
    check(applied.has_value(), "Patch writer applies a confirmed, hash-guarded replacement");
    if (applied) {
        std::ifstream input(root / "src" / "main.cpp", std::ios::binary);
        const std::string changed((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        check(changed.find("return 1;") != std::string::npos && changed.find("return 0;") == std::string::npos,
              "Patch writer atomically publishes the expected new content");
        check(fs::is_regular_file(root / ".aipa" / "backups" / "patch-test-001" / "0001.before"),
              "Patch writer preserves the original file in the backup directory");
        check(fs::is_regular_file(applied.value().archive_directory / "preview.diff") &&
              fs::is_regular_file(applied.value().archive_directory / "apply-result.md"),
              "Patch writer archives the diff and a machine/human-readable apply result");
    }

    // A new file operation is allowed only when explicitly marked expected_absent.
    auto refreshed = aipa::ScanService::execute(initialized.value(), config.value());
    check(refreshed.has_value(), "Project index refreshes after a patch");
    if (refreshed) {
        fs::create_directories(root / "include");
        aipa::PatchRequest create;
        create.protocol = "AIPA/1";
        create.kind = "patch";
        create.patch_id = "patch-create-001";
        create.project_id = refreshed.value().index.project_id;
        create.summary = "Add a new header";
        aipa::PatchOperation operation;
        operation.kind = aipa::PatchOperationKind::CreateFile;
        operation.path = "include/generated.hpp";
        operation.content = "#pragma once\n\nint generated_value();\n";
        create.operations.push_back(operation);
        const std::string create_raw = "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"patch-create-001\",\"project_id\":\"" +
            create.project_id + "\",\"operations\":[{\"op\":\"create_file\",\"path\":\"include/generated.hpp\",\"expected_absent\":true,\"content\":\"#pragma once\\n\\nint generated_value();\\n\"}]}";
        auto created = aipa::PatchService::apply(initialized.value(), config.value(), refreshed.value().index,
            create, create_raw, true);
        check(created.has_value() && fs::is_regular_file(root / "include" / "generated.hpp"),
              "Patch writer supports safe creation of a new project file");
    }

    // New M4.7 operations allow a single reviewed transaction to create nested
    // directories, create files under them, and atomically rewrite full files.
    auto directory_scan = aipa::ScanService::execute(initialized.value(), config.value());
    if (directory_scan) {
        const std::string directory_raw =
            "{\"protocol\":\"AIPA/1\",\"kind\":\"patch\",\"patch_id\":\"patch-dir-001\",\"project_id\":\"" +
            directory_scan.value().index.project_id +
            "\",\"operations\":["
            "{\"op\":\"create_directory\",\"path\":\"generated/deep/api\",\"expected_absent\":true},"
            "{\"op\":\"create_file\",\"path\":\"generated/deep/api/client.hpp\",\"expected_absent\":true,\"content\":\"#pragma once\\n\"}]}";
        auto directory_request = aipa::PatchRequestParser::parse_json(directory_raw);
        check(directory_request.has_value(),
              "Patch parser accepts create_directory and create_file in one proposal");
        if (directory_request) {
            auto directory_plan = aipa::PatchService::prepare(initialized.value(), config.value(),
                directory_scan.value().index, directory_request.value(), directory_raw);
            check(directory_plan.has_value() && directory_plan.value().files.size() == 4U,
                  "Directory planning expands missing nested parents before file creation");
            auto directory_applied = aipa::PatchService::apply(initialized.value(), config.value(),
                directory_scan.value().index, directory_request.value(), directory_raw, true);
            check(directory_applied.has_value() &&
                      fs::is_directory(root / "generated" / "deep" / "api") &&
                      fs::is_regular_file(root / "generated" / "deep" / "api" / "client.hpp"),
                  "Patch writer atomically creates nested directories and a file inside them");
        }

        const fs::path outside_directory = root.parent_path() / (root.filename().string() + "-outside-dir");
        fs::create_directories(outside_directory);
        std::error_code link_error;
        fs::create_directory_symlink(outside_directory, root / "unsafe-dir", link_error);
        if (!link_error) {
            aipa::PatchRequest symlink_directory;
            symlink_directory.protocol = "AIPA/1";
            symlink_directory.kind = "patch";
            symlink_directory.patch_id = "patch-dir-symlink-001";
            symlink_directory.project_id = directory_scan.value().index.project_id;
            aipa::PatchOperation mkdir_through_link;
            mkdir_through_link.kind = aipa::PatchOperationKind::CreateDirectory;
            mkdir_through_link.path = "unsafe-dir/child";
            symlink_directory.operations.push_back(mkdir_through_link);
            auto rejected_directory = aipa::PatchService::prepare(initialized.value(), config.value(),
                directory_scan.value().index, symlink_directory, "symlink-directory-test");
            check(!rejected_directory.has_value(),
                  "Patch writer refuses directory creation through a symbolic-link parent");
            check(!fs::exists(outside_directory / "child"),
                  "Rejected directory creation never touches a symbolic-link target");
        }
        fs::remove_all(outside_directory);

        const std::string before_rewrite = read_text(root / "src" / "main.cpp");
        auto rewrite_scan = aipa::ScanService::execute(initialized.value(), config.value());
        if (rewrite_scan) {
            aipa::PatchRequest rewrite;
            rewrite.protocol = "AIPA/1";
            rewrite.kind = "patch";
            rewrite.patch_id = "patch-write-file-001";
            rewrite.project_id = rewrite_scan.value().index.project_id;
            aipa::PatchOperation write_file;
            write_file.kind = aipa::PatchOperationKind::WriteFile;
            write_file.path = "src/main.cpp";
            write_file.expected_sha256 = aipa::sha256(before_rewrite);
            write_file.content = "int main() {\n    return 42;\n}\n";
            rewrite.operations.push_back(write_file);
            const std::string rewrite_raw = "write-file-full-content-test";
            auto rewritten = aipa::PatchService::apply(initialized.value(), config.value(),
                rewrite_scan.value().index, rewrite, rewrite_raw, true);
            check(rewritten.has_value() && read_text(root / "src" / "main.cpp") == write_file.content,
                  "write_file replaces the full existing UTF-8 file with an exact SHA-256 precondition");
            check(fs::is_regular_file(root / ".aipa" / "backups" / "patch-write-file-001" / "0001.before"),
                  "write_file retains a rollback backup of the previous content");
        }
    }

    // insert_after applies only to a unique exact anchor and is hash guarded.
    write_text(root / "src" / "insert.cpp", "int first = 1;\nint last = 2;\n");
    auto insertion_scan = aipa::ScanService::execute(initialized.value(), config.value());
    if (insertion_scan) {
        const std::string insertion_source = "int first = 1;\nint last = 2;\n";
        aipa::PatchRequest insertion_request;
        insertion_request.protocol = "AIPA/1";
        insertion_request.kind = "patch";
        insertion_request.patch_id = "patch-insert-001";
        insertion_request.project_id = insertion_scan.value().index.project_id;
        aipa::PatchOperation insertion;
        insertion.kind = aipa::PatchOperationKind::InsertAfter;
        insertion.path = "src/insert.cpp";
        insertion.expected_sha256 = aipa::sha256(insertion_source);
        insertion.anchor = "int first = 1;\n";
        insertion.content = "int middle = 10;\n";
        insertion_request.operations.push_back(insertion);
        const std::string insertion_raw = "unique-anchor-insertion";
        auto insertion_applied = aipa::PatchService::apply(initialized.value(), config.value(),
            insertion_scan.value().index, insertion_request, insertion_raw, true);
        const std::string inserted = read_text(root / "src" / "insert.cpp");
        check(insertion_applied.has_value() && inserted.find("int middle = 10;") != std::string::npos,
              "Patch writer applies an insertion after a unique, hash-guarded anchor");
    }

    // Creating secret-like or explicitly excluded files is rejected.
    auto secret_scan = aipa::ScanService::execute(initialized.value(), config.value());
    if (secret_scan) {
        aipa::PatchRequest secret;
        secret.protocol = "AIPA/1";
        secret.kind = "patch";
        secret.patch_id = "patch-secret-001";
        secret.project_id = secret_scan.value().index.project_id;
        aipa::PatchOperation create_secret;
        create_secret.kind = aipa::PatchOperationKind::CreateFile;
        create_secret.path = "src/credentials.json";
        create_secret.content = "{}\n";
        secret.operations.push_back(create_secret);
        auto secret_result = aipa::PatchService::prepare(initialized.value(), config.value(),
            secret_scan.value().index, secret, "secret-create-request");
        check(!secret_result && secret_result.error().code == aipa::ErrorCode::FileExcluded,
              "Patch writer refuses to create sensitive credential-like files");
    }

    // Ambiguous anchors must be rejected rather than selecting an arbitrary occurrence.
    write_text(root / "src" / "ambiguous.cpp", "call();\ncall();\n");
    auto ambiguous_scan = aipa::ScanService::execute(initialized.value(), config.value());
    if (ambiguous_scan) {
        aipa::PatchRequest ambiguous;
        ambiguous.protocol = "AIPA/1";
        ambiguous.kind = "patch";
        ambiguous.patch_id = "patch-ambiguous-001";
        ambiguous.project_id = ambiguous_scan.value().index.project_id;
        aipa::PatchOperation insertion;
        insertion.kind = aipa::PatchOperationKind::InsertAfter;
        insertion.path = "src/ambiguous.cpp";
        insertion.expected_sha256 = aipa::sha256("call();\ncall();\n");
        insertion.anchor = "call();";
        insertion.content = "\n// inserted\n";
        ambiguous.operations.push_back(insertion);
        const std::string ambiguous_raw = "ambiguous-anchor-request";
        auto ambiguous_result = aipa::PatchService::prepare(initialized.value(), config.value(),
            ambiguous_scan.value().index, ambiguous, ambiguous_raw);
        check(!ambiguous_result && ambiguous_result.error().code == aipa::ErrorCode::PatchConflict,
              "Patch service rejects an anchor that appears more than once");
    }

    // Invalid/ambiguous expected content must never create a file change.
    auto stale_scan = aipa::ScanService::execute(initialized.value(), config.value());
    if (stale_scan) {
        aipa::PatchRequest stale = parsed.value();
        stale.patch_id = "patch-stale-001";
        stale.operations.front().expected_sha256 = std::string(64U, '0');
        const std::string stale_raw = "stale request";
        auto rejected = aipa::PatchService::prepare(initialized.value(), config.value(), stale_scan.value().index,
            stale, stale_raw);
        check(!rejected && rejected.error().code == aipa::ErrorCode::HashMismatch,
              "Patch service rejects stale or fabricated expected SHA-256");
    }

    auto recovered = aipa::PatchService::recover(initialized.value(), config.value());
    check(recovered.has_value(), "Patch recovery command handles a clean transaction history");
    fs::remove_all(root);
}

void test_conversation_journal() {
    const fs::path root = make_temp_dir();
    fs::create_directories(root);

    auto note = aipa::ConversationJournal::append_user_note(root,
        "Keep the public CLI stable and do not introduce a network dependency.");
    check(note.has_value(), "ConversationJournal appends persistent task notes");
    auto ai = aipa::ConversationJournal::append_event(root, "AI", "analysis message",
        "The CLI entry point is in src/main.cpp.");
    check(ai.has_value(), "ConversationJournal appends AI/AIPA journal events");

    auto notes = aipa::ConversationJournal::read_user_notes(root);
    check(notes.has_value() && notes.value().find("Keep the public CLI stable") != std::string::npos,
          "ConversationJournal reads back persistent task notes");
    auto recent = aipa::ConversationJournal::read_recent_log(root, 64U * 1024U);
    check(recent.has_value() && recent.value().find("The CLI entry point is in src/main.cpp") != std::string::npos,
          "ConversationJournal retains non-note AI analysis in recent history");
    check(recent.has_value() && recent.value().find("Keep the public CLI stable") == std::string::npos,
          "ConversationJournal avoids duplicating task notes in recent-history continuity");

    const fs::path unsafe_session = root / "unsafe-session";
    fs::create_directories(unsafe_session);
    const fs::path external = root / "external-log.md";
    {
        std::ofstream output(external);
        output << "external data must remain untouched\n";
    }
    std::error_code ec;
    fs::create_symlink(external, unsafe_session / "conversation.md", ec);
    if (!ec) {
        auto rejected = aipa::ConversationJournal::append_event(unsafe_session, "AI", "response", "must not append");
        check(!rejected.has_value(), "ConversationJournal refuses a symlinked journal file");
        std::ifstream input(external);
        const std::string external_contents((std::istreambuf_iterator<char>(input)),
                                             std::istreambuf_iterator<char>());
        check(external_contents == "external data must remain untouched\n",
              "ConversationJournal does not modify the symlink target");
    } else {
        check(false, "ConversationJournal symlink fixture can be created");
    }

    // Exercise real journal rotation and archive checksums using a single large event.
    const fs::path rotation_session = root / "rotation-session";
    fs::create_directories(rotation_session);
    std::string large_event(static_cast<std::size_t>(aipa::ConversationJournal::rotation_threshold_bytes + 512U), 'X');
    large_event.replace(large_event.size() - 24U, 24U, "ARCHIVE-END-MARKER-000001");
    auto large_append = aipa::ConversationJournal::append_event(rotation_session, "AI", "large response", large_event);
    check(large_append.has_value(), "ConversationJournal accepts a bounded event near the rotation threshold");
    auto followup_append = aipa::ConversationJournal::append_event(rotation_session, "AIPA", "follow-up", "rotation-follow-up-event");
    check(followup_append.has_value(), "ConversationJournal rotates the active log before it reaches the hard cap");
    auto archives = aipa::ConversationJournal::list_archives(rotation_session);
    check(archives.has_value() && archives.value().size() == 1U && archives.value().front().checksum_valid,
          "ConversationJournal archive is published with a valid SHA-256 sidecar");
    auto integrity = aipa::ConversationJournal::verify_integrity(rotation_session);
    check(integrity.has_value() && integrity.value().ok() && integrity.value().archive_count == 1U,
          "ConversationJournal integrity verification accepts the current log and archived checksum");
    auto recent_archived = aipa::ConversationJournal::read_recent_log(rotation_session, 2048U);
    check(recent_archived.has_value() && recent_archived.value().find("rotation-follow-up-event") != std::string::npos,
          "ConversationJournal recent log includes the current segment after rotation");
    if (archives && !archives.value().empty()) {
        std::ofstream corrupt(rotation_session / "conversation-archive" / archives.value().front().filename,
                              std::ios::app);
        corrupt << "corruption";
        corrupt.close();
        auto damaged = aipa::ConversationJournal::verify_integrity(rotation_session);
        check(damaged.has_value() && !damaged.value().ok(),
              "ConversationJournal integrity verification detects an altered archived segment");
    }
    fs::remove_all(root);
}

void test_task_state_store() {
    const fs::path root = make_temp_dir();
    fs::create_directories(root);
    const std::string session_id = "20261203-001";

    auto initialized = aipa::TaskStateStore::load_or_create(root, session_id);
    check(initialized.has_value() && initialized.value().revision == 0U &&
              fs::is_regular_file(root / "task-state.json"),
          "TaskStateStore creates a default state for a new session");
    auto goal = aipa::TaskStateStore::set_goal(root, session_id,
        "Refactor the CLI while preserving the existing read and patch protocols.");
    check(goal.has_value() && goal.value().revision == 1U,
          "TaskStateStore persists a structured task goal with a revision");
    auto constraint = aipa::TaskStateStore::add_item(root, session_id,
        aipa::TaskListField::Constraint, "No model API or network dependency.");
    auto decision = aipa::TaskStateStore::add_item(root, session_id,
        aipa::TaskListField::Decision, "Keep the human approval step for file writes.");
    auto next = aipa::TaskStateStore::add_item(root, session_id,
        aipa::TaskListField::NextAction, "Run the Manjaro GCC 16 acceptance suite.");
    auto verification = aipa::TaskStateStore::add_item(root, session_id,
        aipa::TaskListField::Verification, "Release and sanitizer CTest suites.");
    auto blocked = aipa::TaskStateStore::set_status(root, session_id, aipa::TaskStatus::Blocked);
    check(constraint.has_value() && decision.has_value() && next.has_value() && verification.has_value() && blocked.has_value(),
          "TaskStateStore records constraints, decisions, next actions, verification and status");

    auto rendered = aipa::TaskStateStore::render_markdown(root, session_id);
    check(rendered.has_value() && rendered.value().find("Structured task state") != std::string::npos &&
              rendered.value().find("No model API or network dependency") != std::string::npos,
          "TaskStateStore renders a bounded AI-readable state summary");

    auto checkpoint = aipa::TaskStateStore::create_checkpoint(root, session_id);
    check(checkpoint.has_value() && checkpoint.value() == "checkpoint-000001",
          "TaskStateStore creates a monotonically named immutable checkpoint");
    auto checkpoint_list = aipa::TaskStateStore::list_checkpoints(root, session_id);
    check(checkpoint_list.has_value() && checkpoint_list.value().size() == 1U &&
              checkpoint_list.value().front().checksum.size() == 64U,
          "TaskStateStore lists checkpoint metadata and checksums");
    auto checkpoint_state = aipa::TaskStateStore::load_checkpoint(root, session_id, "checkpoint-000001");
    check(checkpoint_state.has_value() && checkpoint_state.value().status == aipa::TaskStatus::Blocked &&
              checkpoint_state.value().next_actions.size() == 1U,
          "TaskStateStore loads a verified immutable checkpoint snapshot");

    auto completed = aipa::TaskStateStore::add_item(root, session_id,
        aipa::TaskListField::Completed, "Conversation checkpoint implementation.");
    auto reopened = aipa::TaskStateStore::set_status(root, session_id, aipa::TaskStatus::Active);
    auto checkpoint_two = aipa::TaskStateStore::create_checkpoint(root, session_id);
    check(completed.has_value() && reopened.has_value() && checkpoint_two.has_value() &&
              checkpoint_two.value() == "checkpoint-000002",
          "TaskStateStore saves subsequent revisions without overwriting prior checkpoints");
    auto old_checkpoint = aipa::TaskStateStore::load_checkpoint(root, session_id, "checkpoint-000001");
    check(old_checkpoint.has_value() && old_checkpoint.value().completed.empty() &&
              old_checkpoint.value().status == aipa::TaskStatus::Blocked,
          "Earlier task checkpoints remain unchanged after later updates");
    auto restored = aipa::TaskStateStore::restore_checkpoint(root, session_id, "checkpoint-000001");
    check(restored.has_value() && restored.value().status == aipa::TaskStatus::Blocked &&
              restored.value().completed.empty() && restored.value().revision > old_checkpoint.value().revision,
          "Restoring a checkpoint restores task metadata as a new revision");
    auto immutable_after_restore = aipa::TaskStateStore::load_checkpoint(root, session_id, "checkpoint-000001");
    check(immutable_after_restore.has_value() && immutable_after_restore.value().checksum == old_checkpoint.value().checksum,
          "Checkpoint restore never mutates the immutable snapshot itself");

    // Corrupted state must fail closed instead of being silently reset.
    {
        std::ifstream input(root / "task-state.json");
        std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto position = text.find("Refactor the CLI");
        if (position != std::string::npos) text.replace(position, std::string("Refactor the CLI").size(), "Break the CLI");
        std::ofstream output(root / "task-state.json", std::ios::trunc);
        output << text;
    }
    auto corrupted = aipa::TaskStateStore::load(root, session_id);
    check(!corrupted.has_value() && corrupted.error().message.find("checksum mismatch") != std::string::npos,
          "TaskStateStore detects modified state using its embedded SHA-256 checksum");

    const fs::path checkpoint_corruption = root / "checkpoint-corruption";
    fs::create_directories(checkpoint_corruption);
    auto checkpoint_state_init = aipa::TaskStateStore::load_or_create(checkpoint_corruption, session_id);
    auto checkpoint_state_goal = aipa::TaskStateStore::set_goal(checkpoint_corruption, session_id, "Checkpoint integrity test");
    auto checkpoint_corruption_id = aipa::TaskStateStore::create_checkpoint(checkpoint_corruption, session_id);
    check(checkpoint_state_init.has_value() && checkpoint_state_goal.has_value() && checkpoint_corruption_id.has_value(),
          "TaskStateStore prepares an isolated checkpoint-integrity fixture");
    write_text(checkpoint_corruption / "checkpoints" / "checkpoint-000001.json", "{}\n");
    auto checkpoint_corrupted = aipa::TaskStateStore::list_checkpoints(checkpoint_corruption, session_id);
    check(!checkpoint_corrupted.has_value(), "TaskStateStore detects a corrupted checkpoint during integrity enumeration");

    const fs::path unsafe = root / "unsafe";
    fs::create_directories(unsafe);
    const fs::path external = root / "external-task-state.json";
    write_text(external, "external must remain unchanged");
    std::error_code ec;
    fs::create_symlink(external, unsafe / "task-state.json", ec);
    if (!ec) {
        auto rejected = aipa::TaskStateStore::load_or_create(unsafe, session_id);
        check(!rejected.has_value() && rejected.error().code == aipa::ErrorCode::SymlinkNotAllowed,
              "TaskStateStore rejects a symlinked task-state file");
        check(read_text(external) == "external must remain unchanged",
              "TaskStateStore never modifies a symlink target");
    } else {
        check(false, "TaskStateStore symlink fixture can be created");
    }
    fs::remove_all(root);
}


void test_task_plan_store_and_parser() {
    const fs::path root = make_temp_dir();
    fs::create_directories(root);
    const std::string session_id = "20261203-046";
    auto initialized = aipa::TaskPlanStore::load_or_create(root, session_id);
    check(initialized.has_value() && initialized.value().revision == 0U &&
              fs::is_regular_file(root / "task-plan.json"),
          "TaskPlanStore initializes a per-session dependency-aware task plan");

    aipa::TaskPlanProposal proposal;
    proposal.protocol = "AIPA/1";
    proposal.kind = "plan";
    proposal.plan_id = "plan-m46-smoke-001";
    proposal.project_id = "aipa-test-project";
    proposal.summary = "Test a three-step implementation plan";
    proposal.tasks = {
        {"inspect", "Inspect current architecture", {}, "Identify extension points"},
        {"design", "Design the implementation", {"inspect"}, "Record interfaces"},
        {"implement", "Implement the change", {"design"}, "Keep the patch small"}
    };
    auto imported = aipa::TaskPlanStore::import_proposal(root, session_id, proposal);
    check(imported.has_value() && imported.value().tasks.size() == 3U && imported.value().revision == 1U,
          "TaskPlanStore atomically imports an AI-proposed plan");
    if (imported) {
        check(imported.value().tasks[0].id == "task-00001" &&
                  imported.value().tasks[1].depends_on == std::vector<std::string>{"task-00001"} &&
                  imported.value().tasks[2].depends_on == std::vector<std::string>{"task-00002"},
              "TaskPlanStore maps AI task keys to local IDs and preserves dependencies");
    }
    auto ready = aipa::TaskPlanStore::ready_tasks(root, session_id);
    check(ready.has_value() && ready.value().size() == 1U && ready.value().front().id == "task-00001",
          "TaskPlanStore exposes only dependency-ready tasks");
    auto premature = aipa::TaskPlanStore::set_status(root, session_id, "task-00002", aipa::PlannedTaskStatus::InProgress);
    check(!premature.has_value(), "TaskPlanStore refuses to start a task before its prerequisites finish");
    auto started = aipa::TaskPlanStore::set_status(root, session_id, "task-00001", aipa::PlannedTaskStatus::InProgress);
    auto finished = aipa::TaskPlanStore::set_status(root, session_id, "task-00001", aipa::PlannedTaskStatus::Done);
    auto ready_after = aipa::TaskPlanStore::ready_tasks(root, session_id);
    check(started.has_value() && finished.has_value() && ready_after.has_value() &&
              ready_after.value().size() == 1U && ready_after.value().front().id == "task-00002",
          "Completing a prerequisite unlocks the next task in the DAG");
    auto duplicate = aipa::TaskPlanStore::import_proposal(root, session_id, proposal);
    check(!duplicate.has_value() && duplicate.error().code == aipa::ErrorCode::DuplicateRequestId,
          "TaskPlanStore rejects re-import of an already imported plan ID");

    auto first = aipa::TaskPlanStore::add_task(root, session_id, "Independent task A");
    auto second = aipa::TaskPlanStore::add_task(root, session_id, "Independent task B");
    auto edge = first && second
        ? aipa::TaskPlanStore::add_dependency(root, session_id, second.value().id, first.value().id)
        : aipa::Result<aipa::TaskPlan>{aipa::Error{aipa::ErrorCode::InvalidArgument, "fixture failed"}};
    auto cycle = first && second
        ? aipa::TaskPlanStore::add_dependency(root, session_id, first.value().id, second.value().id)
        : aipa::Result<aipa::TaskPlan>{aipa::Error{aipa::ErrorCode::InvalidArgument, "fixture failed"}};
    check(edge.has_value() && !cycle.has_value(), "TaskPlanStore rejects dependency cycles");

    auto rendered = aipa::TaskPlanStore::render_markdown(root, session_id);
    check(rendered.has_value() && rendered.value().find("Structured task plan") != std::string::npos &&
              rendered.value().find("Ready tasks") != std::string::npos,
          "TaskPlanStore renders the plan and ready queue for AI context");

    const std::string plan_markdown =
        "```aipa-plan\n{\"protocol\":\"AIPA/1\",\"kind\":\"plan\",\"plan_id\":\"plan-parser-001\","
        "\"project_id\":\"aipa-test-project\",\"summary\":\"parser fixture\",\"tasks\":["
        "{\"key\":\"one\",\"title\":\"First task\",\"depends_on\":[]},"
        "{\"key\":\"two\",\"title\":\"Second task\",\"depends_on\":[\"one\"]}]}\n```\n";
    auto parsed = aipa::TaskPlanRequestParser::parse_markdown(plan_markdown);
    check(parsed.has_value() && parsed.value().tasks.size() == 2U &&
              parsed.value().tasks[1].depends_on.front() == "one",
          "TaskPlanRequestParser accepts a valid aipa-plan block");
    const std::string bad_cycle =
        "```aipa-plan\n{\"protocol\":\"AIPA/1\",\"kind\":\"plan\",\"plan_id\":\"plan-cycle-001\","
        "\"project_id\":\"aipa-test-project\",\"summary\":\"cycle\",\"tasks\":["
        "{\"key\":\"one\",\"title\":\"First\",\"depends_on\":[\"two\"]},"
        "{\"key\":\"two\",\"title\":\"Second\",\"depends_on\":[\"one\"]}]}\n```\n";
    auto rejected_cycle = aipa::TaskPlanRequestParser::parse_markdown(bad_cycle);
    check(!rejected_cycle.has_value() && rejected_cycle.error().message.find("cycle") != std::string::npos,
          "TaskPlanRequestParser rejects a cyclic AI plan before import");
    auto ordinary_text = aipa::TaskPlanRequestParser::parse_markdown("This is ordinary analysis text.");
    check(!ordinary_text.has_value() && ordinary_text.error().message.find("No fenced aipa-plan") != std::string::npos,
          "TaskPlanRequestParser does not misclassify ordinary prose as a malformed task plan");

    const fs::path unsafe = root / "unsafe";
    fs::create_directories(unsafe);
    const fs::path external = root / "external-task-plan.json";
    write_text(external, "external must remain unchanged");
    std::error_code ec;
    fs::create_symlink(external, unsafe / "task-plan.json", ec);
    if (!ec) {
        auto rejected = aipa::TaskPlanStore::load_or_create(unsafe, session_id);
        check(!rejected.has_value() && rejected.error().code == aipa::ErrorCode::SymlinkNotAllowed,
              "TaskPlanStore rejects a symlinked task-plan file");
        check(read_text(external) == "external must remain unchanged",
              "TaskPlanStore never modifies a symlink target");
    }
    fs::remove_all(root);
}

void test_task_plan_review_and_history() {
    const fs::path root = make_temp_dir();
    fs::create_directories(root);
    const std::string session_id = "20261203-review-01";
    auto initialized = aipa::TaskPlanStore::load_or_create(root, session_id);
    check(initialized.has_value(), "M4.6.1 review fixture initializes a task plan");
    if (!initialized) { fs::remove_all(root); return; }

    auto reusable = aipa::TaskPlanStore::add_task(root, session_id, "Inspect architecture");
    auto replaceable = aipa::TaskPlanStore::add_task(root, session_id, "Prototype old parser");
    auto completed = aipa::TaskPlanStore::add_task(root, session_id, "Freeze protocol contract");
    auto completed_status = completed
        ? aipa::TaskPlanStore::set_status(root, session_id, completed.value().id, aipa::PlannedTaskStatus::Done)
        : aipa::Result<aipa::TaskPlan>{aipa::Error{aipa::ErrorCode::InvalidArgument, "fixture failed"}};
    check(reusable && replaceable && completed_status,
          "M4.6.1 fixture creates reusable, replaceable and completed tasks");

    aipa::TaskPlanProposal proposal;
    proposal.protocol = "AIPA/1";
    proposal.kind = "plan";
    proposal.plan_id = "plan-review-001";
    proposal.project_id = "project-review";
    proposal.summary = "Re-plan while preserving verified work";
    proposal.tasks = {
        {"inspect", "Inspect architecture", {}, "Reuse the existing analysis"},
        {"implement", "Implement replacement parser", {"inspect"}, "New work"},
        {"verify", "Verify replacement parser", {"implement"}, "New verification"}
    };
    const auto before_stage = aipa::TaskPlanStore::load(root, session_id);
    auto staged = aipa::TaskPlanStore::stage_proposal(root, session_id, proposal);
    auto after_stage = aipa::TaskPlanStore::load(root, session_id);
    check(staged.has_value() && after_stage.has_value() && before_stage.has_value() &&
              after_stage.value().tasks.size() == before_stage.value().tasks.size(),
          "Staging a proposal creates a review but does not mutate the task graph");
    auto rendered = aipa::TaskPlanStore::render_review(root, session_id, proposal.plan_id);
    check(rendered.has_value() && rendered.value().find("suggestions only; not selected") != std::string::npos,
          "Review diff reports exact-title candidates as suggestions, not automatic reuse");

    auto blocked_completed = aipa::TaskPlanStore::add_supersede(root, session_id, proposal.plan_id, completed.value().id);
    check(!blocked_completed.has_value(), "Review refuses to supersede a completed task");
    auto mapping = aipa::TaskPlanStore::set_reuse(root, session_id, proposal.plan_id, "inspect", reusable.value().id);
    auto supersede = aipa::TaskPlanStore::add_supersede(root, session_id, proposal.plan_id, replaceable.value().id);
    check(mapping.has_value() && supersede.has_value(),
          "Review persists explicit reuse and unfinished-task supersede choices");
    auto wrong_conflict = aipa::TaskPlanStore::add_supersede(root, session_id, proposal.plan_id, reusable.value().id);
    check(!wrong_conflict.has_value(), "A selected reused task cannot also be superseded");

    auto committed = aipa::TaskPlanStore::commit_review(root, session_id, proposal.plan_id);
    check(committed.has_value(), "M4.6.1 commits a valid reviewed re-plan");
    if (committed) {
        const auto find_task = [&](std::string_view id) -> const aipa::PlannedTask* {
            const auto it = std::find_if(committed.value().tasks.begin(), committed.value().tasks.end(),
                [&](const aipa::PlannedTask& task) { return task.id == id; });
            return it == committed.value().tasks.end() ? nullptr : &*it;
        };
        const auto* old_reused = find_task(reusable.value().id);
        const auto* old_replaced = find_task(replaceable.value().id);
        const auto* old_completed = find_task(completed.value().id);
        const auto* new_impl = find_task("task-00004");
        const auto* new_verify = find_task("task-00005");
        check(old_reused && old_reused->title == "Inspect architecture" && old_reused->status == aipa::PlannedTaskStatus::Todo,
              "Explicitly reused task keeps its stable local ID and existing state");
        check(old_replaced && old_replaced->status == aipa::PlannedTaskStatus::Superseded,
              "Selected unfinished task is retained as superseded history, not deleted");
        check(old_completed && old_completed->status == aipa::PlannedTaskStatus::Done,
              "Completed historical task remains immutable after re-planning");
        check(new_impl && new_impl->depends_on == std::vector<std::string>{reusable.value().id} &&
                  new_verify && new_verify->depends_on == std::vector<std::string>{"task-00004"},
              "New dependency edges resolve through reused and newly allocated local task IDs");
        check(committed.value().imported_plan_ids.size() == 1U && committed.value().history.back().action == "plan_committed",
              "Commit records the new plan ID and a revision history event");
    }
    auto duplicate_commit = aipa::TaskPlanStore::commit_review(root, session_id, proposal.plan_id);
    check(!duplicate_commit.has_value(), "A committed review cannot be replayed");
    auto history = aipa::TaskPlanStore::render_history(root, session_id);
    check(history.has_value() && history.value().find("plan_review_staged") != std::string::npos &&
              history.value().find("plan_committed") != std::string::npos,
          "Task-plan history exposes staged and committed revision events");
    auto superseded_transition = aipa::TaskPlanStore::set_status(root, session_id, replaceable.value().id,
        aipa::PlannedTaskStatus::Todo, "try to reopen");
    check(!superseded_transition.has_value(), "Superseded tasks cannot be reopened through ordinary status commands");

    const fs::path guard = root / "dependent-guard";
    fs::create_directories(guard);
    const std::string guard_session = "20261203-review-guard";
    auto guard_init = aipa::TaskPlanStore::load_or_create(guard, guard_session);
    auto prerequisite = aipa::TaskPlanStore::add_task(guard, guard_session, "Old prerequisite");
    auto dependent = aipa::TaskPlanStore::add_task(guard, guard_session, "Still active dependent");
    auto dependency_edge = prerequisite && dependent
        ? aipa::TaskPlanStore::add_dependency(guard, guard_session, dependent.value().id, prerequisite.value().id)
        : aipa::Result<aipa::TaskPlan>{aipa::Error{aipa::ErrorCode::InvalidArgument, "fixture failed"}};
    aipa::TaskPlanProposal guarded_proposal = proposal;
    guarded_proposal.plan_id = "plan-review-dependent-guard";
    guarded_proposal.tasks = {{"new", "Replacement prerequisite", {}, ""}};
    auto guard_stage = aipa::TaskPlanStore::stage_proposal(guard, guard_session, guarded_proposal);
    auto guard_selection = prerequisite
        ? aipa::TaskPlanStore::add_supersede(guard, guard_session, guarded_proposal.plan_id, prerequisite.value().id)
        : aipa::Result<aipa::TaskPlanReview>{aipa::Error{aipa::ErrorCode::InvalidArgument, "fixture failed"}};
    auto unsafe_commit = aipa::TaskPlanStore::commit_review(guard, guard_session, guarded_proposal.plan_id);
    auto unchanged = aipa::TaskPlanStore::load(guard, guard_session);
    check(guard_init && dependency_edge && guard_stage && guard_selection && !unsafe_commit.has_value() &&
              unchanged.has_value() && prerequisite && dependent &&
              std::find_if(unchanged.value().tasks.begin(), unchanged.value().tasks.end(), [&](const aipa::PlannedTask& item) {
                  return item.id == prerequisite.value().id && item.status == aipa::PlannedTaskStatus::Todo;
              }) != unchanged.value().tasks.end(),
          "Commit refuses to strand an active dependent and leaves the original graph unchanged");

    aipa::TaskPlanProposal tampered_proposal = guarded_proposal;
    tampered_proposal.plan_id = "plan-review-checksum";
    auto tampered_stage = aipa::TaskPlanStore::stage_proposal(guard, guard_session, tampered_proposal);
    const fs::path review_file = guard / "plan-review-plan-review-checksum.json";
    std::string review_json = read_text(review_file);
    const std::string checksum_marker = "\"checksum\":\"";
    const auto checksum_pos = review_json.find(checksum_marker);
    if (checksum_pos != std::string::npos && checksum_pos + checksum_marker.size() < review_json.size()) {
        review_json[checksum_pos + checksum_marker.size()] = review_json[checksum_pos + checksum_marker.size()] == '0' ? '1' : '0';
        write_text(review_file, review_json);
    }
    auto tampered_load = aipa::TaskPlanStore::load_review(guard, guard_session, tampered_proposal.plan_id);
    check(tampered_stage.has_value() && checksum_pos != std::string::npos && !tampered_load.has_value(),
          "Task-plan review sidecar detects checksum tampering");

    const fs::path nofollow = guard / "review-no-follow";
    fs::create_directories(nofollow);
    auto nofollow_init = aipa::TaskPlanStore::load_or_create(nofollow, guard_session);
    const fs::path external_review = root / "external-review.json";
    write_text(external_review, "external review must remain unchanged");
    std::error_code review_link_error;
    fs::create_symlink(external_review, nofollow / "plan-review-plan-symlink-review.json", review_link_error);
    aipa::TaskPlanProposal symlink_proposal = guarded_proposal;
    symlink_proposal.plan_id = "plan-symlink-review";
    auto symlink_stage = aipa::TaskPlanStore::stage_proposal(nofollow, guard_session, symlink_proposal);
    check(nofollow_init && !review_link_error && !symlink_stage.has_value() &&
              read_text(external_review) == "external review must remain unchanged",
          "Plan-review store refuses a symlinked review path without modifying its target");
    fs::remove_all(root);
}

void test_task_plan_v1_compatibility() {
    const fs::path root = make_temp_dir();
    fs::create_directories(root);
    const std::string session_id = "legacy-plan-session";
    const std::string canonical = "{\"schema_version\":1,\"session_id\":\"legacy-plan-session\",\"revision\":1,\"tasks\":[],\"imported_plan_ids\":[],\"updated_at\":\"2026-01-01T00:00:00Z\"}";
    const std::string raw = canonical.substr(0U, canonical.size() - 1U) +
        ",\"checksum\":\"" + aipa::sha256(canonical) + "\"}\n";
    write_text(root / "task-plan.json", raw);
    auto loaded = aipa::TaskPlanStore::load(root, session_id);
    check(loaded.has_value() && loaded.value().schema_version == 2U,
          "M4.6.1 reads a schema-v1 M4.6 task plan through the compatibility path");
    auto added = aipa::TaskPlanStore::add_task(root, session_id, "Write after migration");
    const std::string saved = read_text(root / "task-plan.json");
    check(added.has_value() && saved.find("\"schema_version\":2") != std::string::npos &&
              saved.find("\"history\":[") != std::string::npos,
          "The first mutation upgrades a legacy task plan to schema v2 with revision history");
    fs::remove_all(root);
}

void test_directory_transaction_recovery() {
#if defined(AIPA_BUILD_TESTING)
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Directory Recovery Test");
    check(initialized.has_value(), "Directory-recovery fixture initializes");
    if (!initialized) { fs::remove_all(root); return; }
    auto config = aipa::ProjectConfig::load(root / "aipa.toml");
    auto scan = config ? aipa::ScanService::execute(initialized.value(), config.value())
                       : aipa::Result<aipa::ScanReport>{config.error()};
    check(scan.has_value(), "Directory-recovery fixture is indexed");
    if (scan) {
        aipa::PatchRequest request;
        request.protocol = "AIPA/1";
        request.kind = "patch";
        request.patch_id = "dir-recovery-001";
        request.project_id = scan.value().index.project_id;
        aipa::PatchOperation directory;
        directory.kind = aipa::PatchOperationKind::CreateDirectory;
        directory.path = "rollback/deep/child";
        request.operations.push_back(directory);
        aipa::PatchOperation file;
        file.kind = aipa::PatchOperationKind::CreateFile;
        file.path = "rollback/deep/child/file.txt";
        file.content = "transaction payload\n";
        request.operations.push_back(file);
        const std::string raw = "directory-transaction-recovery-test";
        const auto fault_result = aipa::PatchService::set_test_fault_injection({
            aipa::PatchService::TestFaultPoint::after_first_commit,
            aipa::PatchService::TestFaultAction::interrupt, {}});
        (void)fault_result;
        auto interrupted = aipa::PatchService::apply(initialized.value(), config.value(),
            scan.value().index, request, raw, true);
        check(!interrupted.has_value(), "Injected interruption occurs after directory/file commit phase");
        aipa::PatchService::clear_test_fault_injection();
        auto recovered = aipa::PatchService::recover(initialized.value(), config.value(), request.patch_id);
        check(recovered.has_value() && recovered.value() == 1U,
              "Transaction recovery rolls back newly created files and directories");
        check(!fs::exists(root / "rollback"),
              "Directory recovery removes the parent-first tree in child-first order");
    }
    fs::remove_all(root);
#endif
}

void test_parallel_read_determinism_and_idempotency() {
    const fs::path root = make_temp_dir();
    auto initialized = aipa::ProjectRoot::initialize(root, "Parallel Read Test");
    check(initialized.has_value(), "Parallel-read fixture project initializes");
    if (!initialized) { fs::remove_all(root); return; }
    for (int i = 0; i < 12; ++i) {
        write_text(root / "src" / ("file-" + std::to_string(i) + ".cpp"),
            "int value_" + std::to_string(i) + " = " + std::to_string(i) + ";\nreturn_value();\n");
    }
    auto config_result = aipa::ProjectConfig::load(root / "aipa.toml");
    auto scan = config_result ? aipa::ScanService::execute(initialized.value(), config_result.value())
                              : aipa::Result<aipa::ScanReport>{config_result.error()};
    check(scan.has_value(), "Parallel-read fixture is indexed before testing");
    if (!scan) { fs::remove_all(root); return; }

    std::vector<aipa::ReadFileResult> baseline;
    std::vector<std::string> baseline_hashes;
    for (const std::uint64_t workers : {1U, 2U, 4U}) {
        auto config = config_result.value();
        config.reader.workers = workers;
        aipa::ReadRequest request;
        request.protocol = "AIPA/1";
        request.kind = "read";
        request.request_id = "parallel-workers-" + std::to_string(workers);
        request.project_id = scan.value().index.project_id;
        for (const auto& entry : scan.value().index.files) {
            if (entry.relative_path.rfind("src/", 0U) == 0U && entry.status == aipa::ScanStatus::Scanned) {
                request.files.push_back(aipa::ReadFileRequest{entry.relative_path, std::nullopt, {{1U, 2U}}});
            }
        }
        const std::string raw = "parallel test request workers=" + std::to_string(workers);
        auto executed = aipa::ReadService::execute(initialized.value(), config, scan.value().index, request, raw);
        check(executed.has_value(), "ReadService executes the multi-file request with workers=" + std::to_string(workers));
        if (!executed) continue;
        check(executed.value().execution.status == "SUCCESS" && executed.value().execution.files.size() == 12U,
              "Parallel read returns all files in SUCCESS state");
        std::vector<std::string> hashes;
        for (const auto& file : executed.value().execution.files) hashes.push_back(file.path + ":" + file.sha256);
        if (baseline.empty()) {
            baseline = executed.value().execution.files;
            baseline_hashes = hashes;
        } else {
            check(hashes == baseline_hashes,
                  "Read output ordering and SHA-256 values are identical for workers=1/2/4");
            bool lines_equal = executed.value().execution.files.size() == baseline.size();
            for (std::size_t i = 0; lines_equal && i < baseline.size(); ++i) {
                lines_equal = executed.value().execution.files[i].ranges.front().lines == baseline[i].ranges.front().lines;
            }
            check(lines_equal, "Read source lines are identical for workers=1/2/4");
        }
    }

    // Same request identity and raw content must short-circuit before index use.
    if (!baseline.empty()) {
        auto config = config_result.value();
        config.reader.workers = 2U;
        aipa::ReadRequest request;
        request.protocol = "AIPA/1";
        request.kind = "read";
        request.request_id = "parallel-idempotency";
        request.project_id = scan.value().index.project_id;
        request.files.push_back(aipa::ReadFileRequest{"src/file-0.cpp", std::nullopt, {{1U, 2U}}});
        const std::string raw = "same request payload";
        auto first = aipa::ReadService::execute(initialized.value(), config, scan.value().index, request, raw);
        aipa::ProjectIndex deliberately_empty;
        auto second = aipa::ReadService::execute(initialized.value(), config, deliberately_empty, request, raw);
        check(first.has_value() && second.has_value() && second.value().already_executed,
              "Idempotent execution reuses the persisted response before requiring a current index");
    }
    fs::remove_all(root);
}

} // namespace

int main(int argc, char** argv) {
    std::string_view fault_point;
    bool externally_modify_target = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument.rfind("--fault-point=", 0U) == 0U) {
            fault_point = argument.substr(std::string("--fault-point=").size());
        } else if (argument == "--externally-modify-target") {
            externally_modify_target = true;
        }
    }
    if (!fault_point.empty() || externally_modify_target) {
        test_patch_fault_injection_and_recovery(fault_point, externally_modify_target);
        return failures == 0 ? 0 : 1;
    }

    test_result_types();
    test_project_lifecycle();
    test_invalid_config();
    test_sha256();
    test_project_scanner_and_exports();
    test_context_builder();
    test_json_and_protocol_parser();
    test_read_request_validation();
    test_read_service_end_to_end();
    test_bounded_executor();
    test_exchange_workspace_and_atomic_packages();
    test_parallel_read_determinism_and_idempotency();
    test_conversation_journal();
    test_task_state_store();
    test_task_plan_store_and_parser();
    test_task_plan_review_and_history();
    test_task_plan_v1_compatibility();
    test_patch_protocol_and_transactional_writer();
    test_directory_transaction_recovery();

    if (failures != 0) {
        std::cerr << "\n" << failures << " test(s) failed.\n";
        return 1;
    }

    std::cout << "\nAll AIPA tests passed.\n";
    return 0;
}
