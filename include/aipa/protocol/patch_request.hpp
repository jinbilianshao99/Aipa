#pragma once

#include <string>
#include <vector>

namespace aipa {

enum class PatchOperationKind {
    Replace,
    InsertAfter,
    CreateFile,
    WriteFile,
    CreateDirectory
};

struct PatchOperation {
    PatchOperationKind kind{PatchOperationKind::Replace};
    std::string path;
    std::string expected_sha256;
    std::string expected_text;
    std::string replacement;
    std::string anchor;
    std::string content;
};

struct PatchRequest {
    std::string protocol;
    std::string kind;
    std::string patch_id;
    std::string project_id;
    std::string summary;
    std::vector<PatchOperation> operations;
};

} // namespace aipa
