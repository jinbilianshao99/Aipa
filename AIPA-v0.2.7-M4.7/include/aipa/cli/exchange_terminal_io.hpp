#pragma once

#include "aipa/core/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace aipa {

class ExchangeTerminalIO {
public:
    [[nodiscard]] static Result<std::string> build_upload_text(
        const std::filesystem::path& current_directory,
        std::uint64_t max_bytes,
        std::string_view additional_context = {});

    [[nodiscard]] static Result<std::string> read_stdin(
        std::uint64_t max_bytes,
        std::string_view limit_error = "Pasted AI response exceeds exchange.max_incoming_bytes");
    [[nodiscard]] static Result<std::string> read_clipboard(std::uint64_t max_bytes);
    [[nodiscard]] static Result<void> write_clipboard(std::string_view text);
};

} // namespace aipa
