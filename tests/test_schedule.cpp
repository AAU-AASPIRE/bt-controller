// The scheduler (execution plan 4.14 step 8) on the slice: a shuttle carries the vial to the filling module and on to
// the unloading module, occupying and releasing as leaves (D46), the shuttle released once the module has taken the
// vial.
#include "schedule/construct.h"
#include "schedule/schedule.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <tuple>

using namespace schedule;

namespace
{
    const std::string SHUTTLE = "PlanarShuttle", FILLER = "FillingModule", UNLOADER = "UnloadingModule";
    const Time ONE_UNIT = 100 + 4000 + 100 + 20000 + 100 + 4000 + 100 + 5000 + 100;

    Process vial(std::vector<Precedes> extra = {}, std::map<std::string, std::map<std::string, Time>> durations = {},
                 std::vector<std::string> eligible = {})
    {
        Process process{"vial"};
        process.roles = {{"shuttle", SHUTTLE, {}}, {"filler", FILLER, eligible}, {"unloader", UNLOADER, {}}};
        const std::vector<std::tuple<std::string, std::string, Time>> chain{
            {"OccupyShuttle", "shuttle", 100}, {"MoveToFiller", "shuttle", 4000}, {"OccupyFiller", "filler", 100},
            {"Fill", "filler", 20000},         {"ReleaseFiller", "filler", 100},  {"MoveToUnloader", "shuttle", 4000},
            {"OccupyUnloader", "unloader", 100}, {"ReleaseShuttle", "shuttle", 100}, {"Unload", "unloader", 5000},
            {"ReleaseUnloader", "unloader", 100}};
        for (const auto &[path, role, duration] : chain)
            process.leaves.push_back({path, role, duration, durations[path], ""});
        const std::vector<std::pair<std::string, std::string>> order{
            {"OccupyShuttle", "MoveToFiller"},   {"MoveToFiller", "OccupyFiller"},    {"OccupyFiller", "Fill"},
            {"Fill", "ReleaseFiller"},           {"ReleaseFiller", "MoveToUnloader"}, {"MoveToUnloader", "OccupyUnloader"},
            {"OccupyUnloader", "ReleaseShuttle"}, {"OccupyUnloader", "Unload"},        {"Unload", "ReleaseUnloader"}};
        for (const auto &[a, b] : order)
            process.precedes.push_back({a, b});
        for (auto &p : extra)
            process.precedes.push_back(p);
        process.spans = {{"shuttle", "OccupyShuttle", "ReleaseShuttle"},
                         {"filler", "OccupyFiller", "ReleaseFiller"},
                         {"unloader", "OccupyUnloader", "ReleaseUnloader"}};
        process.assumed = {{"Fill", "Filled"}};
        return process;
    }

    std::vector<Instance> line(int shuttles = 3, int fillers = 1, int unloaders = 1, Time filler1_available = 0)
    {
        std::vector<Instance> found;
        for (int i = 1; i <= shuttles; ++i)
            found.push_back({"shuttle" + std::to_string(i), SHUTTLE});
        for (int i = 1; i <= fillers; ++i)
            found.push_back({"filler" + std::to_string(i), FILLER, i == 1 ? filler1_available : 0});
        for (int i = 1; i <= unloaders; ++i)
            found.push_back({"unloader" + std::to_string(i), UNLOADER});
        return found;
    }

    std::string task(int i) { return "urn:process/tasks/" + std::to_string(i); }

    std::vector<Unit> units(int n, std::optional<Time> deadline = std::nullopt)
    {
        std::vector<Unit> found;
        for (int i = 1; i <= n; ++i)
            found.push_back({task(i), "vial", 0, std::nullopt, deadline});
        return found;
    }

    Problem problem(std::vector<Instance> instances, Process process, std::vector<Unit> units)
    {
        return Problem{std::move(instances), {std::move(process)}, std::move(units)};
    }
} // namespace

