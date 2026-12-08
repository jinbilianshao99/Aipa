#include "aipa/protocol/json_value.hpp"

#include <charconv>
#include <limits>
#include <sstream>
#include <utility>

namespace aipa {

const JsonValue::Object* JsonValue::object() const noexcept {
    return std::get_if<Object>(&value);
}
const JsonValue::Array* JsonValue::array() const noexcept {
    return std::get_if<Array>(&value);
}
const std::string* JsonValue::string() const noexcept {
    return std::get_if<std::string>(&value);
}
const std::uint64_t* JsonValue::unsigned_integer() const noexcept {
    return std::get_if<std::uint64_t>(&value);
}
const bool* JsonValue::boolean() const noexcept {
    return std::get_if<bool>(&value);
}

namespace {

Error json_error(const std::size_t offset, const std::string& message) {
    return Error{ErrorCode::InvalidProtocol,
                 "Invalid JSON at byte " + std::to_string(offset) + ": " + message};
}

// Return the byte length of the first valid UTF-8 character, or zero.
std::size_t utf8_character_size(const std::string_view input) {
    const auto lead = static_cast<unsigned char>(input.front());
    if (lead <= 0x7FU) return 1U;
    std::size_t count = 0;
    std::uint32_t codepoint = 0;
    if (lead >= 0xC2U && lead <= 0xDFU) { count = 2U; codepoint = lead & 0x1FU; }
    else if (lead >= 0xE0U && lead <= 0xEFU) { count = 3U; codepoint = lead & 0x0FU; }
    else if (lead >= 0xF0U && lead <= 0xF4U) { count = 4U; codepoint = lead & 0x07U; }
    else return 0U;
    if (input.size() < count) return 0U;
    for (std::size_t i = 1U; i < count; ++i) {
        const auto continuation = static_cast<unsigned char>(input[i]);
        if ((continuation & 0xC0U) != 0x80U) return 0U;
        codepoint = (codepoint << 6U) | (continuation & 0x3FU);
    }
    if ((count == 3U && codepoint < 0x800U) ||
        (count == 4U && codepoint < 0x10000U) ||
        (codepoint >= 0xD800U && codepoint <= 0xDFFFU) || codepoint > 0x10FFFFU) return 0U;
    return count;
}

bool valid_utf8(std::string_view input) {
    while (!input.empty()) {
        const auto count = utf8_character_size(input);
        if (count == 0U) return false;
        input.remove_prefix(count);
    }
    return true;
}

void append_utf8(std::string& output, const std::uint32_t cp) {
    if (cp <= 0x7FU) {
        output.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        output.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        output.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        output.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

class Parser {
public:
    Parser(const std::string_view input, const std::size_t max_depth)
        : input_(input), max_depth_(max_depth) {}

    Result<JsonValue> parse() {
        skip_ws();
        auto value = parse_value(0U);
        if (!value) return value.error();
        skip_ws();
        if (position_ != input_.size()) return json_error(position_, "unexpected trailing characters");
        return value;
    }

private:
    void skip_ws() {
        while (position_ < input_.size()) {
            const char ch = input_[position_];
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') break;
            ++position_;
        }
    }

    bool consume(const char ch) {
        if (position_ < input_.size() && input_[position_] == ch) {
            ++position_;
            return true;
        }
        return false;
    }

    Result<std::uint32_t> parse_hex4() {
        if (input_.size() - position_ < 4U) return json_error(position_, "incomplete Unicode escape");
        std::uint32_t value = 0;
        for (unsigned int i = 0; i < 4U; ++i) {
            const char ch = input_[position_++];
            value <<= 4U;
            if (ch >= '0' && ch <= '9') value |= static_cast<std::uint32_t>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') value |= static_cast<std::uint32_t>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') value |= static_cast<std::uint32_t>(ch - 'A' + 10);
            else return json_error(position_ - 1U, "invalid hexadecimal digit in Unicode escape");
        }
        return value;
    }

    Result<std::string> parse_string() {
        if (!consume('"')) return json_error(position_, "expected string");
        std::string output;
        while (position_ < input_.size()) {
            const unsigned char ch = static_cast<unsigned char>(input_[position_++]);
            if (ch == static_cast<unsigned char>('"')) return output;
            if (ch < 0x20U) return json_error(position_ - 1U, "unescaped control character in string");
            if (ch != static_cast<unsigned char>('\\')) {
                output.push_back(static_cast<char>(ch));
                continue;
            }
            if (position_ >= input_.size()) return json_error(position_, "incomplete escape sequence");
            const char escaped = input_[position_++];
            switch (escaped) {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u': {
                auto first = parse_hex4();
                if (!first) return first.error();
                std::uint32_t cp = first.value();
                if (cp >= 0xD800U && cp <= 0xDBFFU) {
                    if (input_.size() - position_ < 6U || input_[position_] != '\\' ||
                        input_[position_ + 1U] != 'u') {
                        return json_error(position_, "high surrogate must be followed by a low surrogate");
                    }
                    position_ += 2U;
                    auto second = parse_hex4();
                    if (!second) return second.error();
                    if (second.value() < 0xDC00U || second.value() > 0xDFFFU) {
                        return json_error(position_ - 4U, "invalid low surrogate");
                    }
                    cp = 0x10000U + ((cp - 0xD800U) << 10U) + (second.value() - 0xDC00U);
                } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
                    return json_error(position_ - 4U, "unexpected low surrogate");
                }
                append_utf8(output, cp);
                break;
            }
            default: return json_error(position_ - 1U, "unknown escape sequence");
            }
        }
        return json_error(position_, "unterminated string");
    }

