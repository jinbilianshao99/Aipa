#include "aipa/exchange/exchange_workspace.hpp"

#include "aipa/index/hash.hpp"
#include "aipa/protocol/json_value.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <charconv>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <set>
#include <utility>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace aipa {
namespace fs = std::filesystem;
namespace {

class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { if (value_ >= 0) (void)::close(value_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            if (value_ >= 0) (void)::close(value_);
            value_ = other.value_;
            other.value_ = -1;
        }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return value_; }
private:
    int value_;
};

class WorkspaceLock {
public:
    static Result<WorkspaceLock> acquire(const fs::path& workspace) {
        const fs::path lock_path = workspace / ".workspace.lock";
        Fd fd(::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (fd.get() < 0) return Error{ErrorCode::IoError, "Unable to open exchange lock file"};
        struct stat status{};
        if (::fstat(fd.get(), &status) != 0 || !S_ISREG(status.st_mode)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Exchange lock is not a regular file"};
        }
        (void)::fchmod(fd.get(), 0600);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (::flock(fd.get(), LOCK_EX | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
                return Error{ErrorCode::IoError, "Unable to lock exchange workspace"};
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return Error{ErrorCode::ExchangeLocked, "Exchange workspace is busy in another AIPA process"};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return WorkspaceLock(std::move(fd));
    }
    WorkspaceLock(WorkspaceLock&&) noexcept = default;
    WorkspaceLock& operator=(WorkspaceLock&&) noexcept = default;
    WorkspaceLock(const WorkspaceLock&) = delete;
    WorkspaceLock& operator=(const WorkspaceLock&) = delete;
private:
    explicit WorkspaceLock(Fd fd) : fd_(std::move(fd)) {}
    Fd fd_;
};

Error io_error(const std::string& message) {
    return Error{ErrorCode::IoError, message + ": " + std::strerror(errno)};
}

bool safe_component(const std::string_view value) {
    if (value.empty() || value == "." || value == ".." || value.size() > 96U) return false;
    return std::all_of(value.begin(), value.end(), [](const unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
}

bool safe_file_name(const std::string_view value) {
    if (value.empty() || value == "." || value == ".." || value.size() > 160U ||
        value.find('/') != std::string_view::npos || value.find('\\') != std::string_view::npos) return false;
    return std::all_of(value.begin(), value.end(), [](const unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
    });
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
                constexpr char hex[] = "0123456789abcdef";
                output += "\\u00";
                output.push_back(hex[(ch >> 4U) & 0x0FU]);
                output.push_back(hex[ch & 0x0FU]);
            } else output.push_back(static_cast<char>(ch));
        }
    }
    return output;
}

std::string now_iso() {
    const std::time_t value = std::time(nullptr);
    std::tm tm{};
    (void)::gmtime_r(&value, &tm);
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string date_stamp() {
    const std::time_t value = std::time(nullptr);
    std::tm tm{};
    (void)::gmtime_r(&value, &tm);
    std::ostringstream out;
    out << std::put_time(&tm, "%Y%m%d");
    return out.str();
}

Result<void> ensure_directory(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (!ec && fs::exists(status)) {
        if (fs::is_symlink(status) || !fs::is_directory(status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Exchange path component is not a real directory: " + path.string()};
        }
        (void)::chmod(path.c_str(), 0700);
        return success();
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return Error{ErrorCode::IoError, "Unable to inspect exchange directory: " + path.string()};
    }
    ec.clear();
    if (!fs::create_directory(path, ec) || ec) {
        return Error{ErrorCode::IoError, "Unable to create exchange directory: " + path.string() +
                     (ec ? " (" + ec.message() + ")" : "")};
    }
    (void)::chmod(path.c_str(), 0700);
    return success();
}

Result<void> ensure_directory_tree(const fs::path& project_root, const fs::path& relative) {
    if (relative.is_absolute()) return Error{ErrorCode::InvalidConfig, "exchange.root must be relative"};
    fs::path current = project_root;
    for (const auto& part : relative) {
        const std::string component = part.string();
        if (!safe_component(component)) return Error{ErrorCode::InvalidConfig, "Unsafe exchange.root path component"};
        current /= part;
        auto ensured = ensure_directory(current);
        if (!ensured) return ensured.error();
    }
    return success();
}

Result<void> verify_directory_tree(const fs::path& project_root, const fs::path& relative) {
    if (relative.is_absolute()) return Error{ErrorCode::InvalidConfig, "exchange.root must be relative"};
    fs::path current = project_root;
    for (const auto& part : relative) {
        const std::string component = part.string();
        if (!safe_component(component)) return Error{ErrorCode::InvalidConfig, "Unsafe exchange.root path component"};
        current /= part;
        std::error_code ec;
        const auto status = fs::symlink_status(current, ec);
        if (ec || !fs::is_directory(status) || fs::is_symlink(status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Exchange path component is missing, not a directory, or a symlink: " + current.string()};
        }
    }
    return success();
}

Result<std::string> read_regular_file(const fs::path& path, const std::uint64_t limit) {
    Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (fd.get() < 0) {
        if (errno == ELOOP) return Error{ErrorCode::SymlinkNotAllowed, "Refusing symlink: " + path.string()};
        return io_error("Unable to open file " + path.string());
    }
    struct stat status{};
    if (::fstat(fd.get(), &status) != 0 || !S_ISREG(status.st_mode)) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Expected a regular file: " + path.string()};
    }
    if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) > limit) {
        return Error{ErrorCode::ExchangePackageTooLarge, "File exceeds exchange metadata size limit: " + path.string()};
    }
    std::string data;
    data.reserve(static_cast<std::size_t>(status.st_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t count = ::read(fd.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read file " + path.string());
        }
        const auto amount = static_cast<std::size_t>(count);
        if (amount > limit - std::min<std::uint64_t>(limit, static_cast<std::uint64_t>(data.size()))) {
            return Error{ErrorCode::ExchangePackageTooLarge, "File grew beyond exchange metadata size limit"};
        }
        data.append(buffer.data(), amount);
    }
    return data;
}

Result<void> atomic_write(const fs::path& target, const std::string_view data) {
    const fs::path parent = target.parent_path();
    const std::string basename = target.filename().string();
    if (!safe_file_name(basename)) return Error{ErrorCode::InvalidArgument, "Unsafe metadata filename"};
    Fd dir(::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (dir.get() < 0) return io_error("Unable to open metadata directory " + parent.string());
    const std::string temporary = ".tmp-" + basename + "-" + std::to_string(::getpid()) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    Fd file(::openat(dir.get(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.get() < 0) return io_error("Unable to create temporary metadata file");
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t count = ::write(file.get(), data.data() + offset, data.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            (void)::unlinkat(dir.get(), temporary.c_str(), 0);
            return io_error("Unable to write metadata file");
        }
        if (count == 0) {
            (void)::unlinkat(dir.get(), temporary.c_str(), 0);
            return Error{ErrorCode::IoError, "Short write while saving exchange metadata"};
        }
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(file.get()) != 0) {
        (void)::unlinkat(dir.get(), temporary.c_str(), 0);
        return io_error("Unable to sync exchange metadata file");
    }
    if (::renameat(dir.get(), temporary.c_str(), dir.get(), basename.c_str()) != 0) {
        (void)::unlinkat(dir.get(), temporary.c_str(), 0);
        return io_error("Unable to publish exchange metadata file");
    }
    if (::fsync(dir.get()) != 0) return io_error("Unable to sync exchange metadata directory");
    return success();
}

Result<std::uint64_t> json_u64(const JsonValue::Object& object, const std::string_view key,
                               const std::uint64_t fallback = 0U) {
    const auto it = object.find(key);
    if (it == object.end()) return fallback;
    if (const auto* value = it->second.unsigned_integer()) return *value;
    return Error{ErrorCode::ExchangeManifestInvalid, "Invalid integer field in exchange metadata: " + std::string(key)};
}

Result<std::string> json_string(const JsonValue::Object& object, const std::string_view key,
                                std::string fallback = {}) {
    const auto it = object.find(key);
    if (it == object.end()) return fallback;
    if (const auto* value = it->second.string()) return *value;
    return Error{ErrorCode::ExchangeManifestInvalid, "Invalid string field in exchange metadata: " + std::string(key)};
}

Result<ExchangeSessionInfo> load_session(const fs::path& session_directory) {
    auto raw = read_regular_file(session_directory / "session.json", 64U * 1024U);
    if (!raw) return raw.error();
    auto parsed = parse_json(raw.value());
    if (!parsed || parsed.value().object() == nullptr) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Session metadata JSON is invalid"};
    }
    const auto& object = *parsed.value().object();
    auto schema = json_u64(object, "schema_version");
    if (!schema) return schema.error();
    if (schema.value() != 1U) return Error{ErrorCode::ExchangeSchemaUnsupported, "Unsupported session schema version"};
    ExchangeSessionInfo info;
    auto id = json_string(object, "session_id"); if (!id) return id.error(); info.session_id = std::move(id).value();
    auto name = json_string(object, "name"); if (!name) return name.error(); info.name = std::move(name).value();
    auto created = json_string(object, "created_at"); if (!created) return created.error(); info.created_at = std::move(created).value();
    auto updated = json_string(object, "updated_at"); if (!updated) return updated.error(); info.updated_at = std::move(updated).value();
    auto status = json_string(object, "status", "active"); if (!status) return status.error(); info.status = std::move(status).value();
    auto next = json_u64(object, "next_turn", 1U); if (!next) return next.error(); info.next_turn = next.value();
    auto current = json_string(object, "current_turn"); if (!current) return current.error(); info.current_turn = std::move(current).value();
    if (!safe_component(info.session_id) || info.next_turn == 0U) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Session ID or turn counter is invalid"};
    }
    return info;
}

std::string session_json(const ExchangeSessionInfo& session, const std::string& project_id) {
    std::ostringstream out;
    out << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"session_id\": \"" << json_escape(session.session_id) << "\",\n"
        << "  \"name\": \"" << json_escape(session.name) << "\",\n"
        << "  \"project_id\": \"" << json_escape(project_id) << "\",\n"
        << "  \"created_at\": \"" << json_escape(session.created_at) << "\",\n"
        << "  \"updated_at\": \"" << json_escape(session.updated_at) << "\",\n"
        << "  \"next_turn\": " << session.next_turn << ",\n"
        << "  \"current_turn\": \"" << json_escape(session.current_turn) << "\",\n"
        << "  \"status\": \"" << json_escape(session.status) << "\"\n"
        << "}\n";
    return out.str();
}

Result<std::pair<std::string, std::string>> load_workspace_metadata(const fs::path& root) {
    auto raw = read_regular_file(root / "workspace.json", 64U * 1024U);
    if (!raw) return raw.error();
    auto parsed = parse_json(raw.value());
    if (!parsed || parsed.value().object() == nullptr) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Workspace metadata JSON is invalid"};
    }
    const auto& object = *parsed.value().object();
    auto schema = json_u64(object, "schema_version");
    if (!schema) return schema.error();
    if (schema.value() != 1U) return Error{ErrorCode::ExchangeSchemaUnsupported, "Unsupported workspace schema version"};
    auto project_id = json_string(object, "project_id"); if (!project_id) return project_id.error();
    auto active = json_string(object, "active_session_id"); if (!active) return active.error();
    return std::pair<std::string, std::string>{std::move(project_id).value(), std::move(active).value()};
}

std::string workspace_json(const std::string& workspace_id, const std::string& project_id,
                           const std::string& active_session_id, const std::string& created_at) {
    std::ostringstream out;
    out << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"workspace_id\": \"" << json_escape(workspace_id) << "\",\n"
        << "  \"project_id\": \"" << json_escape(project_id) << "\",\n"
        << "  \"created_at\": \"" << json_escape(created_at) << "\",\n"
        << "  \"active_session_id\": \"" << json_escape(active_session_id) << "\"\n"
        << "}\n";
    return out.str();
}

std::string active_json(const std::string& session_id) {
    return "{\n  \"schema_version\": 1,\n  \"session_id\": \"" + json_escape(session_id) + "\"\n}\n";
}

std::string turn_name(const std::uint64_t number) {
    std::ostringstream out;
    out << "turn-" << std::setw(4) << std::setfill('0') << number;
    return out.str();
}

Result<void> copy_limited_file(const fs::path& source, const fs::path& destination,
                               const std::uint64_t remaining,
                               std::uint64_t& copied_bytes, std::string& digest) {
    Fd input(::open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (input.get() < 0) return io_error("Unable to open package source " + source.string());
    struct stat before{};
    if (::fstat(input.get(), &before) != 0 || !S_ISREG(before.st_mode)) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Package source is not a regular file: " + source.string()};
    }
    if (before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) > remaining) {
        return Error{ErrorCode::ExchangePackageTooLarge, "Exchange package exceeds [exchange].max_bundle_bytes"};
    }
    Fd output(::open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (output.get() < 0) return io_error("Unable to create package file " + destination.string());

    std::string content;
    content.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 16U * 1024U> buffer{};
    while (true) {
        const ssize_t count = ::read(input.get(), buffer.data(), buffer.size());
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read package source " + source.string());
        }
        const std::size_t size = static_cast<std::size_t>(count);
        if (content.size() > remaining || size > remaining - content.size()) {
            return Error{ErrorCode::ExchangePackageTooLarge, "Exchange package grew beyond configured byte limit"};
        }
        content.append(buffer.data(), size);
    }
    struct stat after{};
    if (::fstat(input.get(), &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || static_cast<std::uint64_t>(after.st_size) != content.size()) {
        return Error{ErrorCode::FileChangedDuringRead, "Package source changed while being copied: " + source.string()};
    }
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t count = ::write(output.get(), content.data() + offset, content.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to write package file " + destination.string());
        }
        if (count == 0) return Error{ErrorCode::IoError, "Short write while creating exchange package"};
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(output.get()) != 0) return io_error("Unable to sync exchange package file");
    copied_bytes = static_cast<std::uint64_t>(content.size());
    digest = sha256(content);
    return success();
}

Result<void> write_new_file(const fs::path& directory, const std::string& name, const std::string& content) {
    if (!safe_file_name(name)) return Error{ErrorCode::InvalidArgument, "Unsafe exchange package filename: " + name};
    Fd fd(::open((directory / name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (fd.get() < 0) return io_error("Unable to create exchange package file " + name);
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t count = ::write(fd.get(), content.data() + offset, content.size() - offset);
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to write exchange package file " + name);
        }
        if (count == 0) return Error{ErrorCode::IoError, "Short write while writing exchange package"};
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(fd.get()) != 0) return io_error("Unable to sync exchange package file " + name);
    return success();
}

Result<void> remove_staging(const fs::path& directory) {
    std::error_code ec;
    if (fs::exists(fs::symlink_status(directory, ec)) && !ec && !fs::is_symlink(fs::symlink_status(directory))) {
        fs::remove_all(directory, ec);
        if (ec) return Error{ErrorCode::IoError, "Unable to remove exchange staging directory: " + ec.message()};
    }
    return success();
}

} // namespace

Result<ExchangeWorkspace> ExchangeWorkspace::initialize(
    const ProjectRoot& project, const ProjectConfig& config, std::string project_id) {
    if (!config.exchange.enabled) return Error{ErrorCode::InvalidArgument, "AI exchange workspace is disabled in aipa.toml"};
    if (project_id.empty()) return Error{ErrorCode::InvalidArgument, "A non-empty project ID is required to initialize exchange"};
    const fs::path relative(config.exchange.root);
    if (relative.is_absolute() || relative.empty()) return Error{ErrorCode::InvalidConfig, "exchange.root must be a relative project path"};
    const fs::path workspace = project.path() / relative;
    auto dirs = ensure_directory_tree(project.path(), relative);
    if (!dirs) return dirs.error();

    auto sessions_directory = ensure_directory(workspace / "sessions");
    if (!sessions_directory) return sessions_directory.error();
    auto lock = WorkspaceLock::acquire(workspace);
    if (!lock) return lock.error();

    std::error_code metadata_error;
    const auto existing_status = fs::symlink_status(workspace / "workspace.json", metadata_error);
    if (!metadata_error && fs::exists(existing_status)) {
        if (fs::is_symlink(existing_status) || !fs::is_regular_file(existing_status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "workspace.json is not a regular file"};
        }
        auto existing = load_workspace_metadata(workspace);
        if (!existing) return existing.error();
        if (existing.value().first != project_id) return Error{ErrorCode::ProjectIdMismatch, "Existing exchange workspace belongs to a different project ID"};
        return ExchangeWorkspace(workspace, project_id, existing.value().second, config.exchange);
    }
    if (metadata_error && metadata_error != std::errc::no_such_file_or_directory) {
        return Error{ErrorCode::IoError, "Unable to inspect exchange workspace metadata: " + metadata_error.message()};
    }

    const std::string created = now_iso();
    const auto random_part = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string workspace_id = "exchange-" + sha256(project_id + created + std::to_string(random_part)).substr(0, 16U);
    auto saved = atomic_write(workspace / "workspace.json", workspace_json(workspace_id, project_id, "", created));
    if (!saved) return saved.error();
    saved = atomic_write(workspace / "active-session.json", active_json(""));
    if (!saved) return saved.error();
    return ExchangeWorkspace(workspace, std::move(project_id), {}, config.exchange);
}

Result<ExchangeWorkspace> ExchangeWorkspace::open(const ProjectRoot& project, const ProjectConfig& config) {
    if (!config.exchange.enabled) return Error{ErrorCode::InvalidArgument, "AI exchange workspace is disabled in aipa.toml"};
    const fs::path relative(config.exchange.root);
    auto chain = verify_directory_tree(project.path(), relative);
    if (!chain) return Error{ErrorCode::ExchangeNotInitialized, "Exchange workspace is missing or unsafe; run `aipa exchange init`"};
    const fs::path workspace = project.path() / relative;
    std::error_code ec;
    const auto status = fs::symlink_status(workspace, ec);
    if (ec || !fs::is_directory(status) || fs::is_symlink(status)) {
        return Error{ErrorCode::ExchangeNotInitialized, "Exchange workspace is not initialized; run `aipa exchange init`"};
    }
    auto metadata = load_workspace_metadata(workspace);
    if (!metadata) return metadata.error();
    const fs::path sessions = workspace / "sessions";
    const auto sessions_status = fs::symlink_status(sessions, ec);
    if (ec || !fs::is_directory(sessions_status) || fs::is_symlink(sessions_status)) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Exchange sessions directory is missing or unsafe"};
    }
    return ExchangeWorkspace(workspace, metadata.value().first, metadata.value().second, config.exchange);
}