TEST(Schedule, OneUnitRunsItsChainAtOnce)
{
    auto s = solve(problem(line(), vial(), units(1)));
    ASSERT_EQ(s.status, "optimal");
    EXPECT_EQ(*s.makespan, ONE_UNIT);
    EXPECT_EQ(*s.n, 1);
    EXPECT_EQ(s.assignments[task(1)]["filler"], "filler1");
    EXPECT_EQ(s.at(task(1), "OccupyShuttle")->reason, "now");
    EXPECT_EQ(s.at(task(1), "Fill")->reason, "after OccupyFiller");
    EXPECT_EQ(*s.at(task(1), "Fill")->instance, "filler1");
    ASSERT_EQ(s.assumed["vial"].size(), 1u);
    EXPECT_EQ(s.assumed["vial"][0].second, "Filled");
}

TEST(Schedule, UnitsTakeTurnsOnTheOneFillerAndKeepTheirOwnShuttles)
{
    auto s = solve(problem(line(3), vial(), units(3)));
    ASSERT_TRUE(s.solved());
    const auto &filler = s.order["filler1"];
    ASSERT_EQ(filler.size(), 3u);
    for (size_t i = 1; i < filler.size(); ++i)
        EXPECT_LE(filler[i - 1].end, filler[i].start);
    std::set<std::string> shuttles;
    for (auto &[t, roles] : s.assignments)
        shuttles.insert(roles.at("shuttle"));
    EXPECT_EQ(shuttles.size(), 3u);
    EXPECT_EQ(*s.n, 3);
    EXPECT_EQ(s.at(filler[1].task, "OccupyFiller")->reason, "after " + filler[0].task + " on filler1");
}

TEST(Schedule, ASecondFillerShortensTheBatch)
{
    auto one = solve(problem(line(3, 1), vial(), units(3)));
    auto two = solve(problem(line(3, 2), vial(), units(3)));
    EXPECT_LT(*two.makespan, *one.makespan);
    std::set<std::string> fillers;
    for (auto &[t, roles] : two.assignments)
        fillers.insert(roles.at("filler"));
    EXPECT_EQ(fillers, (std::set<std::string>{"filler1", "filler2"}));
}

TEST(Schedule, TooFewShuttlesSerialiseTheUnits)
{
    auto s = solve(problem(line(1), vial(), units(2)));
    ASSERT_TRUE(s.solved());
    EXPECT_EQ(*s.makespan, 2 * ONE_UNIT - 5000); // the second shuttle span starts when the first is released
    EXPECT_EQ(*s.n, 2);
}

TEST(Schedule, TheWipLimitBoundsTheUnitsInProgress)
{
    auto p = problem(line(3), vial(), units(3));
    p.wip = 1;
    auto s = solve(p);
    EXPECT_EQ(*s.n, 1);
    EXPECT_EQ(*s.makespan, 3 * ONE_UNIT);
}

TEST(Schedule, AFasterInstanceIsChosenAndItsDurationAssumed)
{
    auto s = solve(problem(line(3, 2), vial({}, {{"Fill", {{"filler2", 10000}}}}), units(1)));
    EXPECT_EQ(s.assignments[task(1)]["filler"], "filler2");
    EXPECT_EQ(s.at(task(1), "Fill")->duration, 10000);
    EXPECT_EQ(*s.makespan, ONE_UNIT - 10000);
}

TEST(Schedule, EligibilityNarrowsTheRole)
{
    auto s = solve(problem(line(3, 2), vial({}, {}, {"filler2"}), units(2)));
    for (auto &[t, roles] : s.assignments)
        EXPECT_EQ(roles.at("filler"), "filler2");
}

TEST(Schedule, AnInstanceBusyUntilLaterDelaysItsSpans)
{
    auto s = solve(problem(line(3, 1, 1, 60000), vial(), units(1)));
    EXPECT_EQ(s.at(task(1), "OccupyFiller")->start, 60000);
    EXPECT_EQ(s.at(task(1), "OccupyFiller")->reason, "filler1 available");
}

TEST(Schedule, ARoleWithNoInstanceIsReportedBeforeSolving)
{
    auto s = solve(problem(line(3, 1, 0), vial(), units(1)));
    EXPECT_EQ(s.status, "infeasible");
    EXPECT_EQ(s.conflicts, (std::vector<std::string>{"vial: no instance for role unloader (UnloadingModule)"}));
}

