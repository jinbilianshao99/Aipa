#include "aipa/project/project_config.hpp"

#include "aipa/core/error.hpp"

#include <charconv>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string_view>

namespace aipa {
namespace {

using Section = std::map<std::string, std::string>;
using Document = std::map<std::string, Section>;

Error config_error(std::string message) {
    return Error{ErrorCode::InvalidConfig, std::move(message)};
}

std::string trim(std::string_view input) {
    std::size_t first = 0;
    while (first < input.size() && std::isspace(static_cast<unsigned char>(input[first])) != 0) {
        ++first;
    }
    std::size_t last = input.size();
    while (last > first && std::isspace(static_cast<unsigned char>(input[last - 1])) != 0) {
        --last;
    }
    return std::string(input.substr(first, last - first));
}

std::string strip_comment(std::string_view line) {
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
        } else if (ch == '"') {
            in_string = true;
        } else if (ch == '#') {
            return trim(line.substr(0, i));
        }
    }
    return trim(line);
}

bool value_is_complete(std::string_view value) {
    bool in_string = false;
    bool escaped = false;
    int bracket_depth = 0;
    for (const char ch : value) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
        } else if (ch == '"') {
            in_string = true;
        } else if (ch == '[') {
            ++bracket_depth;
        } else if (ch == ']') {
            --bracket_depth;
            if (bracket_depth < 0) {
                return true;
            }
        }
    }
    return !in_string && bracket_depth == 0;
}

std::size_t find_unquoted(const std::string_view text, const char needle) {
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
        } else if (ch == '"') {
            in_string = true;
        } else if (ch == needle) {
            return i;
        }
    }
    return std::string_view::npos;
}

Result<std::string> parse_basic_string(const std::string_view raw) {
    const std::string value = trim(raw);
    if (value.size() < 2U || value.front() != '"' || value.back() != '"') {
        return config_error("Expected a TOML basic string: " + value);
    }

    std::string decoded;
    decoded.reserve(value.size() - 2U);
    for (std::size_t i = 1; i + 1U < value.size(); ++i) {
        const char ch = value[i];
        if (ch == '"') {
            return config_error("Unescaped quote inside TOML basic string");
        }
        if (ch != '\\') {
            if (static_cast<unsigned char>(ch) < 0x20U && ch != '\t') {
                return config_error("Control character is not allowed in a TOML basic string");
            }
            decoded += ch;
            continue;
        }

        if (i + 2U >= value.size()) {
            return config_error("Incomplete escape sequence in TOML string");
        }
        const char escaped = value[++i];
        switch (escaped) {
        case 'b': decoded += '\b'; break;
        case 't': decoded += '\t'; break;
        case 'n': decoded += '\n'; break;
        case 'f': decoded += '\f'; break;
        case 'r': decoded += '\r'; break;
        case '"': decoded += '"'; break;
        case '\\': decoded += '\\'; break;
        default:
            return config_error(std::string("Unsupported TOML escape sequence: \\") + escaped);
        }
    }
    return decoded;
}

Result<std::vector<std::string>> parse_string_array(const std::string_view raw) {
    const std::string value = trim(raw);
    if (value.size() < 2U || value.front() != '[' || value.back() != ']') {
        return config_error("Expected a TOML array: " + value);
    }

    const std::string_view body(value.data() + 1, value.size() - 2U);
    std::vector<std::string> values;
    std::size_t token_start = 0;
    bool in_string = false;
    bool escaped = false;

    for (std::size_t i = 0; i <= body.size(); ++i) {
        const bool at_end = i == body.size();
        const char ch = at_end ? '\0' : body[i];
        if (!at_end && in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
        } else if (!at_end && ch == '"') {
            in_string = true;
        } else if (at_end || ch == ',') {
            const std::string item = trim(body.substr(token_start, i - token_start));
            if (!item.empty()) {
                auto parsed = parse_basic_string(item);
                if (!parsed) return parsed.error();
                values.push_back(std::move(parsed).value());
            } else if (!at_end && i != token_start) {
                return config_error("Empty values are not allowed in string arrays");
            }
            token_start = i + 1U;
        }
    }
    if (in_string) {
        return config_error("Unterminated string in TOML array");
    }
    return values;
}

