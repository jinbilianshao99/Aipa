#include "aipa/application/patch_service.hpp"

#include "aipa/index/hash.hpp"
#include "aipa/protocol/json_value.hpp"

#if defined(AIPA_BUILD_TESTING)
#include <mutex>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <fnmatch.h>
#include <iomanip>
#include <limits>
#include <sstream>
#include <set>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>

namespace aipa {
namespace fs = std::filesystem;
namespace {

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(const int fd) : fd_(fd) {}
    ~UniqueFd() { if (fd_ >= 0) (void)::close(fd_); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) (void)::close(fd_);
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
private:
    int fd_{-1};
};

struct ParentHandle {
    UniqueFd directory;
    std::string basename;
};

struct RawFile {
    std::string content;
    std::uint32_t mode{0644U};
};

struct TransactionFile {
    std::string path;
    bool existed{false};
    bool is_directory{false};
    std::uint32_t mode{0644U};
    std::string old_hash;
    std::string new_hash;
    std::string backup_relative;
    std::string stage_name;
};

struct Transaction {
    std::string patch_id;
    std::string state;
    std::vector<TransactionFile> files;
};

Error io_error(std::string message) {
    return Error{ErrorCode::IoError, std::move(message)};
}

Error patch_conflict(std::string message) {
    return Error{ErrorCode::PatchConflict, std::move(message)};
}

bool is_hex_hash(const std::string_view hash) {
    return hash.size() == 64U && std::all_of(hash.begin(), hash.end(), [](const unsigned char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

bool is_safe_id(const std::string_view id) {
    if (id.empty() || id.size() > 64U) return false;
    const auto first = static_cast<unsigned char>(id.front());
    if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') ||
          (first >= '0' && first <= '9'))) return false;
    return std::all_of(id.begin(), id.end(), [](const unsigned char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
}

std::vector<std::string> split_path(const std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
        parts.emplace_back(path.substr(start, end - start));
        if (slash == std::string_view::npos) break;
        start = slash + 1U;
    }
    return parts;
}

bool safe_relative_path(const std::string_view path) {
    if (path.empty() || path.size() > 1024U || path.front() == '/' ||
        path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
    for (const unsigned char ch : path) {
        if (ch < 0x20U || ch == 0x7FU) return false;
    }
    const auto parts = split_path(path);
    if (parts.empty() || parts.front() == ".aipa" || parts.front() == ".git" ||
        parts.front() == "aipa.toml") return false;
    for (const auto& part : parts) {
        if (part.empty() || part == "." || part == ".." || part.front() == '.') return false;
    }
    return true;
}

bool is_ignored_directory(const ProjectConfig& config, const std::string_view component) {
    for (const auto& pattern : config.scanner.ignore.directories) {
        if (pattern == component) return true;
        if (pattern.ends_with('*') && component.starts_with(std::string_view(pattern).substr(0, pattern.size() - 1U))) return true;
    }
    return false;
}

bool is_sensitive_file_path(const std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    std::string name(path.substr(slash == std::string_view::npos ? 0U : slash + 1U));
    std::transform(name.begin(), name.end(), name.begin(), [](const unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return name == ".env" || name.starts_with(".env.") || name == "id_rsa" ||
           name == "id_ed25519" || name == "credentials.json" || name.starts_with("secrets.") ||
           name.ends_with(".pem") || name.ends_with(".key");
}

bool is_ignored_file_path(const ProjectConfig& config, const std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    const std::string basename(path.substr(slash == std::string_view::npos ? 0U : slash + 1U));
    const std::string owned_path(path);
    for (const auto& pattern : config.scanner.ignore.files) {
        const bool has_separator = pattern.find('/') != std::string::npos;
        if (::fnmatch(pattern.c_str(), has_separator ? owned_path.c_str() : basename.c_str(), FNM_PATHNAME) == 0 ||
            ::fnmatch(pattern.c_str(), owned_path.c_str(), FNM_PATHNAME) == 0) return true;
    }
    return false;
}

const FileEntry* find_entry(const ProjectIndex& index, const std::string_view path) {
    const auto it = std::find_if(index.files.begin(), index.files.end(), [&](const FileEntry& entry) {
        return entry.relative_path == path;
    });
    return it == index.files.end() ? nullptr : &*it;
}

Result<ParentHandle> open_parent(const ProjectRoot& project, const std::string_view relative_path) {
    if (!safe_relative_path(relative_path)) {
        return Error{ErrorCode::PathOutsideProject, "Patch path is not a safe project-relative path: " + std::string(relative_path)};
    }
    const auto parts = split_path(relative_path);
    if (parts.empty()) return Error{ErrorCode::PathOutsideProject, "Patch path is empty"};

    UniqueFd current(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!current) return Error{ErrorCode::SymlinkNotAllowed, "Unable to open project root without following symlinks"};

    for (std::size_t i = 0; i + 1U < parts.size(); ++i) {
        UniqueFd next(::openat(current.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!next) {
            if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Symlink in patch path: " + std::string(relative_path)};
            return Error{errno == ENOENT ? ErrorCode::FileNotFound : ErrorCode::PathOutsideProject,
                         "Unable to open patch parent directory '" + parts[i] + "': " + std::strerror(errno)};
        }
        struct stat status{};
        if (::fstat(next.get(), &status) != 0 || !S_ISDIR(status.st_mode)) {
            return Error{ErrorCode::PathOutsideProject, "Patch path component is not a directory"};
        }
        current = std::move(next);
    }
    return ParentHandle{std::move(current), parts.back()};
}

Result<RawFile> read_project_file(const ProjectRoot& project, const std::string_view path,
                                  const std::uint64_t max_bytes) {
    auto parent_result = open_parent(project, path);
    if (!parent_result) return parent_result.error();
    auto parent = std::move(parent_result).value();
    UniqueFd file(::openat(parent.directory.get(), parent.basename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!file) {
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Refusing to read a symbolic link: " + std::string(path)};
        return Error{errno == ENOENT ? ErrorCode::FileNotFound : ErrorCode::IoError,
                     "Unable to open project file '" + std::string(path) + "': " + std::strerror(errno)};
    }
    struct stat before{};
    if (::fstat(file.get(), &before) != 0 || !S_ISREG(before.st_mode)) {
        return Error{ErrorCode::PathOutsideProject, "Patch target is not a regular file: " + std::string(path)};
    }
    if (before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) > max_bytes) {
        return Error{ErrorCode::FileTooLarge, "Patch target exceeds writer.limits.max_single_file_bytes: " + std::string(path)};
    }

    RawFile result;
    result.mode = static_cast<std::uint32_t>(before.st_mode & 0777);
    result.content.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 16'384> buffer{};
    while (true) {
        const ssize_t count = ::read(file.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Error reading patch target '" + std::string(path) + "': " + std::strerror(errno));
        }
        const auto amount = static_cast<std::size_t>(count);
        if (result.content.size() > max_bytes || amount > max_bytes - result.content.size()) {
            return Error{ErrorCode::FileTooLarge, "Patch target grew beyond configured size limit: " + std::string(path)};
        }
        result.content.append(buffer.data(), amount);
    }
    struct stat after{};
    if (::fstat(file.get(), &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || after.st_size < 0 ||
        static_cast<std::uint64_t>(after.st_size) != result.content.size()) {
        return Error{ErrorCode::FileChangedDuringRead, "Patch target changed while being read: " + std::string(path)};
    }
    return result;
}

Result<std::string> read_named_at(const int directory_fd, const std::string_view name,
                                  const std::uint64_t max_bytes) {
    const std::string owned_name{name};
    UniqueFd file(::openat(directory_fd, owned_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!file) {
        return Error{errno == ELOOP ? ErrorCode::SymlinkNotAllowed : ErrorCode::IoError,
                     "Unable to safely read transaction target: " + std::string(std::strerror(errno))};
    }
    struct stat before{};
    if (::fstat(file.get(), &before) != 0 || !S_ISREG(before.st_mode) || before.st_size < 0 ||
        static_cast<std::uint64_t>(before.st_size) > max_bytes) {
        return Error{ErrorCode::TransactionRecoveryRequired, "Displaced patch target is not a bounded regular file"};
    }
    std::string content;
    content.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 16'384> buffer{};
    while (true) {
        const ssize_t count = ::read(file.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read displaced patch target: " + std::string(std::strerror(errno)));
        }
        const auto amount = static_cast<std::size_t>(count);
        if (content.size() > max_bytes || amount > max_bytes - content.size()) {
            return Error{ErrorCode::FileTooLarge, "Displaced patch target exceeds the configured limit"};
        }
        content.append(buffer.data(), amount);
    }
    struct stat after{};
    if (::fstat(file.get(), &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || static_cast<std::uint64_t>(after.st_size) != content.size()) {
        return Error{ErrorCode::FileChangedDuringRead, "Displaced patch target changed while being checked"};
    }
    return content;
}

bool exchange_names(const int directory_fd, const std::string_view first,
                    const std::string_view second, std::string& error) {
#ifdef SYS_renameat2
    const std::string first_name{first};
    const std::string second_name{second};
    if (::syscall(SYS_renameat2, directory_fd, first_name.c_str(), directory_fd,
                  second_name.c_str(), RENAME_EXCHANGE) == 0) return true;
    error = std::strerror(errno);
#else
    (void)directory_fd;
    (void)first;
    (void)second;
    error = "renameat2(RENAME_EXCHANGE) is unavailable";
#endif
    return false;
}

bool file_absent_at(const ParentHandle& parent, bool& absent, std::string& error) {
    struct stat status{};
    if (::fstatat(parent.directory.get(), parent.basename.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0) {
        absent = false;
        if (S_ISLNK(status.st_mode)) error = "Target path is a symbolic link.";
        else if (!S_ISREG(status.st_mode)) error = "Target path exists but is not a regular file.";
        else error = "Target file already exists.";
        return true;
    }
    if (errno == ENOENT) { absent = true; return true; }
    error = std::strerror(errno);
    return false;
}

bool write_all(const int fd, const std::string_view data, std::string& error) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t count = ::write(fd, data.data() + offset, data.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            error = std::strerror(errno);
            return false;
        }
        if (count == 0) { error = "write returned zero"; return false; }
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

Result<void> stage_project_file(const ProjectRoot& project, const std::string_view path,
                                const std::string_view stage_name, const std::string_view content,
                                const std::uint32_t mode) {
    auto parent_result = open_parent(project, path);
    if (!parent_result) return parent_result.error();
    auto parent = std::move(parent_result).value();
    UniqueFd output(::openat(parent.directory.get(), std::string(stage_name).c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, static_cast<mode_t>(mode)));
    if (!output) return io_error("Unable to stage patch for '" + std::string(path) + "': " + std::strerror(errno));
    std::string error;
    if (!write_all(output.get(), content, error) || ::fchmod(output.get(), static_cast<mode_t>(mode)) != 0 ||
        ::fsync(output.get()) != 0) {
        if (error.empty()) error = std::strerror(errno);
        return io_error("Unable to write staged patch for '" + std::string(path) + "': " + error);
    }
    return success();
}

Result<void> commit_staged_file(const ProjectRoot& project, const TransactionFile& file) {
    auto parent_result = open_parent(project, file.path);
    if (!parent_result) return parent_result.error();
    auto parent = std::move(parent_result).value();

    bool absent = false;
    std::string detail;
    if (!file_absent_at(parent, absent, detail)) return io_error("Unable to inspect patch target: " + detail);
    if (file.existed) {
        if (absent) return patch_conflict("Target disappeared after patch preview: " + file.path);
        std::string exchange_error;
        if (exchange_names(parent.directory.get(), file.stage_name, parent.basename, exchange_error)) {
            // RENAME_EXCHANGE atomically displaces the exact entry we replaced. Hash
            // that displaced entry after the swap to close the check-then-rename race.
            auto displaced = read_named_at(parent.directory.get(), file.stage_name,
                                           std::numeric_limits<std::uint64_t>::max());
            const bool original_matches = displaced && sha256(displaced.value()) == file.old_hash;
            if (!original_matches) {
                std::string rollback_error;
                if (!exchange_names(parent.directory.get(), file.stage_name, parent.basename, rollback_error)) {
                    return Error{ErrorCode::TransactionRecoveryRequired,
                        "Target changed during atomic replacement and immediate restore failed: " + rollback_error};
                }
                (void)::unlinkat(parent.directory.get(), file.stage_name.c_str(), 0);
                if (!displaced) return displaced.error();
                return patch_conflict("Target changed at commit time; atomic swap was reverted: " + file.path);
            }
            if (::unlinkat(parent.directory.get(), file.stage_name.c_str(), 0) != 0) {
                return io_error("Unable to remove displaced original after patching '" + file.path + "': " + std::strerror(errno));
            }
        } else {
            // Compatibility fallback for filesystems/kernels without RENAME_EXCHANGE.
            auto current = read_project_file(project, file.path, std::numeric_limits<std::uint64_t>::max());
            if (!current) return current.error();
            if (sha256(current.value().content) != file.old_hash) {
                return patch_conflict("Target changed after patch preview; refusing to overwrite: " + file.path);
            }
            if (::renameat(parent.directory.get(), file.stage_name.c_str(),
                           parent.directory.get(), parent.basename.c_str()) != 0) {
                return io_error("Unable to atomically replace '" + file.path + "': " + std::strerror(errno));
            }
        }
    } else {
        if (!absent) return patch_conflict("Create target appeared after preview: " + file.path);
#ifdef SYS_renameat2
        if (::syscall(SYS_renameat2, parent.directory.get(), file.stage_name.c_str(),
                      parent.directory.get(), parent.basename.c_str(), RENAME_NOREPLACE) != 0) {
            if (errno == ENOSYS || errno == EINVAL) {
                if (::linkat(parent.directory.get(), file.stage_name.c_str(), parent.directory.get(),
                             parent.basename.c_str(), 0) != 0) {
                    return io_error("Unable to publish new file '" + file.path + "': " + std::strerror(errno));
                }
                (void)::unlinkat(parent.directory.get(), file.stage_name.c_str(), 0);
            } else {
                return patch_conflict("Create target is no longer absent: " + file.path);
            }
        }
#else
        if (::linkat(parent.directory.get(), file.stage_name.c_str(), parent.directory.get(),
                     parent.basename.c_str(), 0) != 0) {
            return io_error("Unable to publish new file '" + file.path + "': " + std::strerror(errno));
        }
        (void)::unlinkat(parent.directory.get(), file.stage_name.c_str(), 0);
#endif
    }
    if (::fsync(parent.directory.get()) != 0) {
        return io_error("Unable to sync directory after patching '" + file.path + "': " + std::strerror(errno));
    }
    return success();
}

Result<void> remove_stage_file(const ProjectRoot& project, const TransactionFile& file) {
    if (file.is_directory) return success();
    auto parent_result = open_parent(project, file.path);
    if (!parent_result) {
        if (parent_result.error().code == ErrorCode::FileNotFound) return success();
        return parent_result.error();
    }
    auto parent = std::move(parent_result).value();
    if (::unlinkat(parent.directory.get(), file.stage_name.c_str(), 0) != 0 && errno != ENOENT) {
        return io_error("Unable to remove staged file for '" + file.path + "': " + std::strerror(errno));
    }
    return success();
}

Result<void> write_project_file_atomic(const ProjectRoot& project, const TransactionFile& file,
                                       const std::string_view content, const std::string_view expected_current_hash) {
    auto parent_result = open_parent(project, file.path);
    if (!parent_result) return parent_result.error();
    auto parent = std::move(parent_result).value();
    auto current = read_project_file(project, file.path, std::numeric_limits<std::uint64_t>::max());
    if (!current) return current.error();
    if (sha256(current.value().content) != expected_current_hash) {
        return patch_conflict("Cannot safely restore modified target; its content changed: " + file.path);
    }
    const std::string temporary = ".aipa-restore-" + file.stage_name;
    UniqueFd output(::openat(parent.directory.get(), temporary.c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, static_cast<mode_t>(file.mode)));
    if (!output) return io_error("Unable to stage rollback for '" + file.path + "': " + std::strerror(errno));
    std::string error;
    if (!write_all(output.get(), content, error) || ::fchmod(output.get(), static_cast<mode_t>(file.mode)) != 0 ||
        ::fsync(output.get()) != 0) {
        if (error.empty()) error = std::strerror(errno);
        (void)::unlinkat(parent.directory.get(), temporary.c_str(), 0);
        return io_error("Unable to write rollback file for '" + file.path + "': " + error);
    }
    std::string exchange_error;
    if (exchange_names(parent.directory.get(), temporary, parent.basename, exchange_error)) {
        auto displaced = read_named_at(parent.directory.get(), temporary,
                                       std::numeric_limits<std::uint64_t>::max());
        const bool expected = displaced && sha256(displaced.value()) == expected_current_hash;
        if (!expected) {
            std::string rollback_error;
            if (!exchange_names(parent.directory.get(), temporary, parent.basename, rollback_error)) {
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "Rollback target changed and restore exchange failed: " + rollback_error};
            }
            (void)::unlinkat(parent.directory.get(), temporary.c_str(), 0);
            if (!displaced) return displaced.error();
            return patch_conflict("Cannot safely restore changed target: " + file.path);
        }
        if (::unlinkat(parent.directory.get(), temporary.c_str(), 0) != 0) {
            return io_error("Unable to remove displaced target after rollback: " + std::string(std::strerror(errno)));
        }
    } else {
        // Best-effort compatibility fallback when atomic exchange is unsupported.
        auto latest = read_project_file(project, file.path, std::numeric_limits<std::uint64_t>::max());
        if (!latest || sha256(latest.value().content) != expected_current_hash) {
            (void)::unlinkat(parent.directory.get(), temporary.c_str(), 0);
            return patch_conflict("Cannot safely restore changed target: " + file.path);
        }
        if (::renameat(parent.directory.get(), temporary.c_str(), parent.directory.get(), parent.basename.c_str()) != 0) {
            const std::string message = std::strerror(errno);
            (void)::unlinkat(parent.directory.get(), temporary.c_str(), 0);
            return io_error("Unable to restore backup for '" + file.path + "': " + message);
        }
    }
    if (::fsync(parent.directory.get()) != 0) return io_error("Unable to sync rollback directory: " + std::string(std::strerror(errno)));
    return success();
}

Result<void> remove_created_project_file(const ProjectRoot& project, const TransactionFile& file) {
    auto parent_result = open_parent(project, file.path);
    if (!parent_result) {
        if (parent_result.error().code == ErrorCode::FileNotFound) return success();
        return parent_result.error();
    }
    auto parent = std::move(parent_result).value();
    auto current = read_project_file(project, file.path, std::numeric_limits<std::uint64_t>::max());
    if (!current) {
        if (current.error().code == ErrorCode::FileNotFound) return success();
        return current.error();
    }
    if (sha256(current.value().content) != file.new_hash) {
        return patch_conflict("Cannot roll back created file because it has changed since patch: " + file.path);
    }
    if (::unlinkat(parent.directory.get(), parent.basename.c_str(), 0) != 0) {
        return io_error("Unable to remove created file during rollback: " + file.path + ": " + std::strerror(errno));
    }
    if (::fsync(parent.directory.get()) != 0) return io_error("Unable to sync rollback directory: " + std::string(std::strerror(errno)));
    return success();
}

Result<void> create_project_directory(const ProjectRoot& project, const std::string_view path) {
    auto parent_result = open_parent(project, path);
    if (!parent_result) return parent_result.error();
    auto parent = std::move(parent_result).value();
    if (::mkdirat(parent.directory.get(), parent.basename.c_str(), 0755) != 0) {
        if (errno == EEXIST) return patch_conflict("Directory appeared after patch preview: " + std::string(path));
        return io_error("Unable to create project directory '" + std::string(path) + "': " + std::strerror(errno));
    }
    if (::fsync(parent.directory.get()) != 0) {
        return io_error("Unable to sync parent directory after creating '" + std::string(path) + "': " + std::strerror(errno));
    }
    return success();
}

Result<void> remove_created_project_directory(const ProjectRoot& project, const TransactionFile& entry) {
    auto parent_result = open_parent(project, entry.path);
    if (!parent_result) {
        if (parent_result.error().code == ErrorCode::FileNotFound) return success();
        return parent_result.error();
    }
    auto parent = std::move(parent_result).value();
    struct stat status{};
    if (::fstatat(parent.directory.get(), parent.basename.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) return success();
        return io_error("Unable to inspect directory during rollback '" + entry.path + "': " + std::strerror(errno));
    }
    if (S_ISLNK(status.st_mode) || !S_ISDIR(status.st_mode)) {
        return Error{ErrorCode::TransactionRecoveryRequired,
                     "Created directory was replaced by a non-directory or symbolic link: " + entry.path};
    }
    if (::unlinkat(parent.directory.get(), parent.basename.c_str(), AT_REMOVEDIR) != 0) {
        if (errno == ENOTEMPTY || errno == EEXIST) {
            return Error{ErrorCode::TransactionRecoveryRequired,
                         "Cannot roll back created directory because it is no longer empty: " + entry.path};
        }
        return io_error("Unable to remove created directory during rollback '" + entry.path + "': " + std::strerror(errno));
    }
    if (::fsync(parent.directory.get()) != 0) {
        return io_error("Unable to sync parent after directory rollback: " + std::string(std::strerror(errno)));
    }
    return success();
}

Result<std::vector<std::string>> missing_directory_prefixes(const ProjectRoot& project,
                                                                  const std::string_view relative_path) {
    if (!safe_relative_path(relative_path)) {
        return Error{ErrorCode::PathOutsideProject, "Unsafe directory path: " + std::string(relative_path)};
    }
    const auto parts = split_path(relative_path);
    UniqueFd current(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!current) return Error{ErrorCode::SymlinkNotAllowed, "Unable to open project root without following symlinks"};
    std::vector<std::string> missing;
    std::string prefix;
    bool first_missing = false;
    for (const auto& part : parts) {
        if (!prefix.empty()) prefix += '/';
        prefix += part;
        if (first_missing) {
            missing.push_back(prefix);
            continue;
        }
        UniqueFd next(::openat(current.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!next) {
            if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Symbolic link in directory path: " + std::string(relative_path)};
            if (errno == ENOENT) {
                first_missing = true;
                missing.push_back(prefix);
                continue;
            }
            if (errno == ENOTDIR) return Error{ErrorCode::PathOutsideProject, "A path component is not a directory: " + prefix};
            return io_error("Unable to inspect directory path '" + prefix + "': " + std::strerror(errno));
        }
        current = std::move(next);
    }
    if (missing.empty()) return patch_conflict("create_directory target already exists: " + std::string(relative_path));
    return missing;
}

Result<bool> parent_is_available_or_planned(const ProjectRoot& project, const std::string_view file_path,
                                             const std::set<std::string, std::less<>>& planned_directories) {
    const auto parts = split_path(file_path);
    if (parts.size() <= 1U) return true;
    UniqueFd current(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!current) return Error{ErrorCode::SymlinkNotAllowed, "Unable to open project root without following symlinks"};
    std::string prefix;
    for (std::size_t i = 0; i + 1U < parts.size(); ++i) {
        if (!prefix.empty()) prefix += '/';
        prefix += parts[i];
        UniqueFd next(::openat(current.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!next) {
            if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Symbolic link in file parent path: " + prefix};
            if (errno == ENOENT && planned_directories.contains(prefix)) {
                for (std::size_t j = i + 1U; j + 1U < parts.size(); ++j) {
                    if (!prefix.empty()) prefix += '/';
                    prefix += parts[j];
                    if (!planned_directories.contains(prefix)) return false;
                }
                return true;
            }
            if (errno == ENOTDIR) return Error{ErrorCode::PathOutsideProject, "File parent component is not a directory: " + prefix};
            if (errno == ENOENT) return false;
            return io_error("Unable to inspect file parent '" + prefix + "': " + std::strerror(errno));
        }
        current = std::move(next);
    }
    return true;
}

bool real_directory(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    return !ec && fs::is_directory(status) && !fs::is_symlink(status);
}

Result<void> ensure_metadata_directory(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (!ec && fs::exists(status)) {
        if (fs::is_symlink(status) || !fs::is_directory(status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "AIPA metadata directory is unsafe: " + path.string()};
        }
        return success();
    }
    if (ec && ec != std::errc::no_such_file_or_directory) return io_error("Unable to inspect metadata directory: " + ec.message());
    ec.clear();
    if (!fs::create_directory(path, ec) || ec) return io_error("Unable to create metadata directory '" + path.string() + "': " + ec.message());
    fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) return io_error("Unable to restrict metadata directory permissions: " + ec.message());
    UniqueFd parent(::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent || ::fsync(parent.get()) != 0) {
        return io_error("Unable to sync parent of AIPA metadata directory '" + path.string() + "': " + std::strerror(errno));
    }
    return success();
}

Result<void> write_metadata_atomic(const fs::path& target, const std::string_view content) {
    if (!real_directory(target.parent_path())) return Error{ErrorCode::SymlinkNotAllowed, "Metadata output parent is missing or unsafe: " + target.parent_path().string()};
    std::error_code ec;
    const auto status = fs::symlink_status(target, ec);
    if (!ec && fs::exists(status) && (fs::is_symlink(status) || !fs::is_regular_file(status))) {
        return Error{ErrorCode::SymlinkNotAllowed, "Metadata output is not a regular file: " + target.string()};
    }
    if (ec && ec != std::errc::no_such_file_or_directory) return io_error("Unable to inspect metadata output: " + ec.message());

    const fs::path temporary = target.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
    UniqueFd fd(::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!fd) return io_error("Unable to create metadata temporary file: " + std::string(std::strerror(errno)));
    std::string error;
    if (!write_all(fd.get(), content, error) || ::fchmod(fd.get(), 0600) != 0 || ::fsync(fd.get()) != 0) {
        if (error.empty()) error = std::strerror(errno);
        fd = UniqueFd{};
        (void)::unlink(temporary.c_str());
        return io_error("Unable to write metadata temporary file: " + error);
    }
    fd = UniqueFd{};
    if (::rename(temporary.c_str(), target.c_str()) != 0) {
        const std::string message = std::strerror(errno);
        (void)::unlink(temporary.c_str());
        return io_error("Unable to publish metadata file: " + message);
    }
    UniqueFd directory(::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory && ::fsync(directory.get()) != 0) return io_error("Unable to sync metadata directory: " + std::string(std::strerror(errno)));
    return success();
}

Result<std::string> read_metadata_file(const fs::path& path, const std::uint64_t max_bytes) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::is_regular_file(status) || fs::is_symlink(status)) return Error{ErrorCode::TransactionRecoveryRequired, "Transaction metadata is missing or unsafe: " + path.string()};
    const auto size = fs::file_size(path, ec);
    if (ec || size > max_bytes) return Error{ErrorCode::TransactionRecoveryRequired, "Transaction metadata exceeds the allowed size"};
    std::ifstream input(path, std::ios::binary);
    if (!input) return io_error("Unable to read transaction metadata: " + path.string());
    std::string content(static_cast<std::size_t>(size), '\0');
    if (size != 0U) input.read(content.data(), static_cast<std::streamsize>(size));
    if (!input || input.peek() != std::char_traits<char>::eof()) return io_error("Transaction metadata changed while reading: " + path.string());
    return content;
}

std::string json_escape(const std::string_view value) {
    std::string output;
    output.reserve(value.size() + 8U);
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (ch < 0x20U) {
                std::ostringstream escaped;
                escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<unsigned int>(ch);
                output += escaped.str();
            } else output.push_back(static_cast<char>(ch));
        }
    }
    return output;
}

std::string operation_name(const PatchOperationKind kind) {
    switch (kind) {
    case PatchOperationKind::Replace: return "replace";
    case PatchOperationKind::InsertAfter: return "insert_after";
    case PatchOperationKind::CreateFile: return "create_file";
    case PatchOperationKind::WriteFile: return "write_file";
    case PatchOperationKind::CreateDirectory: return "create_directory";
    }
    return "unknown";
}

void append_prefixed_lines(std::ostringstream& out, const char prefix, const std::string_view content) {
    if (content.empty()) {
        out << prefix << "(empty file)\n";
        return;
    }
    std::size_t begin = 0U;
    while (begin < content.size()) {
        const std::size_t end = content.find('\n', begin);
        if (end == std::string_view::npos) {
            out << prefix << content.substr(begin) << '\n';
            break;
        }
        out << prefix << content.substr(begin, end - begin) << '\n';
        begin = end + 1U;
    }
}

std::string render_diff(const std::vector<PatchFilePlan>& files) {
    std::ostringstream out;
    out << "AIPA patch preview (full-file diff; review before applying)\n\n";
    for (const auto& file : files) {
        out << "--- a/" << file.path << '\n' << "+++ b/" << file.path << '\n'
            << "@@ operation: " << operation_name(file.operation) << " @@\n";
        if (file.is_directory) {
            out << "+[directory created; no file content]\n";
        } else {
            if (file.existed) append_prefixed_lines(out, '-', file.before_content);
            append_prefixed_lines(out, '+', file.after_content);
        }
        out << "\n# SHA256: " << (file.before_sha256.empty() ? "(new)" : file.before_sha256)
            << " -> " << file.after_sha256 << "\n\n";
    }
    return out.str();
}

std::string make_manifest(const PatchPlan& plan) {
    std::ostringstream out;
    out << "{\n  \"schema_version\": 1,\n  \"protocol\": \"AIPA/1\",\n"
        << "  \"kind\": \"patch\",\n  \"patch_id\": \"" << json_escape(plan.patch_id) << "\",\n"
        << "  \"project_id\": \"" << json_escape(plan.project_id) << "\",\n"
        << "  \"request_sha256\": \"" << plan.request_sha256 << "\",\n"
        << "  \"summary\": \"" << json_escape(plan.summary) << "\",\n  \"files\": [\n";
    for (std::size_t i = 0; i < plan.files.size(); ++i) {
        const auto& file = plan.files[i];
        out << "    {\"path\": \"" << json_escape(file.path) << "\", \"operation\": \""
            << operation_name(file.operation) << "\", \"existed\": " << (file.existed ? "true" : "false")
            << ", \"is_directory\": " << (file.is_directory ? "true" : "false")
            << ", \"before_sha256\": \"" << file.before_sha256 << "\", \"after_sha256\": \""
            << file.after_sha256 << "\", \"before_bytes\": " << file.before_content.size()
            << ", \"after_bytes\": " << file.after_content.size() << "}"
            << (i + 1U == plan.files.size() ? "\n" : ",\n");
    }
    out << "  ]\n}\n";
    return out.str();
}

std::string transaction_text(const Transaction& transaction) {
    std::ostringstream out;
    out << "AIPA-TXN-2\n" << "id\t" << transaction.patch_id << '\n'
        << "state\t" << transaction.state << '\n';
    for (const auto& entry : transaction.files) {
        out << "entry\t" << (entry.is_directory ? "dir" : "file") << '\t'
            << (entry.existed ? "1" : "0") << '\t' << entry.mode << '\t'
            << (entry.old_hash.empty() ? "-" : entry.old_hash) << '\t'
            << (entry.new_hash.empty() ? "-" : entry.new_hash) << '\t'
            << (entry.backup_relative.empty() ? "-" : entry.backup_relative) << '\t'
            << (entry.stage_name.empty() ? "-" : entry.stage_name) << '\t' << entry.path << '\n';
    }
    return out.str();
}

std::vector<std::string> split_tabs(const std::string_view line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (start <= line.size()) {
        const auto tab = line.find('\t', start);
        const auto end = tab == std::string_view::npos ? line.size() : tab;
        fields.emplace_back(line.substr(start, end - start));
        if (tab == std::string_view::npos) break;
        start = tab + 1U;
    }
    return fields;
}

Result<Transaction> parse_transaction(const std::string_view data, const std::string& expected_id) {
    std::istringstream input{std::string(data)};
    std::string line;
    if (!std::getline(input, line) || (line != "AIPA-TXN-1" && line != "AIPA-TXN-2")) {
        return Error{ErrorCode::TransactionRecoveryRequired, "Unknown transaction journal format"};
    }
    const bool version_two = line == "AIPA-TXN-2";
    Transaction transaction;
    if (!std::getline(input, line)) return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal has no ID"};
    auto fields = split_tabs(line);
    if (fields.size() != 2U || fields[0] != "id" || fields[1] != expected_id || !is_safe_id(fields[1])) {
        return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal ID mismatch"};
    }
    transaction.patch_id = fields[1];
    if (!std::getline(input, line)) return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal has no state"};
    fields = split_tabs(line);
    if (fields.size() != 2U || fields[0] != "state") return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal state is malformed"};
    transaction.state = fields[1];
    if (transaction.state != "prepared" && transaction.state != "applying" &&
        transaction.state != "committed" && transaction.state != "rolled_back" &&
        transaction.state != "recovery_required") {
        return Error{ErrorCode::TransactionRecoveryRequired, "Unknown transaction journal state"};
    }
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        fields = split_tabs(line);
        TransactionFile entry;
        unsigned int mode = 0;
        if (!version_two) {
            if (fields.size() != 8U || fields[0] != "file" || (fields[1] != "0" && fields[1] != "1")) {
                return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal file entry is malformed"};
            }
            entry.existed = fields[1] == "1";
            const auto parsed = std::from_chars(fields[2].data(), fields[2].data() + fields[2].size(), mode);
            if (parsed.ec != std::errc{} || parsed.ptr != fields[2].data() + fields[2].size() || mode > 0777U) {
                return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal mode is invalid"};
            }
            entry.mode = mode;
            entry.old_hash = fields[3];
            entry.new_hash = fields[4];
            entry.backup_relative = fields[5];
            entry.stage_name = fields[6];
            entry.path = fields[7];
        } else {
            if (fields.size() != 9U || fields[0] != "entry" ||
                (fields[1] != "file" && fields[1] != "dir") ||
                (fields[2] != "0" && fields[2] != "1")) {
                return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal entry is malformed"};
            }
            entry.is_directory = fields[1] == "dir";
            entry.existed = fields[2] == "1";
            const auto parsed = std::from_chars(fields[3].data(), fields[3].data() + fields[3].size(), mode);
            if (parsed.ec != std::errc{} || parsed.ptr != fields[3].data() + fields[3].size() || mode > 0777U) {
                return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal mode is invalid"};
            }
            entry.mode = mode;
            entry.old_hash = fields[4] == "-" ? "" : fields[4];
            entry.new_hash = fields[5] == "-" ? "" : fields[5];
            entry.backup_relative = fields[6] == "-" ? "" : fields[6];
            entry.stage_name = fields[7] == "-" ? "" : fields[7];
            entry.path = fields[8];
        }
        if (!safe_relative_path(entry.path) ||
            (entry.is_directory ? (entry.existed || !entry.new_hash.empty() || !entry.old_hash.empty() ||
                                   !entry.backup_relative.empty() || !entry.stage_name.empty())
                               : (!is_hex_hash(entry.new_hash) ||
                                  (entry.existed && (!is_hex_hash(entry.old_hash) || entry.backup_relative.empty())) ||
                                  entry.stage_name.empty() || entry.stage_name.find('/') != std::string::npos ||
                                  entry.stage_name.find('\t') != std::string::npos))) {
            return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal contains unsafe path or hash data"};
        }
        transaction.files.push_back(std::move(entry));
    }
    if (transaction.files.empty()) return Error{ErrorCode::TransactionRecoveryRequired, "Transaction journal contains no entries"};
    return transaction;
}

Result<void> write_transaction(const ProjectRoot& project, const Transaction& transaction) {
    return write_metadata_atomic(project.metadata_path() / "transactions" / (transaction.patch_id + ".txn"),
                                 transaction_text(transaction));
}

Result<std::string> read_backup(const ProjectRoot& project, const std::string& relative,
                                const std::uint64_t max_bytes) {
    if (relative.empty() || relative.front() == '/' || relative.find("..") != std::string::npos ||
        relative.find('\\') != std::string::npos) {
        return Error{ErrorCode::TransactionRecoveryRequired, "Backup path in transaction journal is unsafe"};
    }
    const fs::path path = project.metadata_path() / relative;
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        return Error{ErrorCode::TransactionRecoveryRequired, "Required rollback backup is missing or unsafe: " + path.string()};
    }
    auto size = fs::file_size(path, ec);
    if (ec || size > max_bytes) return Error{ErrorCode::TransactionRecoveryRequired, "Rollback backup exceeds configured limit"};
    std::ifstream input(path, std::ios::binary);
    if (!input) return io_error("Unable to open rollback backup: " + path.string());
    std::string content(static_cast<std::size_t>(size), '\0');
    if (size != 0U) input.read(content.data(), static_cast<std::streamsize>(size));
    if (!input || input.peek() != std::char_traits<char>::eof()) return io_error("Unable to read rollback backup completely: " + path.string());
    return content;
}

Result<void> write_backup(const fs::path& target, const std::string_view content) {
    auto ensured = ensure_metadata_directory(target.parent_path());
    if (!ensured) return ensured.error();
    std::error_code ec;
    const auto status = fs::symlink_status(target, ec);
    if (!ec && fs::exists(status)) {
        if (fs::is_symlink(status) || !fs::is_regular_file(status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Existing backup path is unsafe: " + target.string()};
        }
        auto existing = read_metadata_file(target, static_cast<std::uint64_t>(content.size()));
        if (existing && existing.value() == content) return success();
        return io_error("Backup already exists with different content; refusing to overwrite: " + target.string());
    }
    if (ec && ec != std::errc::no_such_file_or_directory) return io_error("Unable to inspect backup path: " + ec.message());
    UniqueFd fd(::open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!fd) return io_error("Unable to create backup: " + std::string(std::strerror(errno)));
    std::string error;
    if (!write_all(fd.get(), content, error) || ::fsync(fd.get()) != 0) {
        if (error.empty()) error = std::strerror(errno);
        return io_error("Unable to write backup: " + error);
    }
    UniqueFd directory(::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory || ::fsync(directory.get()) != 0) {
        return io_error("Unable to sync backup directory: " + std::string(std::strerror(errno)));
    }
    return success();
}

Result<void> save_patch_archive(const ProjectRoot& project, const PatchPlan& plan,
                                std::string_view original_request) {
    const fs::path patches = project.metadata_path() / "patches";
    auto ensured = ensure_metadata_directory(patches);
    if (!ensured) return ensured.error();
    const fs::path archive = patches / plan.patch_id;
    std::error_code ec;
    auto status = fs::symlink_status(archive, ec);
    if (ec == std::errc::no_such_file_or_directory) {
        ec.clear();
        if (!fs::create_directory(archive, ec) || ec) return io_error("Unable to create patch archive: " + ec.message());
        fs::permissions(archive, fs::perms::owner_all, fs::perm_options::replace, ec);
        if (ec) return io_error("Unable to restrict patch archive permissions: " + ec.message());
    } else if (ec) {
        return io_error("Unable to inspect patch archive: " + ec.message());
    } else if (fs::is_symlink(status) || !fs::is_directory(status)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Patch archive path is not a safe directory"};
    }

    const fs::path digest_path = archive / "request.sha256";
    const auto digest_status = fs::symlink_status(digest_path, ec);
    if (!ec && fs::exists(digest_status)) {
        auto previous = read_metadata_file(digest_path, 128U);
        if (!previous) return previous.error();
        if (previous.value() != plan.request_sha256 + "\n") {
            return Error{ErrorCode::DuplicateRequestId, "patch_id already exists with different request content"};
        }
    } else {
        if (ec && ec != std::errc::no_such_file_or_directory) return io_error("Unable to inspect patch fingerprint: " + ec.message());
        auto written = write_metadata_atomic(digest_path, plan.request_sha256 + "\n");
        if (!written) return written.error();
    }
    auto request_saved = write_metadata_atomic(archive / "request.md", original_request);
    if (!request_saved) return request_saved.error();
    auto diff_saved = write_metadata_atomic(archive / "preview.diff", plan.diff);
    if (!diff_saved) return diff_saved.error();
    auto manifest_saved = write_metadata_atomic(archive / "manifest.json", make_manifest(plan));
    if (!manifest_saved) return manifest_saved.error();
    return success();
}

Result<std::uint64_t> recover_one(const ProjectRoot& project, const ProjectConfig& config,
                                  const std::string& patch_id) {
    const fs::path journal = project.metadata_path() / "transactions" / (patch_id + ".txn");
    auto text = read_metadata_file(journal, 128U * 1024U);
    if (!text) return text.error();
    auto parsed = parse_transaction(text.value(), patch_id);
    if (!parsed) return parsed.error();
    Transaction transaction = std::move(parsed).value();
    if (transaction.state == "committed" || transaction.state == "rolled_back") {
        std::error_code ignored;
        fs::remove_all(project.metadata_path() / "transactions" / patch_id, ignored);
        return std::uint64_t{0};
    }

    if (transaction.state == "prepared") {
        for (const auto& file : transaction.files) {
            auto removed = remove_stage_file(project, file);
            if (!removed && removed.error().code != ErrorCode::FileNotFound) return removed.error();
        }
        transaction.state = "rolled_back";
        auto saved = write_transaction(project, transaction);
        if (!saved) return saved.error();
        std::error_code ignored;
        fs::remove_all(project.metadata_path() / "transactions" / patch_id, ignored);
        return std::uint64_t{1};
    }

    for (const auto& entry : transaction.files) {
        auto removed = remove_stage_file(project, entry);
        if (!removed && removed.error().code != ErrorCode::FileNotFound) return removed.error();
    }

    // Roll back file mutations before removing any directories created by this
    // transaction. Directory entries are stored parent-first and removed child-first.
    for (const auto& entry : transaction.files) {
        if (entry.is_directory) continue;
        auto current = read_project_file(project, entry.path, config.writer.limits.max_single_file_bytes);
        if (!current) {
            if (!entry.existed && current.error().code == ErrorCode::FileNotFound) continue;
            return Error{ErrorCode::TransactionRecoveryRequired,
                         "Cannot inspect target while recovering transaction '" + patch_id + "': " + current.error().message};
        }
        const std::string current_hash = sha256(current.value().content);
        if (entry.existed) {
            if (current_hash == entry.old_hash) continue;
            if (current_hash != entry.new_hash) {
                transaction.state = "recovery_required";
                (void)write_transaction(project, transaction);
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "Target has changed since interrupted patch; manual review required: " + entry.path};
            }
            auto backup = read_backup(project, entry.backup_relative, config.writer.limits.max_single_file_bytes);
            if (!backup) return backup.error();
            if (sha256(backup.value()) != entry.old_hash) {
                return Error{ErrorCode::TransactionRecoveryRequired, "Rollback backup hash mismatch: " + entry.path};
            }
            auto restored = write_project_file_atomic(project, entry, backup.value(), entry.new_hash);
            if (!restored) return restored.error();
        } else {
            if (current_hash != entry.new_hash) {
                transaction.state = "recovery_required";
                (void)write_transaction(project, transaction);
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "Created target has changed since interrupted patch; manual review required: " + entry.path};
            }
            auto removed_created = remove_created_project_file(project, entry);
            if (!removed_created) return removed_created.error();
        }
    }

    for (auto it = transaction.files.rbegin(); it != transaction.files.rend(); ++it) {
        if (!it->is_directory) continue;
        auto removed = remove_created_project_directory(project, *it);
        if (!removed) return removed.error();
    }

    transaction.state = "rolled_back";
    auto saved = write_transaction(project, transaction);
    if (!saved) return saved.error();
    std::error_code ignored;
    fs::remove_all(project.metadata_path() / "transactions" / patch_id, ignored);
    return std::uint64_t{1};
}

Result<void> ensure_no_incomplete_transactions(const ProjectRoot& project, const ProjectConfig& config) {
    const fs::path directory = project.metadata_path() / "transactions";
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto st = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_symlink(st) || !fs::is_regular_file(st) || it->path().extension() != ".txn") continue;
        const std::string id = it->path().stem().string();
        if (!is_safe_id(id)) return Error{ErrorCode::TransactionRecoveryRequired, "Unsafe transaction journal filename"};
        auto recovered = recover_one(project, config, id);
        if (!recovered) return recovered.error();
    }
    if (ec) return io_error("Unable to inspect transaction journals: " + ec.message());
    return success();
}

Result<UniqueFd> acquire_patch_lock(const ProjectRoot& project) {
    const fs::path directory = project.metadata_path() / "transactions";
    if (!real_directory(directory)) return Error{ErrorCode::SymlinkNotAllowed, "AIPA transaction directory is missing or unsafe"};
    UniqueFd lock(::open((directory / ".patch.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!lock) return io_error("Unable to open patch lock: " + std::string(std::strerror(errno)));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
        if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) return io_error("Unable to lock patch writer: " + std::string(std::strerror(errno)));
        if (std::chrono::steady_clock::now() >= deadline) return Error{ErrorCode::ExchangeLocked, "Another AIPA patch operation holds the writer lock"};
        ::usleep(20'000);
    }
    return lock;
}

} // namespace

#if defined(AIPA_BUILD_TESTING)
namespace {

std::mutex& test_fault_mutex() {
    static std::mutex mutex;
    return mutex;
}

PatchService::TestFaultInjection& test_fault_state() {
    static PatchService::TestFaultInjection injection;
    return injection;
}

} // namespace

ErrorCode PatchService::set_test_fault_injection(TestFaultInjection injection) {
    std::lock_guard<std::mutex> guard(test_fault_mutex());
    test_fault_state() = std::move(injection);
    return ErrorCode::InternalError;
}

PatchService::TestFaultInjection PatchService::test_fault_injection() {
    std::lock_guard<std::mutex> guard(test_fault_mutex());
    return test_fault_state();
}

void PatchService::clear_test_fault_injection() {
    std::lock_guard<std::mutex> guard(test_fault_mutex());
    test_fault_state() = TestFaultInjection{};
}

std::optional<Error> consume_test_fault(const ProjectRoot& project,
                                        const PatchService::TestFaultPoint point,
                                        const std::vector<TransactionFile>& files) {
    const auto injection = PatchService::test_fault_injection();
    if (injection.action == PatchService::TestFaultAction::none || injection.point != point) {
        return std::nullopt;
    }
    if (injection.action == PatchService::TestFaultAction::interrupt) {
        return Error{ErrorCode::IoError,
                     "Injected test fault at " + std::string(to_string(point))};
    }
    if (files.empty()) {
        return Error{ErrorCode::InvalidArgument,
                     "External-modification fault has no target at " + std::string(to_string(point))};
    }
    auto parent = open_parent(project, files.front().path);
    if (!parent) return parent.error();
    UniqueFd output(::openat(parent.value().directory.get(), parent.value().basename.c_str(),
                             O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                             static_cast<mode_t>(files.front().mode)));
    if (!output) return io_error(std::string("Unable to open fault-injection target: ") + std::strerror(errno));
    std::string error;
    if (!write_all(output.get(), injection.externally_modified_content, error) || ::fsync(output.get()) != 0) {
        if (error.empty()) error = std::strerror(errno);
        return io_error("Unable to apply external modification fault: " + error);
    }
    if (::fsync(parent.value().directory.get()) != 0) {
        return io_error(std::string("Unable to sync external modification fault: ") + std::strerror(errno));
    }
    PatchService::clear_test_fault_injection();
    return Error{ErrorCode::IoError,
                 "Injected external modification at " + std::string(to_string(point))};
}
#endif

Result<PatchPlan> PatchService::prepare(const ProjectRoot& project, const ProjectConfig& config,
                                        const ProjectIndex& index, const PatchRequest& request,
                                        const std::string_view original_request) {
    if (request.protocol != "AIPA/1" || request.kind != "patch") {
        return Error{ErrorCode::UnsupportedProtocolVersion, "Only protocol AIPA/1 with kind=patch is supported"};
    }
    if (!is_safe_id(request.patch_id)) return Error{ErrorCode::InvalidRequestId, "patch_id must be 1-64 safe ASCII characters"};
    if (request.project_id != index.project_id) return Error{ErrorCode::ProjectIdMismatch, "Patch project_id does not match the current project"};
    if (request.operations.empty()) return Error{ErrorCode::InvalidProtocol, "Patch must contain at least one operation"};
    if (request.operations.size() > config.writer.limits.max_transaction_files) {
        return Error{ErrorCode::InvalidArgument, "Patch exceeds writer.limits.max_transaction_files"};
    }
    if (config.writer.allow_outside_project) {
        return Error{ErrorCode::InvalidConfig, "M4 does not support project-external writes; set writer.allow_outside_project = false"};
    }

    PatchPlan plan;
    plan.patch_id = request.patch_id;
    plan.project_id = request.project_id;
    plan.request_sha256 = sha256(original_request);
    plan.summary = request.summary;
    plan.files.reserve(request.operations.size());
    std::uint64_t total_bytes = 0U;

    std::set<std::string, std::less<>> requested_paths;
    std::set<std::string, std::less<>> planned_directories;
    for (const auto& operation : request.operations) {
        if (!safe_relative_path(operation.path)) {
            return Error{ErrorCode::PathOutsideProject, "Unsafe patch path: " + operation.path};
        }
        if (!requested_paths.insert(operation.path).second) {
            return Error{ErrorCode::InvalidProtocol, "A patch may contain only one operation per path: " + operation.path};
        }
        for (const auto& component : split_path(operation.path)) {
            if (is_ignored_directory(config, component)) {
                return Error{ErrorCode::FileExcluded, "Patch target is inside an ignored directory: " + operation.path};
            }
        }
    }

    // Directory proposals are expanded into parent-first create actions. This
    // makes nested directory creation recoverable and lets files in those new
    // directories be created in the same reviewed transaction.
    for (const auto& operation : request.operations) {
        if (operation.kind != PatchOperationKind::CreateDirectory) continue;
        if (!config.writer.allow_create) return Error{ErrorCode::FileExcluded, "Directory creation is disabled by writer.allow_create"};
        auto missing = missing_directory_prefixes(project, operation.path);
        if (!missing) return missing.error();
        for (const auto& directory : missing.value()) {
            if (planned_directories.insert(directory).second) {
                for (const auto& component : split_path(directory)) {
                    if (is_ignored_directory(config, component)) {
                        return Error{ErrorCode::FileExcluded, "New directory is inside an ignored directory: " + directory};
                    }
                }
                PatchFilePlan entry;
                entry.path = directory;
                entry.operation = PatchOperationKind::CreateDirectory;
                entry.existed = false;
                entry.is_directory = true;
                entry.mode = 0755U;
                plan.files.push_back(std::move(entry));
            }
        }
    }

    for (const auto& operation : request.operations) {
        if (operation.kind == PatchOperationKind::CreateDirectory) continue;
        if (operation.kind != PatchOperationKind::CreateFile &&
            operation.kind != PatchOperationKind::WriteFile &&
            operation.kind != PatchOperationKind::Replace &&
            operation.kind != PatchOperationKind::InsertAfter) {
            return Error{ErrorCode::InvalidProtocol, "Unsupported patch operation"};
        }
        if (planned_directories.contains(operation.path)) {
            return patch_conflict("A patch cannot create a directory and a file at the same path: " + operation.path);
        }
        const std::string directory_prefix = operation.path + "/";
        auto child_directory = planned_directories.lower_bound(directory_prefix);
        if (child_directory != planned_directories.end() && child_directory->starts_with(directory_prefix)) {
            return patch_conflict("A patch cannot create a file where a proposed directory is its parent: " + operation.path);
        }

        PatchFilePlan file;
        file.path = operation.path;
        file.operation = operation.kind;
        if (operation.kind == PatchOperationKind::CreateFile) {
            if (!config.writer.allow_create) return Error{ErrorCode::FileExcluded, "File creation is disabled by writer.allow_create"};
            if (is_sensitive_file_path(operation.path) || is_ignored_file_path(config, operation.path)) {
                return Error{ErrorCode::FileExcluded, "New file path is sensitive or excluded by scanner rules: " + operation.path};
            }
            const FileEntry* entry = find_entry(index, operation.path);
            if (entry != nullptr) return patch_conflict("create_file target is already indexed: " + operation.path);
            auto parent_available = parent_is_available_or_planned(project, operation.path, planned_directories);
            if (!parent_available) return parent_available.error();
            if (!parent_available.value()) {
                return Error{ErrorCode::FileNotFound,
                    "create_file parent directory does not exist and is not part of this patch: " + operation.path};
            }
            if (planned_directories.empty() || !planned_directories.contains(
                    operation.path.substr(0U, operation.path.find_last_of('/')))) {
                auto parent_result = open_parent(project, operation.path);
                if (parent_result) {
                    auto parent = std::move(parent_result).value();
                    bool absent = false;
                    std::string detail;
                    if (!file_absent_at(parent, absent, detail)) return io_error("Unable to inspect create target: " + detail);
                    if (!absent) return patch_conflict("create_file target already exists: " + operation.path + " (" + detail + ")");
                } else if (parent_result.error().code != ErrorCode::FileNotFound) {
                    return parent_result.error();
                }
            }
            file.existed = false;
            file.mode = 0644U;
            file.after_content = operation.content;
        } else {
            if (is_sensitive_file_path(operation.path) || is_ignored_file_path(config, operation.path)) {
                return Error{ErrorCode::FileExcluded, "Existing patch target is sensitive or excluded by scanner rules: " + operation.path};
            }
            if (!is_hex_hash(operation.expected_sha256)) {
                return Error{ErrorCode::InvalidProtocol, "expected_sha256 must be 64 hexadecimal characters for " + operation.path};
            }
            const FileEntry* entry = find_entry(index, operation.path);
            if (entry == nullptr || entry->status != ScanStatus::Scanned || !entry->is_text) {
                return Error{ErrorCode::FileExcluded, "Existing patch targets must be indexed UTF-8 text files: " + operation.path};
            }
            auto current = read_project_file(project, operation.path, config.writer.limits.max_single_file_bytes);
            if (!current) return current.error();
            file.existed = true;
            file.mode = current.value().mode;
            file.before_content = current.value().content;
            file.before_sha256 = sha256(file.before_content);
            if (file.before_sha256 != entry->sha256 || file.before_sha256 != operation.expected_sha256) {
                return Error{ErrorCode::HashMismatch, "Current SHA-256 does not match both the project index and expected_sha256: " + operation.path};
            }
            if (operation.kind == PatchOperationKind::WriteFile) {
                file.after_content = operation.content;
            } else if (operation.kind == PatchOperationKind::Replace) {
                if (operation.expected_text.empty()) return Error{ErrorCode::InvalidProtocol, "replace.expected_text must not be empty"};
                const std::size_t first = file.before_content.find(operation.expected_text);
                if (first == std::string::npos) return Error{ErrorCode::ExpectedContentMismatch, "expected_text was not found in " + operation.path};
                if (file.before_content.find(operation.expected_text, first + 1U) != std::string::npos) {
                    return Error{ErrorCode::PatchConflict, "expected_text is ambiguous (appears more than once) in " + operation.path};
                }
                file.after_content = file.before_content;
                file.after_content.replace(first, operation.expected_text.size(), operation.replacement);
            } else if (operation.kind == PatchOperationKind::InsertAfter) {
                if (operation.anchor.empty()) return Error{ErrorCode::InvalidProtocol, "insert_after.anchor must not be empty"};
                const std::size_t first = file.before_content.find(operation.anchor);
                if (first == std::string::npos) return Error{ErrorCode::ExpectedContentMismatch, "insert_after anchor was not found in " + operation.path};
                if (file.before_content.find(operation.anchor, first + 1U) != std::string::npos) {
                    return Error{ErrorCode::PatchConflict, "insert_after anchor is ambiguous in " + operation.path};
                }
                file.after_content = file.before_content;
                file.after_content.insert(first + operation.anchor.size(), operation.content);
            }
        }
        if (file.after_content.size() > config.writer.limits.max_single_file_bytes) {
            return Error{ErrorCode::FileTooLarge, "Patched file exceeds writer.limits.max_single_file_bytes: " + operation.path};
        }
        const std::uint64_t before_size = static_cast<std::uint64_t>(file.before_content.size());
        const std::uint64_t after_size = static_cast<std::uint64_t>(file.after_content.size());
        const std::uint64_t limit = config.writer.limits.max_total_transaction_bytes;
        if (before_size > limit || after_size > limit - before_size ||
            total_bytes > limit - before_size - after_size) {
            return Error{ErrorCode::FileTooLarge, "Patch exceeds writer.limits.max_total_transaction_bytes"};
        }
        total_bytes += before_size + after_size;
        file.after_sha256 = sha256(file.after_content);
        plan.files.push_back(std::move(file));
    }

    if (plan.files.size() > config.writer.limits.max_transaction_files) {
        return Error{ErrorCode::InvalidArgument,
            "Expanded patch exceeds writer.limits.max_transaction_files after parent directories are included"};
    }
    plan.diff = render_diff(plan.files);
    return plan;
}

Result<fs::path> PatchService::save_preview(const ProjectRoot& project, const ProjectConfig& config,
                                             const PatchPlan& plan, const std::string_view original_request) {
    (void)config;
    auto lock = acquire_patch_lock(project);
    if (!lock) return lock.error();
    auto saved = save_patch_archive(project, plan, original_request);
    if (!saved) return saved.error();
    return project.metadata_path() / "patches" / plan.patch_id;
}

Result<PatchApplyReport> PatchService::apply(const ProjectRoot& project, const ProjectConfig& config,
                                             const ProjectIndex& index, const PatchRequest& request,
                                             const std::string_view original_request,
                                             const bool explicitly_confirmed) {
    if (config.writer.require_confirmation && !explicitly_confirmed) {
        return Error{ErrorCode::ConfirmationRequired, "Applying a patch requires explicit local confirmation"};
    }
    auto lock = acquire_patch_lock(project);
    if (!lock) return lock.error();
    auto recovered = ensure_no_incomplete_transactions(project, config);
    if (!recovered) return recovered.error();

    auto plan_result = prepare(project, config, index, request, original_request);
    if (!plan_result) return plan_result.error();
    PatchPlan plan = std::move(plan_result).value();

    const fs::path journal_dir = project.metadata_path() / "transactions";
    const fs::path work_dir = journal_dir / plan.patch_id;
    auto work_ensured = ensure_metadata_directory(work_dir);
    if (!work_ensured) return work_ensured.error();
    const fs::path backup_dir = project.metadata_path() / "backups" / plan.patch_id;
    if (config.writer.create_backup) {
        auto backup_ensured = ensure_metadata_directory(backup_dir);
        if (!backup_ensured) return backup_ensured.error();
    }
    auto archive_saved = save_patch_archive(project, plan, original_request);
    if (!archive_saved) return archive_saved.error();

    const fs::path journal_path = journal_dir / (plan.patch_id + ".txn");
    std::error_code ec;
    const auto old_journal_status = fs::symlink_status(journal_path, ec);
    if (!ec && fs::exists(old_journal_status)) {
        auto old_journal = read_metadata_file(journal_path, 128U * 1024U);
        if (!old_journal) return old_journal.error();
        auto parsed_journal = parse_transaction(old_journal.value(), plan.patch_id);
        if (!parsed_journal) return parsed_journal.error();
        if (parsed_journal.value().state == "committed") {
            return patch_conflict("This patch_id has already been applied: " + plan.patch_id);
        }
    } else if (ec != std::errc::no_such_file_or_directory && ec) {
        return io_error("Unable to inspect prior patch transaction: " + ec.message());
    }

    Transaction transaction;
    transaction.patch_id = plan.patch_id;
    transaction.state = "prepared";
    transaction.files.reserve(plan.files.size());
    for (std::size_t i = 0; i < plan.files.size(); ++i) {
        const auto& file = plan.files[i];
        std::ostringstream suffix;
        suffix << std::setw(4) << std::setfill('0') << (i + 1U);
        TransactionFile entry;
        entry.path = file.path;
        entry.existed = file.existed;
        entry.is_directory = file.is_directory;
        entry.mode = file.mode;
        entry.old_hash = file.before_sha256;
        entry.new_hash = file.after_sha256;
        if (!file.is_directory) {
            entry.backup_relative = "transactions/" + plan.patch_id + "/" + suffix.str() + ".before";
            entry.stage_name = ".aipa-test-tmp-" + plan.patch_id + "-" + suffix.str();
        }
        transaction.files.push_back(std::move(entry));
    }
    auto journal_saved = write_transaction(project, transaction);
    if (!journal_saved) return journal_saved.error();
#if defined(AIPA_BUILD_TESTING)
    if (auto fault = consume_test_fault(project, PatchService::TestFaultPoint::after_journal,
                                        transaction.files)) {
        return *fault;
    }
#endif

    // Persist rollback material before staging or replacing any project file.
    for (std::size_t i = 0; i < plan.files.size(); ++i) {
        const auto& file = plan.files[i];
        if (!file.existed || file.is_directory) continue;
        auto backup = write_backup(work_dir / transaction.files[i].backup_relative.substr(std::string("transactions/").size() + plan.patch_id.size() + 1U),
                                   file.before_content);
        if (!backup) {
            transaction.state = "rolled_back";
            (void)write_transaction(project, transaction);
            return backup.error();
        }
        if (config.writer.create_backup) {
            const fs::path permanent = backup_dir / (transaction.files[i].backup_relative.substr(std::string("transactions/").size() + plan.patch_id.size() + 1U));
            auto permanent_saved = write_backup(permanent, file.before_content);
            if (!permanent_saved) {
                transaction.state = "rolled_back";
                (void)write_transaction(project, transaction);
                return permanent_saved.error();
            }
        }
    }
#if defined(AIPA_BUILD_TESTING)
    if (auto fault = consume_test_fault(project, PatchService::TestFaultPoint::after_backup,
                                        transaction.files)) {
        return *fault;
    }
#endif

    transaction.state = "applying";
    journal_saved = write_transaction(project, transaction);
    if (!journal_saved) {
        transaction.state = "rolled_back";
        (void)write_transaction(project, transaction);
        return journal_saved.error();
    }

    // Directory entries are parent-first. Their presence is journaled before
    // creation, allowing a crash-recovery pass to remove only empty directories.
    for (const auto& entry : transaction.files) {
        if (!entry.is_directory) continue;
        auto created = create_project_directory(project, entry.path);
        if (!created) {
            auto rollback = recover_one(project, config, plan.patch_id);
            if (!rollback) {
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "Directory creation failed and rollback requires recovery: " + rollback.error().message};
            }
            return created.error();
        }
    }

    for (std::size_t i = 0; i < plan.files.size(); ++i) {
        if (plan.files[i].is_directory) continue;
        auto staged = stage_project_file(project, plan.files[i].path, transaction.files[i].stage_name,
                                         plan.files[i].after_content, plan.files[i].mode);
        if (!staged) {
            auto rollback = recover_one(project, config, plan.patch_id);
            if (!rollback) {
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "File staging failed and rollback requires recovery: " + rollback.error().message};
            }
            return staged.error();
        }
    }

    for (const auto& entry : transaction.files) {
        if (entry.is_directory) continue;
        auto committed = commit_staged_file(project, entry);
        if (!committed) {
            auto rollback = recover_one(project, config, plan.patch_id);
            if (!rollback) {
                return Error{ErrorCode::TransactionRecoveryRequired,
                    "Patch commit failed and automatic rollback requires recovery: " + rollback.error().message};
            }
            return committed.error();
        }
    }
#if defined(AIPA_BUILD_TESTING)
    if (auto fault = consume_test_fault(project, PatchService::TestFaultPoint::after_first_commit,
                                        transaction.files)) {
        return *fault;
    }
#endif

    transaction.state = "committed";
    journal_saved = write_transaction(project, transaction);
    if (!journal_saved) {
        return Error{ErrorCode::TransactionRecoveryRequired,
            "Patch files were replaced but the committed journal could not be saved; run `aipa patch recover`: " + journal_saved.error().message};
    }
#if defined(AIPA_BUILD_TESTING)
    if (auto fault = consume_test_fault(project, PatchService::TestFaultPoint::before_commit_marker,
                                        transaction.files)) {
        return *fault;
    }
#endif

    auto result_saved = write_metadata_atomic(project.metadata_path() / "patches" / plan.patch_id / "apply-result.txt",
        "status=committed\nfiles=" + std::to_string(plan.files.size()) + "\nrequest_sha256=" + plan.request_sha256 + "\n");
    if (!result_saved) return result_saved.error();
    const bool has_existing_files = std::any_of(plan.files.begin(), plan.files.end(),
        [](const PatchFilePlan& file) { return file.existed; });
    const bool backups_created = config.writer.create_backup && has_existing_files;
    std::ostringstream result_markdown;
    result_markdown << "# AIPA Patch Apply Result\n\n"
                    << "Protocol: AIPA/1\n"
                    << "Patch ID: " << plan.patch_id << "\n"
                    << "Project ID: " << plan.project_id << "\n"
                    << "Status: SUCCESS\n"
                    << "Files changed: " << plan.files.size() << "\n"
                    << "Backups: " << (backups_created ? "created" : "not required or disabled") << "\n\n"
                    << "The patch was applied locally after explicit confirmation.\n\n"
                    << "| File | Operation | Before SHA-256 | After SHA-256 |\n"
                    << "|---|---|---|---|\n";
    for (const auto& file : plan.files) {
        result_markdown << "| `" << file.path << "` | " << operation_name(file.operation) << " | `"
                        << (file.before_sha256.empty() ? "(new)" : file.before_sha256) << "` | `"
                        << file.after_sha256 << "` |\n";
    }
    result_markdown << "\nNo shell commands were executed. Review the project build and tests before treating the change as complete.\n";
    auto markdown_saved = write_metadata_atomic(project.metadata_path() / "patches" / plan.patch_id / "apply-result.md",
                                                 result_markdown.str());
    if (!markdown_saved) return markdown_saved.error();
#if defined(AIPA_BUILD_TESTING)
    if (auto fault = consume_test_fault(project, PatchService::TestFaultPoint::before_result_publish,
                                        transaction.files)) {
        return *fault;
    }
#endif

    std::error_code ignored;
    fs::remove_all(work_dir, ignored);
    PatchApplyReport report;
    report.patch_id = plan.patch_id;
    report.archive_directory = project.metadata_path() / "patches" / plan.patch_id;
    report.backup_directory = backups_created ? backup_dir : fs::path{};
    report.files_changed = static_cast<std::uint64_t>(plan.files.size());
    report.backups_created = backups_created;
    return report;
}

Result<std::uint64_t> PatchService::recover(const ProjectRoot& project, const ProjectConfig& config,
                                           const std::string& patch_id) {
    const fs::path directory = project.metadata_path() / "transactions";
    if (!real_directory(directory)) return Error{ErrorCode::TransactionRecoveryRequired, "AIPA transaction directory is missing or unsafe"};
    auto lock = acquire_patch_lock(project);
    if (!lock) return lock.error();
    if (!patch_id.empty()) {
        if (!is_safe_id(patch_id)) return Error{ErrorCode::InvalidRequestId, "Invalid patch ID"};
        return recover_one(project, config, patch_id);
    }
    std::error_code ec;
    std::vector<std::string> ids;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_symlink(status) || !fs::is_regular_file(status) || it->path().extension() != ".txn") continue;
        const std::string id = it->path().stem().string();
        if (is_safe_id(id)) ids.push_back(id);
    }
    if (ec) return io_error("Unable to enumerate transaction journals: " + ec.message());
    std::sort(ids.begin(), ids.end());
    std::uint64_t recovered_count = 0U;
    for (const auto& id : ids) {
        auto result = recover_one(project, config, id);
        if (!result) return result.error();
        recovered_count += result.value();
    }
    return recovered_count;
}

} // namespace aipa