TEST(Schedule, ADeadlineThatCannotHoldIsNamed)
{
    auto s = solve(problem(line(), vial(), units(1, ONE_UNIT - 1)));
    EXPECT_EQ(s.status, "infeasible");
    EXPECT_EQ(s.conflicts,
              (std::vector<std::string>{"deadline " + std::to_string(ONE_UNIT - 1) + " of " + task(1)}));
}

TEST(Schedule, ATimingLimitHoldsOrIsNamed)
{
    // Less than the releasing, the move and the occupying between them.
    auto s = solve(problem(line(), vial({{"Fill", "Unload", 0, 4000}}), units(1)));
    EXPECT_EQ(s.status, "infeasible");
    EXPECT_EQ(s.conflicts, (std::vector<std::string>{"timing limit Fill -> Unload of " + task(1)}));
    s = solve(problem(line(), vial({{"Fill", "Unload", 0, 5000}}), units(3)));
    ASSERT_TRUE(s.solved());
    for (auto &[t, roles] : s.assignments)
        EXPECT_LE(s.at(t, "Unload")->start - s.at(t, "Fill")->end, 5000);
}

TEST(Schedule, ADueDateOrdersTheUnits)
{
    std::vector<Unit> two{{"urn:process/tasks/late", "vial"}, {"urn:process/tasks/urgent", "vial", 0, ONE_UNIT}};
    auto s = solve(problem(line(), vial(), two));
    EXPECT_EQ(s.order["filler1"][0].task, "urn:process/tasks/urgent");
}

TEST(Schedule, ARescheduleKeepsWhatRanAndStartsTheRestNow)
{
    const Time now = 30000;
    Unit first{task(1), "vial"};
    first.assigned = {{"shuttle", "shuttle2"}, {"filler", "filler1"}};
    first.progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 100, 4100}, {"OccupyFiller", 4100, 4200},
                      {"Fill", 4200, std::nullopt}}; // filling still, behind its nominal end
    auto p = problem(line(), vial(), {first, Unit{task(2), "vial"}});
    p.now = now;
    auto s = solve(p);
    ASSERT_TRUE(s.solved());
    EXPECT_EQ(s.assignments[task(1)]["shuttle"], "shuttle2");
    EXPECT_EQ(s.at(task(1), "Fill")->reason, "running");
    EXPECT_EQ(s.at(task(1), "Fill")->end, now);
    EXPECT_EQ(s.at(task(1), "MoveToFiller")->reason, "ran");
    EXPECT_GE(s.at(task(2), "OccupyShuttle")->start, now);
    EXPECT_GE(s.at(task(2), "OccupyFiller")->start, now + 100); // after the first releases it
}

TEST(Schedule, TheFirstUnitOnAnInstanceTakesItsOwnTimeTheNextTheUsual)
{
    auto process = vial();
    process.leaves[1].first = {{"shuttle1", 1000}, {"shuttle2", 9000}};
    auto s = solve(problem(line(2), process, units(3)));
    ASSERT_EQ(s.status, "optimal");
    for (const auto &[instance, takes] : std::map<std::string, Time>{{"shuttle1", 1000}, {"shuttle2", 9000}})
    {
        const auto &held = s.order[instance];
        for (size_t i = 0; i < held.size(); ++i)
            EXPECT_EQ(s.at(held[i].task, "MoveToFiller")->duration, i == 0 ? takes : 4000) << instance;
    }
    EXPECT_EQ(s.assignments[s.order["filler1"][0].task]["shuttle"], "shuttle1") << "the nearer one goes first";
    EXPECT_EQ(nlohmann::json(problem(line(2), process, units(1))).get<Problem>().processes[0].leaves[1].first, process.leaves[1].first);
}