Result<Document> parse_config_document(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        return Error{ErrorCode::IoError, "Unable to open config file: " + path.string()};
    }

    Document document;
    std::string current_section;
    std::string line;
    std::string pending_value;
    std::string pending_key;
    std::size_t line_number = 0;
    bool collecting_value = false;
    std::set<std::string> declared_sections;

    while (std::getline(input, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string cleaned = strip_comment(line);
        if (cleaned.empty()) {
            continue;
        }

        if (collecting_value) {
            pending_value += ' ';
            pending_value += cleaned;
            if (!value_is_complete(pending_value)) {
                continue;
            }
            auto& section = document[current_section];
            if (!section.emplace(pending_key, trim(pending_value)).second) {
                return config_error("Duplicate key '" + pending_key + "' in section [" +
                                    current_section + "]");
            }
            collecting_value = false;
            pending_key.clear();
            pending_value.clear();
            continue;
        }

        if (cleaned.front() == '[') {
            if (cleaned.size() < 3U || cleaned.back() != ']' || cleaned[1] == '[') {
                return config_error("Unsupported table header at line " + std::to_string(line_number));
            }
            current_section = trim(std::string_view(cleaned).substr(1, cleaned.size() - 2U));
            if (current_section.empty() || current_section.find_first_of(" []\t") != std::string::npos) {
                return config_error("Invalid table name at line " + std::to_string(line_number));
            }
            if (!declared_sections.insert(current_section).second) {
                return config_error("Duplicate table header [" + current_section + "]");
            }
            document.try_emplace(current_section);
            continue;
        }

        const std::size_t equals = find_unquoted(cleaned, '=');
        if (equals == std::string::npos) {
            return config_error("Expected key = value at line " + std::to_string(line_number));
        }
        const std::string key = trim(std::string_view(cleaned).substr(0, equals));
        const std::string value = trim(std::string_view(cleaned).substr(equals + 1U));
        if (key.empty() || key.find_first_of(" \t[]") != std::string::npos || value.empty()) {
            return config_error("Invalid key/value assignment at line " + std::to_string(line_number));
        }

        if (!value_is_complete(value)) {
            collecting_value = true;
            pending_key = key;
            pending_value = value;
            continue;
        }

        auto& section = document[current_section];
        if (!section.emplace(key, value).second) {
            return config_error("Duplicate key '" + key + "' in section [" + current_section + "]");
        }
    }

    if (!input.eof() && input.fail()) {
        return Error{ErrorCode::IoError, "Error while reading config file: " + path.string()};
    }
    if (collecting_value) {
        return config_error("Unterminated array value for key '" + pending_key + "'");
    }
    return document;
}


Result<void> validate_known_keys(const Document& document) {
    const std::map<std::string, std::set<std::string>> allowed{
        {"", {}},
        {"project", {"name", "version", "root"}},
        {"scanner", {"recursive", "follow_symlinks", "include_hidden", "max_file_size"}},
        {"scanner.ignore", {"directories"}},
        {"scanner.exclude", {"files"}},
        {"context", {"max_output_bytes", "max_file_bytes", "include_line_numbers", "include_hash"}},
        {"reader", {"max_ranges", "max_files", "max_output_bytes", "max_chunk_bytes", "max_file_bytes", "max_request_bytes", "max_total_lines", "max_total_read_bytes", "workers"}},
        {"exchange", {"enabled", "root", "keep_history", "max_sessions", "max_bundle_bytes", "max_incoming_bytes"}},
        {"writer", {"require_confirmation", "create_backup", "allow_create", "allow_delete", "allow_rename", "allow_outside_project"}},
        {"writer.limits", {"max_single_file_bytes", "max_transaction_files", "max_total_transaction_bytes"}}
    };

    for (const auto& [section_name, values] : document) {
        const auto allowed_section = allowed.find(section_name);
        if (allowed_section == allowed.end()) {
            return config_error("Unknown configuration table [" + section_name + "]");
        }
        for (const auto& [key, raw_value] : values) {
            (void)raw_value;
            if (!allowed_section->second.contains(key)) {
                const std::string prefix = section_name.empty() ? "" : "[" + section_name + "].";
                return config_error("Unknown configuration key " + prefix + key);
            }
        }
    }
    return success();
}

const Section* find_section(const Document& document, const std::string_view name) {
    const auto it = document.find(std::string(name));
    return it == document.end() ? nullptr : &it->second;
}

Result<std::string> get_string(
    const Section* section, const std::string_view key, std::string fallback,
    const std::string_view section_name) {
    (void)section_name;
    if (section == nullptr) return fallback;
    const auto it = section->find(std::string(key));
    if (it == section->end()) return fallback;
    return parse_basic_string(it->second);
}

