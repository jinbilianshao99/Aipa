#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_root.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace aipa {

enum class ContextPreset {
    Overview,
    Source,
    AllText
};

[[nodiscard]] const char* to_string(ContextPreset preset) noexcept;
[[nodiscard]] Result<ContextPreset> parse_context_preset(const std::string& value);
[[nodiscard]] Result<FileKind> parse_file_kind(const std::string& value);

struct ContextBuildOptions {
    // A preset is used when no explicit file/directory/kind selectors are set.
    std::optional<ContextPreset> preset{ContextPreset::Overview};
    std::vector<std::string> files;
    std::vector<std::string> directories;
    std::vector<FileKind> kinds;

    // max_total_bytes applies to all generated context-*.md parts combined.
    // chunk_bytes is the upper bound for an individual Markdown part.
    std::uint64_t max_total_bytes{0}; // 0: use [context].max_output_bytes
    std::uint64_t chunk_bytes{0};     // 0: use min(max_total_bytes, 40000)
    std::uint64_t max_file_bytes{0};  // 0: use [context].max_file_bytes

    bool include_line_numbers{true};
    bool include_hash{true};
    bool include_instructions{false};
};

struct ContextPartReport {
    std::string filename;
    std::uint64_t size_bytes{0};
    std::vector<std::string> source_files;
};

struct ContextSkippedFile {
    std::string path;
    std::string reason;
};

struct ContextBuildReport {
    std::string bundle_id;
    std::filesystem::path bundle_directory;
    std::filesystem::path manifest_file;
    std::string instructions_filename;
    std::uint64_t instructions_size_bytes{0};
    std::vector<ContextPartReport> parts;
    std::vector<ContextSkippedFile> skipped_files;
    std::uint64_t total_markdown_bytes{0};
    std::uint64_t selected_files{0};
    std::uint64_t included_files{0};
    std::uint64_t included_segments{0};
};

class ContextBuilder {
public:
    [[nodiscard]] static Result<ContextBuildReport> execute(
        const ProjectRoot& project,
        const ProjectIndex& index,
        const ContextBuildOptions& options);
};

} // namespace aipa
