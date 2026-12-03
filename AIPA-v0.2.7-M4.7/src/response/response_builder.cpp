#include "aipa/response/response_builder.hpp"

#include <algorithm>
#include <iomanip>
#include <filesystem>
#include <map>
#include <sstream>
#include <string_view>

namespace aipa {
namespace {

std::string json_escape(const std::string_view value) {
    std::ostringstream out;
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 0x20U) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[(ch >> 4U) & 0x0FU] << hex[ch & 0x0FU];
            } else {
                out << static_cast<char>(ch);
            }
        }
    }
    return out.str();
}

std::size_t longest_run(const std::string_view value, const char marker) {
    std::size_t longest = 0;
    std::size_t current = 0;
    for (const char ch : value) {
        if (ch == marker) {
            ++current;
            longest = std::max(longest, current);
        } else {
            current = 0;
        }
    }
    return longest;
}

std::string fence_for(const std::vector<std::string>& lines) {
    std::size_t ticks = 0;
    std::size_t tildes = 0;
    for (const auto& line : lines) {
        ticks = std::max(ticks, longest_run(line, '`'));
        tildes = std::max(tildes, longest_run(line, '~'));
    }
    const char marker = ticks <= tildes ? '`' : '~';
    const std::size_t length = std::max<std::size_t>(3U, (marker == '`' ? ticks : tildes) + 1U);
    return std::string(length, marker);
}

std::string markdown_escape(const std::string_view value) {
    constexpr std::string_view special = "\\`*_{}[]<>()#+-.!|";
    std::string escaped;
    escaped.reserve(value.size() + value.size() / 8U);
    for (const char ch : value) {
        if (special.find(ch) != std::string_view::npos) escaped.push_back('\\');
        if (ch == '\r' || ch == '\n') escaped.push_back(' ');
        else escaped.push_back(ch);
    }
    return escaped;
}

std::string language_for(const std::string& path) {
    const std::string extension = std::filesystem::path(path).extension().string();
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
    if (std::filesystem::path(path).filename() == "CMakeLists.txt") return "cmake";
    if (std::filesystem::path(path).filename() == "Makefile") return "makefile";
    return {};
}

std::string line_text(const std::uint64_t number, const std::string& content) {
    std::ostringstream out;
    out << std::setw(4) << std::setfill('0') << number << " | " << content << '\n';
    return out.str();
}

std::string block_prefix(const ReadFileResult& file,
                         const std::uint64_t start_line,
                         const std::uint64_t end_line,
                         const std::string& fence) {
    std::ostringstream out;
    out << "## File: " << markdown_escape(file.path) << "\n\n"
        << "SHA256: `" << file.sha256 << "`  \n"
        << "File lines: " << file.file_line_count << "  \n"
        << "### Requested lines: " << start_line << "-" << end_line << "\n\n"
        << fence << language_for(file.path) << '\n';
    return out.str();
}

std::string make_block(const ReadFileResult& file,
                       const ReadRangeContent& range,
                       const std::size_t first,
                       const std::size_t last,
                       const std::string& fence) {
    const std::uint64_t start_line = range.requested_range.start_line + static_cast<std::uint64_t>(first);
    const std::uint64_t end_line = start_line + static_cast<std::uint64_t>(last - first) - 1U;
    std::string output = block_prefix(file, start_line, end_line, fence);
    for (std::size_t i = first; i < last; ++i) {
        const std::uint64_t number = range.requested_range.start_line + static_cast<std::uint64_t>(i);
        output += line_text(number, range.lines[i]);
    }
    output += fence;
    output += "\n\n";
    return output;
}

std::string chunk_header(const ReadExecutionResult& result) {
    std::ostringstream out;
    out << "# AIPA Read Response\n\n"
        << "Protocol: `AIPA/1`  \n"
        << "Request ID: `" << result.request_id << "`  \n"
        << "Project ID: `" << result.project_id << "`  \n"
        << "Request status: **" << result.status << "**\n\n"
        << "---\n\n";
    return out.str();
}

