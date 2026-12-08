#pragma once

#include "aipa/core/result.hpp"

#include <filesystem>
#include <string>

namespace aipa {

class ProjectRoot {
public:
    [[nodiscard]] static Result<ProjectRoot> open(const std::filesystem::path& root);
    [[nodiscard]] static Result<ProjectRoot> discover(
        const std::filesystem::path& start = std::filesystem::current_path());
    [[nodiscard]] static Result<ProjectRoot> initialize(
        const std::filesystem::path& root,
        const std::string& project_name = {});

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return root_; }
    [[nodiscard]] std::filesystem::path config_path() const;
    [[nodiscard]] std::filesystem::path metadata_path() const;

    // Legacy lexical path guard for callers that need a resolved path.
    // Security-sensitive M1/M2 file reads use descriptor-relative openat() instead.
    [[nodiscard]] Result<std::filesystem::path> resolve_relative(
        const std::filesystem::path& relative,
        bool must_exist = true) const;

private:
    explicit ProjectRoot(std::filesystem::path root) : root_(std::move(root)) {}
    std::filesystem::path root_;
};

} // namespace aipa
