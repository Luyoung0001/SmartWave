#include "smartwave/core/Error.hpp"

namespace smartwave {

const char* error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::UsageError:        return "USAGE_ERROR";
    case ErrorCode::FileNotFound:      return "FILE_NOT_FOUND";
    case ErrorCode::VcdParseError:     return "VCD_PARSE_ERROR";
    case ErrorCode::SignalNotFound:    return "SIGNAL_NOT_FOUND";
    case ErrorCode::SignalAmbiguous:   return "SIGNAL_AMBIGUOUS";
    case ErrorCode::SqlParseError:     return "SQL_PARSE_ERROR";
    case ErrorCode::SqlMultiStatement: return "SQL_MULTI_STATEMENT";
    case ErrorCode::SqlWriteRejected:  return "SQL_WRITE_REJECTED";
    case ErrorCode::SqlPredicateError: return "SQL_PREDICATE_ERROR";
    case ErrorCode::SqlExecutionError: return "SQL_EXECUTION_ERROR";
    case ErrorCode::InternalError:     return "INTERNAL_ERROR";
    }
    return "UNKNOWN_ERROR";
}

} // namespace smartwave
