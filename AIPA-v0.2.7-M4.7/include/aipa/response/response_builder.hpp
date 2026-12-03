#pragma once

#include "aipa/core/result.hpp"
#include "aipa/reader/read_result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aipa {

struct ResponseDocuments {
    std::string summary_markdown;
    std::vector<std::string> response_parts;
    std::string manifest_json;
    std::uint64_t total_markdown_bytes{0};
};

class ResponseBuilder {
public:
    [[nodiscard]] static Result<ResponseDocuments> build(
        const ReadExecutionResult& result,
        std::uint64_t max_chunk_bytes,
        std::uint64_t max_total_bytes);
};

} // namespace aipa
