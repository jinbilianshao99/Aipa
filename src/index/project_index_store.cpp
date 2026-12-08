#include "aipa/index/project_index_store.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace aipa {
namespace {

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

Result<void> write_atomic(const std::filesystem::path& target, const std::string& data) {
    std::error_code ec;
    if (!std::filesystem::is_directory(target.parent_path(), ec) || ec) {
        return Error{ErrorCode::IoError, "Output directory does not exist: " + target.parent_path().string()};
    }

    const auto temporary = target.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
    const std::filesystem::path temp_path{temporary};
    const auto temp_status = std::filesystem::symlink_status(temp_path, ec);
    if (!ec && std::filesystem::exists(temp_status)) {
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
            std::filesystem::remove(temp_path, ec);
            return Error{ErrorCode::IoError, "Unable to write output: " + temp_path.string()};
        }
    }

    std::filesystem::rename(temp_path, target, ec);
    if (ec) {
        const std::string message = ec.message();
        std::error_code ignored;
        std::filesystem::remove(temp_path, ignored);
        return Error{ErrorCode::IoError, "Unable to finalize output '" + target.string() + "': " + message};
    }
    return success();
}

} // namespace

Result<void> ProjectIndexStore::save_json(const ProjectIndex& index,
                                          const std::filesystem::path& output_file) {
    std::ostringstream output;
    output << "{\n"
           << "  \"schema_version\": " << index.schema_version << ",\n"
           << "  \"project_id\": \"" << json_escape(index.project_id) << "\",\n"
           << "  \"project_name\": \"" << json_escape(index.project_name) << "\",\n"
           << "  \"scanned_at\": \"" << json_escape(index.scanned_at) << "\",\n"
           << "  \"statistics\": {\n"
           << "    \"files_seen\": " << index.statistics.files_seen << ",\n"
           << "    \"files_indexed\": " << index.statistics.files_indexed << ",\n"
           << "    \"text_files\": " << index.statistics.text_files << ",\n"
           << "    \"binary_files\": " << index.statistics.binary_files << ",\n"
           << "    \"too_large_files\": " << index.statistics.too_large_files << ",\n"
           << "    \"unsupported_files\": " << index.statistics.unsupported_files << ",\n"
           << "    \"unreadable_files\": " << index.statistics.unreadable_files << ",\n"
           << "    \"directories_skipped\": " << index.statistics.directories_skipped << ",\n"
           << "    \"files_excluded\": " << index.statistics.files_excluded << "\n"
           << "  },\n"
           << "  \"files\": [\n";

    for (std::size_t i = 0; i < index.files.size(); ++i) {
        const FileEntry& file = index.files[i];
        output << "    {\n"
               << "      \"path\": \"" << json_escape(file.relative_path) << "\",\n"
               << "      \"kind\": \"" << to_string(file.kind) << "\",\n"
               << "      \"status\": \"" << to_string(file.status) << "\",\n"
               << "      \"size_bytes\": " << file.size_bytes << ",\n"
               << "      \"modified_time_ns\": " << file.modified_time_ns << ",\n"
               << "      \"is_text\": " << (file.is_text ? "true" : "false") << ",\n"
               << "      \"line_count\": " << file.line_count << ",\n"
               << "      \"encoding\": \"" << json_escape(file.encoding) << "\",\n"
               << "      \"sha256\": \"" << file.sha256 << "\"\n"
               << "    }" << (i + 1U == index.files.size() ? "\n" : ",\n");
    }
    output << "  ]\n}\n";
    return write_atomic(output_file, output.str());
}

} // namespace aipa
