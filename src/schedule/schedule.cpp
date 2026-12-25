#include "schedule/schedule.h"

#include "schedule/construct.h"

#include <ortools/sat/cp_model.h>
#include <ortools/sat/cp_model.pb.h>
#include <ortools/sat/sat_parameters.pb.h>
#include <ortools/util/sorted_interval_list.h>

#include <algorithm>
#include <array>
#include <functional>
#include <set>

/// The model: per unit and role a choice of one eligible instance; per leaf a start and an end, its duration the
/// chosen instance's; per span an optional interval on each eligible instance, present where the role got it, and no
/// overlap per instance (two roles of one type held at once get different instances by that alone, D47). Precedes with
/// their delays; release, due and deadline per unit; at most `wip` units in progress at once where given. A
/// rescheduling fixes what has run and starts the rest at `now`. What has run is a fact, not constrained: a leaf that
/// has started need not come after its predecessors, and a span whose last leaf has started no longer excludes others
/// (the line hands over within milliseconds, which would make the facts infeasible).
///
/// A leaf that may start once an Occupying has its turn (a StartToStart) waits for the unit before it to have *taken* the
/// instance, not to have left it: each such Occupying has a turn, no earlier than its predecessors' ends, and the time from
/// its turn to its end overlaps no other's on the instance. So one unit at most is on its way to an instance still held.
///
/// Two solves, lexicographic: the tardiness, then the makespan; then, with those held and the first solution as hint,
/// the sum of the starts, so that every leaf starts as early as the order allows and its reason is a tight constraint
/// (one objective of all three proved optimality far later). Where the instances differ, a third: with that sum held too,
/// what an earlier unit does comes first, so of two instances one unit each will take it gets the nearer (Order0050: the
/// farther one drove round it). The status is the first's.
///
/// The constraints that may be given up (a deadline, a timing limit, an instance's availability) are each guarded by a
/// literal, true outright; when no schedule exists, the model is built again with those literals assumed, and CP-SAT's
/// sufficient assumptions name the ones that together cannot hold (assumptions slow the search, so only then).
///
/// The search starts from a schedule made without one, unit by unit, each as early as those before leave it room
/// (construct.h): a large problem's few seconds improve on that. Where they end before the search has begun, that schedule
/// is the answer, as it is without any time to search (a time limit of 0).
///
/// Not yet: setup and changeover times between product types (D51: changeovers as tasks of their own), travel outside
/// leaves, the counting of stock (D51 (5)).
namespace schedule
{
    namespace sat = operations_research::sat;
    using operations_research::Domain;

    namespace
    {
        std::vector<std::string> eligible(const Role &role, const std::map<std::string, const Instance *> &instances)
        {
            std::vector<std::string> found;
            if (!role.eligible.empty())
            {
                for (const auto &id : role.eligible)
                {
                    auto it = instances.find(id);
                    if (it != instances.end() && it->second->type == role.type)
                        found.push_back(id);
                }
                return found;
            }
            for (const auto &[id, instance] : instances)
                if (instance->type == role.type)
                    found.push_back(id);
            return found;
        }

        /// What makes the problem unsolvable before a model is built: a reference to nothing, a role with no instance.
        std::vector<std::string> check(const Problem &problem, const std::map<std::string, const Instance *> &instances)
        {
            std::vector<std::string> found;
            std::map<std::string, const Process *> processes;
            for (const auto &process : problem.processes)
                processes[process.name] = &process;
            for (const auto &process : problem.processes)
            {
                std::set<std::string> leaves, roles;
                for (const auto &leaf : process.leaves)
                    leaves.insert(leaf.path);
                for (const auto &role : process.roles)
                    roles.insert(role.name);
                for (const auto &leaf : process.leaves)
                    if (leaf.role && !roles.count(*leaf.role))
                        found.push_back(process.name + ": leaf " + leaf.path + " on an undeclared role " + *leaf.role);
                for (const auto &p : process.precedes)
                    for (const auto *path : {&p.first, &p.second})
                        if (!leaves.count(*path))
                            found.push_back(process.name + ": Precedes names no leaf " + *path);
                for (const auto &span : process.spans)
                {
                    if (!roles.count(span.role))
                        found.push_back(process.name + ": span of an undeclared role " + span.role);
                    for (const auto *path : {&span.first, &span.last})
                        if (!leaves.count(*path))
                            found.push_back(process.name + ": span of " + span.role + " names no leaf " + *path);
                }
                for (const auto &role : process.roles)
                    if (eligible(role, instances).empty())
                        found.push_back(process.name + ": no instance for role " + role.name + " (" + role.type + ")");
            }
            for (const auto &unit : problem.units)
            {
                auto it = processes.find(unit.process);
                if (it == processes.end())
                {
                    found.push_back(unit.task + ": no process " + unit.process);
                    continue;
                }
                for (const auto &[role_name, instance] : unit.assigned)
                {
                    auto role = std::find_if(it->second->roles.begin(), it->second->roles.end(),
                                             [&](const Role &r) { return r.name == role_name; });
                    if (role == it->second->roles.end())
                        found.push_back(unit.task + ": assigned an undeclared role " + role_name);
                    else
                    {
                        auto options = eligible(*role, instances);
                        if (std::find(options.begin(), options.end(), instance) == options.end())
                            found.push_back(unit.task + ": " + instance + " is not eligible for role " + role_name);
                    }
                }
            }
            return found;
        }

