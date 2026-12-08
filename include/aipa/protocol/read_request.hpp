#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aipa {

struct ReadRange {
    std::uint64_t start_line{1};
    std::uint64_t end_line{1};
};

struct ReadFileRequest {
    std::string path;
    std::optional<std::string> expected_sha256;
    std::vector<ReadRange> ranges;
};

struct ReadBudget {
    std::optional<std::uint64_t> max_output_bytes;
};

struct ReadRequest {
    std::string protocol;
    std::string kind;
    std::string request_id;
    std::string project_id;
    ReadBudget budget;
    std::vector<ReadFileRequest> files;
};

} // namespace aipa