std::string build_summary(const ReadExecutionResult& result, const std::uint64_t part_count,
                          const std::uint64_t output_bytes) {
    std::ostringstream out;
    out << "# AIPA Read Summary\n\n"
        << "Protocol: `AIPA/1`  \n"
        << "Request ID: `" << result.request_id << "`  \n"
        << "Project ID: `" << result.project_id << "`  \n"
        << "Status: **" << result.status << "**\n\n"
        << "## Statistics\n\n"
        << "| Metric | Value |\n|---|---:|\n"
        << "| Requested files | " << result.requested_files << " |\n"
        << "| Successful files | " << result.successful_files << " |\n"
        << "| Failed files | " << result.failed_files << " |\n"
        << "| Requested ranges | " << result.requested_ranges << " |\n"
        << "| Returned lines | " << result.returned_lines << " |\n"
        << "| Raw bytes read | " << result.raw_bytes_read << " |\n"
        << "| Response parts | " << part_count << " |\n"
        << "| Response part bytes | " << output_bytes << " |\n\n"
        << "## File Results\n\n"
        << "| File | Status | SHA-256 | Message |\n|---|---|---|---|\n";
    for (const auto& file : result.files) {
        const std::string path = markdown_escape(file.path);
        const std::string message = markdown_escape(file.message);
        out << "| " << path << " | " << file.status << " | `"
            << (file.sha256.empty() ? "-" : file.sha256) << "` | " << (message.empty() ? "-" : message) << " |\n";
    }
    out << "\n## Instructions for the AI\n\n"
        << "Use only code actually included in the response parts. A file with a non-SUCCESS status has no source content available. "
        << "The displayed SHA-256 identifies the exact raw file snapshot used for the returned line ranges.\n";
    return out.str();
}

std::string build_manifest(const ReadExecutionResult& result,
                           const std::vector<std::string>& parts,
                           const std::uint64_t markdown_bytes) {
    std::ostringstream out;
    out << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"protocol\": \"AIPA/1\",\n"
        << "  \"request_id\": \"" << json_escape(result.request_id) << "\",\n"
        << "  \"project_id\": \"" << json_escape(result.project_id) << "\",\n"
        << "  \"request_sha256\": \"" << result.request_sha256 << "\",\n"
        << "  \"status\": \"" << result.status << "\",\n"
        << "  \"statistics\": {\n"
        << "    \"requested_files\": " << result.requested_files << ",\n"
        << "    \"successful_files\": " << result.successful_files << ",\n"
        << "    \"failed_files\": " << result.failed_files << ",\n"
        << "    \"requested_ranges\": " << result.requested_ranges << ",\n"
        << "    \"returned_lines\": " << result.returned_lines << ",\n"
        << "    \"raw_bytes_read\": " << result.raw_bytes_read << ",\n"
        << "    \"markdown_bytes\": " << markdown_bytes << ",\n"
        << "    \"chunk_count\": " << parts.size() << "\n"
        << "  },\n"
        << "  \"files\": [\n";
    for (std::size_t i = 0; i < result.files.size(); ++i) {
        const auto& file = result.files[i];
        out << "    {\"path\": \"" << json_escape(file.path)
            << "\", \"status\": \"" << file.status
            << "\", \"message\": \"" << json_escape(file.message)
            << "\", \"sha256\": \"" << file.sha256
            << "\", \"file_line_count\": " << file.file_line_count
            << ", \"returned_ranges\": [";
        for (std::size_t j = 0; j < file.ranges.size(); ++j) {
            const auto& range = file.ranges[j];
            if (j != 0U) out << ", ";
            out << "{\"start_line\": " << range.requested_range.start_line
                << ", \"end_line\": " << range.requested_range.end_line << "}";
        }
        out << "]}" << (i + 1U == result.files.size() ? "\n" : ",\n");
    }
    out << "  ],\n  \"chunks\": [\n";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        out << "    {\"file\": \"response-" << std::setw(3) << std::setfill('0') << (i + 1U)
            << ".md\", \"size_bytes\": " << parts[i].size() << "}"
            << (i + 1U == parts.size() ? "\n" : ",\n");
    }
    out << "  ]\n}\n";
    return out.str();
}

} // namespace