fs::path ExchangeWorkspace::session_path(const std::string& session_id) const {
    return root_ / "sessions" / session_id;
}

fs::path ExchangeWorkspace::active_session_path() const {
    return session_path(active_session_id_);
}

Result<ExchangeSessionInfo> ExchangeWorkspace::active_session() const {
    if (active_session_id_.empty()) return Error{ErrorCode::SessionNotFound, "No active exchange session; run `aipa exchange new`"};
    const fs::path directory = session_path(active_session_id_);
    std::error_code ec;
    const auto status = fs::symlink_status(directory, ec);
    if (ec || !fs::is_directory(status) || fs::is_symlink(status)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Active exchange session directory is missing or unsafe"};
    }
    return load_session(directory);
}

Result<std::vector<ExchangeSessionInfo>> ExchangeWorkspace::list_sessions() const {
    std::vector<ExchangeSessionInfo> sessions;
    const fs::path directory = root_ / "sessions";
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (!fs::is_directory(status) || fs::is_symlink(status)) continue;
        const std::string id = it->path().filename().string();
        if (!safe_component(id)) continue;
        auto info = load_session(it->path());
        if (!info) return info.error();
        sessions.push_back(std::move(info).value());
    }
    if (ec) return Error{ErrorCode::IoError, "Unable to list exchange sessions: " + ec.message()};
    std::sort(sessions.begin(), sessions.end(), [](const auto& left, const auto& right) {
        return left.session_id < right.session_id;
    });
    return sessions;
}