TEST(Schedule, OfInstancesOneUnitEachWillTakeTheEarlierUnitGetsTheNearer)
{
    // The carrier is taken when the filler is free, so each unit's trip to it delays the ones behind it alike: in which
    // order the carriers are used changes neither the makespan nor the sum of the starts by itself.
    for (const auto &near : {"shuttle1", "shuttle2", "shuttle3"})
    {
        std::map<std::string, Time> first;
        for (const auto &id : {"shuttle1", "shuttle2", "shuttle3"})
            first[id] = std::string(id) == near ? 1000 : 3000;
        Process process{"vial"};
        process.roles = {{"shuttle", SHUTTLE, {}}, {"loader", UNLOADER, {}}, {"filler", FILLER, {}}};
        process.leaves = {{"Move", "shuttle", 2000, {}, "", first}, {"Load", "loader", 2000}, {"Fill", "filler", 20000}};
        process.precedes = {{"Move", "Load"}, {"Load", "Fill"}};
        process.spans = {{"shuttle", "Move", "Fill"}, {"loader", "Move", "Load"}, {"filler", "Fill", "Fill"}};
        auto s = solve(problem(line(3), process, units(3)));
        ASSERT_EQ(s.status, "optimal");
        std::vector<std::pair<Time, std::string>> moves;
        for (int i = 1; i <= 3; ++i)
            moves.emplace_back(s.at(task(i), "Move")->start, s.assignments[task(i)]["shuttle"]);
        std::sort(moves.begin(), moves.end());
        EXPECT_EQ(moves[0].second, near);
    }
    // One is far nearer than the usual, one a little; the third unit's turn comes after both.
    for (const bool swapped : {false, true})
    {
        const std::map<std::string, Time> first{{"shuttle1", 900}, {swapped ? "shuttle3" : "shuttle2", 1100},
                                                {swapped ? "shuttle2" : "shuttle3", 1600}};
        Process process{"vial"};
        process.roles = {{"shuttle", SHUTTLE, {}}, {"loader", UNLOADER, {}}, {"filler", FILLER, {}}};
        process.leaves = {{"Move", "shuttle", 1700, {}, "", first}, {"Load", "loader", 2000}, {"Wait", "loader", 100}, {"Fill", "filler", 20000}};
        process.precedes = {{"Move", "Load"}, {"Load", "Wait"}, {"Wait", "Fill", 0, 0}};
        process.spans = {{"shuttle", "Move", "Fill"}, {"loader", "Move", "Wait"}, {"filler", "Fill", "Fill"}};
        auto s = solve(problem(line(3), process, units(3)));
        ASSERT_EQ(s.status, "optimal");
        std::vector<std::pair<Time, std::string>> moves;
        for (int i = 1; i <= 3; ++i)
            moves.emplace_back(s.at(task(i), "Move")->start, s.assignments[task(i)]["shuttle"]);
        std::sort(moves.begin(), moves.end());
        EXPECT_EQ(moves[0].second, "shuttle1");
        EXPECT_EQ(moves[1].second, swapped ? "shuttle3" : "shuttle2");
        EXPECT_EQ(moves[2].second, swapped ? "shuttle2" : "shuttle3");
    }
}

TEST(Schedule, WhatRanIsAFactEvenWhereTheHandoverOverlapped)
{
    // the first is leaving the filler while the second is on it already, and its move began before the release ended
    Unit first{task(1), "vial"}, second{task(2), "vial"};
    first.assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    first.progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 100, 4100}, {"OccupyFiller", 4100, 4200},
                      {"Fill", 4200, 24200}, {"ReleaseFiller", 24200, std::nullopt}, {"MoveToUnloader", 24190, std::nullopt}};
    second.assigned = {{"shuttle", "shuttle2"}, {"filler", "filler1"}};
    second.progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 100, 4100}, {"OccupyFiller", 24250, 24260}};
    auto p = problem(line(), vial(), {first, second});
    p.now = 24300;
    auto s = solve(p);
    ASSERT_TRUE(s.solved()) << s.status;
    EXPECT_EQ(s.at(task(2), "Fill")->start, p.now);
}

TEST(Schedule, AUnitNextOnAnInstanceKeepsItsPlaceThere)
{
    // the second is due at once and would go first, but the first's turn has passed: it waits at the filler
    Unit first{task(1), "vial"}, second{task(2), "vial", 0, 1};
    first.assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    first.progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 100, 4100}};
    second.assigned = {{"shuttle", "shuttle2"}, {"filler", "filler1"}};
    second.progress = first.progress;
    auto p = problem(line(), vial(), {first, second});
    p.now = 5000;
    EXPECT_EQ(solve(p).order["filler1"][0].task, task(2));
    p.units[0].committed = {"OccupyFiller"};
    EXPECT_EQ(solve(p).order["filler1"][0].task, task(1));
    EXPECT_EQ(nlohmann::json(p).get<Problem>().units[0].committed, p.units[0].committed);
}

