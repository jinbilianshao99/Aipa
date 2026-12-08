#include "aipa/response/response_store.hpp"

#include "aipa/protocol/json_value.hpp"
#include "aipa/protocol/request_validator.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <chrono>
#include <fcntl.h>
#include <linux/fs.h>
#include <string>
#include <system_error>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace aipa {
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

Result<ScopedFd> open_response_directory(const ProjectRoot& project) {
    ScopedFd root(::open(project.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (root.get() < 0) return io_error("Unable to open project root for response storage");
    ScopedFd metadata(::openat(root.get(), ".aipa", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (metadata.get() < 0) return io_error("Unable to safely open .aipa metadata directory");
    const int responses_fd = ::openat(metadata.get(), "responses", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (responses_fd < 0) return io_error("Unable to safely open .aipa/responses directory");
    return ScopedFd(responses_fd);
}

Result<std::string> read_fd_limited(const int fd, const std::uint64_t limit) {
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) return io_error("Response manifest is not a regular file");
    if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) > limit) {
        return Error{ErrorCode::FileTooLarge, "Existing response manifest exceeds the safety limit"};
    }
    std::string data;
    data.reserve(static_cast<std::size_t>(status.st_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t count = ::read(fd, buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read existing response manifest");
        }
        data.append(buffer.data(), static_cast<std::size_t>(count));
        if (data.size() > limit) return Error{ErrorCode::FileTooLarge, "Existing response manifest exceeds the safety limit"};
    }
    return data;
}

Result<void> write_file_at(const int directory_fd, const std::string& name, const std::string_view data) {
    const int fd = ::openat(directory_fd, name.c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return io_error("Unable to create response file '" + name + "'");
    ScopedFd file(fd);
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t count = ::write(file.get(), data.data() + offset, data.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to write response file '" + name + "'");
        }
        if (count == 0) return io_error("Short write while creating response file '" + name + "'");
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(file.get()) != 0) return io_error("Unable to sync response file '" + name + "'");
    return success();
}

Result<void> cleanup_staging(const int responses_fd, const std::string& name, const std::size_t part_count) {
    ScopedFd staging(::openat(responses_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (staging.get() >= 0) {
        // Only files created by this function are removed; no recursive traversal is performed.
        (void)::unlinkat(staging.get(), "request.md", 0);
        (void)::unlinkat(staging.get(), "summary.md", 0);
        (void)::unlinkat(staging.get(), "manifest.json", 0);
        for (std::size_t i = 1U; i <= part_count; ++i) {
            char filename[32]{};
            const int written = std::snprintf(filename, sizeof(filename), "response-%03zu.md", i);
            if (written > 0 && static_cast<std::size_t>(written) < sizeof(filename)) {
                (void)::unlinkat(staging.get(), filename, 0);
            }
        }
    }
    (void)::unlinkat(responses_fd, name.c_str(), AT_REMOVEDIR);
    return success();
}

} // namespace

Result<std::optional<std::filesystem::path>> ResponseStore::find_existing(
    const ProjectRoot& project, const std::string& request_id, const std::string_view request_sha256) {
    if (!is_valid_read_request_id(request_id)) {
        return Error{ErrorCode::InvalidRequestId, "Invalid read request ID"};
    }
    auto responses = open_response_directory(project);
    if (!responses) return responses.error();

    const int existing_fd = ::openat(responses.value().get(), request_id.c_str(),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (existing_fd < 0) {
        if (errno == ENOENT) {
            const std::string attempt_prefix = request_id + "-r";
            const std::string attempts_prefix = request_id + "@";
            std::error_code ec;
            for (std::filesystem::directory_iterator it(project.path() / ".aipa" / "responses", ec), end;
                 !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                const auto suffix = std::string_view(name).substr(std::min(name.size(), attempt_prefix.size()));
                const bool numbered_attempt = name.starts_with(attempt_prefix) && !suffix.empty() &&
                    std::all_of(suffix.begin(), suffix.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
                if (!numbered_attempt && !name.starts_with(attempts_prefix)) continue;
                const auto status = it->symlink_status(ec);
                if (ec == std::errc::no_such_file_or_directory) {
                    ec.clear();
                    continue;
                }
                if (ec) break;
                if (std::filesystem::is_directory(status)) {
                    return Error{ErrorCode::DuplicateRequestId,
                        "Request ID has rerun attempts; use --rerun to create a new attempt: " + request_id};
                }
            }
            if (ec) return io_error("Unable to inspect response attempts");
            return std::optional<std::filesystem::path>{};
        }
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Existing response path is a symbolic link"};
        return io_error("Unable to inspect existing response directory");
    }
    ScopedFd existing(existing_fd);
    ScopedFd manifest(::openat(existing.get(), "manifest.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (manifest.get() < 0) return Error{ErrorCode::DuplicateRequestId, "Request ID already exists but has no readable manifest"};
    auto content = read_fd_limited(manifest.get(), 1'048'576U);
    if (!content) return content.error();
    auto parsed = parse_json(content.value());
    if (!parsed || parsed.value().object() == nullptr) {
        return Error{ErrorCode::DuplicateRequestId, "Request ID already exists but its manifest is invalid"};
    }
    const auto it = parsed.value().object()->find("request_sha256");
    if (it == parsed.value().object()->end() || it->second.string() == nullptr) {
        return Error{ErrorCode::DuplicateRequestId, "Request ID already exists but has no request fingerprint"};
    }
    if (*it->second.string() != request_sha256) {
        return Error{ErrorCode::DuplicateRequestId,
                     "The request_id already belongs to different request content: " + request_id};
    }
    return std::optional<std::filesystem::path>{project.path() / ".aipa" / "responses" / request_id};
}

Result<std::filesystem::path> ResponseStore::save(const ProjectRoot& project,
                                                   const std::string& request_id,
                                                   const std::string_view original_request,
                                                   const ResponseDocuments& documents) {
    return save_attempt(project, request_id, "", original_request, documents);
}

Result<std::filesystem::path> ResponseStore::save_attempt(
    const ProjectRoot& project,
    const std::string& request_id,
    const std::string& attempt_id,
    const std::string_view original_request,
    const ResponseDocuments& documents) {
    if (!is_valid_read_request_id(request_id)) {
        return Error{ErrorCode::InvalidRequestId, "Invalid read request ID"};
    }
    auto responses = open_response_directory(project);
    if (!responses) return responses.error();

    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string staging_name = ".tmp-" + attempt_id + "-" + std::to_string(::getpid()) + "-" + std::to_string(tick);
    if (::mkdirat(responses.value().get(), staging_name.c_str(), 0700) != 0) {
        return io_error("Unable to create temporary response directory");
    }
    ScopedFd staging(::openat(responses.value().get(), staging_name.c_str(),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (staging.get() < 0) {
        (void)::unlinkat(responses.value().get(), staging_name.c_str(), AT_REMOVEDIR);
        return io_error("Unable to open temporary response directory");
    }

    auto fail = [&](const Error& error) -> Result<std::filesystem::path> {
        (void)cleanup_staging(responses.value().get(), staging_name, documents.response_parts.size());
        return error;
    };

    auto request_write = write_file_at(staging.get(), "request.md", original_request);
    if (!request_write) return fail(request_write.error());
    auto summary_write = write_file_at(staging.get(), "summary.md", documents.summary_markdown);
    if (!summary_write) return fail(summary_write.error());

    for (std::size_t i = 0; i < documents.response_parts.size(); ++i) {
        char filename[32]{};
        const int written = std::snprintf(filename, sizeof(filename), "response-%03zu.md", i + 1U);
        if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(filename)) {
            return fail(Error{ErrorCode::InternalError, "Unable to format response part filename"});
        }
        auto part_write = write_file_at(staging.get(), filename, documents.response_parts[i]);
        if (!part_write) return fail(part_write.error());
    }

    auto manifest_write = write_file_at(staging.get(), "manifest.json", documents.manifest_json);
    if (!manifest_write) return fail(manifest_write.error());
    if (::fsync(staging.get()) != 0) return fail(io_error("Unable to sync temporary response directory"));

    const std::string published_name = attempt_id.empty() ? request_id : request_id + "-" + attempt_id;
    const long rename_result = ::syscall(SYS_renameat2,
        responses.value().get(), staging_name.c_str(),
        responses.value().get(), published_name.c_str(), RENAME_NOREPLACE);
    if (rename_result != 0) {
        const int rename_error = errno;
        if (rename_error != EEXIST) {
            return fail(io_error("Unable to publish response bundle: " +
                std::error_code(rename_error, std::generic_category()).message()));
        }
        return fail(Error{ErrorCode::DuplicateRequestId,
            "Response attempt already exists for request_id: " + request_id + " attempt: " + attempt_id});
    }
    if (::fsync(responses.value().get()) != 0) return io_error("Response bundle was published but directory sync failed");
    return project.path() / ".aipa" / "responses" / published_name;
}
} // namespace aipa