Result<ExchangeSessionInfo> ExchangeWorkspace::create_session(const std::string& name) {
    if (name.empty() || name.size() > 96U || std::any_of(name.begin(), name.end(), [](const unsigned char ch) {
            return ch < 0x20U || ch == 0x7FU;
        })) {
        return Error{ErrorCode::SessionIdInvalid, "Session name must contain 1-96 printable characters"};
    }
    auto lock = WorkspaceLock::acquire(root_);
    if (!lock) return lock.error();
    auto sessions = list_sessions();
    if (!sessions) return sessions.error();
    if (sessions.value().size() >= config_.max_sessions) {
        return Error{ErrorCode::InvalidArgument, "Exchange session limit reached ([exchange].max_sessions)"};
    }

    const std::string day = date_stamp();
    unsigned int sequence = 1U;
    for (const auto& session : sessions.value()) {
        if (session.session_id.rfind(day + "-", 0U) == 0U) {
            const std::string suffix = session.session_id.substr(day.size() + 1U);
            unsigned int parsed = 0U;
            const auto result = std::from_chars(suffix.data(), suffix.data() + suffix.size(), parsed);
            if (result.ec == std::errc{} && parsed >= sequence) sequence = parsed + 1U;
        }
    }
    std::ostringstream id_stream;
    id_stream << day << '-' << std::setw(3) << std::setfill('0') << sequence;
    const std::string id = id_stream.str();
    const fs::path directory = session_path(id);
    auto ensured = ensure_directory(directory); if (!ensured) return ensured.error();
    for (const fs::path& subdir : {directory / "to-ai", directory / "to-ai" / "current",
                                   directory / "to-ai" / "history", directory / "from-ai",
                                   directory / "from-ai" / "pending", directory / "from-ai" / "processed"}) {
        ensured = ensure_directory(subdir); if (!ensured) return ensured.error();
    }
    ExchangeSessionInfo info;
    info.session_id = id;
    info.name = name;
    info.created_at = now_iso();
    info.updated_at = info.created_at;
    info.next_turn = 1U;
    auto saved = atomic_write(directory / "session.json", session_json(info, project_id_));
    if (!saved) {
        std::error_code cleanup_error;
        fs::remove_all(directory, cleanup_error);
        return saved.error();
    }
    // workspace.json is the canonical active-session pointer. Preserve the
    // stable workspace ID and creation time by reading them from the file.
    auto raw = read_regular_file(root_ / "workspace.json", 64U * 1024U);
    if (!raw) {
        std::error_code cleanup_error;
        fs::remove_all(directory, cleanup_error);
        return raw.error();
    }
    auto parsed = parse_json(raw.value());
    if (!parsed || parsed.value().object() == nullptr) {
        std::error_code cleanup_error;
        fs::remove_all(directory, cleanup_error);
        return Error{ErrorCode::ExchangeManifestInvalid, "Workspace metadata is invalid"};
    }
    const auto& object = *parsed.value().object();
    auto workspace_id = json_string(object, "workspace_id"); if (!workspace_id) return workspace_id.error();
    auto created_at = json_string(object, "created_at"); if (!created_at) return created_at.error();
    saved = atomic_write(root_ / "workspace.json", workspace_json(workspace_id.value(), project_id_, id, created_at.value()));
    if (!saved) {
        std::error_code cleanup_error;
        fs::remove_all(directory, cleanup_error);
        return saved.error();
    }
    active_session_id_ = id;
    // workspace.json is authoritative; keep the compatibility mirror best-effort.
    (void)atomic_write(root_ / "active-session.json", active_json(id));
    return info;
}