namespace
{
    /// The vial that sets off once it is next at the next module: the module is occupied before the move ends (execution
    /// model 17.1), and the module before is released once the next one is its own.
    Process driving_ahead()
    {
        Process process = vial();
        process.precedes = {{"OccupyShuttle", "OccupyFiller"}, {"OccupyFiller", "MoveToFiller", 0, std::nullopt, Relation::StartToStart},
                            {"OccupyFiller", "MoveToFiller", 0, std::nullopt, Relation::EndToEnd}, {"MoveToFiller", "Fill"},
                            {"Fill", "OccupyUnloader"}, {"OccupyUnloader", "MoveToUnloader", 0, std::nullopt, Relation::StartToStart},
                            {"OccupyUnloader", "MoveToUnloader", 0, std::nullopt, Relation::EndToEnd},
                            {"OccupyUnloader", "ReleaseFiller", 0, std::nullopt, Relation::StartToStart},
                            {"MoveToUnloader", "ReleaseShuttle"}, {"MoveToUnloader", "Unload"}, {"Unload", "ReleaseUnloader"}};
        return process;
    }

    /// The same, each module occupied before the move there starts.
    Process one_after_the_other()
    {
        Process process = driving_ahead();
        std::vector<Precedes> plain;
        for (const auto &p : process.precedes)
            if (p.relation != Relation::EndToEnd)
                plain.push_back({p.first, p.second});
        process.precedes = plain;
        return process;
    }
}

TEST(Schedule, AUnitSetsOffWhileTheOneBeforeItIsStillThere)
{
    auto s = solve(problem(line(), driving_ahead(), units(3)));
    ASSERT_EQ(s.status, "optimal");
    std::vector<std::string> order;
    for (const auto &held : s.order["filler1"])
        order.push_back(held.task);
    ASSERT_EQ(order.size(), 3u);
    for (std::size_t i = 1; i < order.size(); ++i)
    {
        const auto *before = s.at(order[i - 1], "ReleaseFiller"), *claim = s.at(order[i], "OccupyFiller"),
                   *move = s.at(order[i], "MoveToFiller");
        EXPECT_GE(claim->start, before->end) << "the filler is held by one at a time";
        EXPECT_LT(move->start, before->end) << "on its way before the other has left";
        EXPECT_GE(move->start, s.at(order[i - 1], "OccupyFiller")->end) << "but only once it is the next there";
        EXPECT_GE(move->end, claim->end) << "and there no earlier than the filler is its own";
        EXPECT_GE(s.at(order[i], "Fill")->start, move->end);
    }
    // the one behind waits at the filler, not the filler for the move
    EXPECT_EQ(s.at(order[1], "Fill")->start, s.at(order[0], "ReleaseFiller")->end + 100);
    EXPECT_LT(*s.makespan, *solve(problem(line(), one_after_the_other(), units(3))).makespan);
}

namespace
{
    /// What of the model a schedule breaks: the graph's edges, one unit at a time on an instance and on its way to it.
    std::vector<std::string> broken(const Problem &p, const Constructed &s)
    {
        std::vector<std::string> found;
        std::map<std::string, std::vector<std::tuple<Time, Time, std::string>>> held, way;
        for (const auto &unit : p.units)
        {
            const auto ran = [&](const std::string &leaf)
            { return std::any_of(unit.progress.begin(), unit.progress.end(), [&](const auto &r) { return r.leaf == leaf; }); };
            const auto turn = [&](const std::string &leaf)
            { return s.turn.count({unit.task, leaf}) ? s.turn.at({unit.task, leaf}) : s.start.at({unit.task, leaf}); };
            for (const auto &e : p.processes[0].precedes)
            {
                const auto start = s.start.at({unit.task, e.second}), end = s.end.at({unit.task, e.second});
                const auto after = s.end.at({unit.task, e.first});
                if (e.relation == Relation::EndToEnd ? end < after
                                                     : !ran(e.second) && (e.relation == Relation::StartToStart ? turn(e.second) < turn(e.first)
                                                                                                              : turn(e.second) < after))
                    found.push_back(unit.task + " " + e.first + " " + e.second);
                if (start > end)
                    found.push_back(unit.task + " " + e.second);
            }
            for (const auto &span : p.processes[0].spans)
            {
                const auto &on = s.choice.at({unit.task, span.role});
                if (!ran(span.last))
                    held[on].emplace_back(s.start.at({unit.task, span.first}), s.end.at({unit.task, span.last}), unit.task);
                if (!ran(span.first))
                    way[on].emplace_back(turn(span.first), s.end.at({unit.task, span.first}), unit.task);
            }
        }
        for (auto *all : {&held, &way})
            for (auto &[instance, spans] : *all)
            {
                std::sort(spans.begin(), spans.end());
                for (std::size_t i = 1; i < spans.size(); ++i)
                    if (std::get<0>(spans[i]) < std::get<1>(spans[i - 1]))
                        found.push_back(std::get<2>(spans[i]) + " on " + instance + (all == &way ? " (on its way)" : ""));
            }
        return found;
    }

