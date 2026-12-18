// The scheduler's problem of an order (exec/scheduling.h, plan 4.14 step 8): the lab's planned order on its line
// (tests/fixtures/line_envs.json, three shuttles), the graph on the path the scheduler assumes, the roles onto the
// eligible instances, and each unit's tree compiled with the instances the schedule gives it.
#include "exec/compile.h"
#include "exec/scheduling.h"

#include <gtest/gtest.h>

#include <fstream>

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";

    nlohmann::json load(const std::string &name)
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/" + name);
        return nlohmann::json::parse(in);
    }

    struct Fixture
    {
        exec::reading::Environment process, line;
        exec::graph::Graph graph;
        exec::reading::Reading reading;
        exec::compile::ProcessInformation info;
    };

    const Fixture &fixture()
    {
        static const Fixture found = []
        {
            Fixture f;
            auto process = nlohmann::json::array(), line = nlohmann::json::array();
            for (const auto &env : load("line_envs.json"))
                (env["assetAdministrationShells"][0]["assetInformation"].value("assetType", "") ==
                         "https://smartproductionlab.aau.dk/Process"
                     ? process
                     : line)
                    .push_back(env);
            f.process = exec::reading::Environment::fromEnvironments(process);
            f.line = exec::reading::Environment::fromEnvironments(line);
            for (const auto &sm : f.process.submodels())
                if (sm.value("idShort", "") == "ProcessStructure")
                    f.graph = exec::graph::readGraph(sm, f.process.shells()[0]["id"]);
            f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
            f.info = exec::compile::processInformation(f.process);
            return f;
        }();
        return found;
    }

    std::string last(const std::string &path) { return path.substr(path.rfind('/') + 1); }
}

TEST(Scheduling, AssumesTheOutcomeWhoseBranchRejectsNothing)
{
    const auto &f = fixture();
    const auto assumed = exec::scheduling::assumedOutcomes(f.graph);
    ASSERT_FALSE(assumed.empty());
    for (const auto &[leaf, outcome] : assumed)
        EXPECT_TRUE(outcome == LAB + "InTolerance" || outcome == LAB + "Passed") << leaf << " " << outcome;
    for (const auto &path : exec::scheduling::assumedLeaves(f.graph))
        EXPECT_NE(f.graph.processes.at(path).capability, exec::scheduling::REJECTING) << path;
}

TEST(Scheduling, EveryShuttleMayFillTheShuttleRole)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    std::size_t shuttles = 0;
    for (const auto &[role, instances] : eligible)
        if (role.find("Shuttle") != std::string::npos)
            shuttles = instances.size();
    EXPECT_EQ(shuttles, 3u);
}

TEST(Scheduling, TheProblemHasASpanPerOccupyingAndNominalDurations)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto problem = exec::scheduling::problem(f.graph, f.reading, eligible, {"urn:task:1", "urn:task:2"});
    ASSERT_EQ(problem.processes.size(), 1u);
    const auto &process = problem.processes[0];
    std::size_t occupyings = 0;
    for (const auto &leaf : process.leaves)
    {
        if (f.graph.processes.at(leaf.path).capability == exec::scheduling::OCCUPYING)
            ++occupyings;
        if (last(leaf.path).rfind("MoveToPosition", 0) == 0)
            EXPECT_EQ(leaf.duration, 3000) << leaf.path; // the shuttle's MoveToPosition: 3.0 s nominal
    }
    EXPECT_GT(occupyings, 0u);
    EXPECT_EQ(process.spans.size(), occupyings);
    EXPECT_EQ(problem.units.size(), 2u);
}

TEST(Scheduling, UnitsGetShuttlesOfTheirOwnAndTreesWithThem)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    auto problem = exec::scheduling::problem(f.graph, f.reading, eligible, {"urn:task:1", "urn:task:2", "urn:task:3"});
    problem.time_limit = 5.0;
    const auto found = schedule::solve(problem);
    ASSERT_TRUE(found.solved()) << found.status;
    std::string role;
    for (const auto &[name, instances] : eligible)
        if (instances.size() > 1)
            role = name;
    ASSERT_FALSE(role.empty());
    std::set<std::string> shuttles;
    for (const auto &task : {"urn:task:1", "urn:task:2", "urn:task:3"})
        shuttles.insert(found.assignments.at(task).at(role));
    EXPECT_GT(shuttles.size(), 1u); // the units run on more than one shuttle
    EXPECT_GT(found.n.value_or(0), 1);
    // each unit's tree names its own shuttle, and the ledger orders every instance's tasks
    const auto &assigned = found.assignments.at("urn:task:2");
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product, assigned);
    EXPECT_EQ(compiled.roles.at(role), assigned.at(role));
    EXPECT_NE(compiled.xml.find(assigned.at(role)), std::string::npos);
    const auto turns = exec::scheduling::turns(found);
    ASSERT_TRUE(turns.count(assigned.at(role)));
    for (const auto &[instance, tasks] : turns)
        EXPECT_EQ(std::set<std::string>(tasks.begin(), tasks.end()).size(), tasks.size()) << instance;
}

TEST(Scheduling, AnAssignedInstanceThatCannotFillItsRoleIsRefused)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto &[role, _] = *eligible.begin();
    EXPECT_THROW(exec::compile::compile(f.graph, f.line, f.reading, f.info.product, {{role, "urn:not-on-the-line"}}),
                 exec::compile::Refused);
}
