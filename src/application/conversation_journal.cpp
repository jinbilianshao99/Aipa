#include "aipa/application/conversation_journal.hpp"

#include "aipa/index/hash.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <iomanip>
#include <sstream>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace aipa {
namespace {

constexpr std::string_view archive_directory_name{"conversation-archive"};

class Fd {
public:
    explicit Fd(const int value = -1) : value_(value) {}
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
    [[nodiscard]] int release() noexcept { const int value = value_; value_ = -1; return value; }
private:
    int value_;
};

Error io_error(const std::string& action, const std::string& name = {}) {
    std::string message = action;
    if (!name.empty()) message += " " + name;
    message += ": ";
    message += std::strerror(errno);
    return Error{ErrorCode::IoError, std::move(message)};
}

Result<Fd> open_session(const std::filesystem::path& session_directory) {
    const int fd = ::open(session_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return io_error("Unable to open conversation session directory", session_directory.string());
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISDIR(status.st_mode)) {
        (void)::close(fd);
        return Error{ErrorCode::SymlinkNotAllowed, "Conversation session path is not a real directory"};
    }
    return Fd(fd);
}

class SessionJournalLock {
public:
    static Result<SessionJournalLock> acquire(const int directory_fd, const int operation) {
        Fd fd(::openat(directory_fd, ".conversation.lock",
            O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (fd.get() < 0) return io_error("Unable to open conversation lock");
        struct stat st{};
        if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
            return Error{ErrorCode::SymlinkNotAllowed, "Conversation lock is not a regular file"};
        }
        (void)::fchmod(fd.get(), 0600);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (::flock(fd.get(), operation | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
                return io_error("Unable to lock conversation session");
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return Error{ErrorCode::ExchangeLocked, "Conversation session is busy in another AIPA process"};
            }
            (void)::usleep(25'000U);
        }
        return SessionJournalLock(std::move(fd));
    }
    SessionJournalLock(SessionJournalLock&&) noexcept = default;
    SessionJournalLock& operator=(SessionJournalLock&&) noexcept = default;
    SessionJournalLock(const SessionJournalLock&) = delete;
    SessionJournalLock& operator=(const SessionJournalLock&) = delete;
private:
    explicit SessionJournalLock(Fd fd) : fd_(std::move(fd)) {}
    Fd fd_;
};

std::string timestamp_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t value = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    (void)::gmtime_r(&value, &tm);
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string event_markdown(const std::string_view role, const std::string_view event,
                           const std::string_view content) {
    std::ostringstream out;
    out << "\n---\n\n"
        << "### " << timestamp_now() << " · " << role << " · " << event << "\n\n"
        << content;
    if (content.empty() || content.back() != '\n') out << '\n';
    return out.str();
}

Result<void> write_all(const int fd, const std::string_view content, const std::string& filename) {
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t amount = ::write(fd, content.data() + offset, content.size() - offset);
        if (amount < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to write conversation file", filename);
        }
        if (amount == 0) return Error{ErrorCode::IoError, "Short write to conversation file: " + filename};
        offset += static_cast<std::size_t>(amount);
    }
    return success();
}

Result<void> append_file_at(const int directory_fd, const char* filename,
                            const std::string_view content, const std::uint64_t max_bytes) {
    const int raw_fd = ::openat(directory_fd, filename,
        O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (raw_fd < 0) return io_error("Unable to open conversation file", filename);
    Fd fd(raw_fd);
    if (::flock(fd.get(), LOCK_EX) != 0) return io_error("Unable to lock conversation file", filename);
    struct stat status{};
    if (::fstat(fd.get(), &status) != 0 || !S_ISREG(status.st_mode) || status.st_size < 0) {
        (void)::flock(fd.get(), LOCK_UN);
        return Error{ErrorCode::SymlinkNotAllowed, std::string("Conversation file is not regular: ") + filename};
    }
    if (static_cast<std::uint64_t>(status.st_size) > max_bytes ||
        content.size() > max_bytes - static_cast<std::uint64_t>(status.st_size)) {
        (void)::flock(fd.get(), LOCK_UN);
        return Error{ErrorCode::RequestTooLarge, std::string("Conversation file reached its size limit: ") + filename};
    }
    auto written = write_all(fd.get(), content, filename);
    if (!written) { (void)::flock(fd.get(), LOCK_UN); return written.error(); }
    if (::fsync(fd.get()) != 0) {
        (void)::flock(fd.get(), LOCK_UN);
        return io_error("Unable to sync conversation file", filename);
    }
    (void)::flock(fd.get(), LOCK_UN);
    return success();
}

Result<std::string> read_file_at(const int directory_fd, const char* filename,
                                 const std::uint64_t max_bytes, const bool missing_is_empty = false) {
    const int raw_fd = ::openat(directory_fd, filename, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (raw_fd < 0) {
        if (missing_is_empty && errno == ENOENT) return std::string{};
        return io_error("Unable to read conversation file", filename);
    }
    Fd fd(raw_fd);
    struct stat before{};
    if (::fstat(fd.get(), &before) != 0 || !S_ISREG(before.st_mode) || before.st_size < 0) {
        return Error{ErrorCode::SymlinkNotAllowed, std::string("Conversation file is not regular: ") + filename};
    }
    if (static_cast<std::uint64_t>(before.st_size) > max_bytes) {
        return Error{ErrorCode::RequestTooLarge, std::string("Conversation file exceeds its read limit: ") + filename};
    }
    std::string output;
    output.reserve(static_cast<std::size_t>(before.st_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t amount = ::read(fd.get(), buffer.data(), buffer.size());
        if (amount == 0) break;
        if (amount < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read conversation file", filename);
        }
        const auto count = static_cast<std::size_t>(amount);
        if (output.size() > max_bytes || count > max_bytes - output.size()) {
            return Error{ErrorCode::RequestTooLarge, std::string("Conversation file grew beyond its read limit: ") + filename};
        }
        output.append(buffer.data(), count);
    }
    struct stat after{};
    if (::fstat(fd.get(), &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec ||
        static_cast<std::uint64_t>(after.st_size) != output.size()) {
        return Error{ErrorCode::FileChangedDuringRead, std::string("Conversation file changed while reading: ") + filename};
    }
    return output;
}

Result<void> ensure_archive_directory(const int session_fd) {
    if (::mkdirat(session_fd, archive_directory_name.data(), 0700) != 0 && errno != EEXIST) {
        return io_error("Unable to create conversation archive directory");
    }
    struct stat st{};
    if (::fstatat(session_fd, archive_directory_name.data(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Conversation archive path is not a real directory"};
    }
    return success();
}

Result<Fd> open_archive_directory(const int session_fd, const bool create) {
    if (create) {
        auto ensured = ensure_archive_directory(session_fd);
        if (!ensured) return ensured.error();
    }
    Fd fd(::openat(session_fd, archive_directory_name.data(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (fd.get() < 0) {
        if (!create && errno == ENOENT) return Error{ErrorCode::FileNotFound, "No conversation archives exist"};
        return io_error("Unable to open conversation archive directory");
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        return Error{ErrorCode::SymlinkNotAllowed, "Conversation archive path is not a real directory"};
    }
    (void)::fchmod(fd.get(), 0700);
    return fd;
}

std::string archive_name(const std::uint64_t number) {
    std::ostringstream out;
    out << "conversation-" << std::setw(6) << std::setfill('0') << number << ".md";
    return out.str();
}

std::string archive_checksum_name(const std::uint64_t number) {
    std::ostringstream out;
    out << "conversation-" << std::setw(6) << std::setfill('0') << number << ".sha256";
    return out.str();
}

Result<std::vector<JournalArchiveInfo>> list_archives_at(const int archive_fd) {
    Fd duplicate(::dup(archive_fd));
    if (duplicate.get() < 0) return io_error("Unable to enumerate conversation archives");
    DIR* raw_dir = ::fdopendir(duplicate.release());
    if (raw_dir == nullptr) return io_error("Unable to enumerate conversation archives");
    std::vector<JournalArchiveInfo> result;
    errno = 0;
    while (true) {
        errno = 0;
        dirent* entry = ::readdir(raw_dir);
        if (entry == nullptr) break;
        const std::string_view filename(entry->d_name);
        constexpr std::string_view prefix{"conversation-"};
        constexpr std::string_view suffix{".md"};
        if (filename.size() != prefix.size() + 6U + suffix.size() ||
            filename.substr(0, prefix.size()) != prefix ||
            filename.substr(filename.size() - suffix.size()) != suffix) continue;
        std::uint64_t number = 0;
        const auto digits = filename.substr(prefix.size(), 6U);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) continue;
        struct stat file_status{};
        if (::fstatat(archive_fd, entry->d_name, &file_status, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(file_status.st_mode) || file_status.st_size < 0) {
            (void)::closedir(raw_dir);
            return Error{ErrorCode::SymlinkNotAllowed, "Conversation archive contains a non-regular file"};
        }
        const std::string file_name(filename);
        const std::string checksum_file = archive_checksum_name(number);
        auto digest_file = read_file_at(archive_fd, checksum_file.c_str(), 256U, false);
        bool valid = false;
        std::string digest;
        if (digest_file && digest_file.value().size() >= 64U) {
            digest = digest_file.value().substr(0U, 64U);
            auto content = read_file_at(archive_fd, file_name.c_str(), ConversationJournal::max_log_bytes);
            valid = content && sha256(content.value()) == digest;
        }
        result.push_back(JournalArchiveInfo{file_name, static_cast<std::uint64_t>(file_status.st_size), digest, valid});
    }
    const int read_error = errno;
    (void)::closedir(raw_dir);
    if (read_error != 0) { errno = read_error; return io_error("Unable to enumerate conversation archives"); }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.filename < right.filename;
    });
    return result;
}

Result<void> atomic_write_archive_file(const int directory_fd, const char* filename,
                                       const std::string_view content) {
    static std::atomic<std::uint64_t> sequence{0};
    const std::string temp = std::string(".archive-tmp-") + std::to_string(::getpid()) + "-" +
        std::to_string(sequence.fetch_add(1U, std::memory_order_relaxed));
    Fd fd(::openat(directory_fd, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (fd.get() < 0) return io_error("Unable to create conversation archive staging file");
    auto written = write_all(fd.get(), content, filename);
    if (!written) { (void)::unlinkat(directory_fd, temp.c_str(), 0); return written.error(); }
    if (::fsync(fd.get()) != 0) { (void)::unlinkat(directory_fd, temp.c_str(), 0); return io_error("Unable to sync conversation archive staging file"); }
    if (::renameat(directory_fd, temp.c_str(), directory_fd, filename) != 0) {
        (void)::unlinkat(directory_fd, temp.c_str(), 0);
        return io_error("Unable to publish conversation archive");
    }
    if (::fsync(directory_fd) != 0) return io_error("Unable to sync conversation archive directory");
    return success();
}

Result<std::uint64_t> next_archive_number(const int archive_fd) {
    auto archives = list_archives_at(archive_fd);
    if (!archives) return archives.error();
    std::uint64_t max_number = 0;
    for (const auto& archive : archives.value()) {
        const auto dash = archive.filename.find('-');
        const auto dot = archive.filename.rfind('.');
        if (dash == std::string::npos || dot == std::string::npos || dot <= dash + 1U) continue;
        std::uint64_t value = 0;
        const auto digits = std::string_view(archive.filename).substr(dash + 1U, dot - dash - 1U);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size()) max_number = std::max(max_number, value);
    }
    if (max_number >= 999999U) return Error{ErrorCode::RequestTooLarge, "Conversation archive sequence limit reached"};
    return max_number + 1U;
}

Result<void> ensure_archive_checksum(const int archive_fd, const std::uint64_t number,
                                     const std::string_view content) {
    const std::string checksum_name = archive_checksum_name(number);
    const std::string digest = sha256(content);
    struct stat st{};
    if (::fstatat(archive_fd, checksum_name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(st.st_mode)) return Error{ErrorCode::SymlinkNotAllowed, "Conversation archive checksum is not a regular file"};
        auto stored = read_file_at(archive_fd, checksum_name.c_str(), 256U);
        if (!stored) return stored.error();
        if (stored.value().substr(0U, 64U) != digest) {
            return Error{ErrorCode::ExchangeManifestInvalid, "Conversation archive checksum mismatch; refusing to rotate active history"};
        }
        return success();
    }
    if (errno != ENOENT) return io_error("Unable to inspect conversation archive checksum");
    return atomic_write_archive_file(archive_fd, checksum_name.c_str(), digest + "  " + archive_name(number) + "\n");
}

Result<void> rotate_current_log(const int session_fd, const std::uint64_t incoming_bytes) {
    Fd current(::openat(session_fd, "conversation.md", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (current.get() < 0) {
        if (errno == ENOENT) return success();
        return io_error("Unable to open current conversation log");
    }
    struct stat before{};
    if (::fstat(current.get(), &before) != 0 || !S_ISREG(before.st_mode) || before.st_size < 0) {
        return Error{ErrorCode::SymlinkNotAllowed, "Current conversation log is not a regular file"};
    }
    const auto current_size = static_cast<std::uint64_t>(before.st_size);
    if (current_size == 0U || (incoming_bytes <= ConversationJournal::rotation_threshold_bytes &&
        current_size <= ConversationJournal::rotation_threshold_bytes - incoming_bytes)) return success();
    if (incoming_bytes > ConversationJournal::max_log_bytes) {
        return Error{ErrorCode::RequestTooLarge, "A single conversation event exceeds the 10 MiB journal limit"};
    }
    if (current_size > ConversationJournal::max_log_bytes) {
        return Error{ErrorCode::RequestTooLarge, "Current conversation log exceeds the journal safety limit"};
    }

    std::string content;
    content.reserve(static_cast<std::size_t>(current_size));
    std::array<char, 8192> buffer{};
    while (true) {
        const ssize_t amount = ::read(current.get(), buffer.data(), buffer.size());
        if (amount == 0) break;
        if (amount < 0) {
            if (errno == EINTR) continue;
            return io_error("Unable to read conversation log before rotation");
        }
        content.append(buffer.data(), static_cast<std::size_t>(amount));
        if (content.size() > ConversationJournal::max_log_bytes) {
            return Error{ErrorCode::RequestTooLarge, "Conversation log grew beyond the rotation limit"};
        }
    }
    struct stat after{};
    if (::fstat(current.get(), &after) != 0 || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
        before.st_mtim.tv_nsec != after.st_mtim.tv_nsec || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || content.size() != current_size) {
        return Error{ErrorCode::FileChangedDuringRead, "Conversation log changed before rotation"};
    }

    auto archive_open = open_archive_directory(session_fd, true);
    if (!archive_open) return archive_open.error();
    auto archives = list_archives_at(archive_open.value().get());
    if (!archives) return archives.error();
    std::uint64_t archived_bytes = 0;
    for (const auto& archive : archives.value()) {
        if (archived_bytes > ConversationJournal::max_archived_bytes - archive.size_bytes) {
            return Error{ErrorCode::RequestTooLarge, "Conversation archive total already exceeds 100 MiB"};
        }
        archived_bytes += archive.size_bytes;
    }
    // Recover an interrupted previous rotation: if the active file is byte-for-byte
    // identical to the latest archive, complete the archive checksum and truncate
    // the active copy instead of creating a duplicate archive.
    std::uint64_t selected_number = 0;
    bool already_archived = false;
    if (!archives.value().empty()) {
        const auto& latest = archives.value().back();
        const auto dash = latest.filename.find('-');
        const auto dot = latest.filename.rfind('.');
        if (dash != std::string::npos && dot > dash + 1U) {
            const auto digits = std::string_view(latest.filename).substr(dash + 1U, dot - dash - 1U);
            (void)std::from_chars(digits.data(), digits.data() + digits.size(), selected_number);
            if (latest.size_bytes == content.size()) {
                auto previous = read_file_at(archive_open.value().get(), latest.filename.c_str(), ConversationJournal::max_log_bytes);
                already_archived = previous && previous.value() == content;
            }
        }
    }
    if (!already_archived && (archives.value().size() >= ConversationJournal::max_archive_files ||
        current_size > ConversationJournal::max_archived_bytes - archived_bytes)) {
        return Error{ErrorCode::RequestTooLarge, "Conversation archive retention limit reached; export or back up the session before continuing"};
    }
    if (!already_archived) {
        auto next = next_archive_number(archive_open.value().get());
        if (!next) return next.error();
        selected_number = next.value();
        const std::string filename = archive_name(selected_number);
        auto archived = atomic_write_archive_file(archive_open.value().get(), filename.c_str(), content);
        if (!archived) return archived.error();
    }
    auto checksum = ensure_archive_checksum(archive_open.value().get(), selected_number, content);
    if (!checksum) return checksum.error();

    Fd writable(::openat(session_fd, "conversation.md", O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (writable.get() < 0) return io_error("Unable to reopen current conversation log for rotation");
    if (::flock(writable.get(), LOCK_EX) != 0) return io_error("Unable to lock current conversation log for rotation");
    struct stat writable_status{};
    if (::fstat(writable.get(), &writable_status) != 0 || !S_ISREG(writable_status.st_mode) ||
        writable_status.st_dev != before.st_dev || writable_status.st_ino != before.st_ino ||
        writable_status.st_size != before.st_size) {
        (void)::flock(writable.get(), LOCK_UN);
        return Error{ErrorCode::FileChangedDuringRead, "Conversation log changed before rotation commit"};
    }
    if (::ftruncate(writable.get(), 0) != 0 || ::fsync(writable.get()) != 0) {
        (void)::flock(writable.get(), LOCK_UN);
        return io_error("Unable to rotate current conversation log");
    }
    (void)::flock(writable.get(), LOCK_UN);
    if (::fsync(session_fd) != 0) return io_error("Unable to sync session directory after log rotation");
    const std::string header = "# Conversation Journal (continued)\n\nPrevious archive: " + archive_name(selected_number) + "\n";
    return append_file_at(session_fd, "conversation.md", header, ConversationJournal::max_log_bytes);
}

std::string filter_task_notes(const std::string_view text) {
    std::istringstream input{std::string(text)};
    std::ostringstream filtered;
    std::string line;
    bool skipping_note = false;
    while (std::getline(input, line)) {
        if (line.rfind("### ", 0U) == 0U && line.find(" · USER · task note") != std::string::npos) {
            skipping_note = true;
            continue;
        }
        if (skipping_note) {
            if (line == "---") {
                skipping_note = false;
                filtered << line << '\n';
            }
            continue;
        }
        filtered << line << '\n';
    }
    return filtered.str();
}

std::string tail_complete_lines(std::string text, const std::uint64_t max_bytes) {
    if (text.size() <= max_bytes) return text;
    if (max_bytes == 0U) return {};
    constexpr std::string_view marker{"[Earlier conversation history omitted; see local conversation archives]\n\n"};
    if (max_bytes <= marker.size()) return std::string(marker.substr(0U, static_cast<std::size_t>(max_bytes)));
    const std::size_t payload_limit = static_cast<std::size_t>(max_bytes) - marker.size();
    std::size_t start = text.size() - payload_limit;
    const auto newline = text.find('\n', start);
    if (newline != std::string::npos && newline + 1U < text.size()) start = newline + 1U;
    std::string result(marker);
    result += text.substr(start);
    if (result.size() > max_bytes) result.erase(marker.size(), result.size() - static_cast<std::size_t>(max_bytes));
    return result;
}

} // namespace

Result<void> ConversationJournal::append_event(const std::filesystem::path& session_directory,
                                                const std::string_view role,
                                                const std::string_view event,
                                                const std::string_view content) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_EX);
    if (!lock) return lock.error();
    const std::string addition = event_markdown(role, event, content);
    if (addition.size() > max_log_bytes) return Error{ErrorCode::RequestTooLarge, "Conversation event exceeds the 10 MiB journal limit"};
    auto rotated = rotate_current_log(directory.value().get(), static_cast<std::uint64_t>(addition.size()));
    if (!rotated) return rotated.error();
    return append_file_at(directory.value().get(), "conversation.md", addition, max_log_bytes);
}

Result<void> ConversationJournal::append_user_note(const std::filesystem::path& session_directory,
                                                    const std::string_view note) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_EX);
    if (!lock) return lock.error();
    const std::string addition = event_markdown("USER", "task note", note);
    if (addition.size() > max_log_bytes) return Error{ErrorCode::RequestTooLarge, "Task note exceeds the conversation journal limit"};
    auto notes = append_file_at(directory.value().get(), "session-context.md", addition, max_notes_bytes);
    if (!notes) return notes.error();
    auto rotated = rotate_current_log(directory.value().get(), static_cast<std::uint64_t>(addition.size()));
    if (!rotated) return rotated.error();
    return append_file_at(directory.value().get(), "conversation.md", addition, max_log_bytes);
}

Result<std::string> ConversationJournal::read_user_notes(const std::filesystem::path& session_directory) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_SH);
    if (!lock) return lock.error();
    return read_file_at(directory.value().get(), "session-context.md", max_notes_bytes, true);
}

Result<std::string> ConversationJournal::read_recent_log(const std::filesystem::path& session_directory,
                                                          const std::uint64_t max_bytes) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_SH);
    if (!lock) return lock.error();

    std::vector<std::string> segments;
    std::uint64_t collected = 0;
    auto current = read_file_at(directory.value().get(), "conversation.md", max_log_bytes, true);
    if (!current) return current.error();
    std::string current_filtered = filter_task_notes(current.value());
    if (!current_filtered.empty()) {
        if (current_filtered.size() > max_bytes) current_filtered = tail_complete_lines(std::move(current_filtered), max_bytes);
        collected = static_cast<std::uint64_t>(current_filtered.size());
        segments.push_back(std::move(current_filtered));
    }

    if (collected < max_bytes) {
        auto archive_directory = open_archive_directory(directory.value().get(), false);
        if (archive_directory) {
            auto archives = list_archives_at(archive_directory.value().get());
            if (!archives) return archives.error();
            for (auto it = archives.value().rbegin(); it != archives.value().rend() && collected < max_bytes; ++it) {
                auto content = read_file_at(archive_directory.value().get(), it->filename.c_str(), max_log_bytes);
                if (!content) return content.error();
                std::string filtered = filter_task_notes(content.value());
                const std::uint64_t remaining = max_bytes - collected;
                if (filtered.size() > remaining) filtered = tail_complete_lines(std::move(filtered), remaining);
                if (!filtered.empty()) {
                    collected += static_cast<std::uint64_t>(filtered.size());
                    segments.push_back("\n\n--- ARCHIVED HISTORY: " + it->filename + " ---\n\n" + filtered);
                }
            }
        } else if (archive_directory.error().code != ErrorCode::FileNotFound) {
            return archive_directory.error();
        }
    }
    std::reverse(segments.begin(), segments.end());
    std::string history;
    for (const auto& segment : segments) {
        if (!history.empty()) history += "\n";
        history += segment;
    }
    if (history.size() > max_bytes) history = tail_complete_lines(std::move(history), max_bytes);
    return history;
}

Result<std::vector<JournalArchiveInfo>> ConversationJournal::list_archives(
    const std::filesystem::path& session_directory) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_SH);
    if (!lock) return lock.error();
    auto archive_directory = open_archive_directory(directory.value().get(), false);
    if (!archive_directory) {
        if (archive_directory.error().code == ErrorCode::FileNotFound) return std::vector<JournalArchiveInfo>{};
        return archive_directory.error();
    }
    return list_archives_at(archive_directory.value().get());
}

Result<JournalIntegrityReport> ConversationJournal::verify_integrity(
    const std::filesystem::path& session_directory) {
    auto directory = open_session(session_directory);
    if (!directory) return directory.error();
    auto lock = SessionJournalLock::acquire(directory.value().get(), LOCK_SH);
    if (!lock) return lock.error();
    JournalIntegrityReport report;
    auto current = read_file_at(directory.value().get(), "conversation.md", max_log_bytes, true);
    if (!current) return current.error();
    report.current_size_bytes = static_cast<std::uint64_t>(current.value().size());
    report.current_sha256 = sha256(current.value());
    auto archive_directory = open_archive_directory(directory.value().get(), false);
    if (!archive_directory) {
        if (archive_directory.error().code == ErrorCode::FileNotFound) return report;
        return archive_directory.error();
    }
    auto archives = list_archives_at(archive_directory.value().get());
    if (!archives) return archives.error();
    report.archive_count = static_cast<std::uint64_t>(archives.value().size());
    for (const auto& archive : archives.value()) {
        report.archive_size_bytes += archive.size_bytes;
        if (!archive.checksum_valid) report.issues.push_back(archive.filename + ": missing or invalid SHA-256 sidecar");
    }
    return report;
}

} // namespace aipa