    Time spanOf(const Constructed &s)
    {
        Time last = 0;
        for (const auto &[_, end] : s.end)
            last = std::max(last, end);
        return last;
    }
}

TEST(Schedule, TheSolverStartsFromTheUnitsOneAfterTheOther)
{
    for (const auto &process : {driving_ahead(), one_after_the_other(), vial()})
        for (int count : {1, 3, 6})
        {
            const auto p = problem(line(), process, units(count));
            const auto s = construct(p);
            ASSERT_TRUE(s);
            EXPECT_EQ(broken(p, *s), std::vector<std::string>{});
            const auto best = solve(p);
            EXPECT_GE(spanOf(*s), *best.makespan);
            EXPECT_LE(spanOf(*s), *best.makespan * 5 / 4) << count;
        }
}

TEST(Schedule, WhereTheTimeEndsBeforeTheSearchBeganItIsTheScheduleItWasToStartFrom)
{
    auto large = problem(line(6, 2, 2), driving_ahead(), units(100)); // half a second does not do to simplify it
    large.time_limit = 0.5;
    const auto found = solve(large);
    ASSERT_TRUE(found.solved()) << found.status;
    EXPECT_GE(*found.n, 6) << "every shuttle has a vial";
    EXPECT_LE(*found.makespan, spanOf(*construct(large)));

    for (const auto &process : {driving_ahead(), one_after_the_other(), vial()})
    {
        auto p = problem(line(), process, units(6));
        p.time_limit = 0.0;
        const auto s = solve(p);
        ASSERT_EQ(s.status, "feasible");
        EXPECT_EQ(*s.makespan, spanOf(*construct(p)));
        EXPECT_GT(*s.n, 1);
    }
    auto late = problem(line(), vial(), units(1, ONE_UNIT - 1)); // not one that breaks what is asked for
    late.time_limit = 0.0;
    EXPECT_EQ(solve(late).status, "timeout");
}

TEST(Schedule, TheScheduleItStartsFromGoesOnFromWhereTheUnitsAre)
{
    auto all = units(4);
    all[0].assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    all[0].progress = {{"OccupyShuttle", 0, 100}, {"OccupyFiller", 100, 200}, {"MoveToFiller", 100, 4100}, {"Fill", 4100, std::nullopt}};
    all[1].assigned = {{"shuttle", "shuttle2"}, {"filler", "filler1"}};
    all[1].progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 3000, std::nullopt}};
    all[1].committed = {"OccupyFiller"};
    all[2].assigned = {{"shuttle", "shuttle3"}, {"filler", "filler1"}};
    all[2].progress = {{"OccupyShuttle", 0, 100}};
    std::swap(all[0], all[2]); // whatever the order they are listed in
    auto p = problem(line(), driving_ahead(), all);
    p.now = 10000;
    const auto s = construct(p);
    ASSERT_TRUE(s);
    EXPECT_EQ(broken(p, *s), std::vector<std::string>{});
    EXPECT_EQ(s->start.at({task(1), "Fill"}), 4100);
    EXPECT_GE(s->start.at({task(3), "OccupyFiller"}), s->end.at({task(2), "ReleaseFiller"}));
    EXPECT_GE(s->start.at({task(4), "OccupyShuttle"}), 10000);
}

