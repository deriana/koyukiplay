#pragma once

#include <cassert>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace koyuki::core {

enum class ErrorCode : uint32_t {
    Ok = 0,
    InvalidArgument,
    OutOfMemory,
    IoError,
    EndOfFile,
    DecodeError,
    Unsupported,
    NotInitialized,
    PoolExhausted,
    InternalError,
};

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string_view message{};
    int32_t native_code{0};

    [[nodiscard]] constexpr bool operator==(const Error& other) const noexcept = default;
};

template <typename T, typename E = Error>
class [[nodiscard]] Result {
public:
    static constexpr Result ok(T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        return Result(std::in_place_index<0>, std::move(value));
    }

    static constexpr Result err(E error) noexcept(std::is_nothrow_move_constructible_v<E>) {
        return Result(std::in_place_index<1>, std::move(error));
    }

    constexpr Result(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>)
        requires(!std::is_same_v<T, E> && std::is_copy_constructible_v<T>)
        : storage_(std::in_place_index<0>, value) {}

    constexpr Result(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>)
        requires(!std::is_same_v<T, E>)
        : storage_(std::in_place_index<0>, std::move(value)) {}

    constexpr Result(const E& error) noexcept(std::is_nothrow_copy_constructible_v<E>)
        requires(!std::is_same_v<T, E> && std::is_copy_constructible_v<E>)
        : storage_(std::in_place_index<1>, error) {}

    constexpr Result(E&& error) noexcept(std::is_nothrow_move_constructible_v<E>)
        requires(!std::is_same_v<T, E>)
        : storage_(std::in_place_index<1>, std::move(error)) {}

    [[nodiscard]] constexpr bool is_ok() const noexcept { return storage_.index() == 0; }
    [[nodiscard]] constexpr bool is_err() const noexcept { return storage_.index() == 1; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] constexpr T& value() & noexcept {
        assert(is_ok());
        return std::get<0>(storage_);
    }

    [[nodiscard]] constexpr const T& value() const& noexcept {
        assert(is_ok());
        return std::get<0>(storage_);
    }

    [[nodiscard]] constexpr T&& value() && noexcept {
        assert(is_ok());
        return std::get<0>(std::move(storage_));
    }

    [[nodiscard]] constexpr E& error() & noexcept {
        assert(is_err());
        return std::get<1>(storage_);
    }

    [[nodiscard]] constexpr const E& error() const& noexcept {
        assert(is_err());
        return std::get<1>(storage_);
    }

    [[nodiscard]] constexpr E&& error() && noexcept {
        assert(is_err());
        return std::get<1>(std::move(storage_));
    }

    template <typename U>
    [[nodiscard]] constexpr T value_or(U&& fallback) const& {
        return is_ok() ? std::get<0>(storage_) : static_cast<T>(std::forward<U>(fallback));
    }

    template <typename U>
    [[nodiscard]] constexpr T value_or(U&& fallback) && {
        return is_ok() ? std::get<0>(std::move(storage_))
                       : static_cast<T>(std::forward<U>(fallback));
    }

private:
    template <size_t Index, typename Arg>
    constexpr explicit Result(std::in_place_index_t<Index> tag, Arg&& arg)
        : storage_(tag, std::forward<Arg>(arg)) {}

    std::variant<T, E> storage_;
};

template <typename E>
class [[nodiscard]] Result<void, E> {
public:
    static constexpr Result ok() noexcept { return Result{}; }

    static constexpr Result err(E error) noexcept(std::is_nothrow_move_constructible_v<E>) {
        return Result(std::move(error));
    }

    constexpr Result() noexcept = default;

    constexpr Result(const E& error) noexcept(std::is_nothrow_copy_constructible_v<E>)
        requires(std::is_copy_constructible_v<E>)
        : error_(error) {}

    constexpr Result(E&& error) noexcept(std::is_nothrow_move_constructible_v<E>)
        : error_(std::move(error)) {}

    [[nodiscard]] constexpr bool is_ok() const noexcept { return !error_.has_value(); }
    [[nodiscard]] constexpr bool is_err() const noexcept { return error_.has_value(); }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] constexpr E& error() & noexcept {
        assert(is_err());
        return *error_;
    }

    [[nodiscard]] constexpr const E& error() const& noexcept {
        assert(is_err());
        return *error_;
    }

    [[nodiscard]] constexpr E&& error() && noexcept {
        assert(is_err());
        return *std::move(error_);
    }

private:
    std::optional<E> error_{};
};

} // namespace koyuki::core
