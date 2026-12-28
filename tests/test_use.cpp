// When a unit has each resource to itself, derived from what the graph's leaves do (exec/use.h, plan D93): the lab's line with a
// product filled and stoppered twice (tests/fixtures/two_fills_envs.json, planned with its claims), and the graph pddl-planner
// gives it without them (tests/fixtures/two_fills_unclaimed.json).
#include "exec/compile.h"
#include "exec/scheduling.h"
#include "exec/use.h"
#include "without_claims.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/";
    using exec::graph::Graph;
    using without_claims::withoutClaims;

    std::string path(const std::string &name) { return "ProcessStructures/Main/Processes/" + name; }

    struct Line
    {
        exec::reading::Environment line;
        exec::reading::Reading reading;
        std::string product;
        Graph planned, bare;
        std::map<std::string, std::vector<std::string>> eligible;
    };

    const Line &twoFills()
    {
        static const Line found = []
        {
            Line f;
            const auto given = [](const std::string &file)
            {
                std::ifstream in(std::string(FIXTURES_DIR) + "/" + file);
                return nlohmann::json::parse(in)["envs"];
            };
            const auto graphOf = [&](const nlohmann::json &process)
            {
                const auto made = exec::reading::Environment::fromEnvironments(process);
                f.product = exec::compile::processInformation(made).product;
                for (const auto &sm : made.submodels())
                    if (sm.value("idShort", "") == "ProcessStructures")
                        return exec::graph::readGraph(sm, made.shells()[0]["id"]);
                throw std::runtime_error("no graph");
            };
            auto process = nlohmann::json::array(), line = nlohmann::json::array();
            for (const auto &env : given("two_fills_envs.json"))
                (env["assetAdministrationShells"][0]["id"] == AAS + "Order0001Process" ? process : line).push_back(env);
            f.line = exec::reading::Environment::fromEnvironments(line);
            f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
            f.planned = graphOf(process);
            f.bare = graphOf(given("two_fills_unclaimed.json"));
            f.eligible = exec::compile::eligibleInstances(f.bare, f.line, f.reading);
            return f;
        }();
        return found;
    }

    const Graph &derived()
    {
        static const Graph found = exec::use::withUses(twoFills().bare, twoFills().reading, twoFills().eligible);
        return found;
    }

    std::string name(const std::string &p) { return p.substr(p.rfind('/') + 1); }

    /// The leaves of a role's uses, in the graph's order of them: what each begins ahead of, and what its frees come after.
    struct Shown
    {
        std::set<std::string> before, after;
        bool operator==(const Shown &) const = default;
    };

    std::vector<Shown> uses(const Graph &graph, const std::string &role)
    {
        std::vector<Shown> found;
        for (const auto &use : graph.uses)
            if (use.role == role)
            {
                Shown shown;
                for (const auto &e : graph.edges)
                {
                    if (e.first == use.reserve && !graph.processes.at(e.second).derived)
                        shown.before.insert(name(e.second));
                    if (std::find(use.frees.begin(), use.frees.end(), e.second) != use.frees.end())
                        shown.after.insert(name(e.first));
                }
                found.push_back(shown);
            }
        return found;
    }

    std::vector<std::string> leaves(const exec::compile::Compiled &compiled, const std::string &template_id)
    {
        std::vector<std::string> found;
        for (const auto &[path, attributes] : compiled.leaves)
            if (attributes.at("ID") == template_id)
                found.push_back(name(path));
        return found;
    }
}

TEST(Use, AGraphThatSaysItsClaimsIsLeftAsItIs)
{
    const auto &f = twoFills();
    EXPECT_TRUE(exec::use::stated(f.planned));
    EXPECT_FALSE(exec::use::stated(f.bare));
    const auto same = exec::use::withUses(f.planned, f.reading, f.eligible);
    EXPECT_EQ(same.processes.size(), f.planned.processes.size());
    EXPECT_TRUE(same.uses.empty());
}

TEST(Use, TheGraphPlannedWithoutClaimsIsTheOneWithThemLessThose)
{
    const auto &f = twoFills();
    const auto stripped = exec::use::withUses(withoutClaims(f.planned), f.reading, f.eligible);
    const auto made = [](const Graph &graph)
    {
        std::multiset<std::string> found;
        for (const auto &[path, process] : graph.processes)
            if (!process.capability.empty())
                found.insert(process.capability);
        return found;
    };
    EXPECT_EQ(made(stripped), made(derived()));
    for (const auto *role : {"LoadingModule", "FillingModule", "StopperingModule", "InspectionModule", "UnloadingModule", "PlanarShuttle"})
        EXPECT_EQ(uses(stripped, role).size(), uses(derived(), role).size()) << role;
}