TEST(Schedule, NoneIsBuiltWhereRunningUnitsWaitForEachOther)
{
    auto all = units(2);
    all[0].assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    all[0].progress = {{"OccupyShuttle", 0, 100}};
    all[0].committed = {"OccupyFiller"};
    all[1].assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    all[1].progress = {{"OccupyFiller", 0, 100}};
    EXPECT_FALSE(construct(problem(line(), driving_ahead(), all)));
}

TEST(Schedule, WhatStartsWithAnotherSaysSo)
{
    auto s = solve(problem(line(), driving_ahead(), units(1)));
    ASSERT_EQ(s.status, "optimal");
    EXPECT_EQ(s.at(task(1), "MoveToFiller")->reason, "with OccupyFiller");
    EXPECT_EQ(s.at(task(1), "MoveToFiller")->start, s.at(task(1), "OccupyFiller")->start);
    EXPECT_EQ(s.at(task(1), "Fill")->reason, "after MoveToFiller");
}

TEST(Schedule, AMoveUnderWayEndsOnceItsModuleIsItsOwn)
{
    // unit 1 fills until 21000; unit 2 has its turn and is on its way since 3000; unit 3 may not set off before 2 is there
    auto all = units(3);
    all[0].assigned = {{"shuttle", "shuttle1"}, {"filler", "filler1"}};
    all[0].progress = {{"OccupyShuttle", 0, 100}, {"OccupyFiller", 100, 200}, {"MoveToFiller", 100, 4100}, {"Fill", 4100, std::nullopt}};
    all[1].assigned = {{"shuttle", "shuttle2"}, {"filler", "filler1"}};
    all[1].progress = {{"OccupyShuttle", 0, 100}, {"MoveToFiller", 3000, std::nullopt}};
    all[1].committed = {"OccupyFiller"};
    all[2].assigned = {{"shuttle", "shuttle3"}, {"filler", "filler1"}};
    all[2].progress = {{"OccupyShuttle", 0, 100}};
    auto p = problem(line(), driving_ahead(), all);
    p.now = 10000;
    auto s = solve(p);
    ASSERT_TRUE(s.solved()) << s.status;
    const auto taken = s.at(task(2), "OccupyFiller")->end;
    EXPECT_GE(taken, 24100) << "after the first unit's filling";
    EXPECT_EQ(s.at(task(2), "MoveToFiller")->end, taken) << "it arrived long ago, and waits";
    EXPECT_EQ(s.at(task(2), "MoveToFiller")->duration, 4000) << "what the move takes, not its wait";
    EXPECT_GE(s.at(task(3), "MoveToFiller")->start, taken);
    EXPECT_EQ(s.at(task(3), "OccupyFiller")->start, s.at(task(2), "ReleaseFiller")->end);
}

TEST(Schedule, ARelationIsKeptInTheJson)
{
    const auto p = problem(line(), driving_ahead(), units(2));
    const nlohmann::json j = p;
    EXPECT_EQ(j["processes"][0]["precedes"][1]["relation"], "StartToStart");
    EXPECT_FALSE(j["processes"][0]["precedes"][0].contains("relation"));
    EXPECT_EQ(nlohmann::json(j.get<Problem>()), j);
}

TEST(Schedule, AReferenceToNothingIsRefused)
{
    auto s = solve(problem(line(), vial({{"Fill", "Stopper"}}), units(1)));
    EXPECT_EQ(s.conflicts, (std::vector<std::string>{"vial: Precedes names no leaf Stopper"}));
}

TEST(Schedule, TheProblemAndTheScheduleRoundTripAsJson)
{
    auto p = problem(line(), vial({{"Fill", "Unload", 0, 8000}}), units(2));
    p.time_limit = 5;
    nlohmann::json j = p;
    auto again = j.get<Problem>();
    EXPECT_EQ(nlohmann::json(again), j);
    auto s = solve(again);
    nlohmann::json answer = s;
    EXPECT_EQ(answer["status"], "optimal");
    EXPECT_EQ(answer["order"]["filler1"].size(), 2u);
    EXPECT_EQ(answer["assumed"]["vial"][0][1], "Filled");
}
