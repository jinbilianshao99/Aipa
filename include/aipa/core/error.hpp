#pragma once

#include <string>
#include <string_view>

namespace aipa {

enum class ErrorCode {
    InvalidArgument,
    ProjectNotFound,
    ProjectAlreadyInitialized,
    InvalidProjectRoot,
    InvalidConfig,
    ConfigNotFound,
    PathOutsideProject,
    SymlinkNotAllowed,
    FileNotFound,
    FileExcluded,
    FileTooLarge,
    UnsupportedEncoding,
    InvalidRange,
    OutputBudgetExceeded,
    InvalidProtocol,
    UnsupportedProtocolVersion,
    InvalidRequestId,
    ProjectIdMismatch,
    RequestTooLarge,
    FileChangedDuringRead,
    DuplicateRequestId,
    RequestAlreadyExecuted,
    HashMismatch,
    ExpectedContentMismatch,
    PatchConflict,
    ConfirmationRequired,
    TransactionRecoveryRequired,
    ExchangeNotInitialized,
    SessionNotFound,
    SessionIdInvalid,
    PendingRequestAmbiguous,
    PendingRequestNotFound,
    ExchangeLocked,
    ExchangePublishFailed,
    ExchangeManifestInvalid,
    ExchangePackageTooLarge,
    ExchangeSchemaUnsupported,
    TotalReadBudgetExceeded,
    WorkerCountInvalid,
    IoError,
    InternalError
};

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string message;

    [[nodiscard]] std::string_view code_name() const noexcept;
};

[[nodiscard]] std::string_view to_string(ErrorCode code) noexcept;

} // namespace aipa
