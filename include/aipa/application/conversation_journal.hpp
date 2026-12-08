#pragma once

#include "aipa/core/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace aipa {

struct JournalArchiveInfo {
    std::string filename;
    std::uint64_t size_bytes{0};
    std::string sha256;
    bool checksum_valid{false};
};

struct JournalIntegrityReport {
    std::uint64_t current_size_bytes{0};
    std::string current_sha256;
    std::uint64_t archive_count{0};
    std::uint64_t archive_size_bytes{0};
    std::vector<std::string> issues;

    [[nodiscard]] bool ok() const noexcept { return issues.empty(); }
};

// Per-session append-only interaction history plus user-maintained task notes.
// Files are opened relative to a no-follow session directory descriptor.
class ConversationJournal {
public:
    static constexpr std::uint64_t max_log_bytes = 10ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t rotation_threshold_bytes = 8ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t max_archived_bytes = 100ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t max_archive_files = 100ULL;
    static constexpr std::uint64_t max_notes_bytes = 256ULL * 1024ULL;

    [[nodiscard]] static Result<void> append_event(
        const std::filesystem::path& session_directory,
        std::string_view role,
        std::string_view event,
        std::string_view content);

    [[nodiscard]] static Result<void> append_user_note(
        const std::filesystem::path& session_directory,
        std::string_view note);

    [[nodiscard]] static Result<std::string> read_user_notes(
        const std::filesystem::path& session_directory);

    [[nodiscard]] static Result<std::string> read_recent_log(
        const std::filesystem::path& session_directory,
        std::uint64_t max_bytes = 48ULL * 1024ULL);

    [[nodiscard]] static Result<std::vector<JournalArchiveInfo>> list_archives(
        const std::filesystem::path& session_directory);

    // Verifies immutable archive sidecars. The active log is fingerprinted in
    // the report but cannot be compared to a prior digest until it is archived.
    [[nodiscard]] static Result<JournalIntegrityReport> verify_integrity(
        const std::filesystem::path& session_directory);
};

} // namespace aipa