        Schedule only(const std::string &status, double wall)
        {
            Schedule found;
            found.status = status;
            found.solve_time = wall;
            return found;
        }

        int mostAtOnce(const std::vector<std::pair<Time, Time>> &intervals)
        {
            std::vector<std::pair<Time, int>> events;
            for (const auto &[s, e] : intervals)
                if (e > s)
                {
                    events.emplace_back(s, 1);
                    events.emplace_back(e, -1);
                }
            std::sort(events.begin(), events.end());
            int most = 0, at = 0;
            for (const auto &[time, step] : events)
            {
                at += step;
                most = std::max(most, at);
            }
            return most;
        }

        struct OnInstance
        {
            sat::IntervalVar interval;
            std::string task;
            std::string role;
            sat::IntVar start;
            sat::IntVar end;
            sat::BoolVar present;
            bool leaving = false;   // its last leaf has started: no longer in the others' way
            bool started = false;   // its first leaf has
            bool committed = false; // next on the instance (Unit::committed)
            sat::IntVar turn;       // when its turn on the instance has come, and when it has taken it: its first leaf's
            sat::IntVar taken;      // turn (its start, where nothing waits for that) and end
        };

        using Key = std::pair<std::string, std::string>; // (task, leaf or role)

        class Model
        {
        public:
            Model(const Problem &problem, bool explain) : problem_(problem), explain_(explain)
            {
                for (const auto &instance : problem.instances)
                    instances_[instance.id] = &instance;
                for (const auto &process : problem.processes)
                    processes_[process.name] = &process;
                horizon_ = computeHorizon();
            }

            Schedule solve()
            {
                build();
                const auto constructed = explain_ ? std::nullopt : construct(problem_);
                if (constructed)
                    hint(*constructed);
                std::map<std::string, std::vector<std::pair<std::string, std::string>>> assumed;
                for (const auto &process : problem_.processes)
                    assumed[process.name] = process.assumed;

                const double budget = problem_.time_limit;
                const bool search = budget > 0 || !constructed;
                auto first = search ? run(explain_ ? budget : budget * 0.6) : sat::CpSolverResponse{};
                std::string name = statusName(first.status());
                double wall = first.wall_time();
                if (name == "timeout" && constructed)
                    if (const auto given = asHinted())
                    {
                        first = *given;
                        wall += given->wall_time();
                        name = "feasible"; // the best of those that are as it is
                    }
                if (name == "infeasible")
                {
                    auto found = only(name, first.wall_time());
                    found.assumed = assumed;
                    if (explain_)
                        found.conflicts = conflicts(first);
                    return found;
                }
                if (name != "optimal" && name != "feasible")
                {
                    auto found = only(name, first.wall_time());
                    found.assumed = assumed;
                    return found;
                }
                const Time objective = static_cast<Time>(first.objective_value());
                if (!search)
                    return answer(first, name, objective, wall, assumed);
                auto second = compact(first, std::min(budget - wall, budget * 0.4));
                const sat::CpSolverResponse &final = second ? *second : first;
                if (second)
                    wall += second->wall_time();
                if (auto third = second ? earlierFirst(*second, budget - wall) : std::nullopt)
                {
                    wall += third->wall_time();
                    return answer(*third, name, objective, wall, assumed);
                }
                return answer(final, name, objective, wall, assumed);
            }

        private:
            const Problem &problem_;
            bool explain_;
            std::map<std::string, const Instance *> instances_;
            std::map<std::string, const Process *> processes_;
            Time horizon_ = 0;
            sat::CpModelBuilder cp_;
            std::vector<std::pair<std::string, sat::BoolVar>> assumptions_;
            std::map<Key, std::map<std::string, sat::BoolVar>> choice_; // (task, role) -> instance -> literal
            std::map<std::string, std::map<std::string, sat::BoolVar>> first_; // instance -> task: it is the first there
            std::map<Key, sat::IntVar> start_, end_;                     // (task, leaf)
            std::map<Key, sat::IntVar> turn_;                            // (task, Occupying another leaf starts with)
            std::map<Key, sat::LinearExpr> own_;                         // how long a leaf takes that may wait for another's end
            std::map<std::string, std::vector<OnInstance>> on_;
            std::set<int> turns_;                                        // those of turn_, by the variable's index
            std::vector<std::array<sat::IntVar, 3>> sizes_;              // an interval's size, start and end
            std::map<std::string, sat::IntVar> unit_start_, unit_end_;
            std::vector<sat::IntVar> tardiness_;
            sat::IntVar makespan_;

            Time computeHorizon() const
            {
                Time work = 0, delays = 0, late = problem_.now;
                for (const auto &unit : problem_.units)
                {
                    const auto *process = processes_.at(unit.process);
                    for (const auto &leaf : process->leaves)
                    {
                        Time most = leaf.duration;
                        for (const auto *durations : {&leaf.durations, &leaf.first})
                            for (const auto &[_, d] : *durations)
                                most = std::max(most, d);
                        work += most;
                    }
                    for (const auto &p : process->precedes)
                        delays += p.min_delay;
                    late = std::max(late, unit.release);
                    for (const auto &r : unit.progress)
                        late = std::max({late, r.start, r.end.value_or(0)});
                }
                for (const auto &instance : problem_.instances)
                    late = std::max(late, instance.available);
                return late + work + delays + 1;
            }

            sat::IntVar newTime(const std::string &name) { return cp_.NewIntVar(Domain(0, horizon_)).WithName(name); }

