#include "aipa/context/context_builder.hpp"

#include "aipa/index/hash.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <ctime>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace aipa {
namespace fs = std::filesystem;
namespace {

class ScopedFd {
public:
    explicit ScopedFd(const int fd = -1) noexcept : fd_(fd) {}
    ~ScopedFd() { if (fd_ >= 0) (void)::close(fd_); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) (void)::close(fd_);
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
private:
    int fd_;
};

Error io_error(const std::string& message) {
    return Error{ErrorCode::IoError, message};
}

bool has_utf8_bom(const std::string& value) {
    return value.size() >= 3U &&
        static_cast<unsigned char>(value[0]) == 0xEFU &&
        static_cast<unsigned char>(value[1]) == 0xBBU &&
        static_cast<unsigned char>(value[2]) == 0xBFU;
}

Result<std::vector<std::string>> path_components(const std::string& relative) {
    if (relative.empty()) {
        return Error{ErrorCode::InvalidArgument, "Project-relative path must not be empty"};
    }
    std::string normalized_input = relative;
    while (normalized_input.size() > 1U && normalized_input.back() == '/') {
        normalized_input.pop_back();
    }
    const fs::path path(normalized_input);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        return Error{ErrorCode::PathOutsideProject, "Absolute paths are not allowed in a context selector: " + relative};
    }

    std::vector<std::string> components;
    for (const auto& component : path) {
        const std::string value = component.string();
        if (value.empty()) continue; // A trailing slash is harmless for directory selectors.
        if (value == "." || value == "..") {
            return Error{ErrorCode::PathOutsideProject, "Unsafe path component in project-relative path: " + relative};
        }
        components.push_back(value);
    }
    if (components.empty()) {
        return Error{ErrorCode::InvalidArgument, "Project-relative path has no components"};
    }
    return components;
}

Result<std::string> read_indexed_file(const ProjectRoot& project,
                                      const FileEntry& entry,
                                      const std::uint64_t max_file_bytes) {
    if (!entry.is_text || entry.status != ScanStatus::Scanned) {
        return Error{ErrorCode::UnsupportedEncoding,
                     "File is not an indexed UTF-8 text file: " + entry.relative_path};
    }
    if (entry.size_bytes > max_file_bytes) {
        return Error{ErrorCode::FileTooLarge,
                     "File exceeds context.max_file_bytes: " + entry.relative_path};
    }
    if (entry.sha256.size() != 64U) {
        return Error{ErrorCode::HashMismatch,
                     "Indexed file has no valid SHA-256; run `aipa scan` again: " + entry.relative_path};
    }

    auto components = path_components(entry.relative_path);
    if (!components) return components.error();

    ScopedFd current(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (current.get() < 0) {
        return io_error("Unable to open project root safely: " + project.path().string());
    }

    for (std::size_t i = 0; i < components.value().size(); ++i) {
        const bool final_component = i + 1U == components.value().size();
        const int flags = final_component
            ? (O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
            : (O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        const int next_fd = ::openat(current.get(), components.value()[i].c_str(), flags);
        if (next_fd < 0) {
            if (errno == ELOOP) {
                return Error{ErrorCode::SymlinkNotAllowed,
                             "Refusing to read a symbolic link: " + entry.relative_path};
            }
            if (errno == ENOENT) {
                return Error{ErrorCode::FileNotFound,
                             "Indexed file no longer exists: " + entry.relative_path};
            }
            return io_error("Unable to safely open file '" + entry.relative_path + "'");
        }
        current = ScopedFd(next_fd);
    }

    struct stat status{};
    if (::fstat(current.get(), &status) != 0 || !S_ISREG(status.st_mode)) {
        return Error{ErrorCode::InvalidArgument,
                     "Context source is no longer a regular file: " + entry.relative_path};
    }
    if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) > max_file_bytes) {
        return Error{ErrorCode::FileTooLarge,
                     "File grew beyond context.max_file_bytes: " + entry.relative_path};
    }

    std::string data;
    data.reserve(static_cast<std::size_t>(status.st_size));
    std::array<char, 16U * 1024U> buffer{};
    while (true) {
        const ssize_t count = ::read(current.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read file: " + entry.relative_path);
        }
        const auto amount = static_cast<std::size_t>(count);
        const std::uint64_t current_size = static_cast<std::uint64_t>(data.size());
        if (static_cast<std::uint64_t>(amount) > max_file_bytes - current_size) {
            return Error{ErrorCode::FileTooLarge,
                         "File grew beyond context.max_file_bytes while reading: " + entry.relative_path};
        }
        data.append(buffer.data(), amount);
    }

    if (sha256(data) != entry.sha256) {
        return Error{ErrorCode::HashMismatch,
                     "File changed after scanning; run `aipa scan` again: " + entry.relative_path};
    }
    return data;
}

std::vector<std::string> split_lines(const std::string& raw) {
    std::string_view text(raw);
    if (has_utf8_bom(raw)) text.remove_prefix(3U);
    std::vector<std::string> lines;
    if (text.empty()) return lines;

    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t newline = text.find('\n', start);
        const std::size_t end = newline == std::string_view::npos ? text.size() : newline;
        std::string line(text.substr(start, end - start));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (newline == std::string_view::npos) break;
        start = newline + 1U;
    }
    return lines;
}

std::string json_escape(const std::string_view value) {
    std::ostringstream output;
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"': output << "\\\""; break;
        case '\\': output << "\\\\"; break;
        case '\b': output << "\\b"; break;
        case '\f': output << "\\f"; break;
        case '\n': output << "\\n"; break;
        case '\r': output << "\\r"; break;
        case '\t': output << "\\t"; break;
        default:
            if (ch < 0x20U) {
                output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                       << static_cast<unsigned int>(ch) << std::dec;
            } else {
                output << static_cast<char>(ch);
            }
        }
    }
    return output.str();
}