Result<void> ExchangeWorkspace::use_session(const std::string& session_id) {
    if (!safe_component(session_id)) return Error{ErrorCode::SessionIdInvalid, "Invalid session ID"};
    auto lock = WorkspaceLock::acquire(root_);
    if (!lock) return lock.error();
    std::error_code session_error;
    const auto session_status = fs::symlink_status(session_path(session_id), session_error);
    if (session_error || !fs::is_directory(session_status) || fs::is_symlink(session_status)) {
        return Error{ErrorCode::SessionNotFound, "Exchange session not found or unsafe: " + session_id};
    }
    auto session = load_session(session_path(session_id));
    if (!session) return Error{ErrorCode::SessionNotFound, "Exchange session not found: " + session_id};
    auto raw = read_regular_file(root_ / "workspace.json", 64U * 1024U);
    if (!raw) return raw.error();
    auto parsed = parse_json(raw.value());
    if (!parsed || parsed.value().object() == nullptr) return Error{ErrorCode::ExchangeManifestInvalid, "Workspace metadata is invalid"};
    const auto& object = *parsed.value().object();
    auto workspace_id = json_string(object, "workspace_id"); if (!workspace_id) return workspace_id.error();
    auto created_at = json_string(object, "created_at"); if (!created_at) return created_at.error();
    auto saved = atomic_write(root_ / "workspace.json", workspace_json(workspace_id.value(), project_id_, session_id, created_at.value()));
    if (!saved) return saved.error();
    active_session_id_ = session_id;
    (void)atomic_write(root_ / "active-session.json", active_json(session_id));
    return success();
}

