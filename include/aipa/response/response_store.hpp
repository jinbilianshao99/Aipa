#pragma once

#include "aipa/core/result.hpp"
#include "aipa/project/project_root.hpp"
#include "aipa/response/response_builder.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace aipa {

class ResponseStore {
public:
    [[nodiscard]] static Result<std::optional<std::filesystem::path>> find_existing(
        const ProjectRoot& project,
        const std::string& request_id,
        std::string_view request_sha256);

    [[nodiscard]] static Result<std::filesystem::path> save(
        const ProjectRoot& project,
        const std::string& request_id,
        std::string_view original_request,
        const ResponseDocuments& documents);

    [[nodiscard]] static Result<std::filesystem::path> save_attempt(
        const ProjectRoot& project,
        const std::string& request_id,
        const std::string& attempt_id,
        std::string_view original_request,
        const ResponseDocuments& documents);

};

} // namespace aipa