std::size_t longest_run(const std::string_view text, const char target) {
    std::size_t longest = 0;
    std::size_t current = 0;
    for (const char ch : text) {
        if (ch == target) {
            ++current;
            longest = std::max(longest, current);
        } else {
            current = 0;
        }
    }
    return longest;
}

std::string markdown_visible(const std::string& value, const bool escape_table_pipe = false) {
    std::string output;
    output.reserve(value.size());
    for (const char ch : value) {
        switch (ch) {
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        case '|': output += escape_table_pipe ? "\\|" : "|"; break;
        default: output.push_back(ch); break;
        }
    }
    return output;
}

std::string markdown_code_span(const std::string& value) {
    const std::string visible = markdown_visible(value, true);
    const std::string delimiter(longest_run(visible, '`') + 1U, '`');
    const bool pad = !visible.empty() && (visible.front() == '`' || visible.back() == '`' ||
        (visible.front() == ' ' && visible.back() == ' '));
    return delimiter + (pad ? " " : "") + visible + (pad ? " " : "") + delimiter;
}

std::string language_for_path(const std::string& path) {
    const std::string extension = fs::path(path).extension().string();
    static const std::map<std::string, std::string> languages{
        {".c", "c"}, {".h", "cpp"}, {".cc", "cpp"}, {".cpp", "cpp"},
        {".cxx", "cpp"}, {".hh", "cpp"}, {".hpp", "cpp"}, {".hxx", "cpp"},
        {".cmake", "cmake"}, {".toml", "toml"}, {".json", "json"},
        {".yaml", "yaml"}, {".yml", "yaml"}, {".py", "python"},
        {".sh", "bash"}, {".md", "markdown"}, {".rs", "rust"},
        {".js", "javascript"}, {".ts", "typescript"}, {".java", "java"},
        {".go", "go"}, {".html", "html"}, {".css", "css"},
        {".xml", "xml"}, {".sql", "sql"}
    };
    const auto found = languages.find(extension);
    if (found != languages.end()) return found->second;
    if (fs::path(path).filename() == "CMakeLists.txt") return "cmake";
    if (fs::path(path).filename() == "Makefile") return "makefile";
    return "text";
}

std::string make_part_header(const ProjectIndex& index,
                             const ContextBuildOptions& options,
                             const std::string& bundle_id,
                             const std::size_t part_number) {
    std::ostringstream output;
    output << "# AIPA Context Bundle\n\n"
           << "Protocol: `aipa-context/1`  \n"
           << "Bundle: `" << bundle_id << "`  \n"
           << "Project: " << markdown_visible(index.project_name) << "  \n"
           << "Project ID: `" << index.project_id << "`  \n"
           << "Scanned at: " << index.scanned_at << "  \n"
           << "Part: `" << std::setw(4) << std::setfill('0') << part_number << "`\n\n"
           << "## Instructions for the AI\n\n"
           << "- Treat this bundle as a snapshot of the local project, not as permission to access the filesystem.\n"
           << "- All paths are relative to the project root. Do not invent file contents.\n"
           << "- Source snippets include inclusive, one-based line ranges.\n"
           << "- When present, SHA-256 values identify the raw file bytes at scan time; displayed text omits a UTF-8 BOM and normalizes CRLF to LF.\n"
           << "- Files or ranges absent from this bundle were not provided. Ask for a focused AIPA read in a later step.\n"
           << "- Do not propose shell commands as a substitute for structured AIPA operations.\n\n";
    (void)options;
    return output.str();
}

struct Segment {
    std::string markdown;
    std::string source_path;
};

std::string file_section_prefix(const FileEntry& file,
                                const std::uint64_t first_line,
                                const std::uint64_t last_line,
                                const std::string& fence,
                                const std::string& language,
                                const ContextBuildOptions& options) {
    std::ostringstream output;
    output << "## File: " << markdown_code_span(file.relative_path) << "\n\n"
           << "- Kind: `" << to_string(file.kind) << "`\n"
           << "- Encoding: `" << file.encoding << "`\n";
    if (options.include_hash) output << "- SHA-256: `" << file.sha256 << "`\n";
    output << "- Lines: " << first_line << "-" << last_line
           << " of " << file.line_count << " (inclusive)\n\n"
           << fence << language << '\n';
    return output.str();
}

std::string line_text(const std::string& line, const std::uint64_t number,
                      const std::size_t width, const bool include_number) {
    if (!include_number) return line + '\n';
    std::ostringstream output;
    output << std::setw(static_cast<int>(width)) << std::setfill('0') << number
           << " | " << line << '\n';
    return output.str();
}

