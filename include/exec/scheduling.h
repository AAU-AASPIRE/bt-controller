#pragma once

#include "exec/graph.h"
#include "exec/reading.h"
#include "schedule/schedule.h"

#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

/// The scheduler's problem of an order (plan 4.14 step 8; D44, D47, D58): the Process AAS's graph on the path the
/// scheduler assumes, the line's instances that may fill its roles, and the order's units. What the controller hands
/// to schedule::solve before it admits a unit, and how it reads the answer back.
namespace exec::scheduling
{
    inline constexpr const char *OCCUPYING = "https://smartproductionlab.aau.dk/semantics/Occupying";
    inline constexpr const char *RELEASING = "https://smartproductionlab.aau.dk/semantics/Releasing";
    inline constexpr const char *REJECTING = "https://smartproductionlab.aau.dk/semantics/Rejecting";
    /// A leaf whose capability states no nominal Duration: this long (ms).
    inline constexpr schedule::Time DEFAULT_DURATION = 1000;

    /// At each leaf with outcome-guarded edges, the outcome the scheduler assumes: the one whose branch rejects nothing
    /// (no leaf reached only through it requires lab:Rejecting; D49: the conforming outcome, the one the cheapest plan
    /// assumed, D58), the first by meaning where that does not decide. (leaf path, outcome meaning).
    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph);

    /// The leaves on the assumed path: reached from the leaves no edge leads to, through unguarded edges and edges
    /// guarded by the assumed outcome.
    std::set<std::string> assumedLeaves(const graph::Graph &graph);

    /// The problem: one process (the graph on its assumed path; each leaf on its role, its duration its capability's
    /// nominal Duration on each eligible instance; per role the span from its Occupying to its Releasing), the
    /// instances `eligible` names (compile::eligibleInstances), one unit per task, released now.
    schedule::Problem problem(const graph::Graph &graph, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks);

    /// The schedule's order on each instance as the trees' turn ledger keeps it: instance -> its tasks, first first.
    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule);
}