            sat::IntVar sizeOf(const std::string &name, sat::IntVar from, sat::IntVar to)
            {
                auto size = newTime(name);
                cp_.AddEquality(size, to - from);
                sizes_.push_back({size, from, to});
                return size;
            }

            /// A literal that guards a constraint that may be given up: true outright, or (explain) assumed true.
            sat::BoolVar assume(const std::string &name)
            {
                for (const auto &[n, literal] : assumptions_)
                    if (n == name)
                        return literal;
                auto literal = cp_.NewBoolVar().WithName(name);
                assumptions_.emplace_back(name, literal);
                if (!explain_)
                    cp_.FixVariable(literal, true);
                return literal;
            }

            void build()
            {
                for (const auto &unit : problem_.units)
                    addUnit(unit, *processes_.at(unit.process));
                for (auto &[instance, spans] : on_)
                {
                    std::vector<sat::IntervalVar> intervals;
                    for (const auto &span : spans)
                        if (!span.leaving)
                            intervals.push_back(span.interval);
                    cp_.AddNoOverlap(intervals);
                    for (const auto &next : spans)
                        for (const auto &other : spans)
                            if (next.committed && !other.committed && !other.started && next.task != other.task)
                            {
                                cp_.AddLessOrEqual(next.end, other.start).OnlyEnforceIf({next.present, other.present});
                                cp_.AddLessOrEqual(next.taken, other.turn).OnlyEnforceIf({next.present, other.present});
                            }
                    // From its turn to when it has taken the instance each is alone; those that have or are next: above.
                    if (std::any_of(spans.begin(), spans.end(), [&](const auto &s) { return turns_.count(s.turn.index()) > 0; }))
                    {
                        std::vector<sat::IntervalVar> approaches;
                        for (const auto &span : spans)
                            if (!span.started && !span.committed)
                            {
                                auto size = sizeOf(span.task + " " + span.role + " approached", span.turn, span.taken);
                                approaches.push_back(cp_.NewOptionalIntervalVar(span.turn, size, span.taken, span.present));
                            }
                        cp_.AddNoOverlap(approaches);
                    }
                }
                // A unit is an instance's first where it is there before every other, and where units are there one is.
                for (const auto &[instance, tasks] : first_)
                {
                    const auto &spans = on_[instance];
                    const bool taken = std::any_of(spans.begin(), spans.end(), [](const auto &s) { return s.started; });
                    std::vector<sat::BoolVar> any;
                    for (const auto &[task, literal] : tasks)
                    {
                        any.push_back(literal);
                        if (taken)
                            cp_.FixVariable(literal, false);
                        for (const auto &own : spans)
                            for (const auto &other : spans)
                                if (own.task == task && other.task != task && !other.started)
                                    cp_.AddLessOrEqual(own.end, other.start).OnlyEnforceIf({literal, other.present});
                    }
                    if (!taken)
                        for (const auto &span : spans)
                            cp_.AddBoolOr(any).OnlyEnforceIf(span.present);
                }
                if (problem_.wip && !problem_.units.empty())
                {
                    auto cumulative = cp_.AddCumulative(*problem_.wip);
                    for (const auto &unit : problem_.units)
                    {
                        auto s = unit_start_.at(unit.task), e = unit_end_.at(unit.task);
                        auto size = sizeOf("unit " + unit.task + " size", s, e);
                        cumulative.AddDemand(cp_.NewIntervalVar(s, size, e), 1);
                    }
                }
                makespan_ = newTime("makespan");
                std::vector<sat::LinearExpr> ends;
                for (const auto &[_, e] : unit_end_)
                    ends.emplace_back(e);
                cp_.AddMaxEquality(makespan_, ends);
                cp_.Minimize(sat::LinearExpr::Sum(tardiness_) * (horizon_ + 1) + makespan_);
                if (explain_)
                {
                    std::vector<sat::BoolVar> literals;
                    for (const auto &[_, literal] : assumptions_)
                        literals.push_back(literal);
                    cp_.AddAssumptions(literals);
                }
            }

            /// When the leaf may run: an Occupying's turn, where another leaf starts with it, else its start.
            sat::IntVar turnOr(const std::string &task, const std::string &leaf) const
            {
                const auto turn = turn_.find({task, leaf});
                return turn != turn_.end() ? turn->second : start_.at({task, leaf});
            }

