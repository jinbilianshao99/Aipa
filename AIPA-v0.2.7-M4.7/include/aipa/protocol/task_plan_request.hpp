#pragma once

#include "aipa/core/result.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace aipa {

struct ProposedPlanTask {
    std::string key;
    std::string title;
    std::vector<std::string> depends_on;
    std::string note;
};

struct TaskPlanProposal {
    std::string protocol;
    std::string kind;
    std::string plan_id;
    std::string project_id;
    std::string summary;
    std::vector<ProposedPlanTask> tasks;
};

class TaskPlanRequestParser {
public:
    [[nodiscard]] static Result<TaskPlanProposal> parse_markdown(std::string_view markdown);
};

} // namespace aipa
