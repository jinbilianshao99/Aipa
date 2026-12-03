#include "aipa/reader/safe_file_reader.hpp"

#include "aipa/index/hash.hpp"

#include <array>
#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace aipa {
namespace fs = std::filesystem;
namespace {

class ScopedFd {
public:
    explicit ScopedFd(const int fd = -1) noexcept : fd_(fd) {}
    ~ScopedFd() { if (fd_ >= 0) (void)::close(fd_); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) (void)::close(fd_);
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
private:
    int fd_;
};

Error io_error(const std::string& message) {
    return Error{ErrorCode::IoError, message};
}

Result<std::vector<std::string>> split_safe_components(const std::string& relative) {
    if (relative.empty() || relative.size() > 4096U || relative.find('\0') != std::string::npos ||
        relative.find('\\') != std::string::npos) {
        return Error{ErrorCode::PathOutsideProject, "Invalid project-relative path: " + relative};
    }
    const fs::path path(relative);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        return Error{ErrorCode::PathOutsideProject, "Absolute file paths are not allowed: " + relative};
    }
    std::vector<std::string> components;
    for (const auto& component : path) {
        const std::string value = component.string();
        if (value.empty() || value == "." || value == "..") {
            return Error{ErrorCode::PathOutsideProject, "Unsafe path component: " + relative};
        }
        components.push_back(value);
    }
    if (components.empty() || components.front() == ".aipa") {
        return Error{ErrorCode::FileExcluded, "AIPA metadata paths are not readable: " + relative};
    }
    return components;
}

bool same_snapshot_stat(const struct stat& before, const struct stat& after) {
    return before.st_dev == after.st_dev && before.st_ino == after.st_ino &&
           before.st_size == after.st_size && before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
           before.st_mtim.tv_nsec == after.st_mtim.tv_nsec && before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
           before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
}

bool has_utf8_bom(const std::string& value) {
    return value.size() >= 3U &&
        static_cast<unsigned char>(value[0]) == 0xEFU &&
        static_cast<unsigned char>(value[1]) == 0xBBU &&
        static_cast<unsigned char>(value[2]) == 0xBFU;
}

std::vector<std::string> split_lines(const std::string& raw) {
    std::string_view text(raw);
    if (has_utf8_bom(raw)) text.remove_prefix(3U);
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t newline = text.find('\n', start);
        const std::size_t end = newline == std::string_view::npos ? text.size() : newline;
        std::string line(text.substr(start, end - start));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (newline == std::string_view::npos) break;
        start = newline + 1U;
    }
    return lines;
}

} // namespace

Result<FileSnapshot> SafeFileReader::read(const ProjectRoot& project,
                                          const FileEntry& entry,
                                          const std::uint64_t max_file_bytes) {
    if (entry.status != ScanStatus::Scanned || !entry.is_text ||
        (entry.encoding != "UTF-8" && entry.encoding != "UTF-8-BOM")) {
        return Error{entry.status == ScanStatus::Binary ? ErrorCode::UnsupportedEncoding : ErrorCode::FileExcluded,
                     "File is not an eligible indexed UTF-8 text file: " + entry.relative_path};
    }
    if (entry.size_bytes > max_file_bytes) {
        return Error{ErrorCode::FileTooLarge, "Indexed file exceeds reader.max_file_bytes: " + entry.relative_path};
    }
    if (entry.sha256.size() != 64U) {
        return Error{ErrorCode::HashMismatch, "Indexed file has no valid SHA-256: " + entry.relative_path};
    }

    auto components = split_safe_components(entry.relative_path);
    if (!components) return components.error();

    ScopedFd current(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (current.get() < 0) return io_error("Unable to open project root safely");

    for (std::size_t i = 0; i < components.value().size(); ++i) {
        const bool final_component = i + 1U == components.value().size();
        const int flags = final_component
            ? (O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
            : (O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        const int next_fd = ::openat(current.get(), components.value()[i].c_str(), flags);
        if (next_fd < 0) {
            if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Symbolic-link access is forbidden: " + entry.relative_path};
            if (errno == ENOENT) return Error{ErrorCode::FileNotFound, "File no longer exists: " + entry.relative_path};
            if (errno == ENOTDIR) return Error{ErrorCode::PathOutsideProject, "A path component is not a directory: " + entry.relative_path};
            return io_error("Unable to safely open file: " + entry.relative_path);
        }
        current = ScopedFd(next_fd);
    }

    struct stat before{};
    if (::fstat(current.get(), &before) != 0) return io_error("Unable to stat file: " + entry.relative_path);
    if (!S_ISREG(before.st_mode)) return Error{ErrorCode::FileExcluded, "Requested path is not a regular file: " + entry.relative_path};
    if (before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) > max_file_bytes) {
        return Error{ErrorCode::FileTooLarge, "File exceeds reader.max_file_bytes: " + entry.relative_path};
    }

    std::string raw;
    raw.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 16U * 1024U> buffer{};
    while (true) {
        const ssize_t count = ::read(current.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read file: " + entry.relative_path);
        }
        const std::size_t amount = static_cast<std::size_t>(count);
        if (raw.size() > max_file_bytes || amount > max_file_bytes - raw.size()) {
            return Error{ErrorCode::FileTooLarge, "File grew beyond reader.max_file_bytes while reading: " + entry.relative_path};
        }
        raw.append(buffer.data(), amount);
    }

    struct stat after{};
    if (::fstat(current.get(), &after) != 0) return io_error("Unable to re-stat file: " + entry.relative_path);
    if (!same_snapshot_stat(before, after) || static_cast<std::uint64_t>(after.st_size) != raw.size()) {
        return Error{ErrorCode::FileChangedDuringRead, "File changed while being read: " + entry.relative_path};
    }

    const std::string digest = sha256(raw);
    if (digest != entry.sha256) {
        return Error{ErrorCode::HashMismatch, "File content no longer matches the current project index: " + entry.relative_path};
    }

    FileSnapshot snapshot;
    snapshot.relative_path = entry.relative_path;
    snapshot.sha256 = digest;
    snapshot.raw_size_bytes = static_cast<std::uint64_t>(raw.size());
    snapshot.lines = split_lines(raw);
    return snapshot;
}

} // namespace aipa
