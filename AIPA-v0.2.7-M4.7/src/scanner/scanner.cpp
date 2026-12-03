#include "aipa/scanner/scanner.hpp"

#include "aipa/index/hash.hpp"

#include <algorithm>
#include <cerrno>
#include <array>
#include <chrono>
#include <cctype>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>
#include <map>
#include <sstream>
#include <vector>
#include <string_view>
#include <system_error>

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

struct IgnorePattern {
    std::string value;
    bool negated{false};
    bool directory_only{false};
    bool anchored{false};
    bool has_slash{false};
};

std::string trim(std::string value) {
    const auto is_space = [](const unsigned char ch) { return std::isspace(ch) != 0; };
    while (!value.empty() && is_space(static_cast<unsigned char>(value.front()))) value.erase(value.begin());
    while (!value.empty() && is_space(static_cast<unsigned char>(value.back()))) value.pop_back();
    return value;
}

bool glob_match_impl(const std::string_view pattern, const std::string_view text,
                     const std::size_t p, const std::size_t t,
                     std::map<std::pair<std::size_t, std::size_t>, bool>& memo,
                     std::map<std::pair<std::size_t, std::size_t>, bool>& seen) {
    const auto key = std::make_pair(p, t);
    if (const auto found = seen.find(key); found != seen.end()) return memo[key];
    seen[key] = true;

    bool matched = false;
    if (p == pattern.size()) {
        matched = t == text.size();
    } else if (pattern[p] == '*') {
        const bool double_star = p + 1U < pattern.size() && pattern[p + 1U] == '*';
        std::size_t next_p = p + (double_star ? 2U : 1U);
        if (double_star) {
            while (next_p < pattern.size() && pattern[next_p] == '*') ++next_p;
            // Git-style **/ also matches a file in the project root.
            if (next_p < pattern.size() && pattern[next_p] == '/') {
                matched = glob_match_impl(pattern, text, next_p + 1U, t, memo, seen);
            }
            if (!matched) matched = glob_match_impl(pattern, text, next_p, t, memo, seen);
            if (!matched && t < text.size()) {
                matched = glob_match_impl(pattern, text, p, t + 1U, memo, seen);
            }
        } else {
            matched = glob_match_impl(pattern, text, next_p, t, memo, seen);
            if (!matched && t < text.size() && text[t] != '/') {
                matched = glob_match_impl(pattern, text, p, t + 1U, memo, seen);
            }
        }
    } else if (pattern[p] == '?') {
        matched = t < text.size() && text[t] != '/' &&
                  glob_match_impl(pattern, text, p + 1U, t + 1U, memo, seen);
    } else {
        matched = t < text.size() && pattern[p] == text[t] &&
                  glob_match_impl(pattern, text, p + 1U, t + 1U, memo, seen);
    }

    memo[key] = matched;
    return matched;
}

bool glob_match(const std::string_view pattern, const std::string_view text) {
    std::map<std::pair<std::size_t, std::size_t>, bool> memo;
    std::map<std::pair<std::size_t, std::size_t>, bool> seen;
    return glob_match_impl(pattern, text, 0U, 0U, memo, seen);
}

IgnorePattern parse_pattern(std::string raw, const bool allow_negation) {
    IgnorePattern pattern;
    raw = trim(std::move(raw));
    if (allow_negation && !raw.empty() && raw.front() == '!') {
        pattern.negated = true;
        raw.erase(raw.begin());
    }
    if (!raw.empty() && raw.front() == '/') {
        pattern.anchored = true;
        raw.erase(raw.begin());
    }
    if (!raw.empty() && raw.back() == '/') {
        pattern.directory_only = true;
        raw.pop_back();
    }
    pattern.has_slash = raw.find('/') != std::string::npos;
    pattern.value = std::move(raw);
    return pattern;
}