TEST(Use, APlaceIsInUseWhileTheUnitsCarrierIsThereAndFreeBetweenTwoVisits)
{
    const auto &graph = derived();
    EXPECT_EQ(uses(graph, "FillingModule").size(), 2u) << "it is stoppered between its two fills";
    EXPECT_EQ(uses(graph, "StopperingModule").size(), 2u);
    for (const auto *role : {"LoadingModule", "InspectionModule", "UnloadingModule"})
        EXPECT_EQ(uses(graph, role).size(), 1u) << role;
    // each use of a place begins with the way there and ends as the way on begins
    for (const auto *role : {"FillingModule", "StopperingModule"})
        for (const auto &use : uses(graph, role))
        {
            ASSERT_EQ(use.before.size(), 1u) << role;
            EXPECT_EQ(use.before.begin()->rfind("MoveToPosition", 0), 0u) << *use.before.begin();
            for (const auto &leaving : use.after)
                EXPECT_EQ(leaving.rfind("MoveToPosition", 0), 0u) << leaving;
        }
}

TEST(Use, ACarrierIsInUseFromItsFirstMoveUntilItHoldsNothing)
{
    const auto &graph = derived();
    const auto found = uses(graph, "PlanarShuttle");
    ASSERT_EQ(found.size(), 1u) << "however often the graph moves it";
    EXPECT_EQ(found[0].before.size(), 1u);
    for (const auto &last : found[0].after)
        EXPECT_TRUE(last.rfind("Unloading", 0) == 0 || last.rfind("Rejecting", 0) == 0) << last;
}

TEST(Use, OnEveryWayThroughTheGraphEachUseThatBeganEnds)
{
    const auto &graph = derived();
    std::vector<std::pair<std::string, std::string>> guarded;
    std::map<std::string, std::set<std::string>> outcomes;
    for (const auto &e : graph.edges)
        if (e.outcome)
            outcomes[e.first].insert(*e.outcome);
    std::vector<std::map<std::string, std::string>> ways{{}};
    for (const auto &[leaf, named] : outcomes)
    {
        std::vector<std::map<std::string, std::string>> more;
        for (const auto &way : ways)
            for (const auto &outcome : named)
            {
                more.push_back(way);
                more.back()[leaf] = outcome;
            }
        ways = std::move(more);
    }
    ASSERT_GT(ways.size(), 1u);
    for (const auto &way : ways)
    {
        const auto runs = graph.runs([&](const auto &e) { return way.at(e.first) == *e.outcome; });
        for (const auto &use : graph.uses)
            EXPECT_EQ(std::count_if(use.frees.begin(), use.frees.end(), [&](const auto &free) { return runs.at(free); }), runs.at(use.reserve) ? 1 : 0)
                << name(use.reserve);
    }
}

TEST(Use, TheRunKeepsWhatStandsAndEachUnitTakesWhatMoves)
{
    const auto &f = twoFills();
    const auto compiled = exec::compile::compile(derived(), f.line, f.reading, f.product);
    EXPECT_TRUE(leaves(compiled, "OccupyLeaf").empty());
    EXPECT_EQ(leaves(compiled, "TakeLeaf").size(), derived().uses.size());
    EXPECT_TRUE(leaves(compiled, "HoldLeaf").empty()) << "every resource of the lab offers to be occupied";
    std::size_t frees = 0, gives = 0;
    for (const auto &use : derived().uses)
    {
        EXPECT_EQ(use.kept, use.role != "PlanarShuttle") << use.role;
        EXPECT_EQ(derived().kept(use.role), use.kept);
        (use.kept ? gives : frees) += use.frees.size();
    }
    EXPECT_GT(frees, 0u);
    EXPECT_EQ(leaves(compiled, "FreeLeaf").size(), frees) << "a unit's shuttle is released once the vial is off it";
    EXPECT_EQ(leaves(compiled, "GiveLeaf").size(), gives) << "a module stays occupied";
    for (const auto &[path, attributes] : compiled.leaves)
    {
        const auto &process = derived().processes.at(path);
        const bool kept = derived().kept(process.binding->role);
        EXPECT_EQ(attributes.at("subjects").find(kept ? "\"task\"" : "\"session\""), std::string::npos)
            << path << ": its calls are made in the session it is occupied for";
        if (attributes.at("ID") == "TakeLeaf")
            EXPECT_EQ(attributes.at("occupant"), kept ? "{session}" : "{task}") << path;
        if (attributes.at("ID") == "GiveLeaf")
        {
            EXPECT_EQ(attributes.at("pre").find("OccupiedBy"), std::string::npos) << path << ": " << attributes.at("pre");
            EXPECT_EQ(attributes.at("post"), "") << path;
        }
    }
    // Loading asks that the shuttle that gets the vial is the unit's own, and that its module is the run's.
    const auto loading = std::find_if(compiled.leaves.begin(), compiled.leaves.end(), [](const auto &l) { return l.first.find("/Loading") != std::string::npos &&
                                                                                                              l.second.at("ID") == "Leaf"; });
    ASSERT_NE(loading, compiled.leaves.end());
    EXPECT_NE(loading->second.at("pre").find("OccupiedBy"), std::string::npos) << loading->second.at("pre");
    EXPECT_NE(loading->second.at("bindings").find("{task}"), std::string::npos) << loading->second.at("bindings");
    EXPECT_NE(loading->second.at("bindings").find("{session}"), std::string::npos) << loading->second.at("bindings");
    // a module is given back once the carrier has left it: it is no longer where the module is (its Location is derived)
    const auto &free = compiled.leaves.at(derived().uses.front().frees.front());
    EXPECT_NE(free.at("pre").find("AbsoluteX"), std::string::npos) << free.at("pre");
}

