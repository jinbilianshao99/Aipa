#include "aipa/protocol/markdown_extractor.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace aipa {
namespace {

struct Fence {
    char marker{'`'};
    std::size_t length{0};
};

std::string_view trim_left(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1U);
    return value;
}

std::string_view trim(std::string_view value) {
    value = trim_left(value);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1U);
    return value;
}

bool all_spaces(std::string_view value) {
    return std::all_of(value.begin(), value.end(), [](const char ch) { return ch == ' ' || ch == '\t'; });
}

bool parse_opening(std::string_view line, Fence& fence, std::string_view& language) {
    if (line.size() >= 4U && line.substr(0, 4U) == "    ") return false;
    std::size_t indent = 0;
    while (indent < line.size() && indent < 4U && line[indent] == ' ') ++indent;
    if (indent > 3U || indent >= line.size()) return false;
    line.remove_prefix(indent);
    const char marker = line.front();
    if (marker != '`' && marker != '~') return false;
    std::size_t count = 0;
    while (count < line.size() && line[count] == marker) ++count;
    if (count < 3U) return false;
    std::string_view info = trim(line.substr(count));
    if (marker == '`' && info.find('`') != std::string_view::npos) return false;
    fence = Fence{marker, count};
    language = info;
    return true;
}

bool is_closing(std::string_view line, const Fence& fence) {
    std::size_t indent = 0;
    while (indent < line.size() && indent < 4U && line[indent] == ' ') ++indent;
    if (indent > 3U) return false;
    line.remove_prefix(indent);
    std::size_t count = 0;
    while (count < line.size() && line[count] == fence.marker) ++count;
    if (count < fence.length) return false;
    return all_spaces(line.substr(count));
}

} // namespace

namespace {

Result<std::string> extract_fenced(std::string_view markdown, const std::string_view wanted_language) {
    std::size_t position = 0;
    std::size_t found_count = 0;
    std::string extracted;

    while (position <= markdown.size()) {
        const std::size_t line_end = markdown.find('\n', position);
        const std::size_t next = line_end == std::string_view::npos ? markdown.size() : line_end + 1U;
        std::string_view line = markdown.substr(position,
            (line_end == std::string_view::npos ? markdown.size() : line_end) - position);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1U);

        Fence fence;
        std::string_view language;
        if (parse_opening(line, fence, language)) {
            if (language == wanted_language) {
                ++found_count;
                if (found_count > 1U) {
                    return Error{ErrorCode::InvalidProtocol, "Multiple " + std::string(wanted_language) + " code blocks were found"};
                }
                std::size_t body_position = next;
                std::size_t cursor = next;
                bool closed = false;
                while (cursor <= markdown.size()) {
                    const std::size_t end = markdown.find('\n', cursor);
                    const std::size_t after = end == std::string_view::npos ? markdown.size() : end + 1U;
                    std::string_view body_line = markdown.substr(cursor,
                        (end == std::string_view::npos ? markdown.size() : end) - cursor);
                    if (!body_line.empty() && body_line.back() == '\r') body_line.remove_suffix(1U);
                    if (is_closing(body_line, fence)) {
                        const std::size_t body_end = cursor;
                        extracted.assign(markdown.substr(body_position, body_end - body_position));
                        closed = true;
                        position = after;
                        break;
                    }
                    if (end == std::string_view::npos) break;
                    cursor = after;
                }
                if (!closed) return Error{ErrorCode::InvalidProtocol, "Unterminated " + std::string(wanted_language) + " code block"};
                continue;
            }
            // Skip non-AIPA fenced code blocks so nested-looking text is not treated as a request.
            std::size_t cursor = next;
            bool closed = false;
            while (cursor <= markdown.size()) {
                const std::size_t end = markdown.find('\n', cursor);
                const std::size_t after = end == std::string_view::npos ? markdown.size() : end + 1U;
                std::string_view candidate = markdown.substr(cursor,
                    (end == std::string_view::npos ? markdown.size() : end) - cursor);
                if (!candidate.empty() && candidate.back() == '\r') candidate.remove_suffix(1U);
                if (is_closing(candidate, fence)) {
                    position = after;
                    closed = true;
                    break;
                }
                if (end == std::string_view::npos) break;
                cursor = after;
            }
            if (!closed) return Error{ErrorCode::InvalidProtocol, "Unterminated Markdown code fence"};
            continue;
        }

        if (line_end == std::string_view::npos) break;
        position = next;
    }

    if (found_count == 0U) {
        const std::string_view cleaned = trim(markdown);
        if (!cleaned.empty() && cleaned.front() == '{' && cleaned.back() == '}') {
            return std::string(cleaned);
        }
        return Error{ErrorCode::InvalidProtocol, "No fenced " + std::string(wanted_language) + " block or raw JSON object was found"};
    }
    if (trim(extracted).empty()) return Error{ErrorCode::InvalidProtocol, std::string(wanted_language) + " code block is empty"};
    return extracted;
}

} // namespace

Result<std::string> MarkdownExtractor::extract_aipa_request(const std::string_view markdown) {
    return extract_fenced(markdown, "aipa-request");
}

Result<std::string> MarkdownExtractor::extract_aipa_patch(const std::string_view markdown) {
    return extract_fenced(markdown, "aipa-patch");
}

Result<std::string> MarkdownExtractor::extract_aipa_plan(const std::string_view markdown) {
    return extract_fenced(markdown, "aipa-plan");
}

} // namespace aipa