Result<ResponseDocuments> ResponseBuilder::build(const ReadExecutionResult& result,
                                                  const std::uint64_t max_chunk_bytes,
                                                  const std::uint64_t max_total_bytes) {
    if (max_chunk_bytes == 0U || max_total_bytes == 0U) {
        return Error{ErrorCode::InvalidArgument, "Response byte limits must be positive"};
    }

    const std::string header = chunk_header(result);
    if (header.size() >= max_chunk_bytes) {
        return Error{ErrorCode::OutputBudgetExceeded, "Response chunk budget is too small for the required header"};
    }

    std::vector<std::string> blocks;
    for (const auto& file : result.files) {
        if (file.status != "SUCCESS") continue;
        for (const auto& range : file.ranges) {
            if (range.lines.empty()) continue;
            const std::string fence = fence_for(range.lines);
            std::size_t first = 0;
            while (first < range.lines.size()) {
                std::size_t best = first;
                std::uint64_t line_bytes = 0;
                for (std::size_t end = first + 1U; end <= range.lines.size(); ++end) {
                    const std::uint64_t number = range.requested_range.start_line + static_cast<std::uint64_t>(end - 1U);
                    line_bytes += static_cast<std::uint64_t>(line_text(number, range.lines[end - 1U]).size());
                    const std::uint64_t start_line = range.requested_range.start_line + static_cast<std::uint64_t>(first);
                    const std::uint64_t end_line = range.requested_range.start_line + static_cast<std::uint64_t>(end - 1U);
                    const std::string prefix = block_prefix(file, start_line, end_line, fence);
                    const std::uint64_t candidate_bytes = static_cast<std::uint64_t>(prefix.size()) +
                        line_bytes + static_cast<std::uint64_t>(fence.size() + 2U);
                    if (static_cast<std::uint64_t>(header.size()) + candidate_bytes > max_chunk_bytes) break;
                    best = end;
                }
                if (best == first) {
                    return Error{ErrorCode::OutputBudgetExceeded,
                                 "A single source line cannot fit within reader.max_chunk_bytes: " + file.path};
                }
                blocks.push_back(make_block(file, range, first, best, fence));
                first = best;
            }
        }
    }

    ResponseDocuments documents;
    std::string current = header;
    for (const auto& block : blocks) {
        if (current.size() + block.size() > max_chunk_bytes) {
            documents.response_parts.push_back(std::move(current));
            current = header;
        }
        if (current.size() + block.size() > max_chunk_bytes) {
            return Error{ErrorCode::OutputBudgetExceeded, "A response section exceeds the configured chunk budget"};
        }
        current += block;
    }
    if (!blocks.empty()) documents.response_parts.push_back(std::move(current));

    // Build summary once with the final output byte count (excluding the manifest itself).
    std::uint64_t part_bytes = 0;
    for (const auto& part : documents.response_parts) part_bytes += static_cast<std::uint64_t>(part.size());
    documents.summary_markdown = build_summary(result,
        static_cast<std::uint64_t>(documents.response_parts.size()), part_bytes);
    if (documents.summary_markdown.size() > max_chunk_bytes) {
        return Error{ErrorCode::OutputBudgetExceeded,
                     "Response summary requires " + std::to_string(documents.summary_markdown.size()) +
                     " bytes, exceeding reader.max_chunk_bytes (" + std::to_string(max_chunk_bytes) + ")"};
    }
    documents.total_markdown_bytes = part_bytes + static_cast<std::uint64_t>(documents.summary_markdown.size());
    if (documents.total_markdown_bytes > max_total_bytes) {
        return Error{ErrorCode::OutputBudgetExceeded,
                     "Complete response requires " + std::to_string(documents.total_markdown_bytes) +
                     " Markdown bytes, exceeding the effective budget of " + std::to_string(max_total_bytes)};
    }
    documents.manifest_json = build_manifest(result, documents.response_parts, documents.total_markdown_bytes);
    return documents;
}

} // namespace aipa
