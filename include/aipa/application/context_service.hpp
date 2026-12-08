#pragma once

#include "aipa/application/scan_service.hpp"
#include "aipa/context/context_builder.hpp"

namespace aipa {

struct ContextServiceReport {
    ScanReport scan;
    ContextBuildReport context;
};

class ContextService {
public:
    // Refreshes the project index first, then builds a content snapshot against
    // the freshly scanned hashes. This avoids relying on an old M1 index.
    [[nodiscard]] static Result<ContextServiceReport> execute(
        const ProjectRoot& project,
        const ProjectConfig& config,
        ContextBuildOptions options);
};

} // namespace aipa