            void addUnit(const Unit &unit, const Process &process)
            {
                const auto &task = unit.task;
                const Time now = problem_.now;
                std::map<std::string, const Progress *> progress;
                for (const auto &r : unit.progress)
                    progress[r.leaf] = &r;
                for (const auto &role : process.roles)
                {
                    std::vector<std::string> options;
                    if (auto it = unit.assigned.find(role.name); it != unit.assigned.end())
                        options = {it->second};
                    else
                        options = eligible(role, instances_);
                    auto &literals = choice_[{task, role.name}];
                    std::vector<sat::BoolVar> one;
                    for (const auto &instance : options)
                    {
                        literals.emplace(instance, cp_.NewBoolVar().WithName(task + " " + role.name + " " + instance));
                        one.push_back(literals.at(instance));
                    }
                    cp_.AddExactlyOne(one);
                }
                std::vector<sat::LinearExpr> starts, ends;
                std::map<std::string, std::vector<std::string>> ends_after; // leaf -> the firsts of its EndToEnds
                std::set<std::string> begun;                                // the firsts of StartToStarts
                for (const auto &p : process.precedes)
                    if (p.relation == Relation::EndToEnd)
                        ends_after[p.second].push_back(p.first);
                    else if (p.relation == Relation::StartToStart)
                        begun.insert(p.first);
                std::vector<std::function<void()>> late;                    // once every leaf has its variables
                for (const auto &leaf : process.leaves)
                {
                    Key key{task, leaf.path};
                    auto s = newTime("start " + task + " " + leaf.path);
                    auto e = newTime("end " + task + " " + leaf.path);
                    sat::LinearExpr d(leaf.duration);
                    if (leaf.role)
                    {
                        d = sat::LinearExpr();
                        for (const auto &[instance, literal] : choice_.at({task, *leaf.role}))
                        {
                            auto it = leaf.durations.find(instance);
                            const Time usual = it != leaf.durations.end() ? it->second : leaf.duration;
                            d += literal * usual;
                            if (const auto own = leaf.first.find(instance); own != leaf.first.end() && !progress.count(leaf.path))
                            {
                                auto &tasks = first_[instance];
                                auto at = tasks.find(task);
                                if (at == tasks.end())
                                {
                                    at = tasks.emplace(task, cp_.NewBoolVar().WithName(task + " first on " + instance)).first;
                                    cp_.AddImplication(at->second, literal);
                                }
                                d += at->second * (own->second - usual);
                            }
                        }
                    }
                    auto ran = progress.find(leaf.path);
                    const auto firsts = ends_after.find(leaf.path);
                    if (firsts != ends_after.end() && (ran == progress.end() || !ran->second->end))
                    {
                        own_.emplace(key, d);
                        const bool running = ran != progress.end();
                        if (running)
                            cp_.AddEquality(s, ran->second->start);
                        else
                            cp_.AddGreaterOrEqual(s, std::max(now, unit.release));
                        late.push_back([this, e, s, d, running, now, &task, paths = firsts->second]
                                       {
                                           std::vector<sat::LinearExpr> none_before{s + d};
                                           if (running)
                                               none_before.emplace_back(now);
                                           for (const auto &path : paths)
                                               none_before.emplace_back(end_.at({task, path}));
                                           cp_.AddMaxEquality(e, none_before);
                                       });
                    }
                    else if (ran == progress.end())
                    {
                        cp_.AddGreaterOrEqual(s, std::max(now, unit.release));
                        cp_.AddEquality(e, s + d);
                    }
                    else if (ran->second->end)
                    {
                        cp_.AddEquality(s, ran->second->start);
                        cp_.AddEquality(e, *ran->second->end);
                    }
                    else
                    {
                        cp_.AddEquality(s, ran->second->start);
                        cp_.AddMaxEquality(e, {s + d, sat::LinearExpr(now)});
                    }
                    start_.emplace(key, s);
                    end_.emplace(key, e);
                    starts.emplace_back(s);
                    ends.emplace_back(e);
                }
                for (const auto &constrain : late)
                    constrain();
                for (const auto &span : process.spans) // an Occupying another leaf starts with: its turn, apart from its start
                    if (begun.count(span.first) && !progress.count(span.first))
                    {
                        auto turn = newTime("turn " + task + " " + span.first);
                        const bool next = std::find(unit.committed.begin(), unit.committed.end(), span.first) != unit.committed.end();
                        cp_.AddLessOrEqual(turn, start_.at({task, span.first}));
                        cp_.AddGreaterOrEqual(turn, next ? 0 : std::max(now, unit.release)); // next there: it has come
                        turn_.emplace(Key{task, span.first}, turn);
                        turns_.insert(turn.index());
                    }
                for (const auto &p : process.precedes)
                {
                    if (progress.count(p.second) || p.relation == Relation::EndToEnd)
                        continue;
                    if (p.relation == Relation::StartToStart)
                    {
                        const auto turn = turn_.find({task, p.first});
                        cp_.AddGreaterOrEqual(turnOr(task, p.second), turn != turn_.end() ? turn->second : start_.at({task, p.first}));
                        continue;
                    }
                    auto first = end_.at({task, p.first});
                    auto second = turnOr(task, p.second);
                    cp_.AddGreaterOrEqual(second, first + p.min_delay);
                    if (p.max_delay)
                        cp_.AddLessOrEqual(second, first + *p.max_delay)
                            .OnlyEnforceIf(assume("timing limit " + p.first + " -> " + p.second + " of " + task));
                }
                for (const auto &span : process.spans)
                {
                    auto s = start_.at({task, span.first});
                    auto e = end_.at({task, span.last});
                    const bool started = progress.count(span.first) > 0, leaving = progress.count(span.last) > 0;
                    const bool committed = !started && std::find(unit.committed.begin(), unit.committed.end(),
                                                                 span.first) != unit.committed.end();
                    auto size = sizeOf(task + " " + span.role + " held", s, e);
                    for (const auto &[instance, present] : choice_.at({task, span.role}))
                    {
                        auto interval = cp_.NewOptionalIntervalVar(s, size, e, present);
                        on_[instance].push_back({interval, task, span.role, s, e, present, leaving, started, committed,
                                                 turnOr(task, span.first), end_.at({task, span.first})});
                        const Time available = instances_.at(instance)->available;
                        if (available > now && !started)
                            cp_.AddGreaterOrEqual(s, available)
                                .OnlyEnforceIf({present, assume(instance + " available at " + std::to_string(available))});
                    }
                }
                unit_start_.emplace(task, newTime("start " + task));
                unit_end_.emplace(task, newTime("end " + task));
                cp_.AddMinEquality(unit_start_.at(task), starts);
                cp_.AddMaxEquality(unit_end_.at(task), ends);
                if (unit.due)
                {
                    auto late = newTime("tardiness " + task);
                    cp_.AddGreaterOrEqual(late, unit_end_.at(task) - *unit.due);
                    tardiness_.push_back(late);
                }
                if (unit.deadline)
                    cp_.AddLessOrEqual(unit_end_.at(task), *unit.deadline)
                        .OnlyEnforceIf(assume("deadline " + std::to_string(*unit.deadline) + " of " + task));
            }

