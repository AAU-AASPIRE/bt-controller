#pragma once

#include "exec/graph.h"
#include "trace/trace.h"

#include <nlohmann/json.hpp>

#include <map>
#include <string>
#include <vector>

/// The batch as it is now, for whoever looks at it (`GET /units`): where each unit is in the process, what it waits for and
/// since when. The trace answers that only once a step has ended.
namespace exec::units
{
    /// A unit of the batch as the controller has it.
    struct Unit
    {
        std::string unit, task;
        std::size_t ordinal = 0;
        std::string state; // running, releasing (its tree failed, what it holds is let go), succeeded, failed
        std::string error;
        std::map<std::string, std::string> assigned; // role -> instance
        std::vector<trace::TaskTrace::NodeRun> runs;
    };

    /// {"process", "steps": [{"name", "capability", "role", "refines"}], "edges": [{"first", "second", "outcome", "relation"}]}:
    /// the process as its units run it, steps by name (a process's idShort). `refines`: the product's own step it is (true
    /// or left out).
    nlohmann::json process(const graph::Graph &graph);

    /// {"unit", "task", "ordinal", "state", "assigned", "done": [names], "outcomes": {name: outcome}, "open": [{"step", "resource",
    /// "since", "waits"}]}. `waits`, where an open step does: {"for": "turn", "resource", "task", "since"}, the task whose turn
    /// it is there ("": nobody's yet), or {"for": "condition", "check", "query", "subjects", "since"}. Times are seconds since the epoch.
    nlohmann::json unit(const Unit &unit);

    double seconds(trace::Clock::time_point when);
}
