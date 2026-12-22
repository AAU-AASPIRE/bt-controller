#pragma once

#include "exec/graph.h"
#include "exec/reading.h"
#include "schedule/schedule.h"
#include "trace/trace.h"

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
    /// A learned Duration (spec 17.11, D65) is taken from this many runs on; fewer, the authored one.
    inline constexpr long MIN_LEARNED_RUNS = 5;

    /// What was learned of a capability's Duration where it may be taken: enough runs, and for a Formula fitted to the
    /// Formula the capability states now (its signature); else nullptr, and the authored Duration stands.
    const reading::LearnedDuration *usableLearned(const reading::Capability &capability);

    /// Where things are, as the state store has it: identity (an AAS's id, a place's `<submodel id>#<path>`) ->
    /// meaning (lab:AbsoluteX, lab:AbsoluteY) -> value (mm, the line's frame).
    using Positions = std::map<std::string, std::map<std::string, double>>;

    /// At each leaf with outcome-guarded edges, the outcome the scheduler assumes: the one whose branch rejects nothing
    /// (no leaf reached only through it requires lab:Rejecting; D49: the conforming outcome, the one the cheapest plan
    /// assumed, D58), the first by meaning where that does not decide. (leaf path, outcome meaning).
    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph);

    /// The leaves on the assumed path: reached from the leaves no edge leads to, through unguarded edges and edges
    /// guarded by the assumed outcome.
    std::set<std::string> assumedLeaves(const graph::Graph &graph);

    /// The problem: one process (the graph on its assumed path; each leaf on its role, its duration its capability's
    /// Duration on each eligible instance; per role the span from its Occupying to its Releasing), the instances
    /// `eligible` names (compile::eligibleInstances), one unit per task, released now.
    ///
    /// A Duration that is a Formula (a move's, D60) is evaluated per leaf: its Arguments on the leaf's subjects read
    /// `positions`, except where the instance itself stands when the leaf starts, which is where the leaf before it
    /// on the same role left it (a `Location := place` effect); the role's first such leaf starts where its last
    /// left it, since that is where the unit before it on the instance ended. An instance standing elsewhere now is
    /// available that much later (its first trip). Arguments of the instance's own AAS are read from `line`. A
    /// Formula that cannot be evaluated (no positions) falls back to the nominal Value, else DEFAULT_DURATION.
    schedule::Problem problem(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks, const Positions &positions = {});

    /// The schedule's order on each instance as the trees' turn ledger keeps it: instance -> its tasks, first first.
    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule);

    /// The scheduler's records (plan 4.15 step 3; spec 17.10): one `exec_solve` span for the solve (its trigger, status,
    /// objective, makespan, N, the input it assumed and, without a schedule, the conflicts), and one `exec_planned`
    /// span per leaf of each unit as scheduled, at its planned start: the schedule's time 0 is `origin`, the solve ended
    /// at `solved`. A planned span carries the instance and the duration assumed and the reason for its start; its node
    /// tag is the leaf's idShort, as the controller's `exec_node` has it, so plan and run join on (task, node). Returns
    /// the solve's span id, empty when the tracer writes nothing.
    std::string record(const trace::Tracer &tracer, const graph::Graph &graph, const schedule::Problem &problem,
                       const schedule::Schedule &schedule, trace::Clock::time_point solved,
                       trace::Clock::time_point origin, const std::string &trigger);
}
