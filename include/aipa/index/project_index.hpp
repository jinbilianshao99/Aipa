#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aipa {

enum class FileKind {
    Source,
    Header,
    BuildConfig,
    Documentation,
    Configuration,
    Script,
    Data,
    Other,
    Binary
};

enum class ScanStatus {
    Scanned,
    Binary,
    TooLarge,
    UnsupportedEncoding,
    Unreadable
};

[[nodiscard]] const char* to_string(FileKind kind) noexcept;
[[nodiscard]] const char* to_string(ScanStatus status) noexcept;

struct FileEntry {
    std::string relative_path;
    FileKind kind{FileKind::Other};
    ScanStatus status{ScanStatus::Scanned};
    std::uint64_t size_bytes{0};
    std::int64_t modified_time_ns{0};
    bool is_text{false};
    std::uint64_t line_count{0};
    std::string encoding{"unknown"};
    std::string sha256;
};

struct ScanStatistics {
    std::uint64_t files_seen{0};
    std::uint64_t files_indexed{0};
    std::uint64_t text_files{0};
    std::uint64_t binary_files{0};
    std::uint64_t too_large_files{0};
    std::uint64_t unsupported_files{0};
    std::uint64_t unreadable_files{0};
    std::uint64_t directories_skipped{0};
    std::uint64_t files_excluded{0};
};

struct ProjectIndex {
    std::uint32_t schema_version{1};
    std::string project_id;
    std::string project_name;
    std::string scanned_at;
    ScanStatistics statistics;
    std::vector<FileEntry> files;
};

} // namespace aipa
