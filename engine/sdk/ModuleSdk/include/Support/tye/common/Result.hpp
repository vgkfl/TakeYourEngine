#ifndef TYE_CORE_COMMON_RESULT_HPP
#define TYE_CORE_COMMON_RESULT_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#if defined(__clang__)
#define TYE_ERROR_LIFETIMEBOUND [[clang::lifetimebound]]
#else
#define TYE_ERROR_LIFETIMEBOUND
#endif

namespace tye {

// Error reporting remains available when the operation cannot allocate.
// Text is owned here, including diagnostics received from unloadable modules.
class Error final {
public:
    static constexpr std::size_t CodeCapacity = 128;
    static constexpr std::size_t MessageCapacity = 512;

    Error() noexcept = default;
    template<std::size_t CodeSize, std::size_t MessageSize>
    Error(const char (&code)[CodeSize], const char (&message)[MessageSize]) noexcept
        : Error(BoundedText(code), BoundedText(message)) {}
    Error(std::string_view code, std::string_view message) noexcept {
        if (code.size() > CodeCapacity) {
            code = "error.code_capacity_exceeded";
            message = "The supplied error code exceeds the Host error code capacity.";
        }
        _codeSize = code.size();
        _messageSize = std::min(message.size(), MessageCapacity);
        _messageTruncated = message.size() > MessageCapacity;
        if (_codeSize) std::memcpy(_code.data(), code.data(), _codeSize);
        if (_messageSize) std::memcpy(_message.data(), message.data(), _messageSize);
    }

    [[nodiscard]] const std::string_view Code() const noexcept TYE_ERROR_LIFETIMEBOUND { return {_code.data(), _codeSize}; }
    [[nodiscard]] const std::string_view Message() const noexcept TYE_ERROR_LIFETIMEBOUND { return {_message.data(), _messageSize}; }
    [[nodiscard]] bool MessageTruncated() const noexcept { return _messageTruncated; }

    void AppendMessage(std::string_view text) noexcept {
        const auto remaining = MessageCapacity - _messageSize;
        const auto size = std::min(text.size(), remaining);
        if (size) std::memcpy(_message.data() + _messageSize, text.data(), size);
        _messageSize += size;
        _messageTruncated = _messageTruncated || size != text.size();
    }

    [[nodiscard]] static Error Compose(std::string_view code,
                                      std::initializer_list<std::string_view> parts) noexcept {
        Error error(code, {});
        if (code.size() <= CodeCapacity) for (auto part : parts) error.AppendMessage(part);
        return error;
    }

    // ABI fields need not contain a terminating NUL. Never scan past the field.
    template<std::size_t CodeSize, std::size_t MessageSize>
    [[nodiscard]] static Error FromBuffers(const char (&code)[CodeSize],
                                           const char (&message)[MessageSize],
                                           std::string_view fallbackCode = {},
                                           std::string_view fallbackMessage = {}) noexcept {
        const auto codeText = BoundedText(code);
        const auto messageText = BoundedText(message);
        return Error(codeText.empty() ? fallbackCode : codeText,
                     messageText.empty() ? fallbackMessage : messageText);
    }

    template<std::size_t CodeSize, std::size_t MessageSize>
    void WriteToBuffers(char (&code)[CodeSize], char (&message)[MessageSize]) const noexcept {
        CopyTo(code, Code());
        CopyTo(message, Message());
    }

private:
    template<std::size_t Size>
    static void CopyTo(char (&target)[Size], std::string_view text) noexcept {
        static_assert(Size > 0);
        const auto size = std::min(text.size(), Size - 1);
        std::fill(target, target + Size, '\0');
        if (size) std::memcpy(target, text.data(), size);
    }

    template<std::size_t Size>
    static std::string_view BoundedText(const char (&text)[Size]) noexcept {
        const auto end = std::find(text, text + Size, '\0');
        return {text, static_cast<std::size_t>(end - text)};
    }

    std::array<char, CodeCapacity + 1> _code{};
    std::array<char, MessageCapacity + 1> _message{};
    std::size_t _codeSize = 0;
    std::size_t _messageSize = 0;
    bool _messageTruncated = false;
};

template <typename T>
class Result {
public:
    static Result Success(T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        return Result(std::move(value));
    }

    static Result Failure(std::string_view code, std::string_view message) noexcept {
        return Result(Error{code, message});
    }
    template<std::size_t CodeSize, std::size_t MessageSize>
    static Result Failure(const char (&code)[CodeSize], const char (&message)[MessageSize]) noexcept {
        return Result(Error{code, message});
    }
    static Result Failure(Error error) noexcept { return Result(std::move(error)); }

    [[nodiscard]] bool IsSuccess() const noexcept { return _value.has_value(); }
    explicit operator bool() const noexcept { return IsSuccess(); }

    T& Value() & noexcept { return *_value; }
    const T& Value() const& noexcept { return *_value; }
    T&& Value() && noexcept { return std::move(*_value); }
    const Error& GetError() const noexcept TYE_ERROR_LIFETIMEBOUND { return _error; }

private:
    explicit Result(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
        : _value(std::move(value)) {}
    explicit Result(Error error) noexcept : _error(std::move(error)) {}

    std::optional<T> _value;
    Error _error;
};

template <>
class Result<void> {
public:
    static Result Success() noexcept { return Result(true, {}); }

    static Result Failure(std::string_view code, std::string_view message) noexcept {
        return Result(false, Error{code, message});
    }
    template<std::size_t CodeSize, std::size_t MessageSize>
    static Result Failure(const char (&code)[CodeSize], const char (&message)[MessageSize]) noexcept {
        return Result(false, Error{code, message});
    }
    static Result Failure(Error error) noexcept { return Result(false, std::move(error)); }

    [[nodiscard]] bool IsSuccess() const noexcept { return _isSuccess; }
    explicit operator bool() const noexcept { return IsSuccess(); }
    const Error& GetError() const noexcept TYE_ERROR_LIFETIMEBOUND { return _error; }

private:
    Result(bool isSuccess, Error error) noexcept
        : _isSuccess(isSuccess), _error(std::move(error)) {}

    bool _isSuccess = false;
    Error _error;
};

namespace detail {
// Explicit recovery boundary for a Host operation called through a C table.
// The body owns rollback through its existing RAII objects. No exception may
// escape; the error path itself never allocates.
template<class CError, class Body>
std::uint32_t InvokeCAbi(CError* error, std::string_view exceptionCode,
                        std::string_view exceptionMessage, Body&& body) noexcept {
    try {
        return std::forward<Body>(body)();
    } catch (const std::bad_alloc&) {
        if (error) Error("host.out_of_memory", "The Host could not allocate memory for this operation.")
            .WriteToBuffers(error->Code, error->Message);
    } catch (...) {
        if (error) Error(exceptionCode, exceptionMessage).WriteToBuffers(error->Code, error->Message);
    }
    return 0;
}

// Domain-external OOM ends the Host at its entry boundary. C ABI and declared
// transaction recovery boundaries catch their own OOM before reaching here.
template<class Body>
decltype(auto) HostFatalAllocationBoundary(Body&& body) {
    try {
        return std::forward<Body>(body)();
    } catch (const std::bad_alloc&) {
        std::fputs("TYE fatal: Host allocation failed outside a recovery domain.\n", stderr);
        std::abort();
    }
}
}  // namespace detail

}  // namespace tye

#undef TYE_ERROR_LIFETIMEBOUND

#endif  // TYE_CORE_COMMON_RESULT_HPP
