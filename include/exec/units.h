#pragma once

#include "exec/compile.h"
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
        std::map<std::string, std::string> nodes; // an open step's node name -> how each node of its leaf stands (bt/tree_view.h)
        std::vector<std::string> skipped;         // the names of the steps on branches it does not take
    };

    /// {"process", "steps": [{"name", "capability", "role", "refines"}], "edges": [{"first", "second", "outcome", "relation"}]}:
    /// What the units are, by the product's AAS on the line: {"id", "name": its display name, "type": its asset type}. Null where
    /// the process makes no product (a changeover's or a repair's own AAS is of no type below `Product/`).
    nlohmann::json product(const reading::Environment &line, const std::string &id);

    /// the process as its units run it, steps by name (a process's idShort). `refines`: the product's own step it is (true
    /// or left out). With the tree `compiled` from it, the steps in its order, each with its `number` there, the template
    /// (`leaf`) it is and what it `has` of what a leaf may have (pre, invariant, ends_after, ...), and the tree's `branches`:
    /// [[names]], side by side in one Parallel, each its steps one after the other.
    nlohmann::json process(const graph::Graph &graph, const compile::Compiled *compiled = nullptr);

    /// {"unit", "task", "ordinal", "state", "assigned", "began", "done": [names], "times": [[from, to]], "outcomes": {name: outcome},
    /// "failed": [names], "skipped": [names], "open": [{"step", "resource", "since", "nodes", "waits"}]}. `times`: when each of `done` ran, in seconds after
    /// `began`, the unit's first step's start. `failed` (left out without any): those that failed or were halted. `skipped` (the same): those on branches it does not take. `nodes`: a letter for each
    /// node of the step's leaf. `waits`, where an open step does: {"for": "turn", "resource", "task", "since"}, the task whose turn
    /// it is there ("": nobody's yet), or {"for": "condition", "check", "query", "subjects", "since"}. Times are seconds since the epoch.
    nlohmann::json unit(const Unit &unit);

    double seconds(trace::Clock::time_point when);
}
