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
    /// That a task needs a resource no longer, where that makes a difference to it (vocabulary 0.48, D94).
    inline constexpr const char *DISMISSING = "https://smartproductionlab.aau.dk/semantics/Dismissing";
    inline constexpr const char *REJECTING = "https://smartproductionlab.aau.dk/semantics/Rejecting";
    /// Whether the unit has the resource no more once the leaf has ended.
    inline bool givesBack(const graph::Process &process) { return process.capability == RELEASING || process.ends_use; }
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

    /// The meanings the Durations of the graph's capabilities read of their subjects: what of the Positions is needed.
    std::set<std::string> positionVariables(const graph::Graph &graph, const reading::Reading &reading);

    /// (leaf path -> outcome meaning)
    using Outcomes = std::map<std::string, std::string>;

    /// The outcome each leaf with outcome-guarded edges normally ends with, as the capability it requires says (its
    /// ExpectedOutcome, spec 5.6, D77 (3)). A leaf is left out where no capability of the line says one, two say different
    /// ones, or no edge is guarded by it.
    Outcomes expectedOutcomes(const graph::Graph &graph, const reading::Reading &reading);

    /// At each leaf with outcome-guarded edges, the outcome the scheduler assumes: its `expected` one (expectedOutcomes).
    /// For a line whose AASs say none, the one whose branch rejects nothing (no leaf reached only through it requires
    /// lab:Rejecting; D49), the first by meaning where that does not decide. (leaf path, outcome meaning).
    /// `known` is what a running unit's leaves answered: taken as it is, whatever it leads to.
    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph, const Outcomes &known = {},
                                                                     const Outcomes &expected = {});

    /// The leaves on the assumed path: those that run (section 17.2 (3), each by its Join) where every guarded leaf ends with
    /// its assumed outcome.
    std::set<std::string> assumedLeaves(const graph::Graph &graph, const Outcomes &known = {}, const Outcomes &expected = {});

    /// The problem: one process (the graph on its assumed path; each leaf on its role, its duration its capability's
    /// Duration on each eligible instance; per role the span from its Occupying to its Releasing), the instances
    /// `eligible` names (compile::eligibleInstances), one unit per task, released now.
    ///
    /// A Duration that is a Formula (a move's, D60) is evaluated per leaf: its Arguments on the leaf's subjects read
    /// `positions`, except where the instance itself stands when the leaf starts, which is where the leaf before it
    /// on the same role left it (a `Location := place` effect); the role's first such leaf starts where its last
    /// left it, since that is where the unit before it on the instance ended. Its first unit's takes
    /// what it is from where the instance stands now (Leaf::first). Arguments of the instance's own AAS are read from `line`. A
    /// Formula that cannot be evaluated (no positions) falls back to the nominal Value, else DEFAULT_DURATION.
    schedule::Problem problem(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks, const Positions &positions = {},
                              const Outcomes &known = {});

    // ── Rescheduling (D67): the order's running units and those not admitted yet, scheduled again ──

    /// A graph node of a running unit as its trace has it, times in the schedule's (ms since the batch's start).
    struct Ran
    {
        std::string node; // the Step's, as the trace names it (compile::stepName)
        schedule::Time start = 0;
        std::optional<schedule::Time> end;
        std::string status;  // succeeded, failed, skipped, halted; "" while it runs
        std::string outcome; // what its call answered, where it has outcomes
    };

    /// A unit whose tree runs: its instances (fixed: its tree is compiled with them), what of it has run, and the
    /// instances whose turn it has taken without being on them yet (TurnLedger::passing).
    struct Running
    {
        std::string task;
        std::map<std::string, std::string> assigned;
        std::vector<Ran> ran;
        std::set<std::string> passing;
    };

    /// The outcomes the unit's leaves answered, by leaf path, as the graph's edges name them.
    Outcomes outcomesOf(const graph::Graph &graph, const reading::Reading &reading, const Running &unit);

    /// The instances the running units are on: an Occupying done, its Releasing not.
    std::map<std::string, std::string> held(const graph::Graph &graph, const std::vector<Running> &running);

    /// The problem of what is left at `now`: each running unit on its own instances, on the branch its outcomes took,
    /// with what has run of it; `pending` (not admitted) as in `problem`, on `eligible`, first in `processes`. An
    /// Occupying that has not ended has not started: until then the unit is not on the instance. It is next there where its
    /// turn has passed, and on what it starts with from its admission on, which was given for that.
    schedule::Problem remaining(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                                const std::map<std::string, std::vector<std::string>> &eligible,
                                const std::vector<Running> &running, const std::vector<std::string> &pending,
                                const Positions &positions, schedule::Time now);

    /// The leaf at which a running unit took a branch `schedule` did not assume for it, as "<task> <node>=<outcome>",
    /// the first not in `known`; "" where every unit is on its assumed branch.
    std::string unassumed(const graph::Graph &graph, const reading::Reading &reading, const schedule::Schedule &schedule,
                          const std::vector<Running> &running, const std::set<std::string> &known);

    /// The leaf that runs past its planned end by more than its margin, as "<task> <node>", the first not in `known`;
    /// "" where all are in time. The margin: the learned P95 over the median where there is one (D65), else half the
    /// leaf's duration, and at least `least`.
    std::string late(const graph::Graph &graph, const reading::Reading &reading, const schedule::Schedule &schedule,
                     const std::vector<Running> &running, schedule::Time now, const std::set<std::string> &known,
                     schedule::Time least);

    /// `tasks` in the order the schedule has them start; of those that start together, first whose leaves come first (the
    /// unit due first at what they share). Those it does not plan come after them, in the order they were in.
    std::vector<std::string> startOrder(const schedule::Schedule &schedule, std::vector<std::string> tasks);

    /// The units of `pending` one schedule plans: the first `window` of them; 0: all. A solve's time is short and its
    /// problem grows with the units, so a large order planned whole gets a poor plan or none; the units far off start on
    /// another schedule anyway, since each that ends asks for one.
    std::vector<std::string> ahead(const std::vector<std::string> &pending, std::size_t window);

    /// Whether `schedule` is to plan further: of `pending` it leaves some out, and half a window or less is left of those
    /// it has. A unit that ends moves the window on too; this is for a line that starts many before the first one ends.
    bool runsOut(const schedule::Schedule &schedule, const std::vector<std::string> &pending, std::size_t window);

    /// The Occupyings a unit starts with, before anything else is done: those with only such before them, on the assumed
    /// path. A unit takes them all or waits with none (D69): one it held while waiting for the next would be taken from
    /// the others for nothing, and could stand in the way of what it waits for.
    std::vector<std::string> openingClaims(const graph::Graph &graph);

    /// `held`, and what a unit is just taking (its turn passed, the Occupying not ended).
    std::map<std::string, std::string> taken(const graph::Graph &graph, const std::vector<Running> &running);

    /// Whether `task`, not admitted yet, can start: every instance its opening claims occupy is free (`held`: what is
    /// `taken`), and the tasks before it there have had their turn (`order`: the turn ledger's).
    bool mayStart(const graph::Graph &graph, const schedule::Schedule &schedule,
                  const std::map<std::string, std::deque<std::string>> &order,
                  const std::map<std::string, std::string> &held, const std::string &task);

    /// The instance to fill `role` for `task`, about to start, in place of the one the schedule gave it: which of several
    /// alike takes a unit is decided when it starts, by what is so then and not when the schedule was made (D78). Of those
    /// that are free, wait for nothing but `pending` and take as long as the given one at every leaf once under way, the
    /// one done soonest from the state it is in (`now`: problem() of this task with the present state; Leaf::first). What
    /// makes one sooner is the Duration its capability declares, whatever that depends on. None where the given one is as
    /// soon, or is itself not to be exchanged.
    std::optional<std::string> sooner(const schedule::Process &now, const schedule::Schedule &schedule,
                                      const std::map<std::string, std::deque<std::string>> &order,
                                      const std::map<std::string, std::vector<std::string>> &eligible,
                                      const std::vector<std::string> &pending,
                                      const std::map<std::string, std::string> &held, const std::string &task,
                                      const std::string &role);

    /// What `pending` were to do on instance `a` they do on `b`, and the other way round: the order and the times stand.
    /// The turns are the ledger's to exchange. The tasks whose instances changed.
    std::vector<std::string> exchange(schedule::Schedule &schedule, const std::vector<std::string> &pending,
                                      const std::string &a, const std::string &b);

    /// The first of `pending` (in the order they are to start) that a new schedule leaves as they are, so that they may
    /// be admitted while it is made (D72): on eligible instances, first in the `order` on what their opening claims occupy,
    /// and that free (`held`: what is `taken`) or without another to choose: none is kept waiting for an instance where
    /// the new schedule may give it a free one. Not by their planned start: admission goes by the order alone, and a
    /// schedule not proven optimal may plan a start long after the unit can.
    std::vector<std::string> nextUp(const graph::Graph &graph, const schedule::Schedule &schedule,
                                    const std::map<std::string, std::deque<std::string>> &order,
                                    const std::map<std::string, std::string> &held,
                                    const std::map<std::string, std::vector<std::string>> &eligible,
                                    const std::vector<std::string> &pending);

    /// Leave `tasks` in `problem` as `schedule` has them: their instances, and first on what they start with.
    void keep(schedule::Problem &problem, const graph::Graph &graph, const schedule::Schedule &schedule,
              const std::vector<std::string> &tasks);

    /// The schedule's order on each instance as the trees' turn ledger keeps it: instance -> its tasks, first first;
    /// without the turns that are over (`problem`: an Occupying that has run).
    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule);
    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule, const schedule::Problem &problem);

    /// The scheduler's records (plan 4.15 step 3; spec 17.10): one `exec_solve` span for the solve (its trigger, status,
    /// objective, makespan, N, the input it assumed and, without a schedule, the conflicts), and one `exec_planned`
    /// span per leaf of each unit as scheduled, at its planned start: the schedule's time 0 is `origin`, the solve ended
    /// at `solved`. A planned span carries the instance and the duration assumed and the reason for its start; its node
    /// tag is the leaf's idShort, as the controller's `exec_node` has it, so plan and run join on (task, node). Returns
    /// the solve's span id, empty when the tracer writes nothing. Of a rescheduling, only what had not started is planned:
    /// what ran keeps the plan it ran against; the leaves in `inputs` are those of the units not admitted, where any are,
    /// and `later` there how many units the schedule does not plan yet (`ahead`).
    std::string record(const trace::Tracer &tracer, const graph::Graph &graph, const schedule::Problem &problem,
                       const schedule::Schedule &schedule, trace::Clock::time_point solved,
                       trace::Clock::time_point origin, const std::string &trigger, std::size_t later = 0);
}
