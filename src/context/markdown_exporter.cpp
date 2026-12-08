#include "aipa/context/markdown_exporter.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string_view>
#include <vector>
#include <system_error>
#include <unistd.h>

namespace aipa {
namespace fs = std::filesystem;
namespace {

struct TreeNode {
    std::map<std::string, TreeNode> directories;
    std::vector<const FileEntry*> files;
};

void insert_file(TreeNode& root, const FileEntry& file) {
    fs::path path(file.relative_path);
    TreeNode* current = &root;
    for (auto it = path.begin(); it != path.end(); ++it) {
        const auto next = std::next(it);
        if (next == path.end()) {
            current->files.push_back(&file);
        } else {
            current = &current->directories[it->string()];
        }
    }
}

void render_tree(const TreeNode& node, std::ostream& output,
                 const std::string& prefix) {
    struct Item { std::string name; const TreeNode* directory; const FileEntry* file; };
    std::vector<Item> items;
    items.reserve(node.directories.size() + node.files.size());
    for (const auto& [name, child] : node.directories) items.push_back({name + "/", &child, nullptr});
    for (const FileEntry* file : node.files) {
        const fs::path path(file->relative_path);
        items.push_back({path.filename().string(), nullptr, file});
    }
    std::sort(items.begin(), items.end(), [](const Item& lhs, const Item& rhs) {
        return lhs.name < rhs.name;
    });

    for (std::size_t i = 0; i < items.size(); ++i) {
        const bool last = i + 1U == items.size();
        output << prefix << (last ? "└── " : "├── ") << items[i].name;
        if (items[i].file != nullptr) {
            output << "  `" << items[i].file->line_count << " lines, "
                   << items[i].file->size_bytes << " bytes`";
        }
        output << '\n';
        if (items[i].directory != nullptr) {
            render_tree(*items[i].directory, output,
                        prefix + (last ? "    " : "│   "));
        }
    }
}

std::string visible_path(std::string value) {
    std::string output;
    output.reserve(value.size());
    for (const char ch : value) {
        switch (ch) {
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        case '|': output += "\\|"; break;
        default: output.push_back(ch); break;
        }
    }
    return output;
}

std::size_t longest_backtick_run(const std::string_view value) {
    std::size_t longest = 0;
    std::size_t current = 0;
    for (const char ch : value) {
        if (ch == '`') {
            ++current;
            longest = std::max(longest, current);
        } else {
            current = 0;
        }
    }
    return longest;
}

std::string markdown_code_span(const std::string& value) {
    const std::string escaped = visible_path(value);
    const std::string delimiter(longest_backtick_run(escaped) + 1U, '`');
    const bool needs_padding = !escaped.empty() &&
        (escaped.front() == '`' || escaped.back() == '`' ||
         (escaped.front() == ' ' && escaped.back() == ' '));
    return delimiter + (needs_padding ? " " : "") + escaped +
           (needs_padding ? " " : "") + delimiter;
}

Result<void> write_atomic(const fs::path& target, const std::string& data) {
    std::error_code ec;
    if (!fs::is_directory(target.parent_path(), ec) || ec) {
        return Error{ErrorCode::IoError, "Output directory does not exist: " + target.parent_path().string()};
    }
    const fs::path temp_path{target.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()))};
    const auto temp_status = fs::symlink_status(temp_path, ec);
    if (!ec && fs::exists(temp_status)) {
        return Error{ErrorCode::IoError, "Temporary output already exists: " + temp_path.string()};
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return Error{ErrorCode::IoError, "Unable to inspect temporary output: " + ec.message()};
    }
    {
        std::ofstream output(temp_path, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!output) return Error{ErrorCode::IoError, "Unable to create output: " + temp_path.string()};
        output.write(data.data(), static_cast<std::streamsize>(data.size()));
        output.flush();
        if (!output) {
            output.close();
            fs::remove(temp_path, ec);
            return Error{ErrorCode::IoError, "Unable to write output: " + temp_path.string()};
        }
    }
    fs::rename(temp_path, target, ec);
    if (ec) {
        const std::string message = ec.message();
        std::error_code ignored;
        fs::remove(temp_path, ignored);
        return Error{ErrorCode::IoError, "Unable to finalize output: " + message};
    }
    return success();
}

std::string status_summary(const ScanStatistics& s) {
    std::ostringstream out;
    out << "- Files indexed: " << s.files_indexed << '\n'
        << "- Text files: " << s.text_files << '\n'
        << "- Binary files: " << s.binary_files << '\n'
        << "- Too large: " << s.too_large_files << '\n'
        << "- Unsupported encoding: " << s.unsupported_files << '\n'
        << "- Unreadable: " << s.unreadable_files << '\n'
        << "- Excluded: " << s.files_excluded << '\n'
        << "- Directories skipped: " << s.directories_skipped << '\n';
    return out.str();
}

} // namespace

Result<void> MarkdownExporter::write_project_map(const ProjectIndex& index, const fs::path& output_file) {
    TreeNode tree;
    for (const auto& file : index.files) insert_file(tree, file);

    std::size_t fence_length = std::max<std::size_t>(3U, longest_backtick_run(index.project_name) + 1U);
    for (const auto& file : index.files) {
        fence_length = std::max(fence_length, longest_backtick_run(file.relative_path) + 1U);
    }
    const std::string fence(fence_length, '`');

    std::ostringstream output;
    output << "# Project: " << index.project_name << "\n\n"
           << "## Project Information\n\n"
           << "- Project ID: `" << index.project_id << "`\n"
           << "- Root: `.` (all file paths are project-relative)\n"
           << "- Scanned at: " << index.scanned_at << "\n"
           << "- Indexed files: " << index.files.size() << "\n\n"
           << "## Scan Statistics\n\n"
           << status_summary(index.statistics) << '\n'
           << "## Directory Structure\n\n"
           << fence << "text\n" << visible_path(index.project_name) << "/\n";
    render_tree(tree, output, "");
    output << fence << "\n\n"
           << "## Notes\n\n"
           << "This map contains file metadata, not source file contents. "
           << "Use AIPA file-range reading to retrieve code before making changes.\n";
    return write_atomic(output_file, output.str());
}

Result<void> MarkdownExporter::write_file_list(const ProjectIndex& index, const fs::path& output_file) {
    std::ostringstream output;
    output << "# File List: " << index.project_name << "\n\n"
           << "Project ID: `" << index.project_id << "`  \n"
           << "Scanned at: " << index.scanned_at << "\n\n"
           << "| Path | Kind | Status | Size (bytes) | Lines | Encoding | SHA-256 |\n"
           << "|---|---|---|---:|---:|---|---|\n";
    for (const auto& file : index.files) {
        output << "| " << markdown_code_span(file.relative_path)
               << " | " << to_string(file.kind)
               << " | " << to_string(file.status)
               << " | " << file.size_bytes
               << " | " << (file.is_text ? std::to_string(file.line_count) : "-")
               << " | " << file.encoding
               << " | `" << (file.sha256.empty() ? "-" : file.sha256) << "` |\n";
    }
    output << "\n" << status_summary(index.statistics);
    return write_atomic(output_file, output.str());
}

} // namespace aipa