TEST(Use, TheRunOccupiesWhatItKeepsAtOnceAndAFailedUnitsUseOfItEndsWithoutACall)
{
    const auto &f = twoFills();
    const auto xml = exec::compile::occupies(f.line, f.reading, {AAS + "FillingModule", AAS + "StopperingModule", "urn:offers:nothing"});
    EXPECT_NE(xml.find("Occupy FillingModule"), std::string::npos) << xml;
    EXPECT_NE(xml.find("Occupy StopperingModule"), std::string::npos) << xml;
    EXPECT_NE(xml.find("&quot;session&quot;"), std::string::npos) << xml;
    EXPECT_EQ(xml.find("OccupyLeaf"), std::string::npos) << "it waits for nobody";
    EXPECT_EQ(exec::compile::occupies(f.line, f.reading, {"urn:offers:nothing"}), "");

    const auto compiled = exec::compile::compile(derived(), f.line, f.reading, f.product);
    const auto released = exec::compile::releases(compiled, derived(), {AAS + "FillingModule"});
    EXPECT_NE(released.find("GiveLeaf"), std::string::npos) << released;
    EXPECT_EQ(released.find("FreeLeaf"), std::string::npos) << released;
    EXPECT_EQ(released.find("AbsoluteX"), std::string::npos) << "its shuttle need not have left\n" << released;

    const auto ended = exec::compile::frees(f.line, f.reading, {AAS + "FillingModule"}, "", 1, 250, true);
    EXPECT_NE(ended.find("Release FillingModule"), std::string::npos) << "as the run ends: about no unit";
    EXPECT_EQ(ended.find("HeldBy"), std::string::npos) << ended;
}

TEST(Use, AResourceNothingIsCalledOfIsStillOneUnitsAtATime)
{
    const auto &f = twoFills();
    auto reading = f.reading;
    const auto claims = [](const auto &c)
    { return c.aas == AAS + "FillingModule" && (c.meaning == exec::scheduling::OCCUPYING || c.meaning == exec::scheduling::RELEASING); };
    std::erase_if(reading.capabilities, claims);
    const auto eligible = exec::compile::eligibleInstances(f.bare, f.line, reading);
    const auto graph = exec::use::withUses(f.bare, reading, eligible);
    EXPECT_EQ(uses(graph, "FillingModule"), uses(derived(), "FillingModule"));
    const auto compiled = exec::compile::compile(graph, f.line, reading, f.product);
    EXPECT_EQ(leaves(compiled, "HoldLeaf").size(), 2u);
    ASSERT_FALSE(leaves(compiled, "GiveLeaf").empty());
    for (const auto &[path, attributes] : compiled.leaves)
        if (attributes.at("ID") == "GiveLeaf" && attributes.at("resource") == AAS + "FillingModule")
            EXPECT_NE(attributes.at("pre").find("AbsoluteX"), std::string::npos) << path << ": what was there is gone";
    // its other leaves do not ask what it cannot show
    for (const auto &[path, attributes] : compiled.leaves)
        if (attributes.at("resource") == AAS + "FillingModule")
            EXPECT_EQ(attributes.at("invariant").find("OccupiedBy"), std::string::npos) << path;
}

TEST(Use, TheScheduleKeepsUnitsApartAndGoesInBetweenTwoVisits)
{
    const auto &f = twoFills();
    const auto &graph = derived();
    auto problem = exec::scheduling::problem(graph, f.line, f.reading, f.eligible, {"urn:t:1", "urn:t:2", "urn:t:3"});
    problem.time_limit = 5.0;
    const auto found = schedule::solve(problem);
    ASSERT_TRUE(found.solved()) << found.status;
    for (const auto &[instance, spans] : found.order)
        for (std::size_t i = 1; i < spans.size(); ++i)
            EXPECT_LE(spans[i - 1].end, spans[i].start) << instance;
    EXPECT_EQ(found.order.at(AAS + "FillingModule").size(), 6u) << "two visits of each unit";
    const auto turns = exec::scheduling::turns(found, problem);
    EXPECT_EQ(turns.at(AAS + "FillingModule").size(), 6u) << "a turn for each visit";
}