            sat::CpSolverResponse run(double seconds)
            {
                sat::SatParameters parameters;
                parameters.set_max_time_in_seconds(std::max(seconds, 0.5));
                if (problem_.workers > 0)
                    parameters.set_num_workers(problem_.workers);
                return sat::SolveWithParameters(cp_.Build(), parameters);
            }

            /// The schedule the search was to start from, where a large problem's time ended before the search began (it
            /// was still being simplified: 25 Dec, two fillers, two stopperers and six shuttles on a busy computer);
            /// none where the model does not allow it: a deadline, say. Nothing is left to search, so it takes little.
            std::optional<sat::CpSolverResponse> asHinted()
            {
                sat::SatParameters parameters;
                parameters.set_fix_variables_to_their_hinted_value(true);
                parameters.set_max_time_in_seconds(2.0);
                auto found = sat::SolveWithParameters(cp_.Build(), parameters);
                if (found.status() != sat::CpSolverStatus::OPTIMAL && found.status() != sat::CpSolverStatus::FEASIBLE)
                    return std::nullopt;
                return found;
            }

            static std::string statusName(sat::CpSolverStatus status)
            {
                switch (status)
                {
                case sat::CpSolverStatus::OPTIMAL:
                    return "optimal";
                case sat::CpSolverStatus::FEASIBLE:
                    return "feasible";
                case sat::CpSolverStatus::INFEASIBLE:
                    return "infeasible";
                case sat::CpSolverStatus::MODEL_INVALID:
                    return "invalid";
                default:
                    return "timeout";
                }
            }

            /// The second solve: the first's tardiness and makespan held, every leaf as early as they allow; none
            /// where it found nothing in `seconds`.
            std::optional<sat::CpSolverResponse> compact(const sat::CpSolverResponse &first, double seconds)
            {
                auto value = [&](const sat::LinearExpr &x) { return sat::SolutionIntegerValue(first, x); };
                if (!tardiness_.empty())
                    cp_.AddLessOrEqual(sat::LinearExpr::Sum(tardiness_), value(sat::LinearExpr::Sum(tardiness_)));
                cp_.AddLessOrEqual(makespan_, value(makespan_));
                hint(first);
                std::vector<sat::IntVar> starts;
                for (const auto &[_, s] : start_)
                    starts.push_back(s);
                cp_.Minimize(sat::LinearExpr::Sum(starts));
                auto second = run(seconds);
                if (second.status() != sat::CpSolverStatus::OPTIMAL && second.status() != sat::CpSolverStatus::FEASIBLE)
                    return std::nullopt;
                return second;
            }

            /// The third solve: the sum of the starts held as well, an earlier unit's leaves before a later one's. None
            /// where every instance takes the same time, one unit is left or `seconds` are over.
            std::optional<sat::CpSolverResponse> earlierFirst(const sat::CpSolverResponse &second, double seconds)
            {
                const bool differ = std::any_of(problem_.processes.begin(), problem_.processes.end(), [](const auto &p)
                                                { return std::any_of(p.leaves.begin(), p.leaves.end(), [](const auto &l)
                                                                     { return !l.durations.empty() || !l.first.empty(); }); });
                if (!differ || problem_.units.size() < 2 || seconds <= 0)
                    return std::nullopt;
                std::vector<std::pair<Time, std::string>> units;
                for (const auto &[task, start] : unit_start_)
                    units.emplace_back(sat::SolutionIntegerValue(second, start), task);
                std::sort(units.begin(), units.end());
                std::map<std::string, Time> weight;
                for (std::size_t i = 0; i < units.size(); ++i)
                    weight[units[i].second] = static_cast<Time>(units.size() - i);
                sat::LinearExpr starts, weighted;
                Time sum = 0;
                for (const auto &[key, s] : start_)
                {
                    starts += s;
                    sum += sat::SolutionIntegerValue(second, s);
                    weighted += sat::LinearExpr::Term(s, weight.at(key.first));
                }
                cp_.AddLessOrEqual(starts, sum);
                hint(second);
                cp_.Minimize(weighted);
                auto third = run(seconds);
                if (third.status() != sat::CpSolverStatus::OPTIMAL && third.status() != sat::CpSolverStatus::FEASIBLE)
                    return std::nullopt;
                return third;
            }

            /// Where the next solve starts looking: `found`.
            void hint(const sat::CpSolverResponse &found)
            {
                auto &hints = *cp_.MutableProto()->mutable_solution_hint();
                hints.Clear();
                for (int i = 0; i < found.solution_size(); ++i)
                {
                    hints.add_vars(i);
                    hints.add_values(found.solution(i));
                }
            }