Result<bool> get_bool(
    const Section* section, const std::string_view key, const bool fallback,
    const std::string_view section_name) {
    (void)section_name;
    if (section == nullptr) return fallback;
    const auto it = section->find(std::string(key));
    if (it == section->end()) return fallback;
    if (it->second == "true") return true;
    if (it->second == "false") return false;
    return config_error("Expected boolean for key '" + std::string(key) + "'");
}

Result<std::uint64_t> get_u64(
    const Section* section, const std::string_view key, const std::uint64_t fallback,
    const std::string_view section_name) {
    (void)section_name;
    if (section == nullptr) return fallback;
    const auto it = section->find(std::string(key));
    if (it == section->end()) return fallback;
    std::int64_t parsed = 0;
    const char* begin = it->second.data();
    const char* end = begin + it->second.size();
    const auto result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end || parsed < 0) {
        return config_error("Expected a non-negative integer for key '" + std::string(key) + "'");
    }
    return static_cast<std::uint64_t>(parsed);
}

Result<std::vector<std::string>> get_string_array(
    const Section* section, const std::string_view key,
    std::vector<std::string> fallback, const std::string_view section_name) {
    (void)section_name;
    if (section == nullptr) return fallback;
    const auto it = section->find(std::string(key));
    if (it == section->end()) return fallback;
    return parse_string_array(it->second);
}

std::string quote_toml_string(const std::string& value) {
    std::string output{"\""};
    for (const char ch : value) {
        switch (ch) {
        case '\\': output += "\\\\"; break;
        case '"': output += "\\\""; break;
        case '\b': output += "\\b"; break;
        case '\t': output += "\\t"; break;
        case '\n': output += "\\n"; break;
        case '\f': output += "\\f"; break;
        case '\r': output += "\\r"; break;
        default: output += ch; break;
        }
    }
    output += '"';
    return output;
}

std::string format_array(const std::vector<std::string>& values) {
    std::ostringstream output;
    output << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0U) output << ", ";
        output << quote_toml_string(values[i]);
    }
    output << ']';
    return output.str();
}

} // namespace

ProjectConfig ProjectConfig::defaults(std::string project_name) {
    ProjectConfig config;
    config.name = std::move(project_name);
    return config;
}