Result<ExchangeStatusInfo> ExchangeWorkspace::status() const {
    auto session = active_session();
    if (!session) return session.error();
    ExchangeStatusInfo info;
    info.session = session.value();
    info.current_directory = active_session_path() / "to-ai" / "current";
    std::error_code ec;
    const auto current_status = fs::symlink_status(info.current_directory, ec);
    if (ec || !fs::is_directory(current_status) || fs::is_symlink(current_status)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Current upload directory is missing or unsafe"};
    }
    ec.clear();
    const auto manifest_status = fs::symlink_status(info.current_directory / "manifest.json", ec);
    if (!ec && fs::is_regular_file(manifest_status) && !fs::is_symlink(manifest_status)) {
        info.has_current_bundle = true;
    } else if (ec != std::errc::no_such_file_or_directory) {
        return Error{ErrorCode::ExchangeManifestInvalid, "Current bundle manifest is unsafe"};
    }
    ec.clear();
    const fs::path pending = active_session_path() / "from-ai" / "pending";
    const auto pending_status = fs::symlink_status(pending, ec);
    if (ec || !fs::is_directory(pending_status) || fs::is_symlink(pending_status)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Pending request directory is missing or unsafe"};
    }
    ec.clear();
    for (fs::directory_iterator it(pending, ec), end; !ec && it != end; it.increment(ec)) {
        const auto file_status = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_regular_file(file_status) && !fs::is_symlink(file_status) &&
            (it->path().extension() == ".md" || it->path().extension() == ".json")) ++info.pending_requests;
    }
    if (ec) return Error{ErrorCode::IoError, "Unable to inspect pending requests: " + ec.message()};
    return info;
}

