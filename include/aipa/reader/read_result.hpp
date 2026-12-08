#pragma once

#include "aipa/protocol/read_request.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aipa {

struct ReadRangeContent {
    ReadRange requested_range;
    std::vector<std::string> lines;
};

struct ReadFileResult {
    std::string path;
    std::string status;
    std::string message;
    std::string sha256;
    std::uint64_t file_line_count{0};
    std::uint64_t raw_size_bytes{0};
    std::vector<ReadRangeContent> ranges;
};

struct ReadExecutionResult {
    std::string request_id;
    std::string project_id;
    std::string status;
    std::string request_sha256;
    std::uint64_t requested_files{0};
    std::uint64_t successful_files{0};
    std::uint64_t failed_files{0};
    std::uint64_t requested_ranges{0};
    std::uint64_t returned_lines{0};
    std::uint64_t raw_bytes_read{0};
    std::vector<ReadFileResult> files;
};

} // namespace aipa