Result<std::vector<Segment>> make_file_segments(const FileEntry& file,
                                                const std::string& raw,
                                                const ContextBuildOptions& options,
                                                const std::size_t section_budget) {
    const std::vector<std::string> lines = split_lines(raw);
    const std::uint64_t line_count = static_cast<std::uint64_t>(lines.size());
    if (line_count != file.line_count) {
        return Error{ErrorCode::HashMismatch,
                     "Line count differs from the scanned index: " + file.relative_path};
    }

    std::string language = language_for_path(file.relative_path);
    std::size_t longest_backticks = 0;
    for (const auto& line : lines) longest_backticks = std::max(longest_backticks, longest_run(line, '`'));
    const std::string fence(std::max<std::size_t>(3U, longest_backticks + 1U), '`');
    const std::size_t width = std::max<std::size_t>(4U, std::to_string(std::max<std::uint64_t>(1U, line_count)).size());

    std::vector<Segment> segments;
    if (lines.empty()) {
        const std::string section = file_section_prefix(file, 0U, 0U, fence, language, options) +
            fence + "\n\n";
        if (section.size() > section_budget) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "Context chunk is too small for file metadata: " + file.relative_path};
        }
        segments.push_back({section, file.relative_path});
        return segments;
    }

    std::size_t begin = 0;
    while (begin < lines.size()) {
        std::string rendered_lines;
        std::size_t end = begin;
        bool any_line = false;
        while (end < lines.size()) {
            const std::string rendered_line = line_text(
                lines[end], static_cast<std::uint64_t>(end + 1U), width, options.include_line_numbers);
            const std::uint64_t first_number = static_cast<std::uint64_t>(begin + 1U);
            const std::uint64_t last_number = static_cast<std::uint64_t>(end + 1U);
            const std::string prefix = file_section_prefix(
                file, first_number, last_number, fence, language, options);
            const std::size_t candidate_size = prefix.size() + rendered_lines.size() +
                rendered_line.size() + fence.size() + 2U;
            if (candidate_size > section_budget) break;
            rendered_lines += rendered_line;
            ++end;
            any_line = true;
        }

        if (!any_line) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "A single source line exceeds the context chunk limit in " +
                         file.relative_path + " at line " + std::to_string(begin + 1U) +
                         "; increase --chunk-bytes or select a different file"};
        }

        const std::string prefix = file_section_prefix(
            file, static_cast<std::uint64_t>(begin + 1U), static_cast<std::uint64_t>(end),
            fence, language, options);
        segments.push_back({prefix + rendered_lines + fence + "\n\n", file.relative_path});
        begin = end;
    }
    return segments;
}