            /// Where the first solve starts looking: the units one after the other (construct.h).
            void hint(const Constructed &found)
            {
                std::map<int, Time> values;
                const auto set = [&](const sat::IntVar &v, Time value)
                {
                    values[v.index()] = value;
                    cp_.AddHint(v, value);
                };
                for (const auto &[key, v] : start_)
                    set(v, found.start.at(key));
                for (const auto &[key, v] : end_)
                    set(v, found.end.at(key));
                for (const auto &[key, v] : turn_)
                    set(v, found.turn.at(key));
                Time last = 0;
                std::size_t late = 0;
                for (const auto &unit : problem_.units)
                {
                    Time from = horizon_, to = 0;
                    for (const auto &leaf : processes_.at(unit.process)->leaves)
                    {
                        from = std::min(from, found.start.at({unit.task, leaf.path}));
                        to = std::max(to, found.end.at({unit.task, leaf.path}));
                    }
                    set(unit_start_.at(unit.task), from);
                    set(unit_end_.at(unit.task), to);
                    if (unit.due)
                        set(tardiness_.at(late++), std::max<Time>(0, to - *unit.due));
                    last = std::max(last, to);
                }
                set(makespan_, last);
                for (const auto &[size, from, to] : sizes_)
                    cp_.AddHint(size, values.at(to.index()) - values.at(from.index()));
                for (const auto &[key, literals] : choice_)
                    for (const auto &[instance, literal] : literals)
                        cp_.AddHint(literal, found.choice.at(key) == instance);
                for (const auto &[instance, tasks] : first_)
                    for (const auto &[task, literal] : tasks)
                        cp_.AddHint(literal, found.first.count(instance) && found.first.at(instance) == task);
            }

            std::vector<std::string> conflicts(const sat::CpSolverResponse &response) const
            {
                std::vector<std::string> found;
                for (int index : response.sufficient_assumptions_for_infeasibility())
                    for (const auto &[name, literal] : assumptions_)
                        if (literal.index() == index)
                            found.push_back(name);
                std::sort(found.begin(), found.end());
                found.erase(std::unique(found.begin(), found.end()), found.end());
                if (!found.empty())
                    return found;
                // Roles of one unit held at once that outnumber their type's instances.
                for (const auto &process : problem_.processes)
                {
                    std::map<std::string, int> roles;
                    for (const auto &role : process.roles)
                        ++roles[role.type];
                    for (const auto &[type, count] : roles)
                    {
                        int have = 0;
                        for (const auto &[_, instance] : instances_)
                            have += instance->type == type;
                        if (count > have)
                            found.push_back(process.name + ": " + std::to_string(count) + " roles of " + type +
                                            ", the line has " + std::to_string(have) + " (if held at once)");
                    }
                }
                if (found.empty())
                    found.push_back("the units' spans cannot share the line's instances");
                return found;
            }

            Schedule answer(const sat::CpSolverResponse &r, const std::string &status, Time objective, double wall,
                            std::map<std::string, std::vector<std::pair<std::string, std::string>>> assumed) const
            {
                auto value = [&](const sat::IntVar &x) { return sat::SolutionIntegerValue(r, x); };
                auto found = only(status, wall);
                found.objective = objective;
                found.makespan = value(makespan_);
                found.assumed = std::move(assumed);
                for (const auto &[key, literals] : choice_)
                    for (const auto &[instance, literal] : literals)
                        if (sat::SolutionBooleanValue(r, literal))
                            found.assignments[key.first][key.second] = instance;
                for (const auto &[instance, spans] : on_)
                {
                    std::vector<Held> held;
                    for (const auto &span : spans)
                        if (sat::SolutionBooleanValue(r, span.present))
                            held.push_back({span.task, span.role, value(span.start), value(span.end)});
                    std::sort(held.begin(), held.end(), [](const Held &a, const Held &b) {
                        return std::tie(a.start, a.end, a.task) < std::tie(b.start, b.end, b.task);
                    });
                    if (!held.empty())
                        found.order[instance] = std::move(held);
                }
                std::vector<std::pair<Time, Time>> units;
                for (const auto &unit : problem_.units)
                {
                    units.emplace_back(value(unit_start_.at(unit.task)), value(unit_end_.at(unit.task)));
                    const auto &process = *processes_.at(unit.process);
                    std::map<std::string, const Progress *> progress;
                    for (const auto &p : unit.progress)
                        progress[p.leaf] = &p;
                    for (const auto &leaf : process.leaves)
                    {
                        Key key{unit.task, leaf.path};
                        Time s = value(start_.at(key)), e = value(end_.at(key));
                        std::optional<std::string> instance;
                        if (leaf.role)
                            instance = found.assignments[unit.task][*leaf.role];
                        std::string reason;
                        if (auto it = progress.find(leaf.path); it != progress.end())
                            reason = it->second->end ? "ran" : "running";
                        else
                            reason = this->reason(unit, process, leaf.path, s, r, found);
                        const auto own = own_.find(key); // without what it waits
                        const Time takes = own == own_.end() ? e - s : sat::SolutionIntegerValue(r, own->second);
                        found.planned.push_back({unit.task, leaf.path, s, e, instance, takes, reason});
                    }
                }
                found.n = mostAtOnce(units);
                return found;
            }

