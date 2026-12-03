#pragma once

#include "aipa/core/error.hpp"

#include <optional>
#include <utility>
#include <variant>

namespace aipa {

template <typename T>
class Result {
public:
    Result(T value) : storage_(std::move(value)) {}
    Result(Error error) : storage_(std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept {
        return std::holds_alternative<T>(storage_);
    }

    explicit operator bool() const noexcept { return has_value(); }

    T& value() & { return std::get<T>(storage_); }
    const T& value() const& { return std::get<T>(storage_); }
    T&& value() && { return std::get<T>(std::move(storage_)); }

    Error& error() & { return std::get<Error>(storage_); }
    const Error& error() const& { return std::get<Error>(storage_); }

private:
    std::variant<T, Error> storage_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept { return !error_.has_value(); }
    explicit operator bool() const noexcept { return has_value(); }

    Error& error() & { return error_.value(); }
    const Error& error() const& { return error_.value(); }

private:
    std::optional<Error> error_;
};

[[nodiscard]] inline Result<void> success() { return Result<void>{}; }

} // namespace aipa
