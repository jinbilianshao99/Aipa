#include "aipa/project/project_root.hpp"

#include "aipa/core/error.hpp"
#include "aipa/project/project_config.hpp"

#include <array>
#include <fstream>
#include <system_error>
#include <vector>

namespace aipa {
namespace fs = std::filesystem;
namespace {

Error io_error(std::string message) {
    return Error{ErrorCode::IoError, std::move(message)};
}

bool path_has_prefix(const fs::path& path, const fs::path& prefix) {
    auto path_it = path.begin();
    auto prefix_it = prefix.begin();
    for (; prefix_it != prefix.end(); ++prefix_it, ++path_it) {
        if (path_it == path.end() || *path_it != *prefix_it) {
            return false;
        }
    }
    return true;
}

Result<void> ensure_directory(const fs::path& directory, std::vector<fs::path>& created) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(directory, ec);
    if (!ec && fs::exists(status)) {
        if (fs::is_symlink(status)) {
            return Error{ErrorCode::SymlinkNotAllowed,
                         "Refusing to use symlink as AIPA metadata directory: " + directory.string()};
        }
        if (!fs::is_directory(status)) {
            return Error{ErrorCode::InvalidProjectRoot,
                         "AIPA metadata path exists but is not a directory: " + directory.string()};
        }
        return success();
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return io_error("Unable to inspect directory '" + directory.string() + "': " + ec.message());
    }

    ec.clear();
    if (!fs::create_directory(directory, ec) || ec) {
        return io_error("Unable to create directory '" + directory.string() + "': " + ec.message());
    }
    created.push_back(directory);
    fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) {
        return io_error("Unable to restrict permissions on '" + directory.string() + "': " + ec.message());
    }
    return success();
}

void cleanup_created_directories(const std::vector<fs::path>& created) {
    std::error_code ignored;
    for (auto it = created.rbegin(); it != created.rend(); ++it) {
        fs::remove(*it, ignored); // Only removes an empty directory.
        ignored.clear();
    }
}

} // namespace

Result<ProjectRoot> ProjectRoot::open(const fs::path& root) {
    if (root.empty()) {
        return Error{ErrorCode::InvalidArgument, "Project root path must not be empty"};
    }

    std::error_code ec;
    const fs::path canonical_root = fs::canonical(root, ec);
    if (ec) {
        return Error{ErrorCode::ProjectNotFound,
                     "Project directory does not exist or cannot be resolved: " + root.string()};
    }
    if (!fs::is_directory(canonical_root, ec) || ec) {
        return Error{ErrorCode::InvalidProjectRoot,
                     "Project root is not a directory: " + canonical_root.string()};
    }

    const fs::path config = canonical_root / "aipa.toml";
    const fs::file_status config_status = fs::symlink_status(config, ec);
    if (ec || !fs::exists(config_status)) {
        return Error{ErrorCode::ConfigNotFound,
                     "No aipa.toml found in project root: " + canonical_root.string()};
    }
    if (fs::is_symlink(config_status)) {
        return Error{ErrorCode::SymlinkNotAllowed,
                     "Project configuration must not be a symbolic link: " + config.string()};
    }
    if (!fs::is_regular_file(config_status)) {
        return Error{ErrorCode::InvalidConfig,
                     "aipa.toml is not a regular file: " + config.string()};
    }

    return ProjectRoot{canonical_root};
}

Result<ProjectRoot> ProjectRoot::discover(const fs::path& start) {
    if (start.empty()) {
        return Error{ErrorCode::InvalidArgument, "Discovery start path must not be empty"};
    }

    std::error_code ec;
    fs::path current = fs::absolute(start, ec);
    if (ec) {
        return io_error("Unable to make discovery path absolute: " + ec.message());
    }

    if (fs::exists(current, ec) && !ec && !fs::is_directory(current, ec)) {
        current = current.parent_path();
    }
    if (ec) {
        return io_error("Unable to inspect discovery path: " + ec.message());
    }

    current = fs::weakly_canonical(current, ec);
    if (ec) {
        return io_error("Unable to resolve discovery path: " + ec.message());
    }

    while (!current.empty()) {
        const fs::path candidate = current / "aipa.toml";
        const fs::file_status status = fs::symlink_status(candidate, ec);
        if (!ec && fs::exists(status)) {
            return open(current);
        }
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return io_error("Unable to inspect '" + candidate.string() + "': " + ec.message());
        }
        ec.clear();

        const fs::path parent = current.parent_path();
        if (parent == current) {
            break;
        }
        current = parent;
    }

    return Error{ErrorCode::ProjectNotFound,
                 "Unable to find aipa.toml in the current directory or its parents"};
}

