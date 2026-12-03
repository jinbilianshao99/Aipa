#pragma once

#include "aipa/core/result.hpp"
#include "aipa/index/project_index.hpp"
#include "aipa/project/project_root.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aipa {

struct FileSnapshot {
    std::string relative_path;
    std::string sha256;
    std::uint64_t raw_size_bytes{0};
    std::vector<std::string> lines;
};

class SafeFileReader {
public:
    [[nodiscard]] static Result<FileSnapshot> read(
        const ProjectRoot& project,
        const FileEntry& entry,
        std::uint64_t max_file_bytes);
};

} // namespace aipa