Result<std::filesystem::path> ExchangePackageBuilder::publish(
    const ExchangeWorkspace& workspace,
    const ExchangeSessionInfo& session,
    const std::vector<std::pair<std::filesystem::path, std::string>>& files,
    const std::string& bundle_kind,
    const std::string& project_id,
    const std::string& source_request_id) {
    if (!safe_component(session.session_id)) return Error{ErrorCode::SessionIdInvalid, "Invalid session ID"};
    if (bundle_kind != "initial_context" && bundle_kind != "read_response" && bundle_kind != "patch_result") {
        return Error{ErrorCode::InvalidArgument, "Unsupported exchange bundle kind"};
    }
    auto lock = WorkspaceLock::acquire(workspace.path());
    if (!lock) return lock.error();

    const fs::path session_dir = workspace.session_path(session.session_id);
    const fs::path to_ai = session_dir / "to-ai";
    const fs::path current = to_ai / "current";
    const fs::path history = to_ai / "history";
    for (const fs::path& required : {session_dir, to_ai, history}) {
        std::error_code verify_error;
        const auto status = fs::symlink_status(required, verify_error);
        if (verify_error || !fs::is_directory(status) || fs::is_symlink(status)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Exchange session directory is missing or unsafe: " + required.string()};
        }
    }
    auto persisted_session = load_session(session_dir);
    if (!persisted_session) return persisted_session.error();
    const ExchangeSessionInfo current_session = std::move(persisted_session).value();
    if (current_session.session_id != session.session_id) {
        return Error{ErrorCode::SessionNotFound, "Persisted exchange session ID changed unexpectedly"};
    }
    const std::string new_turn = turn_name(current_session.next_turn);
    const std::string staging_name = ".staging-" + new_turn + "-" + std::to_string(::getpid()) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path staging = to_ai / staging_name;
    auto ensured = ensure_directory(staging); if (!ensured) return ensured.error();

    auto fail = [&](const Error& error) -> Result<fs::path> {
        (void)remove_staging(staging);
        return error;
    };

    std::vector<std::pair<std::string, std::pair<std::uint64_t, std::string>>> manifest_files;
    std::uint64_t total_bytes = 0U;
    std::set<std::string> names;
    for (const auto& [source, name] : files) {
        if (!safe_file_name(name) || name == "manifest.json" || name == "00-README.md" || !names.insert(name).second) {
            return fail(Error{ErrorCode::InvalidArgument, "Unsafe or duplicate exchange package filename: " + name});
        }
        if (total_bytes >= workspace.max_bundle_bytes()) {
            return fail(Error{ErrorCode::ExchangePackageTooLarge, "Exchange package exceeds [exchange].max_bundle_bytes"});
        }
        std::uint64_t copied = 0U;
        std::string digest;
        auto copied_result = copy_limited_file(source, staging / name,
            workspace.max_bundle_bytes() - total_bytes, copied, digest);
        if (!copied_result) return fail(copied_result.error());
        total_bytes += copied;
        manifest_files.push_back({name, {copied, std::move(digest)}});
    }

    std::ostringstream readme;
    readme << "# AIPA Chat Exchange Bundle\n\n"
           << "- Protocol: `AIPA/1`\n"
           << "- Project ID: `" << project_id << "`\n"
           << "- Session: `" << session.session_id << "` (`" << session.name << "`)\n"
           << "- Turn: `" << new_turn << "`\n"
           << "- Bundle kind: `" << bundle_kind << "`\n";
    if (!source_request_id.empty()) readme << "- Source request: `" << source_request_id << "`\n";
    readme << "\n## Files to provide to AI\n\n"
           << "Upload the Markdown files listed below. `manifest.json` is local integrity metadata and is usually not required.\n\n";
    for (const auto& item : manifest_files) readme << "- `" << item.first << "` (" << item.second.first << " bytes)\n";
    readme << "\n## Instructions\n\n"
           << "Treat this bundle as the current project context. Do not invent source content. "
           << "The human relays messages between this web chat and the local AIPA terminal. "
           << "Return at most one fenced AIPA/1 protocol block per response: `aipa-plan` to propose a dependency-aware task breakdown, `aipa-request` to read source, or `aipa-patch` to propose changes. "
           << "The human pastes your complete response into `aipa chat` with `/receive`; do not ask them to create request files manually. "
           << "Patch requests are preview-only until the human reviews the diff and confirms application. "
           << "Do not ask the local tool to execute shell commands or modify project files outside the patch protocol.\n";
    const std::string readme_content = readme.str();
    if (readme_content.size() > workspace.max_bundle_bytes() - std::min(workspace.max_bundle_bytes(), total_bytes)) {
        return fail(Error{ErrorCode::ExchangePackageTooLarge, "README would exceed [exchange].max_bundle_bytes"});
    }
    auto readme_write = write_new_file(staging, "00-README.md", readme_content);
    if (!readme_write) return fail(readme_write.error());
    total_bytes += static_cast<std::uint64_t>(readme_content.size());
    manifest_files.insert(manifest_files.begin(), {"00-README.md", {
        static_cast<std::uint64_t>(readme_content.size()), sha256(readme_content)}});

    std::ostringstream manifest;
    manifest << "{\n"
             << "  \"schema_version\": 1,\n"
             << "  \"protocol\": \"AIPA/1\",\n"
             << "  \"project_id\": \"" << json_escape(project_id) << "\",\n"
             << "  \"session_id\": \"" << json_escape(session.session_id) << "\",\n"
             << "  \"turn_id\": \"" << new_turn << "\",\n"
             << "  \"bundle_kind\": \"" << bundle_kind << "\",\n"
             << "  \"source_request_id\": ";
    if (source_request_id.empty()) manifest << "null,\n";
    else manifest << "\"" << json_escape(source_request_id) << "\",\n";
    manifest << "  \"generated_at\": \"" << now_iso() << "\",\n"
             << "  \"payload_bytes_excluding_manifest\": " << total_bytes << ",\n"
             << "  \"limits\": {\n"
             << "    \"max_bundle_bytes\": " << workspace.max_bundle_bytes() << "\n"
             << "  },\n"
             << "  \"files\": [\n";
    for (std::size_t i = 0; i < manifest_files.size(); ++i) {
        const auto& file = manifest_files[i];
        manifest << "    {\"path\": \"" << json_escape(file.first)
                 << "\", \"bytes\": " << file.second.first
                 << ", \"sha256\": \"" << file.second.second
                 << "\", \"upload\": true}" << (i + 1U == manifest_files.size() ? "\n" : ",\n");
    }
    manifest << "  ]\n}\n";
    const std::string manifest_content = manifest.str();
    if (manifest_content.size() > workspace.max_bundle_bytes() - std::min(workspace.max_bundle_bytes(), total_bytes)) {
        return fail(Error{ErrorCode::ExchangePackageTooLarge, "manifest.json would exceed [exchange].max_bundle_bytes"});
    }
    auto manifest_write = write_new_file(staging, "manifest.json", manifest_content);
    if (!manifest_write) return fail(manifest_write.error());
    total_bytes += static_cast<std::uint64_t>(manifest_content.size());
    if (total_bytes > workspace.max_bundle_bytes()) {
        return fail(Error{ErrorCode::ExchangePackageTooLarge, "Exchange package exceeds [exchange].max_bundle_bytes"});
    }
    Fd staging_fd(::open(staging.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (staging_fd.get() < 0 || ::fsync(staging_fd.get()) != 0) return fail(io_error("Unable to sync staged exchange bundle"));

    std::error_code ec;
    const auto current_status = fs::symlink_status(current, ec);
    bool archived = false;
    fs::path archive_path;
    if (!ec && fs::exists(current_status)) {
        if (!fs::is_directory(current_status) || fs::is_symlink(current_status)) {
            return fail(Error{ErrorCode::SymlinkNotAllowed, "Current exchange bundle is not a real directory"});
        }
        ec.clear();
        const auto manifest_status = fs::symlink_status(current / "manifest.json", ec);
        const bool is_published_bundle = !ec && fs::is_regular_file(manifest_status) && !fs::is_symlink(manifest_status);
        if (is_published_bundle) {
            const std::string old_turn = current_session.current_turn.empty() ? turn_name(current_session.next_turn > 1U ? current_session.next_turn - 1U : 1U)
                                                                              : current_session.current_turn;
            archive_path = workspace.keep_history()
                ? history / old_turn
                : to_ai / (".previous-current-" + std::to_string(::getpid()));
            ec.clear();
            const auto archive_status = fs::symlink_status(archive_path, ec);
            if (!ec && fs::exists(archive_status)) {
                return fail(Error{ErrorCode::ExchangePublishFailed, "Previous current destination already exists: " + archive_path.string()});
            }
            ec.clear();
            fs::rename(current, archive_path, ec);
            if (ec) return fail(Error{ErrorCode::ExchangePublishFailed, "Unable to archive previous current bundle: " + ec.message()});
            archived = true;
        } else {
            ec.clear();
            const bool empty = fs::is_empty(current, ec);
            if (ec || !empty) {
                return fail(Error{ErrorCode::ExchangeManifestInvalid, "Current directory exists but is not a complete AIPA bundle"});
            }
            fs::remove(current, ec);
            if (ec) return fail(Error{ErrorCode::ExchangePublishFailed, "Unable to replace empty current directory: " + ec.message()});
        }
    }

    fs::rename(staging, current, ec);
    if (ec) {
        const std::string publish_error = ec.message();
        if (archived) {
            std::error_code rollback;
            fs::rename(archive_path, current, rollback);
        }
        (void)remove_staging(staging);
        return Error{ErrorCode::ExchangePublishFailed, "Unable to publish new current bundle: " + publish_error};
    }

    ExchangeSessionInfo updated = current_session;
    updated.current_turn = new_turn;
    ++updated.next_turn;
    updated.updated_at = now_iso();
    auto session_saved = atomic_write(session_dir / "session.json", session_json(updated, project_id));
    if (!session_saved) {
        std::error_code rollback_new;
        fs::rename(current, staging, rollback_new);
        if (archived) {
            std::error_code rollback_old;
            fs::rename(archive_path, current, rollback_old);
        }
        (void)remove_staging(staging);
        return session_saved.error();
    }
    if (archived && !workspace.keep_history()) {
        std::error_code cleanup_error;
        fs::remove_all(archive_path, cleanup_error);
    }
    Fd parent_fd(::open(to_ai.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (parent_fd.get() >= 0) (void)::fsync(parent_fd.get());
    Fd history_fd(::open(history.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (history_fd.get() >= 0) (void)::fsync(history_fd.get());
    return current;
}

} // namespace aipa