            /// The constraint that holds the leaf at `start`: a predecessor, the instance's previous holder, its
            /// availability, the release or the clock; or a timing limit to a successor that cannot start earlier.
            std::string reason(const Unit &unit, const Process &process, const std::string &path, Time start,
                               const sat::CpSolverResponse &r, const Schedule &found) const
            {
                auto value = [&](const sat::IntVar &x) { return sat::SolutionIntegerValue(r, x); };
                const auto &task = unit.task;
                for (const auto &p : process.precedes)
                    if (p.relation == Relation::EndToStart && p.second == path && value(end_.at({task, p.first})) + p.min_delay == start)
                        return "after " + p.first + (p.min_delay ? " +" + std::to_string(p.min_delay) : "");
                for (const auto &span : process.spans)
                {
                    if (span.first != path)
                        continue;
                    const auto &instance = found.assignments.at(task).at(span.role);
                    if (auto it = found.order.find(instance); it != found.order.end())
                        for (const auto &held : it->second)
                        {
                            if (held.end != start)
                                continue;
                            if (held.task != task)
                                return "after " + held.task + " on " + instance;
                            if (held.role != span.role)
                                return "after " + held.role + " on " + instance;
                        }
                    if (start > 0 && start == instances_.at(instance)->available)
                        return instance + " available";
                }
                for (const auto &p : process.precedes)
                    if (p.relation == Relation::StartToStart && p.second == path && value(turnOr(task, p.first)) == start)
                        return "with " + p.first;
                if (start == std::max(problem_.now, unit.release))
                    return unit.release > problem_.now ? "release" : "now";
                for (const auto &p : process.precedes)
                    if (p.first == path && p.max_delay &&
                        value(start_.at({task, p.second})) == value(end_.at({task, path})) + *p.max_delay)
                        return "timing limit before " + p.second;
                return "slack";
            }
        };
    } // namespace

    const Planned *Schedule::at(const std::string &task, const std::string &leaf) const
    {
        for (const auto &p : planned)
            if (p.task == task && p.leaf == leaf)
                return &p;
        return nullptr;
    }

    Schedule solve(const Problem &problem)
    {
        std::map<std::string, const Instance *> instances;
        for (const auto &instance : problem.instances)
            instances[instance.id] = &instance;
        if (auto found = check(problem, instances); !found.empty())
        {
            auto infeasible = only("infeasible", 0.0);
            infeasible.conflicts = std::move(found);
            return infeasible;
        }
        auto schedule = Model(problem, false).solve();
        if (schedule.status == "infeasible")
            return Model(problem, true).solve();
        return schedule;
    }

    // ── JSON ──────────────────────────────────────────────────────────────────

    namespace
    {
        template <typename T>
        void optional_to(nlohmann::json &j, const char *name, const std::optional<T> &value)
        {
            j[name] = value ? nlohmann::json(*value) : nlohmann::json(nullptr);
        }

        template <typename T>
        std::optional<T> optional_from(const nlohmann::json &j, const char *name)
        {
            if (!j.contains(name) || j.at(name).is_null())
                return std::nullopt;
            return j.at(name).get<T>();
        }

        nlohmann::json pairs(const std::vector<std::pair<std::string, std::string>> &items)
        {
            auto found = nlohmann::json::array();
            for (const auto &[a, b] : items)
                found.push_back({a, b});
            return found;
        }

        std::vector<std::pair<std::string, std::string>> pairsFrom(const nlohmann::json &j, const char *name)
        {
            std::vector<std::pair<std::string, std::string>> found;
            if (j.contains(name))
                for (const auto &item : j.at(name))
                    found.emplace_back(item.at(0).get<std::string>(), item.at(1).get<std::string>());
            return found;
        }

        template <typename T>
        T valueOr(const nlohmann::json &j, const char *name, T otherwise)
        {
            return j.contains(name) && !j.at(name).is_null() ? j.at(name).get<T>() : otherwise;
        }
    } // namespace

    void to_json(nlohmann::json &j, const Problem &problem)
    {
        j = nlohmann::json::object();
        auto &instances = j["instances"] = nlohmann::json::array();
        for (const auto &i : problem.instances)
            instances.push_back({{"id", i.id}, {"type", i.type}, {"available", i.available}});
        auto &processes = j["processes"] = nlohmann::json::array();
        for (const auto &p : problem.processes)
        {
            nlohmann::json process{{"name", p.name}, {"assumed", pairs(p.assumed)}};
            auto &roles = process["roles"] = nlohmann::json::array();
            for (const auto &r : p.roles)
                roles.push_back({{"name", r.name}, {"type", r.type}, {"eligible", r.eligible}});
            auto &leaves = process["leaves"] = nlohmann::json::array();
            for (const auto &l : p.leaves)
            {
                nlohmann::json leaf{{"path", l.path}, {"duration", l.duration}, {"capability", l.capability}};
                optional_to(leaf, "role", l.role);
                auto &durations = leaf["durations"] = nlohmann::json::array();
                for (const auto &[instance, d] : l.durations)
                    durations.push_back({instance, d});
                for (const auto &[instance, d] : l.first)
                    leaf["first"].push_back({instance, d});
                leaves.push_back(leaf);
            }
            auto &precedes = process["precedes"] = nlohmann::json::array();
            for (const auto &x : p.precedes)
            {
                nlohmann::json edge{{"first", x.first}, {"second", x.second}, {"min_delay", x.min_delay}};
                optional_to(edge, "max_delay", x.max_delay);
                if (x.relation != Relation::EndToStart)
                    edge["relation"] = x.relation == Relation::StartToStart ? "StartToStart" : "EndToEnd";
                precedes.push_back(edge);
            }
            auto &spans = process["spans"] = nlohmann::json::array();
            for (const auto &s : p.spans)
                spans.push_back({{"role", s.role}, {"first", s.first}, {"last", s.last}});
            processes.push_back(process);
        }
        auto &units = j["units"] = nlohmann::json::array();
        for (const auto &u : problem.units)
        {
            nlohmann::json unit{{"task", u.task}, {"process", u.process}, {"release", u.release}};
            optional_to(unit, "due", u.due);
            optional_to(unit, "deadline", u.deadline);
            auto &assigned = unit["assigned"] = nlohmann::json::array();
            for (const auto &[role, instance] : u.assigned)
                assigned.push_back({role, instance});
            auto &progress = unit["progress"] = nlohmann::json::array();
            for (const auto &r : u.progress)
            {
                nlohmann::json ran{{"leaf", r.leaf}, {"start", r.start}};
                optional_to(ran, "end", r.end);
                progress.push_back(ran);
            }
            if (!u.committed.empty())
                unit["committed"] = u.committed;
            units.push_back(unit);
        }
        j["now"] = problem.now;
        optional_to(j, "wip", problem.wip);
        j["time_limit"] = problem.time_limit;
        j["workers"] = problem.workers;
    }