bool pattern_matches(const IgnorePattern& pattern, const std::string_view relative,
                     const bool is_directory) {
    if (pattern.value.empty() || (pattern.directory_only && !is_directory)) return false;
    if (pattern.anchored || pattern.has_slash) return glob_match(pattern.value, relative);

    std::size_t begin = 0;
    while (begin <= relative.size()) {
        const std::size_t end = relative.find('/', begin);
        const std::string_view component = relative.substr(
            begin, end == std::string_view::npos ? relative.size() - begin : end - begin);
        if (glob_match(pattern.value, component)) return true;
        if (end == std::string_view::npos) break;
        begin = end + 1U;
    }
    return false;
}

class IgnoreMatcher {
public:
    explicit IgnoreMatcher(const ScannerConfig& config) {
        for (const auto& value : config.ignore.directories) {
            directory_patterns_.push_back(parse_pattern(value, false));
        }
        for (const auto& value : config.ignore.files) {
            file_patterns_.push_back(parse_pattern(value, false));
        }
    }

    [[nodiscard]] bool ignored_directory(const std::string& relative) const {
        if (relative == ".aipa" || relative.starts_with(".aipa/")) return true;
        if (matches_any(directory_patterns_, relative, true)) return true;
        return gitignore_match(relative, true, false);
    }

    [[nodiscard]] bool ignored_file(const std::string& relative, const bool is_directory = false) const {
        if (relative == ".aipa" || relative.starts_with(".aipa/")) return true;
        if (is_sensitive_path(relative)) return true;
        if (matches_any(file_patterns_, relative, is_directory)) return true;
        return gitignore_match(relative, is_directory, false);
    }

private:
    static bool matches_any(const std::vector<IgnorePattern>& patterns,
                            const std::string& relative, const bool is_directory) {
        return std::any_of(patterns.begin(), patterns.end(), [&](const IgnorePattern& pattern) {
            return pattern_matches(pattern, relative, is_directory);
        });
    }

    static bool is_sensitive_path(const std::string& relative) {
        const std::size_t slash = relative.find_last_of('/');
        const std::string name = relative.substr(slash == std::string::npos ? 0U : slash + 1U);
        const std::string lower = [&name] {
            std::string value = name;
            std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            return value;
        }();
        if (lower == ".env" || lower.starts_with(".env.") || lower == "id_rsa" ||
            lower == "id_ed25519" || lower == "credentials.json" || lower.starts_with("secrets.")) {
            return true;
        }
        return lower.ends_with(".pem") || lower.ends_with(".key");
    }

    bool gitignore_match(const std::string& relative, const bool is_directory,
                         const bool initial_ignored) const {
        bool ignored = initial_ignored;
        for (const auto& pattern : gitignore_patterns_) {
            if (pattern_matches(pattern, relative, is_directory)) ignored = !pattern.negated;
        }
        return ignored;
    }

public:
    void set_project_root(const int root_fd) {
        const int raw_fd = ::openat(root_fd, ".gitignore",
                                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (raw_fd < 0) return;
        ScopedFd file_fd(raw_fd);
        struct stat info {};
        if (::fstat(file_fd.get(), &info) != 0 || !S_ISREG(info.st_mode) ||
            info.st_size < 0 || info.st_size > 256 * 1024) return;

        std::string contents;
        std::array<char, 4096> buffer{};
        while (true) {
            const ssize_t count = ::read(file_fd.get(), buffer.data(), buffer.size());
            if (count < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (count == 0) break;
            contents.append(buffer.data(), static_cast<std::size_t>(count));
            if (contents.size() > 256U * 1024U) return;
        }

        std::istringstream input(contents);
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            line = trim(std::move(line));
            if (line.empty() || line.front() == '#') continue;
            // Backslash-escaped patterns are outside the v1 subset.
            if (line.find('\\') != std::string::npos) continue;
            gitignore_patterns_.push_back(parse_pattern(std::move(line), true));
        }
    }

private:
    std::vector<IgnorePattern> directory_patterns_;
    std::vector<IgnorePattern> file_patterns_;
    std::vector<IgnorePattern> gitignore_patterns_;
};

bool has_control_character(const std::string_view value) {
    return std::any_of(value.begin(), value.end(), [](const unsigned char ch) {
        return ch < 0x20U || ch == 0x7FU;
    });
}

bool has_hidden_component(const std::string& relative) {
    std::size_t begin = 0;
    while (begin <= relative.size()) {
        const std::size_t end = relative.find('/', begin);
        const std::string_view component = std::string_view(relative).substr(
            begin, end == std::string::npos ? relative.size() - begin : end - begin);
        if (!component.empty() && component.front() == '.') return true;
        if (end == std::string::npos) break;
        begin = end + 1U;
    }
    return false;
}

bool valid_utf8(const std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c <= 0x7FU) {
            ++i;
            continue;
        }
        std::uint32_t codepoint = 0;
        std::size_t length = 0;
        if ((c & 0xE0U) == 0xC0U) { codepoint = c & 0x1FU; length = 2U; }
        else if ((c & 0xF0U) == 0xE0U) { codepoint = c & 0x0FU; length = 3U; }
        else if ((c & 0xF8U) == 0xF0U) { codepoint = c & 0x07U; length = 4U; }
        else return false;
        if (i + length > text.size()) return false;
        for (std::size_t j = 1U; j < length; ++j) {
            const auto continuation = static_cast<unsigned char>(text[i + j]);
            if ((continuation & 0xC0U) != 0x80U) return false;
            codepoint = (codepoint << 6U) | (continuation & 0x3FU);
        }
        if ((length == 2U && codepoint < 0x80U) ||
            (length == 3U && codepoint < 0x800U) ||
            (length == 4U && codepoint < 0x10000U) ||
            codepoint > 0x10FFFFU || (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
            return false;
        }
        i += length;
    }
    return true;
}