    Result<JsonValue> parse_number() {
        const std::size_t start = position_;
        if (consume('-')) return json_error(start, "negative numbers are not allowed in AIPA requests");
        if (position_ >= input_.size() || input_[position_] < '0' || input_[position_] > '9') {
            return json_error(position_, "expected unsigned integer");
        }
        if (input_[position_] == '0') {
            ++position_;
            if (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') {
                return json_error(position_, "leading zeros are not allowed");
            }
        } else {
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
        }
        if (position_ < input_.size() && (input_[position_] == '.' || input_[position_] == 'e' || input_[position_] == 'E')) {
            return json_error(position_, "only integer numbers are supported");
        }
        std::uint64_t value = 0;
        const auto result = std::from_chars(input_.data() + start, input_.data() + position_, value);
        if (result.ec != std::errc{}) return json_error(start, "integer is out of range");
        JsonValue output;
        output.value = value;
        return output;
    }

    Result<JsonValue> parse_array(const std::size_t depth) {
        consume('[');
        JsonValue::Array array;
        skip_ws();
        if (consume(']')) {
            JsonValue output;
            output.value = std::move(array);
            return output;
        }
        while (true) {
            skip_ws();
            auto item = parse_value(depth + 1U);
            if (!item) return item.error();
            array.push_back(std::move(item).value());
            skip_ws();
            if (consume(']')) break;
            if (!consume(',')) return json_error(position_, "expected ',' or ']' in array");
            skip_ws();
            if (position_ < input_.size() && input_[position_] == ']') {
                return json_error(position_, "trailing commas are not allowed");
            }
        }
        JsonValue output;
        output.value = std::move(array);
        return output;
    }

    Result<JsonValue> parse_object(const std::size_t depth) {
        consume('{');
        JsonValue::Object object;
        skip_ws();
        if (consume('}')) {
            JsonValue output;
            output.value = std::move(object);
            return output;
        }
        while (true) {
            skip_ws();
            if (position_ >= input_.size() || input_[position_] != '"') {
                return json_error(position_, "object keys must be strings");
            }
            auto key = parse_string();
            if (!key) return key.error();
            skip_ws();
            if (!consume(':')) return json_error(position_, "expected ':' after object key");
            skip_ws();
            auto value = parse_value(depth + 1U);
            if (!value) return value.error();
            if (!object.emplace(std::move(key).value(), std::move(value).value()).second) {
                return json_error(position_, "duplicate object key");
            }
            skip_ws();
            if (consume('}')) break;
            if (!consume(',')) return json_error(position_, "expected ',' or '}' in object");
            skip_ws();
            if (position_ < input_.size() && input_[position_] == '}') {
                return json_error(position_, "trailing commas are not allowed");
            }
        }
        JsonValue output;
        output.value = std::move(object);
        return output;
    }

    Result<JsonValue> parse_value(const std::size_t depth) {
        if (depth > max_depth_) return json_error(position_, "maximum JSON nesting depth exceeded");
        skip_ws();
        if (position_ >= input_.size()) return json_error(position_, "unexpected end of input");
        const char ch = input_[position_];
        if (ch == '{') return parse_object(depth);
        if (ch == '[') return parse_array(depth);
        if (ch == '"') {
            auto parsed = parse_string();
            if (!parsed) return parsed.error();
            JsonValue output;
            output.value = std::move(parsed).value();
            return output;
        }
        if ((ch >= '0' && ch <= '9') || ch == '-') return parse_number();
        if (input_.substr(position_, 4U) == "true") {
            position_ += 4U;
            JsonValue output; output.value = true; return output;
        }
        if (input_.substr(position_, 5U) == "false") {
            position_ += 5U;
            JsonValue output; output.value = false; return output;
        }
        if (input_.substr(position_, 4U) == "null") {
            position_ += 4U;
            JsonValue output; output.value = std::monostate{}; return output;
        }
        return json_error(position_, "unexpected token");
    }

    std::string_view input_;
    std::size_t position_{0};
    std::size_t max_depth_;
};

} // namespace

std::string escape_json_string(std::string_view value) {
    std::ostringstream out;
    while (!value.empty()) {
        const auto ch = static_cast<unsigned char>(value.front());
        if (ch > 0x7FU) {
            const auto count = utf8_character_size(value);
            if (count == 0U) {
                out << "\\ufffd";
                value.remove_prefix(1U);
            } else {
                out << value.substr(0, count);
                value.remove_prefix(count);
            }
            continue;
        }
        value.remove_prefix(1U);
        switch (ch) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 0x20U) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[(ch >> 4U) & 0x0FU] << hex[ch & 0x0FU];
            } else {
                out << static_cast<char>(ch);
            }
        }
    }
    return out.str();
}

Result<JsonValue> parse_json(const std::string_view input, const std::size_t max_depth) {
    if (max_depth == 0U) return Error{ErrorCode::InvalidArgument, "JSON maximum depth must be positive"};
    if (!valid_utf8(input)) return Error{ErrorCode::InvalidProtocol, "JSON input is not valid UTF-8"};
    return Parser(input, max_depth).parse();
}

} // namespace aipa