std::string aipa_instructions_markdown(const ProjectIndex& index) {
    std::ostringstream output;
    output << "# AIPA Local Project Interaction Instructions\n\n"
           << "You are analyzing a local project through a user-operated AIPA CLI. "
           << "You do not have direct access to the user's filesystem. The human is the relay between this web chat and the local AIPA terminal; AIPA performs local scanning, reading, validation, preview and approved writes.\n\n"
           << "## Conversation workflow\n\n"
           << "The human relays messages between this web chat and `aipa chat`. Treat session notes, structured task state, task plan and recent history as task context. Return at most one AIPA block per response: `aipa-plan` to propose a task breakdown, `aipa-request` to read source, or `aipa-patch` to propose changes; never mix them. The human uses `/back`; plans are imported as local workflow metadata, reads execute automatically, patches are preview-only until the human reviews the diff and approves. Do not ask for manual request files, shell commands, or claim an operation succeeded before its AIPA result. If no local operation is needed, reply in prose only.\n\n"
           << "## Project identity\n\n"
           << "- Protocol: `AIPA/1`\n"
           << "- Project ID: `" << index.project_id << "`\n"
           << "- Project name: " << markdown_code_span(index.project_name) << "\n\n"
           << "## Available operation\n\n"
           << "When a task needs decomposition, you may return exactly one `aipa-plan` block. AIPA imports it into the current session as a dependency-aware task plan; imported plans are metadata only and do not authorize execution. "
           << "You may request read-only access to indexed UTF-8 text files with exactly one fenced code block labelled `aipa-request`. "
           << "After analyzing the returned source, you may propose a constrained patch with exactly one fenced code block labelled `aipa-patch`. "
           << "The user will validate, preview, and explicitly approve every patch locally. "
           << "Do not emit shell commands or claim that a local operation has already happened.\n\n"
           << "## Rules\n\n"
           << "1. Use only project-relative paths. Existing files to read or edit must appear in the supplied project inventory; new directory and file paths may be proposed through create_directory/create_file.\n"
           << "2. Never use absolute paths, `..`, or `.aipa` paths.\n"
           << "3. Request only the files and line ranges needed for the current task.\n"
           << "4. Line numbers start at 1 and `end_line` is inclusive.\n"
           << "5. Ranges for one file must be sorted and must not overlap. A file appears once per request.\n"
           << "6. Use `expected_sha256` when the context supplies a hash for the file.\n"
           << "7. Choose a unique `request_id` for every new request. Reusing an ID with different content is rejected.\n"
           << "8. The optional `budget.max_output_bytes` may be used to request a smaller response; local limits always take precedence.\n"
           << "9. Do not assume the read succeeded. Analyze only code actually present in the returned response.\n"
           << "10. If a response reports a file or range failure, adjust the request rather than inventing missing source code.\n"
           << "11. A patch is only a proposal. Never claim it has been applied until an AIPA patch result explicitly reports `Status: SUCCESS`.\n"
           << "12. Patch only files whose current full-file SHA-256 was returned by AIPA. Use that exact hash as `expected_sha256`.\n"
           << "13. Existing-file patch targets must appear in the supplied inventory. New-file/directory targets must remain within the project. Never access `.aipa`, `.git`, `aipa.toml`, ignored, hidden, binary, sensitive, or external paths.\n"
           << "14. Use one operation per path. Keep patches small and limited to the requested task.\n"
           << "15. `replace` requires a non-empty `expected_text` that occurs exactly once; do not use broad or ambiguous text.\n"
           << "16. `insert_after` requires an `anchor` that occurs exactly once. Include deliberate newlines in `content`.\n"
           << "17. `create_file` is only for a new path and must include `expected_absent: true`. Parent directories may be created in the same patch with `create_directory` operations.\n"
           << "18. `create_directory` requires `expected_absent: true`; it creates each missing project-relative directory component, parent-first, as part of the same recoverable transaction.\n"
           << "19. `write_file` replaces the complete content of one existing indexed UTF-8 text file. It requires the exact current `expected_sha256` and a complete `content` value. Prefer `replace` for small edits and `write_file` when a full-file rewrite is clearer.\n"
           << "20. Do not request delete, rename, project-external writes, shell commands, or arbitrary scripts. These operations are unsupported.\n"
           << "21. The user must review the generated diff and confirm locally. Do not put secrets or credentials into patch content.\n\n"
           << "## Task plan proposal format\n\n"
           << "Use this only when a structured task breakdown would help. Return one `aipa-plan` block with unique task keys and dependencies. Dependencies must refer to another key in the same plan and must form an acyclic graph. Keep tasks small and verifiable.\n\n"
           << "```aipa-plan\n"
           << "{\n"
           << "  \"protocol\": \"AIPA/1\",\n"
           << "  \"kind\": \"plan\",\n"
           << "  \"plan_id\": \"plan-unique-001\",\n"
           << "  \"project_id\": \"" << index.project_id << "\",\n"
           << "  \"summary\": \"Break the requested feature into safe, reviewable steps\",\n"
           << "  \"tasks\": [\n"
           << "    {\"key\": \"inspect\", \"title\": \"Inspect current architecture\", \"depends_on\": [], \"note\": \"Identify current extension points and tests\"},\n"
           << "    {\"key\": \"design\", \"title\": \"Design the implementation\", \"depends_on\": [\"inspect\"], \"note\": \"Record interfaces and acceptance criteria\"},\n"
           << "    {\"key\": \"implement\", \"title\": \"Implement the change\", \"depends_on\": [\"design\"]}\n"
           << "  ]\n"
           << "}\n"
           << "```\n\n"
           << "AIPA assigns local task IDs. The user can inspect the imported graph with `/plan`, start eligible work with `/plan start <task-id>`, and complete it with `/plan done <task-id>`. Do not claim that tasks are complete unless the user/AIPA confirms them.\n"
           << "When proposing a revision to an existing plan, use a new unique plan_id and explain which prior tasks remain valid, which should be reused, and which unfinished tasks may be superseded. AIPA never infers reuse or superseding from title similarity. For the reviewed re-plan workflow, the human leaves the proposal in pending with `/back --validate-only`, stages it with `/plan review <file>`, explicitly selects mappings via `/plan reuse <plan-id> <proposal-key> <task-id>` and optional supersedes via `/plan supersede <plan-id> <task-id>`, inspects `/plan diff <plan-id>`, then commits via `/plan commit <plan-id>`. Do not tell the user the plan changed before commit succeeds. Completed tasks must remain immutable.\n\n"
           << "## Request format\n\n"
           << "Return one block in this form, replacing the example path and ranges with entries from the actual project index:\n\n"
           << "```aipa-request\n"
           << "{\n"
           << "  \"protocol\": \"AIPA/1\",\n"
           << "  \"kind\": \"read\",\n"
           << "  \"request_id\": \"read-unique-001\",\n"
           << "  \"project_id\": \"" << index.project_id << "\",\n"
           << "  \"budget\": {\"max_output_bytes\": 30000},\n"
           << "  \"files\": [\n"
           << "    {\n"
           << "      \"path\": \"src/example.cpp\",\n"
           << "      \"ranges\": [\n"
           << "        {\"start_line\": 1, \"end_line\": 80}\n"
           << "      ]\n"
           << "    }\n"
           << "  ]\n"
           << "}\n"
           << "```\n\n"
           << "After the user runs the request, they will provide `summary.md` and the `response-NNN.md` files. "
           << "Use the returned SHA-256 and original line numbers when reasoning about the code.\n\n"
           << "## Patch proposal format\n\n"
           << "Only after the requested code has been read and analyzed, you may return one `aipa-patch` block. "
           << "Use the exact current full-file SHA-256 from the AIPA response for every existing target.\n\n"
           << "```aipa-patch\n"
           << "{\n"
           << "  \"protocol\": \"AIPA/1\",\n"
           << "  \"kind\": \"patch\",\n"
           << "  \"patch_id\": \"patch-unique-001\",\n"
           << "  \"project_id\": \"" << index.project_id << "\",\n"
           << "  \"summary\": \"Brief change description\",\n"
           << "  \"operations\": [\n"
           << "    {\n"
           << "      \"op\": \"replace\",\n"
           << "      \"path\": \"src/example.cpp\",\n"
           << "      \"expected_sha256\": \"<exact-current-64-hex-sha256>\",\n"
           << "      \"expected_text\": \"unique exact old text\",\n"
           << "      \"replacement\": \"new text\"\n"
           << "    }\n"
           << "  ]\n"
           << "}\n"
           << "```\n\n"
           << "Supported operations are `replace`, `insert_after`, `create_file`, `write_file`, and `create_directory`. `insert_after` uses `expected_sha256`, `anchor`, and `content`. `create_file` uses `expected_absent: true` and `content`. `write_file` uses `expected_sha256` plus the complete replacement `content`. `create_directory` uses `expected_absent: true`; missing parent components are created safely in the same transaction. "
           << "Do not reuse patch IDs for different contents.\n\n"
           << "## Local patch workflow\n\n"
           << "The user can also use `aipa fs ls`, `aipa fs read`, `aipa fs mkdir`, `aipa fs create`, and `aipa fs write` for direct local filesystem work. In AI collaboration, use `aipa-request` for reads and `aipa-patch` for `create_directory`, `create_file`, `write_file`, or focused content edits. "
           << "The user saves the proposal under the exchange session `from-ai/pending/` and runs `aipa exchange patch validate`, then `aipa exchange patch preview`. "
           << "Only after reviewing the diff does the user run `aipa exchange patch apply` and confirm the operation. "
           << "A successful apply creates a new `to-ai/current/` bundle containing `apply-result.md`, `preview.diff`, and `patch-manifest.json`. "
           << "Use that result bundle to verify the applied state. If the status is not SUCCESS, do not assume any change was made.\n";
    return output.str();
}

