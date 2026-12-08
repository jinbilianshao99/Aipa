#include "aipa/application/context_service.hpp"

#include "aipa/context/context_builder.hpp"

namespace aipa {

Result<ContextServiceReport> ContextService::execute(
    const ProjectRoot& project,
    const ProjectConfig& config,
    ContextBuildOptions options) {
    auto scan = ScanService::execute(project, config);
    if (!scan) return scan.error();

    if (options.max_total_bytes == 0U) {
        options.max_total_bytes = config.context.max_output_bytes;
    }
    if (options.chunk_bytes == 0U) {
        options.chunk_bytes = options.max_total_bytes < 40'000U
            ? options.max_total_bytes : 40'000U;
    }
    if (options.max_file_bytes == 0U) {
        options.max_file_bytes = config.context.max_file_bytes;
    }
    options.include_line_numbers = config.context.include_line_numbers;
    options.include_hash = config.context.include_hash;

    auto context = ContextBuilder::execute(project, scan.value().index, options);
    if (!context) return context.error();

    ContextServiceReport report;
    report.scan = std::move(scan).value();
    report.context = std::move(context).value();
    return report;
}

} // namespace aipa
