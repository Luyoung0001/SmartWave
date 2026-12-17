#pragma once

#include <stdexcept>
#include <string>

namespace smartwave {

// Stable, machine-readable error codes for AI / scripting consumers.
// Surface stays additive: never re-use a code for a different meaning.
enum class ErrorCode {
    UsageError,         // CLI argv shape was wrong (missing arg, unknown flag, …)
    FileNotFound,       // VCD file could not be opened or stat'd
    VcdParseError,      // VCD content was malformed
    SignalNotFound,     // Query referenced a signal path that does not exist
    SqlParseError,      // DuckDB could not parse the SQL text
    SqlMultiStatement,  // SQL guard: more than one statement in one request
    SqlWriteRejected,   // SQL guard: not a SELECT/EXPLAIN statement
    SqlPredicateError,  // search_intervals(): predicate string was malformed
    SqlExecutionError,  // DuckDB returned an error while running the query
    InternalError,      // Catch-all; bug to be reported
    SignalAmbiguous,    // More than one declaration matches a context selector
};

const char* error_code_name(ErrorCode code);

class SmartWaveError : public std::runtime_error {
public:
    SmartWaveError(ErrorCode code, std::string message, std::string hint = "")
        : std::runtime_error(message),
          code_(code),
          message_(std::move(message)),
          hint_(std::move(hint)) {}

    ErrorCode code() const { return code_; }
    const std::string& message() const { return message_; }
    const std::string& hint() const { return hint_; }

private:
    ErrorCode code_;
    std::string message_;
    std::string hint_;
};

} // namespace smartwave