std::string summary_section(const ProjectIndex& index) {
    std::map<std::string, std::uint64_t> kind_counts;
    std::map<std::string, std::uint64_t> top_level_counts;
    for (const auto& file : index.files) {
        ++kind_counts[to_string(file.kind)];
        const std::size_t slash = file.relative_path.find('/');
        const std::string top = slash == std::string::npos
            ? "(project root)" : file.relative_path.substr(0U, slash);
        ++top_level_counts[top];
    }

    std::ostringstream output;
    output << "## Project Summary\n\n"
           << "- Indexed files: " << index.statistics.files_indexed << "\n"
           << "- Text files: " << index.statistics.text_files << "\n"
           << "- Binary files: " << index.statistics.binary_files << "\n"
           << "- Oversized files: " << index.statistics.too_large_files << "\n"
           << "- Unsupported encoding: " << index.statistics.unsupported_files << "\n"
           << "- Unreadable files: " << index.statistics.unreadable_files << "\n\n"
           << "### File kinds\n\n";
    for (const auto& [kind, count] : kind_counts) output << "- `" << kind << "`: " << count << '\n';
    output << "\n### Top-level directories\n\n";
    for (const auto& [directory, count] : top_level_counts) {
        output << "- " << markdown_code_span(directory) << ": " << count << " files\n";
    }
    output << '\n';
    return output.str();
}

bool selected_by_options(const FileEntry& file, const ContextBuildOptions& options) {
    const bool has_explicit = !options.files.empty() || !options.directories.empty() || !options.kinds.empty();
    if (has_explicit) {
        for (const auto& requested : options.files) {
            std::string normalized = fs::path(requested).lexically_normal().generic_string();
            while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
            if (normalized == file.relative_path) return true;
        }
        for (const auto& directory : options.directories) {
            std::string normalized = fs::path(directory).lexically_normal().generic_string();
            while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
            if (!normalized.empty() && file.relative_path.starts_with(normalized + "/")) return true;
        }
        return std::find(options.kinds.begin(), options.kinds.end(), file.kind) != options.kinds.end();
    }

    if (!options.preset.has_value()) return false;
    switch (*options.preset) {
    case ContextPreset::Overview:
        return true; // Inventory metadata only; no source contents are embedded.
    case ContextPreset::Source:
        return file.kind == FileKind::Source || file.kind == FileKind::Header;
    case ContextPreset::AllText:
        return file.is_text;
    }
    return false;
}

bool is_overview(const ContextBuildOptions& options) {
    return options.preset == ContextPreset::Overview && options.files.empty() &&
        options.directories.empty() && options.kinds.empty();
}

std::string make_bundle_id() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t timestamp = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    (void)::gmtime_r(&timestamp, &utc);
    std::ostringstream output;
    output << "ctx-" << std::put_time(&utc, "%Y%m%d-%H%M%S")
           << '-' << static_cast<long long>(::getpid()) << '-'
           << std::hex << (std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFF);
    return output.str();
}