    void from_json(const nlohmann::json &j, Problem &problem)
    {
        problem = Problem{};
        for (const auto &i : j.value("instances", nlohmann::json::array()))
            problem.instances.push_back({i.at("id"), i.at("type"), valueOr<Time>(i, "available", 0)});
        for (const auto &p : j.value("processes", nlohmann::json::array()))
        {
            Process process;
            process.name = p.at("name").get<std::string>();
            for (const auto &r : p.value("roles", nlohmann::json::array()))
                process.roles.push_back({r.at("name"), r.at("type"),
                                         r.value("eligible", std::vector<std::string>{})});
            for (const auto &l : p.value("leaves", nlohmann::json::array()))
            {
                Leaf leaf;
                leaf.path = l.at("path").get<std::string>();
                leaf.role = optional_from<std::string>(l, "role");
                leaf.duration = valueOr<Time>(l, "duration", 0);
                for (const auto &d : l.value("durations", nlohmann::json::array()))
                    leaf.durations[d.at(0).get<std::string>()] = d.at(1).get<Time>();
                for (const auto &d : l.value("first", nlohmann::json::array()))
                    leaf.first[d.at(0).get<std::string>()] = d.at(1).get<Time>();
                leaf.capability = valueOr<std::string>(l, "capability", "");
                process.leaves.push_back(leaf);
            }
            for (const auto &x : p.value("precedes", nlohmann::json::array()))
            {
                const auto relation = x.value("relation", std::string());
                process.precedes.push_back({x.at("first"), x.at("second"), valueOr<Time>(x, "min_delay", 0),
                                            optional_from<Time>(x, "max_delay"),
                                            relation == "StartToStart" ? Relation::StartToStart
                                            : relation == "EndToEnd"   ? Relation::EndToEnd
                                                                       : Relation::EndToStart});
            }
            for (const auto &s : p.value("spans", nlohmann::json::array()))
                process.spans.push_back({s.at("role"), s.at("first"), s.at("last")});
            process.assumed = pairsFrom(p, "assumed");
            problem.processes.push_back(process);
        }
        for (const auto &u : j.value("units", nlohmann::json::array()))
        {
            Unit unit;
            unit.task = u.at("task").get<std::string>();
            unit.process = u.at("process").get<std::string>();
            unit.release = valueOr<Time>(u, "release", 0);
            unit.due = optional_from<Time>(u, "due");
            unit.deadline = optional_from<Time>(u, "deadline");
            for (const auto &[role, instance] : pairsFrom(u, "assigned"))
                unit.assigned[role] = instance;
            for (const auto &r : u.value("progress", nlohmann::json::array()))
                unit.progress.push_back({r.at("leaf"), r.at("start").get<Time>(), optional_from<Time>(r, "end")});
            unit.committed = u.value("committed", std::vector<std::string>{});
            problem.units.push_back(unit);
        }
        problem.now = valueOr<Time>(j, "now", 0);
        problem.wip = optional_from<int>(j, "wip");
        problem.time_limit = valueOr<double>(j, "time_limit", 10.0);
        problem.workers = valueOr<int>(j, "workers", 0);
    }

    void to_json(nlohmann::json &j, const Schedule &schedule)
    {
        j = {{"status", schedule.status}, {"solve_time", schedule.solve_time}, {"assignments", schedule.assignments},
             {"conflicts", schedule.conflicts}};
        optional_to(j, "objective", schedule.objective);
        optional_to(j, "makespan", schedule.makespan);
        optional_to(j, "n", schedule.n);
        auto &planned = j["planned"] = nlohmann::json::array();
        for (const auto &p : schedule.planned)
        {
            nlohmann::json leaf{{"task", p.task}, {"leaf", p.leaf}, {"start", p.start}, {"end", p.end},
                                {"duration", p.duration}, {"reason", p.reason}};
            optional_to(leaf, "instance", p.instance);
            planned.push_back(leaf);
        }
        auto &order = j["order"] = nlohmann::json::object();
        for (const auto &[instance, held] : schedule.order)
        {
            auto &spans = order[instance] = nlohmann::json::array();
            for (const auto &h : held)
                spans.push_back({{"task", h.task}, {"role", h.role}, {"start", h.start}, {"end", h.end}});
        }
        auto &assumed = j["assumed"] = nlohmann::json::object();
        for (const auto &[process, items] : schedule.assumed)
            assumed[process] = pairs(items);
    }
} // namespace schedule