Result<ProjectConfig> ProjectConfig::load(const std::filesystem::path& config_file) {
    auto parsed_document = parse_config_document(config_file);
    if (!parsed_document) return parsed_document.error();
    const Document& document = parsed_document.value();
    auto keys_valid = validate_known_keys(document);
    if (!keys_valid) return keys_valid.error();

    const Section* project = find_section(document, "project");
    if (project == nullptr) return config_error("Missing required [project] table");

    ProjectConfig config;
    auto name = get_string(project, "name", "", "project");
    if (!name) return name.error();
    config.name = std::move(name).value();
    if (config.name.empty()) return config_error("[project].name must not be empty");

    auto version = get_u64(project, "version", 1, "project");
    if (!version) return version.error();
    if (version.value() != 1U) {
        return config_error("Unsupported project config version: " + std::to_string(version.value()));
    }
    config.version = static_cast<std::uint32_t>(version.value());

    auto root = get_string(project, "root", ".", "project");
    if (!root) return root.error();
    config.root = std::move(root).value();
    if (config.root != ".") return config_error("For M0, [project].root must be '.'");

    const Section* scanner = find_section(document, "scanner");
#define AIPA_READ_BOOL(target, section, key, fallback, name) \
    do { auto v = get_bool(section, key, fallback, name); if (!v) return v.error(); target = v.value(); } while (false)
#define AIPA_READ_U64(target, section, key, fallback, name) \
    do { auto v = get_u64(section, key, fallback, name); if (!v) return v.error(); target = v.value(); } while (false)
#define AIPA_READ_STRINGS(target, section, key, fallback, name) \
    do { auto v = get_string_array(section, key, fallback, name); if (!v) return v.error(); target = std::move(v).value(); } while (false)

    AIPA_READ_BOOL(config.scanner.recursive, scanner, "recursive", true, "scanner");
    AIPA_READ_BOOL(config.scanner.follow_symlinks, scanner, "follow_symlinks", false, "scanner");
    AIPA_READ_BOOL(config.scanner.include_hidden, scanner, "include_hidden", false, "scanner");
    AIPA_READ_U64(config.scanner.max_file_size, scanner, "max_file_size", 10ULL * 1024ULL * 1024ULL, "scanner");

    const Section* scanner_ignore = find_section(document, "scanner.ignore");
    AIPA_READ_STRINGS(config.scanner.ignore.directories, scanner_ignore, "directories",
                      config.scanner.ignore.directories, "scanner.ignore");
    const Section* scanner_exclude = find_section(document, "scanner.exclude");
    AIPA_READ_STRINGS(config.scanner.ignore.files, scanner_exclude, "files",
                      config.scanner.ignore.files, "scanner.exclude");

    const Section* context = find_section(document, "context");
    AIPA_READ_U64(config.context.max_output_bytes, context, "max_output_bytes", 50'000, "context");
    AIPA_READ_U64(config.context.max_file_bytes, context, "max_file_bytes", 1'048'576, "context");
    AIPA_READ_BOOL(config.context.include_line_numbers, context, "include_line_numbers", true, "context");
    AIPA_READ_BOOL(config.context.include_hash, context, "include_hash", true, "context");

    const Section* reader = find_section(document, "reader");
    AIPA_READ_U64(config.reader.max_ranges, reader, "max_ranges", 50, "reader");
    AIPA_READ_U64(config.reader.max_files, reader, "max_files", 100, "reader");
    AIPA_READ_U64(config.reader.max_output_bytes, reader, "max_output_bytes", 50'000, "reader");
    AIPA_READ_U64(config.reader.max_chunk_bytes, reader, "max_chunk_bytes", 40'000, "reader");
    AIPA_READ_U64(config.reader.max_file_bytes, reader, "max_file_bytes", 1'048'576, "reader");
    AIPA_READ_U64(config.reader.max_request_bytes, reader, "max_request_bytes", 262'144, "reader");
    AIPA_READ_U64(config.reader.max_total_lines, reader, "max_total_lines", 20'000, "reader");
    AIPA_READ_U64(config.reader.max_total_read_bytes, reader, "max_total_read_bytes", 16'777'216, "reader");
    AIPA_READ_U64(config.reader.workers, reader, "workers", 2, "reader");

    const Section* exchange = find_section(document, "exchange");
    AIPA_READ_BOOL(config.exchange.enabled, exchange, "enabled", true, "exchange");
    { auto v = get_string(exchange, "root", ".aipa/chat-exchange", "exchange"); if (!v) return v.error(); config.exchange.root = std::move(v).value(); }
    AIPA_READ_BOOL(config.exchange.keep_history, exchange, "keep_history", true, "exchange");
    AIPA_READ_U64(config.exchange.max_sessions, exchange, "max_sessions", 100, "exchange");
    AIPA_READ_U64(config.exchange.max_bundle_bytes, exchange, "max_bundle_bytes", 200'000, "exchange");
    AIPA_READ_U64(config.exchange.max_incoming_bytes, exchange, "max_incoming_bytes", 1'048'576, "exchange");

    const Section* writer = find_section(document, "writer");
    AIPA_READ_BOOL(config.writer.require_confirmation, writer, "require_confirmation", true, "writer");
    AIPA_READ_BOOL(config.writer.create_backup, writer, "create_backup", true, "writer");
    AIPA_READ_BOOL(config.writer.allow_create, writer, "allow_create", true, "writer");
    AIPA_READ_BOOL(config.writer.allow_delete, writer, "allow_delete", false, "writer");
    AIPA_READ_BOOL(config.writer.allow_rename, writer, "allow_rename", false, "writer");
    AIPA_READ_BOOL(config.writer.allow_outside_project, writer, "allow_outside_project", false, "writer");

    const Section* writer_limits = find_section(document, "writer.limits");
    AIPA_READ_U64(config.writer.limits.max_single_file_bytes, writer_limits,
                  "max_single_file_bytes", 5'242'880, "writer.limits");
    AIPA_READ_U64(config.writer.limits.max_transaction_files, writer_limits,
                  "max_transaction_files", 20, "writer.limits");
    AIPA_READ_U64(config.writer.limits.max_total_transaction_bytes, writer_limits,
                  "max_total_transaction_bytes", 16'777'216, "writer.limits");

#undef AIPA_READ_BOOL
#undef AIPA_READ_U64
#undef AIPA_READ_STRINGS

    if (config.scanner.max_file_size == 0 || config.context.max_output_bytes == 0 ||
        config.context.max_file_bytes == 0 || config.reader.max_files == 0 ||
        config.reader.max_ranges == 0 || config.reader.max_output_bytes == 0 ||
        config.reader.max_chunk_bytes == 0 || config.reader.max_file_bytes == 0 ||
        config.reader.max_request_bytes == 0 || config.reader.max_total_lines == 0 ||
        config.reader.max_total_read_bytes == 0 ||
        config.reader.workers == 0 || config.reader.workers > 4 ||
        config.exchange.max_sessions == 0 || config.exchange.max_bundle_bytes == 0 ||
        config.exchange.max_incoming_bytes == 0 ||
        config.exchange.root.empty() || config.exchange.root.front() == '/' ||
        config.exchange.root.rfind(".aipa/", 0U) != 0U || config.exchange.root.find("..") != std::string::npos ||
        config.writer.limits.max_single_file_bytes == 0 ||
        config.writer.limits.max_transaction_files == 0 ||
        config.writer.limits.max_total_transaction_bytes == 0) {
        return config_error("Configured size and count limits must be greater than zero");
    }

    return config;
}

std::string ProjectConfig::to_toml() const {
    std::ostringstream out;
    out << "[project]\n"
        << "name = " << quote_toml_string(name) << "\n"
        << "version = " << version << "\n"
        << "root = \".\"\n\n";

    out << "[scanner]\n"
        << "recursive = " << (scanner.recursive ? "true" : "false") << "\n"
        << "follow_symlinks = " << (scanner.follow_symlinks ? "true" : "false") << "\n"
        << "include_hidden = " << (scanner.include_hidden ? "true" : "false") << "\n"
        << "max_file_size = " << scanner.max_file_size << "\n\n";

    out << "[scanner.ignore]\n"
        << "directories = " << format_array(scanner.ignore.directories) << "\n\n";
    out << "[scanner.exclude]\n"
        << "files = " << format_array(scanner.ignore.files) << "\n\n";

    out << "[context]\n"
        << "max_output_bytes = " << context.max_output_bytes << "\n"
        << "max_file_bytes = " << context.max_file_bytes << "\n"
        << "include_line_numbers = " << (context.include_line_numbers ? "true" : "false") << "\n"
        << "include_hash = " << (context.include_hash ? "true" : "false") << "\n\n";

    out << "[reader]\n"
        << "max_ranges = " << reader.max_ranges << "\n"
        << "max_files = " << reader.max_files << "\n"
        << "max_output_bytes = " << reader.max_output_bytes << "\n"
        << "max_chunk_bytes = " << reader.max_chunk_bytes << "\n"
        << "max_file_bytes = " << reader.max_file_bytes << "\n"
        << "max_request_bytes = " << reader.max_request_bytes << "\n"
        << "max_total_lines = " << reader.max_total_lines << "\n"
        << "max_total_read_bytes = " << reader.max_total_read_bytes << "\n"
        << "workers = " << reader.workers << "\n\n";

    out << "[exchange]\n"
        << "enabled = " << (exchange.enabled ? "true" : "false") << "\n"
        << "root = " << quote_toml_string(exchange.root) << "\n"
        << "keep_history = " << (exchange.keep_history ? "true" : "false") << "\n"
        << "max_sessions = " << exchange.max_sessions << "\n"
        << "max_bundle_bytes = " << exchange.max_bundle_bytes << "\n"
        << "max_incoming_bytes = " << exchange.max_incoming_bytes << "\n\n";

    out << "[writer]\n"
        << "require_confirmation = " << (writer.require_confirmation ? "true" : "false") << "\n"
        << "create_backup = " << (writer.create_backup ? "true" : "false") << "\n"
        << "allow_create = " << (writer.allow_create ? "true" : "false") << "\n"
        << "allow_delete = " << (writer.allow_delete ? "true" : "false") << "\n"
        << "allow_rename = " << (writer.allow_rename ? "true" : "false") << "\n"
        << "allow_outside_project = " << (writer.allow_outside_project ? "true" : "false") << "\n\n";

    out << "[writer.limits]\n"
        << "max_single_file_bytes = " << writer.limits.max_single_file_bytes << "\n"
        << "max_transaction_files = " << writer.limits.max_transaction_files << "\n"
        << "max_total_transaction_bytes = " << writer.limits.max_total_transaction_bytes << "\n";
    return out.str();
}

} // namespace aipa
