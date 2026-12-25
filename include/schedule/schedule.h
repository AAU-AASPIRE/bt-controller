#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <set>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/// The scheduler (execution plan 4.14 step 8; D44, D47, D51): an order's units on the line's instances, on OR-Tools'
/// CP-SAT, in the controller's own process.
///
/// A process is one product type's graph on the path the scheduler assumes (at each guarded edge the outcome that
/// reaches the goal without repair, open question 32): its leaves, the Precedes between them with the timing limits
/// D47 passes through, and per role the spans it is occupied (an Occupying's start to its Releasing's end, D46). A role
/// is one choice of instance, whatever its spans. The order's units each run that process as a task (D50), from a
/// release time, by a due date. Times are integer milliseconds on the line's clock; `now` is where a rescheduling
/// stands.
///
/// The answer: which instance each unit's roles get, the order of the spans on each instance (which the controller
/// keeps as precedence, not as times, D44), each leaf's planned start with the reason it starts then (4.15's
/// exec_planned), and N, the most units in progress at once. Where no schedule exists, the deadlines, timing limits
/// and availabilities that cannot hold together.
namespace schedule
{
    using Time = long long;

    /// A resource of the line: its AAS id, its type (the roles it may fill), and when it is free of what the order
    /// does not see (a changeover, another order).
    struct Instance
    {
        std::string id;
        std::string type;
        Time available = 0;
    };

    /// A planning object of the process standing for one instance of `type` (D47); `eligible` narrows it (a module
    /// with the product's liquid loaded). Empty: every instance of the type.
    struct Role
    {
        std::string name;
        std::string type;
        std::vector<std::string> eligible;
    };

    /// A leaf of the graph: the role it runs on (none for a leaf that occupies nothing counted), its nominal duration
    /// and the durations of the instances that differ from it; `first`: what it takes the unit that is the instance's
    /// first of those not started, where that differs (it comes from where it stands, not from where a unit left it).
    struct Leaf
    {
        std::string path;
        std::optional<std::string> role;
        Time duration = 0;
        std::map<std::string, Time> durations;
        std::string capability;
        std::map<std::string, Time> first = {};
    };

    /// Which ends of its two leaves a Precedes orders (execution model 17.1, D82).
    enum class Relation
    {
        EndToStart,
        StartToStart,
        EndToEnd
    };

    /// `first` ends before `second` starts, by at least `min_delay` and, where given, at most `max_delay` (a timing
    /// limit: stoppered within 5 min of filling). StartToStart: `second` starts no earlier than `first`, or, where `first`
    /// occupies an instance (a span's), than its turn there comes: every unit before it has taken the instance, the last
    /// may be on it still. EndToEnd: `second` ends no earlier than `first`, and takes that much longer (a carrier waiting
    /// on its way). These two have no delays.
    struct Precedes
    {
        std::string first;
        std::string second;
        Time min_delay = 0;
        std::optional<Time> max_delay = std::nullopt;
        Relation relation = Relation::EndToStart;
    };

    /// `role` is occupied from `first`'s start to `last`'s end (an Occupying to its Releasing).
    struct Span
    {
        std::string role;
        std::string first;
        std::string last;
    };

    /// One product type's graph as the scheduler assumes it runs; `assumed`: the outcome taken at each guarded edge,
    /// (leaf, outcome), kept with the schedule so that a different one triggers a new solve.
    struct Process
    {
        std::string name;
        std::vector<Role> roles;
        std::vector<Leaf> leaves;
        std::vector<Precedes> precedes;
        std::vector<Span> spans;
        std::vector<std::pair<std::string, std::string>> assumed;
    };

    /// What has run of a leaf: its start, and its end once it has ended.
    struct Progress
    {
        std::string leaf;
        Time start = 0;
        std::optional<Time> end;
    };

    /// A task of the order (D50: its IRI) running `process`. `release`: not before; `due`: wanted by (tardiness is
    /// minimised); `deadline`: required by; `assigned`: roles already given an instance (a unit holding a shuttle
    /// keeps it); `progress`: the leaves that have started; `committed`: Occupying leaves whose turn has passed but
    /// which have not ended (the unit is next on the instance, waiting for the one on it): before any other's.
    struct Unit
    {
        std::string task;
        std::string process;
        Time release = 0;
        std::optional<Time> due;
        std::optional<Time> deadline;
        std::map<std::string, std::string> assigned;
        std::vector<Progress> progress;
        std::vector<std::string> committed;
    };

    struct Problem
    {
        std::vector<Instance> instances;
        std::vector<Process> processes;
        std::vector<Unit> units;
        Time now = 0;
        std::optional<int> wip;   // at most this many units started and not ended at once
        double time_limit = 10.0; // seconds for both solves together
        int workers = 0;          // CP-SAT's search workers; 0: its default
        std::map<std::string, std::set<std::string>> learned; // leaf -> the instances whose duration was learned (D65)
    };

    /// A leaf of a unit as scheduled; `reason`: the constraint that holds its start ("after <leaf>", "with <leaf>" (a
    /// StartToStart), "after <task> on <instance>", "<instance> available", "release", "now", "timing limit before <leaf>"; "ran" and "running" for
    /// what has started; "slack" where none is tight, in a schedule not proven optimal).
    struct Planned
    {
        std::string task;
        std::string leaf;
        Time start = 0;
        Time end = 0;
        std::optional<std::string> instance;
        Time duration = 0; // what it takes: less than from start to end where it waits for another's end (an EndToEnd)
        std::string reason;
    };

    /// A span on an instance: which unit's role holds it, from when to when.
    struct Held
    {
        std::string task;
        std::string role;
        Time start = 0;
        Time end = 0;
    };

    /// `status`: optimal, feasible, infeasible, timeout (nothing found in the time limit) or invalid.
    struct Schedule
    {
        std::string status;
        double solve_time = 0.0;
        std::optional<Time> objective;
        std::optional<Time> makespan;
        std::optional<int> n;
        std::map<std::string, std::map<std::string, std::string>> assignments; // task -> role -> instance
        std::vector<Planned> planned;
        std::map<std::string, std::vector<Held>> order; // instance -> its spans in order
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> assumed; // process -> (leaf, outcome)
        std::vector<std::string> conflicts;

        bool solved() const { return status == "optimal" || status == "feasible"; }
        const Planned *at(const std::string &task, const std::string &leaf) const;
    };

    /// The schedule of `problem`'s units, or why there is none.
    Schedule solve(const Problem &problem);

    // JSON, field by field as above (the journal keeps the answer, plan 4.14 step 8).
    void to_json(nlohmann::json &j, const Problem &problem);
    void from_json(const nlohmann::json &j, Problem &problem);
    void to_json(nlohmann::json &j, const Schedule &schedule);
} // namespace schedule