FileKind classify_file(const fs::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](const unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    const std::string filename = path.filename().string();

    if (filename == "CMakeLists.txt" || filename == "Makefile" || filename == "makefile" ||
        filename == "meson.build" || extension == ".cmake" || extension == ".mk" || extension == ".ninja") {
        return FileKind::BuildConfig;
    }
    if (extension == ".c" || extension == ".cc" || extension == ".cpp" || extension == ".cxx" ||
        extension == ".m" || extension == ".mm" || extension == ".rs" || extension == ".go" ||
        extension == ".java" || extension == ".js" || extension == ".ts" || extension == ".py" ||
        extension == ".sh") return FileKind::Source;
    if (extension == ".h" || extension == ".hh" || extension == ".hpp" || extension == ".hxx" ||
        extension == ".inl" || extension == ".ipp") return FileKind::Header;
    if (extension == ".md" || extension == ".rst" || extension == ".txt" || extension == ".adoc") {
        return FileKind::Documentation;
    }
    if (extension == ".toml" || extension == ".json" || extension == ".yaml" || extension == ".yml" ||
        extension == ".ini" || extension == ".conf" || extension == ".xml" || extension == ".properties") {
        return FileKind::Configuration;
    }
    if (extension == ".html" || extension == ".css" || extension == ".sql" || extension == ".csv" ||
        extension == ".proto" || extension == ".graphql") return FileKind::Data;
    if (extension == ".lua" || extension == ".rb" || extension == ".pl" || extension == ".php" ||
        extension == ".bat" || extension == ".ps1") return FileKind::Script;
    return FileKind::Other;
}

std::string make_project_id(const fs::path& root) {
    return "aipa-" + sha256(root.generic_string()).substr(0U, 16U);
}

std::string utc_now() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    gmtime_r(&time, &tm);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

enum class SafeReadState { Ok, TooLarge, Unreadable, Symlink };

struct SafeReadResult {
    SafeReadState state{SafeReadState::Unreadable};
    std::uint64_t size_bytes{0};
    std::int64_t modified_time_ns{0};
    std::string bytes;
};