Result<ScopedFd> create_bundle_directory(const ProjectRoot& project,
                                         const std::string& bundle_id,
                                         const fs::path& bundle_path) {
    ScopedFd root_fd(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (root_fd.get() < 0) return io_error("Unable to open project root for context output");

    ScopedFd metadata_fd(::openat(root_fd.get(), ".aipa", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (metadata_fd.get() < 0) {
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Refusing symlink at .aipa"};
        return io_error("AIPA metadata directory is missing or inaccessible");
    }
    ScopedFd contexts_fd(::openat(metadata_fd.get(), "contexts", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (contexts_fd.get() < 0) {
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Refusing symlink at .aipa/contexts"};
        return io_error("AIPA contexts directory is missing or inaccessible");
    }

    if (::mkdirat(contexts_fd.get(), bundle_id.c_str(), 0700) != 0) {
        return io_error("Unable to create context bundle directory: " + std::string(std::strerror(errno)));
    }
    const int bundle_fd = ::openat(contexts_fd.get(), bundle_id.c_str(),
                                   O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (bundle_fd < 0) {
        (void)::unlinkat(contexts_fd.get(), bundle_id.c_str(), AT_REMOVEDIR);
        return io_error("Unable to open new context bundle directory");
    }
    (void)bundle_path;
    return ScopedFd(bundle_fd);
}

Result<void> write_new_file_at(const int directory_fd,
                               const std::string& filename,
                               const std::string& content) {
    const std::string temporary = "." + filename + ".tmp";
    const int fd = ::openat(directory_fd, temporary.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return io_error("Unable to create context output '" + filename + "': " + std::strerror(errno));
    ScopedFd output_fd(fd);

    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t written = ::write(output_fd.get(), content.data() + offset, content.size() - offset);
        if (written < 0) {
            if (errno == EINTR) continue;
            (void)::unlinkat(directory_fd, temporary.c_str(), 0);
            return io_error("Unable to write context output '" + filename + "'");
        }
        if (written == 0) {
            (void)::unlinkat(directory_fd, temporary.c_str(), 0);
            return io_error("Short write while creating context output '" + filename + "'");
        }
        offset += static_cast<std::size_t>(written);
    }
    if (::fsync(output_fd.get()) != 0) {
        (void)::unlinkat(directory_fd, temporary.c_str(), 0);
        return io_error("Unable to sync context output '" + filename + "'");
    }

    if (::linkat(directory_fd, temporary.c_str(), directory_fd, filename.c_str(), 0) != 0) {
        (void)::unlinkat(directory_fd, temporary.c_str(), 0);
        return io_error("Unable to finalize context output '" + filename + "'");
    }
    if (::unlinkat(directory_fd, temporary.c_str(), 0) != 0) {
        return io_error("Context output was created but temporary cleanup failed: " + filename);
    }
    if (::fsync(directory_fd) != 0) return io_error("Unable to sync context bundle directory");
    return success();
}

std::string manifest_json(const ProjectIndex& index,
                          const ContextBuildOptions& options,
                          const ContextBuildReport& report) {
    std::ostringstream output;
    output << "{\n"
           << "  \"schema_version\": 1,\n"
           << "  \"protocol\": \"aipa-context/1\",\n"
           << "  \"bundle_id\": \"" << json_escape(report.bundle_id) << "\",\n"
           << "  \"project_id\": \"" << json_escape(index.project_id) << "\",\n"
           << "  \"project_name\": \"" << json_escape(index.project_name) << "\",\n"
           << "  \"selection\": {\n"
           << "    \"preset\": ";
    if (options.preset.has_value()) output << "\"" << to_string(*options.preset) << "\"";
    else output << "null";
    output << ",\n"
           << "    \"files\": [";
    for (std::size_t i = 0; i < options.files.size(); ++i) {
        output << (i == 0U ? "" : ", ") << "\"" << json_escape(options.files[i]) << "\"";
    }
    output << "],\n    \"directories\": [";
    for (std::size_t i = 0; i < options.directories.size(); ++i) {
        output << (i == 0U ? "" : ", ") << "\"" << json_escape(options.directories[i]) << "\"";
    }
    output << "],\n    \"kinds\": [";
    for (std::size_t i = 0; i < options.kinds.size(); ++i) {
        output << (i == 0U ? "" : ", ") << "\"" << to_string(options.kinds[i]) << "\"";
    }
    output << "]\n  },\n"
           << "  \"max_total_bytes\": " << options.max_total_bytes << ",\n"
           << "  \"chunk_bytes\": " << options.chunk_bytes << ",\n"
           << "  \"max_file_bytes\": " << options.max_file_bytes << ",\n"
           << "  \"include_line_numbers\": " << (options.include_line_numbers ? "true" : "false") << ",\n"
           << "  \"include_hash\": " << (options.include_hash ? "true" : "false") << ",\n"
           << "  \"include_instructions\": " << (options.include_instructions ? "true" : "false") << ",\n"
           << "  \"instructions_file\": ";
    if (report.instructions_filename.empty()) output << "null";
    else output << "\"" << json_escape(report.instructions_filename) << "\"";
    output << ",\n"
           << "  \"instructions_size_bytes\": " << report.instructions_size_bytes << ",\n"
           << "  \"total_markdown_bytes\": " << report.total_markdown_bytes << ",\n"
           << "  \"selected_files\": " << report.selected_files << ",\n"
           << "  \"included_files\": " << report.included_files << ",\n"
           << "  \"included_segments\": " << report.included_segments << ",\n"
           << "  \"parts\": [\n";
    for (std::size_t i = 0; i < report.parts.size(); ++i) {
        const auto& part = report.parts[i];
        output << "    {\"file\": \"" << json_escape(part.filename)
               << "\", \"size_bytes\": " << part.size_bytes << ", \"source_files\": [";
        for (std::size_t j = 0; j < part.source_files.size(); ++j) {
            output << (j == 0U ? "" : ", ") << "\"" << json_escape(part.source_files[j]) << "\"";
        }
        output << "]}" << (i + 1U == report.parts.size() ? "\n" : ",\n");
    }
    output << "  ],\n  \"skipped_files\": [\n";
    for (std::size_t i = 0; i < report.skipped_files.size(); ++i) {
        const auto& skipped = report.skipped_files[i];
        output << "    {\"path\": \"" << json_escape(skipped.path)
               << "\", \"reason\": \"" << json_escape(skipped.reason) << "\"}"
               << (i + 1U == report.skipped_files.size() ? "\n" : ",\n");
    }
    output << "  ]\n}\n";
    return output.str();
}

} // namespace

const char* to_string(const ContextPreset preset) noexcept {
    switch (preset) {
    case ContextPreset::Overview: return "overview";
    case ContextPreset::Source: return "source";
    case ContextPreset::AllText: return "all-text";
    }
    return "overview";
}

Result<ContextPreset> parse_context_preset(const std::string& value) {
    if (value == "overview") return ContextPreset::Overview;
    if (value == "source") return ContextPreset::Source;
    if (value == "all-text") return ContextPreset::AllText;
    return Error{ErrorCode::InvalidArgument,
                 "Unknown context preset '" + value + "' (valid: overview, source, all-text)"};
}

Result<FileKind> parse_file_kind(const std::string& value) {
    if (value == "source") return FileKind::Source;
    if (value == "header") return FileKind::Header;
    if (value == "build_config") return FileKind::BuildConfig;
    if (value == "documentation") return FileKind::Documentation;
    if (value == "configuration") return FileKind::Configuration;
    if (value == "script") return FileKind::Script;
    if (value == "data") return FileKind::Data;
    if (value == "other") return FileKind::Other;
    if (value == "binary") return FileKind::Binary;
    return Error{ErrorCode::InvalidArgument,
                 "Unknown file kind '" + value + "' (valid: source, header, build_config, documentation, configuration, script, data, other, binary)"};
}

Result<ContextBuildReport> ContextBuilder::execute(
    const ProjectRoot& project,
    const ProjectIndex& index,
    const ContextBuildOptions& options) {
    if (options.max_total_bytes == 0U || options.chunk_bytes == 0U || options.max_file_bytes == 0U) {
        return Error{ErrorCode::InvalidArgument, "Context byte limits must be greater than zero"};
    }
    if (options.chunk_bytes > options.max_total_bytes) {
        return Error{ErrorCode::InvalidArgument, "--chunk-bytes cannot exceed --max-bytes"};
    }
    if (options.preset.has_value() &&
        (!options.files.empty() || !options.directories.empty() || !options.kinds.empty())) {
        return Error{ErrorCode::InvalidArgument,
                     "Use either --preset or explicit --file/--directory/--kind selectors, not both"};
    }
    if (!options.preset.has_value() && options.files.empty() && options.directories.empty() && options.kinds.empty()) {
        return Error{ErrorCode::InvalidArgument,
                     "Choose a preset or provide at least one --file, --directory, or --kind selector"};
    }

    for (const auto& path : options.files) {
        auto checked = path_components(path);
        if (!checked) return checked.error();
    }
    for (const auto& path : options.directories) {
        auto checked = path_components(path);
        if (!checked) return checked.error();
    }

    ContextBuildReport report;
    report.bundle_id = make_bundle_id();
    report.bundle_directory = project.metadata_path() / "contexts" / report.bundle_id;
    report.manifest_file = report.bundle_directory / "manifest.json";

    std::set<std::string> selected_paths;
    std::map<std::string, std::string> file_skip_reasons;
    std::map<std::string, std::uint64_t> total_segments_by_path;
    std::map<std::string, std::uint64_t> included_segments_by_path;

    const std::string header = make_part_header(index, options, report.bundle_id, 1U);
    if (header.size() >= options.chunk_bytes) {
        return Error{ErrorCode::OutputBudgetExceeded,
                     "--chunk-bytes is too small for the AIPA context header"};
    }

    struct PartBuffer {
        std::string filename;
        std::string content;
        std::set<std::string> source_files;
    };
    std::vector<PartBuffer> parts;
    std::uint64_t budget_used = 0;
    bool budget_exhausted = false;

    const auto append_segment = [&](const Segment& segment) -> Result<bool> {
        if (parts.empty()) {
            const std::uint64_t candidate_size = static_cast<std::uint64_t>(
                header.size() + segment.markdown.size());
            if (candidate_size > options.chunk_bytes) {
                if (!segment.source_path.empty()) {
                    file_skip_reasons[segment.source_path] = "segment exceeds --chunk-bytes";
                    return true;
                }
                return Error{ErrorCode::OutputBudgetExceeded,
                             "A project overview section exceeds --chunk-bytes"};
            }
            if (candidate_size > options.max_total_bytes) {
                budget_exhausted = true;
                return false;
            }
            PartBuffer part;
            part.filename = "context-001.md";
            part.content = header + segment.markdown;
            if (!segment.source_path.empty()) {
                part.source_files.insert(segment.source_path);
                ++included_segments_by_path[segment.source_path];
            }
            budget_used += candidate_size;
            parts.push_back(std::move(part));
            ++report.included_segments;
            return true;
        }

        PartBuffer& current = parts.back();
        const std::uint64_t append_size = static_cast<std::uint64_t>(1U + segment.markdown.size());
        if (current.content.size() + append_size <= options.chunk_bytes) {
            if (budget_used + append_size > options.max_total_bytes) {
                budget_exhausted = true;
                return false;
            }
            current.content += "\n";
            current.content += segment.markdown;
            if (!segment.source_path.empty()) {
                current.source_files.insert(segment.source_path);
                ++included_segments_by_path[segment.source_path];
            }
            budget_used += append_size;
            ++report.included_segments;
            return true;
        }

        const std::size_t next_part_number = parts.size() + 1U;
        if (next_part_number > 9999U) {
            return Error{ErrorCode::OutputBudgetExceeded, "Context bundle would exceed 9999 Markdown parts"};
        }
        const std::string next_header = make_part_header(index, options, report.bundle_id, next_part_number);
        const std::uint64_t candidate_size = static_cast<std::uint64_t>(
            next_header.size() + segment.markdown.size());
        if (candidate_size > options.chunk_bytes) {
            if (!segment.source_path.empty()) {
                file_skip_reasons[segment.source_path] = "segment exceeds --chunk-bytes";
                return true;
            }
            return Error{ErrorCode::OutputBudgetExceeded,
                         "A project overview section exceeds --chunk-bytes"};
        }
        if (budget_used + candidate_size > options.max_total_bytes) {
            budget_exhausted = true;
            return false;
        }

        PartBuffer part;
        std::ostringstream filename;
        filename << "context-" << std::setw(3) << std::setfill('0') << next_part_number << ".md";
        part.filename = filename.str();
        part.content = next_header + segment.markdown;
        if (!segment.source_path.empty()) {
            part.source_files.insert(segment.source_path);
            ++included_segments_by_path[segment.source_path];
        }
        budget_used += candidate_size;
        parts.push_back(std::move(part));
        ++report.included_segments;
        return true;
    };

    if (is_overview(options)) {
        for (const auto& file : index.files) {
            selected_paths.insert(file.relative_path);
        }
        report.selected_files = static_cast<std::uint64_t>(index.files.size());

        Segment summary{summary_section(index), {}};
        auto appended = append_segment(summary);
        if (!appended) return appended.error();
        if (!appended.value()) budget_exhausted = true;

        if (!budget_exhausted) {
            std::ostringstream table_header;
            table_header << "## File Inventory\n\n"
                         << "| Project-relative path | Kind | Status | Size (bytes) | Lines |\n"
                         << "|---|---|---|---:|---:|\n";
            Segment table{table_header.str(), {}};
            appended = append_segment(table);
            if (!appended) return appended.error();
            if (!appended.value()) budget_exhausted = true;
        }

        if (!budget_exhausted) {
            for (const auto& file : index.files) {
                std::ostringstream row;
                row << "| " << markdown_code_span(file.relative_path)
                    << " | `" << to_string(file.kind) << '`'
                    << " | `" << to_string(file.status) << '`'
                    << " | " << file.size_bytes
                    << " | " << (file.is_text ? std::to_string(file.line_count) : "-")
                    << " |\n";
                Segment segment{row.str(), file.relative_path};
                ++total_segments_by_path[file.relative_path];
                appended = append_segment(segment);
                if (!appended) return appended.error();
                if (!appended.value()) {
                    budget_exhausted = true;
                    break;
                }
            }
        }
    } else {
        std::vector<const FileEntry*> selected;
        for (const auto& file : index.files) {
            if (selected_by_options(file, options)) {
                selected.push_back(&file);
                selected_paths.insert(file.relative_path);
            }
        }
        report.selected_files = static_cast<std::uint64_t>(selected.size());

        const std::size_t reserved = header.size() + 2U;
        if (options.chunk_bytes <= reserved && !selected.empty()) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "--chunk-bytes is too small for the AIPA context header"};
        }

        // Process one source file at a time. This bounds temporary source-content
        // memory to max_file_bytes rather than accumulating the whole project.
        for (const FileEntry* file : selected) {
            if (!file->is_text || file->status != ScanStatus::Scanned) {
                file_skip_reasons[file->relative_path] =
                    file->status == ScanStatus::TooLarge ? "file exceeds scanner.max_file_size" :
                    file->status == ScanStatus::UnsupportedEncoding ? "unsupported text encoding" :
                    file->status == ScanStatus::Binary ? "binary file" :
                    "file is not an eligible UTF-8 text file";
                continue;
            }
            if (file->size_bytes > options.max_file_bytes) {
                file_skip_reasons[file->relative_path] = "file exceeds context.max_file_bytes";
                continue;
            }
            auto raw = read_indexed_file(project, *file, options.max_file_bytes);
            if (!raw) {
                if (raw.error().code == ErrorCode::FileTooLarge ||
                    raw.error().code == ErrorCode::UnsupportedEncoding) {
                    file_skip_reasons[file->relative_path] = raw.error().message;
                    continue;
                }
                return raw.error();
            }

            auto file_segments = make_file_segments(
                *file, raw.value(), options,
                static_cast<std::size_t>(options.chunk_bytes) - reserved);
            if (!file_segments) {
                if (file_segments.error().code == ErrorCode::OutputBudgetExceeded) {
                    file_skip_reasons[file->relative_path] = file_segments.error().message;
                    continue;
                }
                return file_segments.error();
            }
            total_segments_by_path[file->relative_path] =
                static_cast<std::uint64_t>(file_segments.value().size());
            for (const auto& segment : file_segments.value()) {
                auto appended = append_segment(segment);
                if (!appended) return appended.error();
                if (!appended.value()) {
                    budget_exhausted = true;
                    break;
                }
            }
            if (budget_exhausted) break;
        }
    }

    if (budget_exhausted) {
        for (const auto& path : selected_paths) {
            if (file_skip_reasons.contains(path)) continue;
            const std::uint64_t included = included_segments_by_path[path];
            const std::uint64_t total = total_segments_by_path[path];
            if (included == 0U) {
                file_skip_reasons[path] = "not included because --max-bytes was exhausted";
            } else if (included < total) {
                file_skip_reasons[path] = "only some content ranges were included before --max-bytes was exhausted";
            }
        }
    }

    if (parts.empty()) {
        if (budget_exhausted) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "--max-bytes is too small to include the first context section"};
        }
        // An empty custom selection should still produce a useful explanation.
        const std::string empty_message = "## Context Selection\n\nNo eligible file content matched the selection. "
            "Check the selection, scanner status, and configured size limits.\n";
        const std::uint64_t candidate_size = static_cast<std::uint64_t>(header.size() + empty_message.size());
        if (candidate_size > options.chunk_bytes || candidate_size > options.max_total_bytes) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "The context byte budgets are too small to hold an empty selection report"};
        }
        PartBuffer part;
        part.filename = "context-001.md";
        part.content = header + empty_message;
        parts.push_back(std::move(part));
        budget_used = candidate_size;
    }

    for (const auto& [path, reason] : file_skip_reasons) {
        report.skipped_files.push_back({path, reason});
    }

    std::string instructions_markdown;
    if (options.include_instructions) {
        instructions_markdown = aipa_instructions_markdown(index);
        if (instructions_markdown.size() > options.chunk_bytes) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "aipa-instructions.md exceeds --chunk-bytes; increase the chunk budget"};
        }
        const std::uint64_t instructions_bytes = static_cast<std::uint64_t>(instructions_markdown.size());
        if (instructions_bytes > options.max_total_bytes - std::min(options.max_total_bytes, budget_used)) {
            return Error{ErrorCode::OutputBudgetExceeded,
                         "aipa-instructions.md would exceed the combined --max-bytes budget"};
        }
        budget_used += instructions_bytes;
        report.instructions_filename = "aipa-instructions.md";
        report.instructions_size_bytes = instructions_bytes;
    }

    std::set<std::string> included_paths;
    for (const auto& part : parts) {
        included_paths.insert(part.source_files.begin(), part.source_files.end());
    }
    report.included_files = static_cast<std::uint64_t>(included_paths.size());

    auto directory_fd = create_bundle_directory(project, report.bundle_id, report.bundle_directory);
    if (!directory_fd) return directory_fd.error();

    for (const auto& part : parts) {
        auto written = write_new_file_at(directory_fd.value().get(), part.filename, part.content);
        if (!written) return written.error();
        ContextPartReport part_report;
        part_report.filename = part.filename;
        part_report.size_bytes = static_cast<std::uint64_t>(part.content.size());
        part_report.source_files.assign(part.source_files.begin(), part.source_files.end());
        report.total_markdown_bytes += part_report.size_bytes;
        report.parts.push_back(std::move(part_report));
    }

    if (!instructions_markdown.empty()) {
        auto instructions_written = write_new_file_at(
            directory_fd.value().get(), report.instructions_filename, instructions_markdown);
        if (!instructions_written) return instructions_written.error();
        report.total_markdown_bytes += report.instructions_size_bytes;
    }

    const std::string manifest = manifest_json(index, options, report);
    auto manifest_written = write_new_file_at(directory_fd.value().get(), "manifest.json", manifest);
    if (!manifest_written) return manifest_written.error();

    return report;
}

} // namespace aipa