Result<ProjectRoot> ProjectRoot::initialize(const fs::path& root, const std::string& project_name) {
    if (root.empty()) {
        return Error{ErrorCode::InvalidArgument, "Project root path must not be empty"};
    }

    std::error_code ec;
    const fs::path canonical_root = fs::canonical(root, ec);
    if (ec || !fs::is_directory(canonical_root, ec) || ec) {
        return Error{ErrorCode::InvalidProjectRoot,
                     "Initialization target must be an existing directory: " + root.string()};
    }

    const fs::path config_path = canonical_root / "aipa.toml";
    const fs::file_status config_status = fs::symlink_status(config_path, ec);
    if (!ec && fs::exists(config_status)) {
        return Error{ErrorCode::ProjectAlreadyInitialized,
                     "aipa.toml already exists: " + config_path.string()};
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return io_error("Unable to inspect config path: " + ec.message());
    }
    ec.clear();

    std::string name = project_name;
    if (name.empty()) {
        name = canonical_root.filename().string();
    }
    if (name.empty()) {
        name = "project";
    }

    const fs::path metadata = canonical_root / ".aipa";
    const std::array<fs::path, 10> directories{
        metadata,
        metadata / "index",
        metadata / "exports",
        metadata / "contexts",
        metadata / "requests",
        metadata / "responses",
        metadata / "patches",
        metadata / "backups",
        metadata / "transactions",
        metadata / "logs"
    };

    std::vector<fs::path> created_directories;
    for (const auto& directory : directories) {
        auto result = ensure_directory(directory, created_directories);
        if (!result) {
            cleanup_created_directories(created_directories);
            return result.error();
        }
    }

    const fs::path temporary_config = canonical_root / ".aipa.toml.tmp";
    const fs::file_status temp_status = fs::symlink_status(temporary_config, ec);
    if (!ec && fs::exists(temp_status)) {
        cleanup_created_directories(created_directories);
        return Error{ErrorCode::IoError,
                     "Temporary config file already exists; inspect it before retrying: " + temporary_config.string()};
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        cleanup_created_directories(created_directories);
        return io_error("Unable to inspect temporary config path: " + ec.message());
    }
    ec.clear();

    const ProjectConfig config = ProjectConfig::defaults(name);
    {
        std::ofstream output(temporary_config, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!output) {
            cleanup_created_directories(created_directories);
            return io_error("Unable to create temporary config file: " + temporary_config.string());
        }
        const std::string contents = config.to_toml();
        output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        output.flush();
        if (!output) {
            output.close();
            fs::remove(temporary_config, ec);
            cleanup_created_directories(created_directories);
            return io_error("Unable to write temporary config file: " + temporary_config.string());
        }
    }

    fs::rename(temporary_config, config_path, ec);
    if (ec) {
        const std::string rename_message = ec.message();
        std::error_code cleanup_error;
        fs::remove(temporary_config, cleanup_error);
        cleanup_created_directories(created_directories);
        return io_error("Unable to finalize aipa.toml: " + rename_message);
    }

    return ProjectRoot{canonical_root};
}

fs::path ProjectRoot::config_path() const {
    return root_ / "aipa.toml";
}

fs::path ProjectRoot::metadata_path() const {
    return root_ / ".aipa";
}

Result<fs::path> ProjectRoot::resolve_relative(const fs::path& relative, const bool must_exist) const {
    if (relative.empty() || relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) {
        return Error{ErrorCode::PathOutsideProject,
                     "Expected a non-empty project-relative path: " + relative.string()};
    }

    fs::path candidate = root_;
    for (const auto& component : relative) {
        if (component == "..") {
            return Error{ErrorCode::PathOutsideProject,
                         "Parent-directory components are not allowed: " + relative.string()};
        }
        if (component == "." || component.empty()) {
            continue;
        }
        candidate /= component;

        std::error_code ec;
        const fs::file_status status = fs::symlink_status(candidate, ec);
        if (!ec && fs::exists(status) && fs::is_symlink(status)) {
            return Error{ErrorCode::SymlinkNotAllowed,
                         "Symbolic links are not allowed in project paths: " + relative.string()};
        }
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return io_error("Unable to inspect path component '" + candidate.string() + "': " + ec.message());
        }
    }

    candidate = candidate.lexically_normal();
    if (!path_has_prefix(candidate, root_)) {
        return Error{ErrorCode::PathOutsideProject,
                     "Resolved path is outside project root: " + relative.string()};
    }

    if (must_exist) {
        std::error_code ec;
        if (!fs::exists(candidate, ec) || ec) {
            return Error{ErrorCode::FileNotFound,
                         "Project path does not exist: " + relative.string()};
        }
    }

    return candidate;
}

} // namespace aipa