SafeReadResult read_project_file(const int root_fd, const fs::path& relative,
                                 const std::uint64_t max_file_size) {
    SafeReadResult result;
    std::vector<std::string> components;
    for (const auto& component : relative) {
        const std::string name = component.string();
        if (name.empty() || name == "." || name == "..") return result;
        components.push_back(name);
    }
    if (components.empty()) return result;

    ScopedFd current(::dup(root_fd));
    if (current.get() < 0) return result;
    for (std::size_t i = 0; i + 1U < components.size(); ++i) {
        const int next = ::openat(current.get(), components[i].c_str(),
                                  O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (next < 0) {
            if (errno == ELOOP) result.state = SafeReadState::Symlink;
            return result;
        }
        current = ScopedFd(next);
    }

    ScopedFd file(::openat(current.get(), components.back().c_str(),
                           O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.get() < 0) {
        if (errno == ELOOP) result.state = SafeReadState::Symlink;
        return result;
    }

    struct stat info {};
    if (::fstat(file.get(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return result;
    result.size_bytes = static_cast<std::uint64_t>(info.st_size);
    result.modified_time_ns = static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1'000'000'000LL +
                              static_cast<std::int64_t>(info.st_mtim.tv_nsec);
    if (result.size_bytes > max_file_size) {
        result.state = SafeReadState::TooLarge;
        return result;
    }

    constexpr std::size_t chunk_size = 64U * 1024U;
    std::array<char, chunk_size> buffer{};
    while (true) {
        const ssize_t count = ::read(file.get(), buffer.data(), buffer.size());
        if (count < 0) {
            if (errno == EINTR) continue;
            result.bytes.clear();
            result.state = SafeReadState::Unreadable;
            return result;
        }
        if (count == 0) break;
        const auto amount = static_cast<std::size_t>(count);
        if (result.bytes.size() > max_file_size || amount > max_file_size - result.bytes.size()) {
            result.bytes.clear();
            result.state = SafeReadState::TooLarge;
            return result;
        }
        result.bytes.append(buffer.data(), amount);
    }

    result.size_bytes = static_cast<std::uint64_t>(result.bytes.size());
    result.state = SafeReadState::Ok;
    return result;
}

bool looks_binary(const std::string_view data) {
    if (data.find('\0') != std::string_view::npos) return true;
    const std::size_t sample_size = std::min<std::size_t>(data.size(), 8192U);
    std::size_t control_count = 0;
    for (std::size_t i = 0; i < sample_size; ++i) {
        const auto ch = static_cast<unsigned char>(data[i]);
        if ((ch < 0x20U && ch != '\n' && ch != '\r' && ch != '\t' && ch != '\f' && ch != '\b') ||
            ch == 0x7FU) {
            ++control_count;
        }
    }
    return sample_size > 0U && control_count * 100U > sample_size;
}

std::uint64_t count_lines(const std::string_view data) {
    if (data.empty()) return 0;
    const auto newlines = static_cast<std::uint64_t>(std::count(data.begin(), data.end(), '\n'));
    return data.back() == '\n' ? newlines : newlines + 1U;
}

} // namespace

const char* to_string(const FileKind kind) noexcept {
    switch (kind) {
    case FileKind::Source: return "source";
    case FileKind::Header: return "header";
    case FileKind::BuildConfig: return "build_config";
    case FileKind::Documentation: return "documentation";
    case FileKind::Configuration: return "configuration";
    case FileKind::Script: return "script";
    case FileKind::Data: return "data";
    case FileKind::Other: return "other";
    case FileKind::Binary: return "binary";
    }
    return "other";
}

const char* to_string(const ScanStatus status) noexcept {
    switch (status) {
    case ScanStatus::Scanned: return "scanned";
    case ScanStatus::Binary: return "binary";
    case ScanStatus::TooLarge: return "too_large";
    case ScanStatus::UnsupportedEncoding: return "unsupported_encoding";
    case ScanStatus::Unreadable: return "unreadable";
    }
    return "unreadable";
}

Result<ProjectIndex> ProjectScanner::scan(const ProjectRoot& project, const ProjectConfig& config) {
    const fs::path root = project.path();
    std::error_code ec;
    if (!fs::is_directory(root, ec) || ec) {
        return Error{ErrorCode::InvalidProjectRoot, "Project root is not accessible: " + root.string()};
    }
    ScopedFd root_fd(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (root_fd.get() < 0) {
        return Error{ErrorCode::IoError, "Unable to open project root safely: " + root.string()};
    }

    IgnoreMatcher ignores(config.scanner);
    ignores.set_project_root(root_fd.get());

    ProjectIndex index;
    index.project_name = config.name;
    index.project_id = make_project_id(root);
    index.scanned_at = utc_now();

    fs::recursive_directory_iterator iterator(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    if (ec) {
        return Error{ErrorCode::IoError, "Unable to start project scan: " + ec.message()};
    }

    while (iterator != end) {
        const fs::directory_entry entry = *iterator;
        const fs::path relative_path = entry.path().lexically_relative(root);
        const std::string relative = relative_path.generic_string();
        const fs::file_status status = entry.symlink_status(ec);
        if (ec) {
            ec.clear();
            iterator.increment(ec);
            if (ec) ec.clear();
            continue;
        }

        if (fs::is_symlink(status)) {
            ++index.statistics.files_excluded;
        } else if (fs::is_directory(status)) {
            const bool hidden = !config.scanner.include_hidden && has_hidden_component(relative);
            if (!config.scanner.recursive || hidden || ignores.ignored_directory(relative)) {
                iterator.disable_recursion_pending();
                ++index.statistics.directories_skipped;
            }
        } else if (fs::is_regular_file(status)) {
            ++index.statistics.files_seen;
            const bool hidden = !config.scanner.include_hidden && has_hidden_component(relative);
            if (!valid_utf8(relative) || has_control_character(relative) || hidden || ignores.ignored_file(relative)) {
                ++index.statistics.files_excluded;
            } else {
                FileEntry file;
                file.relative_path = relative;
                file.kind = classify_file(entry.path());
                const SafeReadResult read = read_project_file(
                    root_fd.get(), relative_path, config.scanner.max_file_size);
                file.size_bytes = read.size_bytes;
                file.modified_time_ns = read.modified_time_ns;
                if (read.state == SafeReadState::TooLarge) {
                    file.status = ScanStatus::TooLarge;
                    file.encoding = "not_read";
                    ++index.statistics.too_large_files;
                } else if (read.state == SafeReadState::Symlink) {
                    ++index.statistics.files_excluded;
                    iterator.increment(ec);
                    if (ec) ec.clear();
                    continue;
                } else if (read.state == SafeReadState::Unreadable) {
                    file.status = ScanStatus::Unreadable;
                    file.encoding = "unknown";
                    ++index.statistics.unreadable_files;
                } else {
                    file.sha256 = sha256(read.bytes);
                    const bool bom = read.bytes.size() >= 3U &&
                        static_cast<unsigned char>(read.bytes[0]) == 0xEFU &&
                        static_cast<unsigned char>(read.bytes[1]) == 0xBBU &&
                        static_cast<unsigned char>(read.bytes[2]) == 0xBFU;
                    const std::string_view text = bom ? std::string_view(read.bytes).substr(3U)
                                                      : std::string_view(read.bytes);
                    if (looks_binary(read.bytes)) {
                        file.kind = FileKind::Binary;
                        file.status = ScanStatus::Binary;
                        file.encoding = "binary";
                        ++index.statistics.binary_files;
                    } else if (!valid_utf8(text)) {
                        file.status = ScanStatus::UnsupportedEncoding;
                        file.encoding = "unsupported";
                        ++index.statistics.unsupported_files;
                    } else {
                        file.status = ScanStatus::Scanned;
                        file.is_text = true;
                        file.encoding = bom ? "UTF-8-BOM" : "UTF-8";
                        file.line_count = count_lines(text);
                        ++index.statistics.text_files;
                    }
                }
                ++index.statistics.files_indexed;
                index.files.push_back(std::move(file));
            }
        }

        iterator.increment(ec);
        if (ec) ec.clear();
    }

    std::sort(index.files.begin(), index.files.end(), [](const FileEntry& lhs, const FileEntry& rhs) {
        return lhs.relative_path < rhs.relative_path;
    });
    return index;
}

} // namespace aipa
