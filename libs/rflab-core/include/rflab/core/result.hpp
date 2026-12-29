#pragma once

#include <string>
#include <utility>
#include <variant>
#include <cstdint>

namespace rflab {

enum class ErrorCode : int32_t {
    Ok = 0,
    InvalidArgument = 1,
    NotFound = 2,
    NotConnected = 3,
    Timeout = 4,
    TransportIo = 5,
    ProtocolError = 6,
    InstrumentError = 7,
    CapabilityBlocked = 8,
    CalibrationRequired = 9,
    CalibrationError = 10,
    TimingViolation = 11,
    SafetyInterlock = 12,
    Aborted = 13,
    DllLoadFailed = 14,
    ParseError = 15,
    InternalError = 16
};

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string message;
    std::string context;

    static Error make(ErrorCode c, std::string msg, std::string ctx = {}) {
        return Error{c, std::move(msg), std::move(ctx)};
    }
};

template <typename T>
class Result {
public:
    Result(T val) : storage_(std::move(val)) {}
    Result(Error err) : storage_(std::move(err)) {}

    [[nodiscard]] bool ok() const noexcept { return std::holds_alternative<T>(storage_); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }

    [[nodiscard]] const T& value() const& { return std::get<T>(storage_); }
    [[nodiscard]] T& value() & { return std::get<T>(storage_); }
    [[nodiscard]] T&& value() && { return std::get<T>(std::move(storage_)); }

    [[nodiscard]] const Error& error() const& { return std::get<Error>(storage_); }
    [[nodiscard]] Error&& error() && { return std::get<Error>(std::move(storage_)); }

private:
    std::variant<T, Error> storage_;
};

template <>
class Result<void> {
public:
    Result() : err_(Error{ErrorCode::Ok, {}, {}}), ok_(true) {}
    Result(Error err) : err_(std::move(err)), ok_(err.code == ErrorCode::Ok) {}

    static Result<void> success() { return Result<void>(); }

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] explicit operator bool() const noexcept { return ok_; }
    [[nodiscard]] const Error& error() const& { return err_; }

private:
    Error err_;
    bool ok_{true};
};

} // namespace rflab
