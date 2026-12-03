#pragma once

#include "aipa/core/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace aipa {

struct IgnoreConfig {
    std::vector<std::string> directories{
        ".git", ".aipa", "build", "cmake-build-*", "node_modules", "dist", ".cache"
    };
    std::vector<std::string> files{
        ".env", "*.pem", "*.key", "id_rsa", "credentials.json"
    };
};

struct ScannerConfig {
    bool recursive{true};
    bool follow_symlinks{false};
    bool include_hidden{false};
    std::uint64_t max_file_size{10ULL * 1024ULL * 1024ULL};
    IgnoreConfig ignore;
};

struct ContextConfig {
    std::uint64_t max_output_bytes{50'000};
    std::uint64_t max_file_bytes{1'048'576};
    bool include_line_numbers{true};
    bool include_hash{true};
};

struct ReaderConfig {
    std::uint64_t max_ranges{50};
    std::uint64_t max_files{100};
    std::uint64_t max_output_bytes{50'000};
    std::uint64_t max_chunk_bytes{40'000};
    std::uint64_t max_file_bytes{1'048'576};
    std::uint64_t max_request_bytes{262'144};
    std::uint64_t max_total_lines{20'000};
    std::uint64_t max_total_read_bytes{16'777'216};
    std::uint64_t workers{2};
};

struct ExchangeConfig {
    bool enabled{true};
    std::string root{".aipa/chat-exchange"};
    bool keep_history{true};
    std::uint64_t max_sessions{100};
    std::uint64_t max_bundle_bytes{200'000};
    std::uint64_t max_incoming_bytes{1'048'576};
};

struct WriterLimits {
    std::uint64_t max_single_file_bytes{5'242'880};
    std::uint64_t max_transaction_files{20};
    std::uint64_t max_total_transaction_bytes{16'777'216};
};

struct WriterConfig {
    bool require_confirmation{true};
    bool create_backup{true};
    bool allow_create{true};
    bool allow_delete{false};
    bool allow_rename{false};
    bool allow_outside_project{false};
    WriterLimits limits;
};

struct ProjectConfig {
    std::string name;
    std::uint32_t version{1};
    std::string root{"."};

    ScannerConfig scanner;
    ContextConfig context;
    ReaderConfig reader;
    ExchangeConfig exchange;
    WriterConfig writer;

    [[nodiscard]] static ProjectConfig defaults(std::string project_name);
    [[nodiscard]] static Result<ProjectConfig> load(const std::filesystem::path& config_file);
    [[nodiscard]] std::string to_toml() const;
};

} // namespace aipa
