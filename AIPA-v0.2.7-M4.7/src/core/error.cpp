#include "aipa/core/error.hpp"

namespace aipa {

std::string_view to_string(const ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::InvalidArgument: return "INVALID_ARGUMENT";
    case ErrorCode::ProjectNotFound: return "PROJECT_NOT_FOUND";
    case ErrorCode::ProjectAlreadyInitialized: return "PROJECT_ALREADY_INITIALIZED";
    case ErrorCode::InvalidProjectRoot: return "INVALID_PROJECT_ROOT";
    case ErrorCode::InvalidConfig: return "INVALID_CONFIG";
    case ErrorCode::ConfigNotFound: return "CONFIG_NOT_FOUND";
    case ErrorCode::PathOutsideProject: return "PATH_OUTSIDE_PROJECT";
    case ErrorCode::SymlinkNotAllowed: return "SYMLINK_NOT_ALLOWED";
    case ErrorCode::FileNotFound: return "FILE_NOT_FOUND";
    case ErrorCode::FileExcluded: return "FILE_EXCLUDED";
    case ErrorCode::FileTooLarge: return "FILE_TOO_LARGE";
    case ErrorCode::UnsupportedEncoding: return "UNSUPPORTED_ENCODING";
    case ErrorCode::InvalidRange: return "INVALID_RANGE";
    case ErrorCode::OutputBudgetExceeded: return "OUTPUT_BUDGET_EXCEEDED";
    case ErrorCode::InvalidProtocol: return "INVALID_PROTOCOL";
    case ErrorCode::UnsupportedProtocolVersion: return "UNSUPPORTED_PROTOCOL_VERSION";
    case ErrorCode::InvalidRequestId: return "INVALID_REQUEST_ID";
    case ErrorCode::ProjectIdMismatch: return "PROJECT_ID_MISMATCH";
    case ErrorCode::RequestTooLarge: return "REQUEST_TOO_LARGE";
    case ErrorCode::FileChangedDuringRead: return "FILE_CHANGED_DURING_READ";
    case ErrorCode::DuplicateRequestId: return "DUPLICATE_REQUEST_ID";
    case ErrorCode::RequestAlreadyExecuted: return "REQUEST_ALREADY_EXECUTED";
    case ErrorCode::HashMismatch: return "HASH_MISMATCH";
    case ErrorCode::ExpectedContentMismatch: return "EXPECTED_CONTENT_MISMATCH";
    case ErrorCode::PatchConflict: return "PATCH_CONFLICT";
    case ErrorCode::ConfirmationRequired: return "CONFIRMATION_REQUIRED";
    case ErrorCode::TransactionRecoveryRequired: return "TRANSACTION_RECOVERY_REQUIRED";
    case ErrorCode::ExchangeNotInitialized: return "EXCHANGE_NOT_INITIALIZED";
    case ErrorCode::SessionNotFound: return "SESSION_NOT_FOUND";
    case ErrorCode::SessionIdInvalid: return "SESSION_ID_INVALID";
    case ErrorCode::PendingRequestAmbiguous: return "PENDING_REQUEST_AMBIGUOUS";
    case ErrorCode::PendingRequestNotFound: return "PENDING_REQUEST_NOT_FOUND";
    case ErrorCode::ExchangeLocked: return "EXCHANGE_LOCKED";
    case ErrorCode::ExchangePublishFailed: return "EXCHANGE_PUBLISH_FAILED";
    case ErrorCode::ExchangeManifestInvalid: return "EXCHANGE_MANIFEST_INVALID";
    case ErrorCode::ExchangePackageTooLarge: return "EXCHANGE_PACKAGE_TOO_LARGE";
    case ErrorCode::ExchangeSchemaUnsupported: return "EXCHANGE_SCHEMA_UNSUPPORTED";
    case ErrorCode::TotalReadBudgetExceeded: return "TOTAL_READ_BUDGET_EXCEEDED";
    case ErrorCode::WorkerCountInvalid: return "WORKER_COUNT_INVALID";
    case ErrorCode::IoError: return "IO_ERROR";
    case ErrorCode::InternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN_ERROR";
}

std::string_view Error::code_name() const noexcept {
    return to_string(code);
}

} // namespace aipa
