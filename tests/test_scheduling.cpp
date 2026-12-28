// The scheduler's problem of an order (exec/scheduling.h, plan 4.14 step 8): the lab's planned order on its line
// (tests/fixtures/line_envs.json, three shuttles), the graph on the path the scheduler assumes, the roles onto the
// eligible instances, and each unit's tree compiled with the instances the schedule gives it.
#include "bt/turns.h"
#include "exec/agenda.h"
#include "exec/compile.h"
#include "exec/scheduling.h"
#include "exec/use.h"

#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <functional>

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
                if (sm.value("idShort", "") == "ProcessStructures")
                    f.graph = exec::graph::readGraph(sm, f.process.shells()[0]["id"]);
            f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
            f.info = exec::compile::processInformation(f.process);
            return f;
        }();
        return found;
    }

    std::string last(const std::string &path) { return path.substr(path.rfind('/') + 1); }

    /// The fixture's line with the claim of the first place before the way there, as the planner orders it now (D59 (3)):
    /// a unit starts with two claims, one after the other.
    const Fixture &claimsFirst()
    {
        static const Fixture found = []
        {
            Fixture f = fixture();
            for (auto &edge : f.graph.edges) // carrier -> move -> place  becomes  carrier -> place -> move
            {
                const auto first = last(edge.first), second = last(edge.second);
                if (first == "MoveToPosition" && second == "Occupying_LoadingModule")
                    std::swap(edge.first, edge.second);
                else if (first == "Occupying_PlanarShuttle1" && second == "MoveToPosition")
                    edge.second = edge.second.substr(0, edge.second.rfind('/') + 1) + "Occupying_LoadingModule";
                else if (first == "Occupying_LoadingModule" && second == "Loading")
                    edge.first = edge.first.substr(0, edge.first.rfind('/') + 1) + "MoveToPosition";
            }
            return f;
        }();
        return found;
    }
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

TEST(Scheduling, TheExpectedOutcomeIsAssumedWhateverItIsCalledAndWhereItsBranchLeads)
{
    exec::graph::Graph graph; // both steps' other outcome leads to one Rejecting, as a graph may join them (Join Any)
    for (const std::string name : {"Filling", "Inspection", "Unloading", "Rejecting"})
        graph.processes[name] = {name, name, LAB + name, std::nullopt, std::nullopt, std::nullopt};
    graph.edges = {{"a", "Filling", "Inspection", LAB + "WithinTolerance", std::nullopt},
                   {"b", "Filling", "Rejecting", LAB + "OutOfTolerance", std::nullopt},
                   {"c", "Inspection", "Unloading", LAB + "Passed", std::nullopt},
                   {"d", "Inspection", "Rejecting", LAB + "Failed", std::nullopt}};
    const auto offering = [](const std::string &aas, const std::string &meaning, const std::string &expected)
    {
        exec::reading::Term one;
        one.kind = exec::reading::Term::Kind::OneOf;
        for (const std::string outcome : {"OutOfTolerance", "WithinTolerance"})
            one.outcomes.push_back({outcome, LAB + outcome, {}, outcome == expected});
        exec::reading::Capability capability;
        capability.aas = aas;
        capability.meaning = LAB + meaning;
        capability.end = {one};
        return capability;
    };
    using Leaves = std::set<std::string>;
    using exec::scheduling::Outcomes;
    const auto expected = [&](std::vector<exec::reading::Capability> capabilities)
    { return exec::scheduling::expectedOutcomes(graph, {std::move(capabilities), {}}); };

    // Where none says it the shared Rejecting tells nothing and the first by name is taken: every unit planned rejected.
    EXPECT_EQ(expected({offering("urn:a", "Filling", "")}), Outcomes{});
    EXPECT_EQ(exec::scheduling::assumedLeaves(graph), (Leaves{"Filling", "Rejecting"}));

    const auto said = expected({offering("urn:a", "Filling", "WithinTolerance"), offering("urn:b", "Filling", "")});
    EXPECT_EQ(said, (Outcomes{{"Filling", LAB + "WithinTolerance"}}));
    EXPECT_EQ(exec::scheduling::assumedLeaves(graph, {}, said), (Leaves{"Filling", "Inspection", "Unloading"}));
    EXPECT_EQ(exec::scheduling::assumedLeaves(graph, {{"Filling", LAB + "OutOfTolerance"}}, said), (Leaves{"Filling", "Rejecting"}))
        << "what a unit's own step answered comes first";

    EXPECT_EQ(expected({offering("urn:a", "Filling", "WithinTolerance"), offering("urn:b", "Filling", "OutOfTolerance")}), Outcomes{})
        << "two that say different ones say none";
}

TEST(Scheduling, TheExpectedOutcomeIsReadFromTheLinesAASs)
{
    // The line's AASs with Failed qualified as an Inspection's expected outcome: against what the branches would tell.
    const auto &f = fixture();
    EXPECT_TRUE(exec::scheduling::expectedOutcomes(f.graph, f.reading).empty()) << "the fixture is of before the qualifier";
    std::size_t qualified = 0;
    const std::function<void(nlohmann::json &)> qualify = [&](nlohmann::json &element)
    {
        if (element.is_object() && element.value("idShort", "") == "Failed" &&
            exec::reading::semanticId(element) == "https://smartproductionlab.aau.dk/execution/OneOf/Outcome/1/0")
        {
            element["qualifiers"] = {{{"type", "ExpectedOutcome"}, {"valueType", "xs:boolean"}, {"value", "true"},
                                      {"semanticId", {{"type", "ExternalReference"}, {"keys", {{{"type", "GlobalReference"},
                                          {"value", "https://smartproductionlab.aau.dk/execution/ExpectedOutcome/1/0"}}}}}}}};
            ++qualified;
        }
        if (element.is_structured())
            for (auto &child : element)
                qualify(child);
    };
    auto line = nlohmann::json::array();
    for (auto env : load("line_envs.json"))
        if (env["assetAdministrationShells"][0]["assetInformation"].value("assetType", "") != "https://smartproductionlab.aau.dk/Process")
        {
            qualify(env);
            line.push_back(std::move(env));
        }
    ASSERT_GT(qualified, 0u);
    const auto environment = exec::reading::Environment::fromEnvironments(line);
    const auto reading = exec::reading::read(environment, {LAB + "Free", LAB + "Location"});
    const auto expected = exec::scheduling::expectedOutcomes(f.graph, reading);
    ASSERT_FALSE(expected.empty());
    for (const auto &[leaf, outcome] : expected)
    {
        EXPECT_EQ(f.graph.processes.at(leaf).capability, LAB + "Inspection");
        EXPECT_EQ(outcome, LAB + "Failed");
    }
    const auto problem = exec::scheduling::problem(f.graph, environment, reading,
                                                   exec::compile::eligibleInstances(f.graph, environment, reading), {"urn:task:1"});
    std::size_t taken = 0;
    for (const auto &[leaf, outcome] : problem.processes.at(0).assumed)
        taken += expected.count(leaf) && outcome == LAB + "Failed";
    EXPECT_EQ(taken, expected.size()) << "the problem is of the path the capability says";
}

TEST(Scheduling, AfterOneFailedInspectionOfTwoOnlyTheRejectionIsPlanned)
{
    exec::graph::Graph graph;
    for (const auto &[name, capability, join] : {std::tuple{"Top", "Inspection", ""}, {"Side", "Inspection", ""},
                                                 {"Unload", "Unloading", "All"}, {"Reject", "Rejecting", "Any"}, {"Release", "Releasing", ""}})
        graph.processes[name] = {name, name, LAB + capability, std::nullopt, std::nullopt,
                                 *join ? std::optional<std::string>(join) : std::nullopt};
    for (const std::string first : {"Top", "Side"})
    {
        graph.edges.push_back({first + "_Unload", first, "Unload", LAB + "Passed", std::nullopt});
        graph.edges.push_back({first + "_Reject", first, "Reject", LAB + "Failed", std::nullopt});
    }
    graph.edges.push_back({"Unload_Release", "Unload", "Release", std::nullopt, std::nullopt});
    graph.edges.push_back({"Reject_Release", "Reject", "Release", std::nullopt, std::nullopt});
    using Leaves = std::set<std::string>;
    EXPECT_EQ(exec::scheduling::assumedLeaves(graph), (Leaves{"Release", "Side", "Top", "Unload"}));
    EXPECT_EQ(exec::scheduling::assumedLeaves(graph, {{"Side", LAB + "Failed"}}), (Leaves{"Reject", "Release", "Side", "Top"}))
        << "the unloading module is not booked for a unit it will not get";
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

TEST(Scheduling, TheProblemHasASpanPerOccupyingAndDefaultsWithoutPositions)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {"urn:task:1", "urn:task:2"});
    ASSERT_EQ(problem.processes.size(), 1u);
    const auto &process = problem.processes[0];
    std::size_t occupyings = 0;
    for (const auto &leaf : process.leaves)
    {
        if (f.graph.processes.at(leaf.path).capability == exec::scheduling::OCCUPYING)
            ++occupyings;
        if (last(leaf.path).rfind("MoveToPosition", 0) == 0)
            EXPECT_EQ(leaf.duration, exec::scheduling::DEFAULT_DURATION) << leaf.path; // a distance, but no positions
    }
    EXPECT_GT(occupyings, 0u);
    EXPECT_EQ(process.spans.size(), occupyings);
    EXPECT_EQ(problem.units.size(), 2u);
}

TEST(Scheduling, UnitsGetShuttlesOfTheirOwnAndTreesWithThem)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {"urn:task:1", "urn:task:2", "urn:task:3"});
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

TEST(Scheduling, TheSolveAndEachPlannedLeafAreTraced)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const std::vector<std::string> tasks{"urn:task:1", "urn:task:2"};
    auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, tasks);
    problem.time_limit = 5.0;
    const auto found = schedule::solve(problem);
    ASSERT_TRUE(found.solved()) << found.status;

    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    tracer.setRun({f.graph.aas, "run-1", "production", "bt:test", "urn:batch:1"});
    const auto origin = trace::Clock::now();
    const auto id = exec::scheduling::record(tracer, f.graph, problem, found, origin, origin, "start");
    ASSERT_FALSE(id.empty());

    const auto points = sink->points();
    std::vector<trace::Point> solves, planned;
    for (const auto &p : points)
        (p.measurement == "exec_solve" ? solves : planned).push_back(p);
    ASSERT_EQ(solves.size(), 1u);
    const auto &solve = solves[0];
    EXPECT_EQ(solve.tags.at("trigger"), "start");
    EXPECT_EQ(solve.tags.at("batch"), "urn:batch:1"); // the run's tags, as every span of the run
    EXPECT_EQ(std::get<std::string>(solve.fields.at("span_id")), id);
    EXPECT_EQ(std::get<std::string>(solve.fields.at("status")), found.status);
    EXPECT_EQ(std::get<long long>(solve.fields.at("n")), *found.n);
    const auto inputs = nlohmann::json::parse(std::get<std::string>(solve.fields.at("inputs")));
    EXPECT_EQ(inputs["leaves"].size(), problem.processes.front().leaves.size());
    EXPECT_EQ(inputs["instances"].size(), problem.instances.size());

    // one planned span per (task, leaf), named as the compiled tree's Steps name their nodes, at origin + start
    ASSERT_EQ(planned.size(), found.planned.size());
    std::set<std::string> names;
    for (const auto &[path, process] : f.graph.processes)
        names.insert(process.name);
    for (std::size_t i = 0; i < planned.size(); ++i)
    {
        const auto &p = planned[i];
        const auto &s = found.planned[i];
        EXPECT_EQ(p.measurement, "exec_planned");
        EXPECT_EQ(p.tags.at("task"), s.task);
        EXPECT_TRUE(names.count(p.tags.at("node"))) << p.tags.at("node");
        EXPECT_EQ(p.time, origin + std::chrono::milliseconds(s.start));
        EXPECT_EQ(std::get<std::string>(p.fields.at("parent_id")), id);
        EXPECT_EQ(std::get<std::string>(p.fields.at("reason")), s.reason);
        EXPECT_FALSE(s.reason.empty());
        if (s.instance)
            EXPECT_EQ(p.tags.at("resource"), *s.instance);
    }
}

TEST(Scheduling, AnAssignedInstanceThatCannotFillItsRoleIsRefused)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto &[role, _] = *eligible.begin();
    EXPECT_THROW(exec::compile::compile(f.graph, f.line, f.reading, f.info.product, {{role, "urn:not-on-the-line"}}),
                 exec::compile::Refused);
}

namespace
{
    /// The lab's state store on 18 Dec: the places' and the shuttles' absolute X and Y (mm), none of them turned.
    exec::scheduling::Positions labPositions()
    {
        const std::string aas = "https://smartproductionlab.aau.dk/aas/";
        const auto point = [&](const std::string &module, const std::string &name)
        { return aas + module + "/submodels/Variables#Measurements.Coordinates." + name; };
        const auto at = [&](double x, double y)
        { return std::map<std::string, double>{{LAB + "AbsoluteX", x}, {LAB + "AbsoluteY", y}, {LAB + "AbsoluteYaw", 0}}; };
        return {{point("LoadingModule", "Process"), at(120, 120)}, {point("FillingModule", "Fill"), at(60, 600)},
                {point("StopperingModule", "Process"), at(120, 900)}, {point("CappingModule", "Process"), at(600, 900)},
                {point("InspectionModule", "Process"), at(660, 600)}, {point("UnloadingModule", "Process"), at(600, 120)},
                {aas + "PlanarShuttle1", at(540, 60)}, {aas + "PlanarShuttle2", at(420, 60)},
                {aas + "PlanarShuttle3", at(600, 900)}};
    }

    /// The shuttle's MoveToPosition Duration (D60): distance / 500 mm/s + 500 / 2000 s + 0.5 s, in ms.
    long long travel(double dx, double dy) { return std::llround((std::hypot(dx, dy) / 500.0 + 0.25 + 0.5) * 1000.0); }
}

TEST(Scheduling, AsksTheStoreForThePositionsTheDurationsRead)
{
    const auto &f = fixture();
    const auto asked = exec::scheduling::positionVariables(f.graph, f.reading);
    EXPECT_TRUE(asked.count(LAB + "AbsoluteX") && asked.count(LAB + "AbsoluteY")) << asked.size();
    auto reading = f.reading;
    for (auto &capability : reading.capabilities)
        capability.duration_formula.reset();
    EXPECT_TRUE(exec::scheduling::positionVariables(f.graph, reading).empty());
}

TEST(Scheduling, AMoveTakesItsDistanceFromWhereTheLeafBeforeLeftTheShuttle)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {"urn:task:1"}, labPositions());
    std::map<std::string, long long> moves; // the move's target module -> its duration
    for (const auto &leaf : problem.processes[0].leaves)
        if (leaf.capability == LAB + "Transporting")
        {
            const auto &binding = *f.graph.processes.at(leaf.path).binding;
            moves[binding.subjects.at(1).role] = leaf.duration;
            EXPECT_TRUE(leaf.durations.empty()) << leaf.path << ": the shuttles move alike";
        }
    EXPECT_EQ(moves.at("LoadingModule"), travel(480, 0)) << "the first: from Unloading, where the unit before left it";
    EXPECT_EQ(moves.at("FillingModule"), travel(60, 480));
    EXPECT_EQ(moves.at("StopperingModule"), travel(60, 300));
    EXPECT_EQ(moves.at("UnloadingModule"), travel(60, 480));
    // each shuttle's first trip is from where it stands, nearer or farther than Unloading
    const std::string aas = "https://smartproductionlab.aau.dk/aas/";
    for (const auto &leaf : problem.processes[0].leaves)
        if (leaf.capability == LAB + "Transporting" && f.graph.processes.at(leaf.path).binding->subjects.at(1).role == "LoadingModule")
            EXPECT_EQ(leaf.first, (std::map<std::string, long long>{{aas + "PlanarShuttle1", travel(420, 60)},
                                                                    {aas + "PlanarShuttle2", travel(300, 60)},
                                                                    {aas + "PlanarShuttle3", travel(480, 780)}}));
        else
            EXPECT_TRUE(leaf.first.empty()) << leaf.path;
}

TEST(Scheduling, ATurnTakesItsTimeTheShorterWayRound)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    auto positions = labPositions();
    for (auto &[id, at] : positions) // each module's own heading; the shuttles stand at 0
        for (const auto &[module, yaw] : std::map<std::string, double>{{"LoadingModule", -90}, {"FillingModule", 180}, {"StopperingModule", 90}})
            if (id.find("/" + module + "/") != std::string::npos)
                at[LAB + "AbsoluteYaw"] = yaw;
    const auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {"urn:task:1"}, positions);
    std::map<std::string, long long> moves;
    for (const auto &leaf : problem.processes[0].leaves)
        if (leaf.capability == LAB + "Transporting")
            moves[f.graph.processes.at(leaf.path).binding->subjects.at(1).role] = leaf.duration;
    const double quarter = 90.0 / 110.0 * 1000.0; // ms at 110 deg/s
    EXPECT_NEAR(static_cast<double>(moves.at("FillingModule") - travel(60, 480)), quarter, 1.0) << "from -90 to 180: a quarter, not three";
    EXPECT_NEAR(static_cast<double>(moves.at("StopperingModule") - travel(60, 300)), quarter, 1.0);
}

TEST(Scheduling, TheInstanceStandingNearestGoesFirst)
{
    const auto &f = fixture();
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    for (const std::string near : {"PlanarShuttle1", "PlanarShuttle2", "PlanarShuttle3"})
    {
        const std::string id = "https://smartproductionlab.aau.dk/aas/" + near;
        auto positions = labPositions();
        positions[id] = {{LAB + "AbsoluteX", 60}, {LAB + "AbsoluteY", 60}, {LAB + "AbsoluteYaw", 0}};
        auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {"urn:t:1", "urn:t:2", "urn:t:3"}, positions);
        const auto s = schedule::solve(problem);
        ASSERT_TRUE(s.solved());
        const auto &loading = s.order.at("https://smartproductionlab.aau.dk/aas/LoadingModule");
        EXPECT_EQ(s.assignments.at(loading.front().task).at("PlanarShuttle"), id);
    }
}

namespace
{
    /// The lab's line with LearnedVariables in the Variables of each shuttle (a learned Speed and a residual for the move)
    /// and on the loading module (its Loading), as modlearn writes it (spec 17.11).
    exec::reading::Environment learnedLine(const std::string &fitted_to_suffix, long count)
    {
        const auto &f = fixture();
        const auto element = [](const std::string &id_short, const std::string &value, const std::string &type = "xs:string")
        { return nlohmann::json{{"idShort", id_short}, {"modelType", "Property"}, {"valueType", type}, {"value", value}}; };
        const auto reference = [](const std::string &id_short, const nlohmann::json &keys)
        { return nlohmann::json{{"idShort", id_short}, {"modelType", "ReferenceElement"}, {"value", {{"type", "ModelReference"}, {"keys", keys}}}}; };
        const auto durationKeys = [](const exec::reading::Capability &c)
        {
            nlohmann::json keys = nlohmann::json::array({{{"type", "Submodel"}, {"value", c.aas + "/submodels/CapabilityDescription"}}});
            std::string rest = c.path.substr(c.path.find('/') + 1) + "/CapabilityRelations/Duration";
            for (std::size_t at = 0; at != std::string::npos;)
            {
                const auto next = rest.find('/', at);
                keys.push_back({{"type", "SubmodelElementCollection"}, {"value", rest.substr(at, next - at)}});
                at = next == std::string::npos ? next : next + 1;
            }
            return keys;
        };
        std::map<std::string, nlohmann::json> learned; // aas -> its LearnedVariables entries
        for (const auto &c : f.reading.capabilities)
        {
            if (c.meaning == LAB + "Transporting" && c.duration_formula)
            {
                nlohmann::json speed;
                for (const auto &child : exec::reading::children(*c.duration_formula))
                    if (child.value("idShort", "") == "Arguments")
                        for (const auto &argument : exec::reading::children(child))
                        {
                            const auto &keys = argument["second"]["keys"];
                            if (keys.back().value("value", "") == "Value" && keys[keys.size() - 2].value("value", "") == "Speed")
                                speed = keys;
                        }
                learned[c.aas].push_back({{"idShort", "MoveToPosition"}, {"modelType", "SubmodelElementCollection"}, {"value", {
                    reference("Duration", durationKeys(c)), element("Residual", "Difference"),
                    element("FittedTo", c.duration_signature + fitted_to_suffix),
                    {{"idShort", "Parameters"}, {"modelType", "SubmodelElementList"}, {"value", {{{"modelType", "SubmodelElementCollection"}, {"value", {
                        reference("Replaces", speed), element("Value", "400.0", "xs:double")}}}}}},
                    {{"idShort", "Quantiles"}, {"modelType", "SubmodelElementCollection"}, {"value", {element("P50", "0.1", "xs:double")}}},
                    element("Count", std::to_string(count), "xs:int")}}});
            }
            if (c.meaning == LAB + "Loading")
                learned[c.aas].push_back({{"idShort", "Loading"}, {"modelType", "SubmodelElementCollection"}, {"value", {
                    reference("Duration", durationKeys(c)), element("Residual", "Duration"),
                    {{"idShort", "Quantiles"}, {"modelType", "SubmodelElementCollection"}, {"value", {element("P50", "2.05", "xs:double")}}},
                    element("Count", std::to_string(count), "xs:int")}}});
        }
        auto envs = nlohmann::json::array();
        for (auto env : load("line_envs.json"))
        {
            auto &shell = env["assetAdministrationShells"][0];
            if (const auto it = learned.find(shell.value("id", "")); it != learned.end())
            {
                const auto global = [](const char *value)
                { return nlohmann::json{{"type", "ExternalReference"}, {"keys", {{{"type", "GlobalReference"}, {"value", value}}}}}; };
                const nlohmann::json group = {{"idShort", "LearnedVariables"}, {"modelType", "SubmodelElementCollection"},
                                              {"semanticId", global(exec::reading::LEARNED_VARIABLES)}, {"value", it->second}};
                bool placed = false;
                for (auto &sm : env["submodels"])
                    if (sm.value("idShort", "") == "Variables")
                        sm["submodelElements"].push_back(group), placed = true;
                if (!placed)
                {
                    const std::string id = it->first + "/submodels/Variables";
                    env["submodels"].push_back({{"id", id}, {"idShort", "Variables"}, {"modelType", "Submodel"},
                                                {"semanticId", global(exec::reading::VARIABLES)}, {"submodelElements", {group}}});
                    shell["submodels"].push_back({{"type", "ModelReference"}, {"keys", {{{"type", "Submodel"}, {"value", id}}}}});
                }
            }
            if (env["assetAdministrationShells"][0]["assetInformation"].value("assetType", "") != "https://smartproductionlab.aau.dk/Process")
                envs.push_back(env);
        }
        return exec::reading::Environment::fromEnvironments(envs);
    }

    std::map<std::string, long long> moveDurations(const schedule::Problem &problem)
    {
        std::map<std::string, long long> moves;
        for (const auto &leaf : problem.processes[0].leaves)
            if (leaf.capability == LAB + "Transporting")
                moves[fixture().graph.processes.at(leaf.path).binding->subjects.at(1).role] = leaf.duration;
        return moves;
    }
}

// An order's Eligibility (plan D76) says which instances may fill each role: only those, and every role said.
TEST(Scheduling, AnOrderSaysWhichInstancesMayFillARole)
{
    const auto &f = fixture();
    const auto able = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto shuttles = std::find_if(able.begin(), able.end(), [](const auto &r) { return r.second.size() > 1; });
    ASSERT_NE(shuttles, able.end());

    auto roles = nlohmann::json::array();
    for (const auto &[role, instances] : able)
    {
        auto listed = nlohmann::json::array();
        for (const auto &instance : instances)
            if (role != shuttles->first || instance != instances.front())
                listed.push_back({{"modelType", "ReferenceElement"},
                                  {"value", {{"type", "ModelReference"},
                                             {"keys", nlohmann::json::array({{{"type", "AssetAdministrationShell"}, {"value", instance}}})}}}});
        roles.push_back({{"modelType", "SubmodelElementCollection"},
                         {"value", {{{"idShort", "Role"}, {"value", role}}, {{"idShort", "Instances"}, {"value", listed}}}}});
    }
    const nlohmann::json submodel = {{"idShort", "Eligibility"},
                                     {"submodelElements", {{{"idShort", "Steps"}, {"value", nlohmann::json::array()}},
                                                           {{"idShort", "Roles"}, {"value", roles}}}}};
    auto declared = exec::compile::declaredInstances(submodel);
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading, declared);
    for (const auto &[role, instances] : able)
        if (role == shuttles->first)
            EXPECT_EQ(eligible.at(role), std::vector<std::string>(instances.begin() + 1, instances.end()));
        else
            EXPECT_EQ(eligible.at(role), instances);

    // The tree compiled without a schedule keeps to them too.
    EXPECT_EQ(exec::compile::compile(f.graph, f.line, f.reading, f.info.product, {}, declared).roles.at(shuttles->first),
              shuttles->second.at(1));

    declared.at(shuttles->first) = {"https://smartproductionlab.aau.dk/aas/NotOnTheLine"};
    EXPECT_TRUE(exec::compile::eligibleInstances(f.graph, f.line, f.reading, declared).at(shuttles->first).empty());
    declared.erase(shuttles->first);
    EXPECT_THROW(exec::compile::eligibleInstances(f.graph, f.line, f.reading, declared), exec::compile::Refused);
    EXPECT_THROW(exec::compile::declaredInstances({{"submodelElements", nlohmann::json::array()}}), exec::compile::Refused);
}

TEST(Scheduling, LearnedDurationsReplaceTheAuthoredWhereEnoughRunsStandBehindThemAndTheFormulaIsStillTheirs)
{
    const auto &f = fixture();
    const auto line = learnedLine("", 10);
    const auto reading = exec::reading::read(line, {LAB + "Free", LAB + "Location"});
    const auto eligible = exec::compile::eligibleInstances(f.graph, line, reading);
    const auto problem = exec::scheduling::problem(f.graph, line, reading, eligible, {"urn:task:1"}, labPositions());
    // the move: the learned Speed (400 mm/s) in the authored Formula, Acceleration and CallOverhead as authored, plus
    // the residual's median (0.1 s)
    EXPECT_EQ(moveDurations(problem).at("FillingModule"),
              std::llround((std::hypot(60.0, 480.0) / 400.0 + 400.0 / 2000.0 + 0.5 + 0.1) * 1000.0));
    bool loading = false;
    for (const auto &leaf : problem.processes[0].leaves)
        if (leaf.capability == LAB + "Loading")
        {
            loading = true;
            EXPECT_EQ(leaf.duration, 2050);
            EXPECT_TRUE(problem.learned.count(leaf.path)) << "the solve says it took a learned duration";
        }
    EXPECT_TRUE(loading);

    // fitted to another Formula, or on too few runs: the authored durations stand
    for (const auto &[suffix, count] : std::vector<std::pair<std::string, long>>{{" + 1", 10}, {"", 3}})
    {
        const auto other = learnedLine(suffix, count);
        const auto r = exec::reading::read(other, {LAB + "Free", LAB + "Location"});
        const auto p = exec::scheduling::problem(f.graph, other, r, exec::compile::eligibleInstances(f.graph, other, r),
                                                 {"urn:task:1"}, labPositions());
        EXPECT_EQ(moveDurations(p).at("FillingModule"), travel(60, 480)) << suffix << " " << count;
    }
}

TEST(Scheduling, AProcessTakesAsLongAsTheCapabilityItWasPlannedWithWhereTwoHaveOneMeaning)
{
    const auto &f = fixture();
    auto reading = f.reading;
    std::vector<exec::reading::Capability> others; // listed first, of the same meaning, much longer
    for (const auto &c : f.reading.capabilities)
        if (c.meaning == LAB + "Loading")
        {
            others.push_back(c);
            others.back().path += "InMaintenance";
            others.back().duration = 99.0;
        }
    ASSERT_FALSE(others.empty());
    reading.capabilities.insert(reading.capabilities.begin(), others.begin(), others.end());
    const auto eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    const auto loading = [&](const exec::reading::Reading &r)
    {
        for (const auto &leaf : exec::scheduling::problem(f.graph, f.line, r, eligible, {"urn:task:1"}, labPositions()).processes[0].leaves)
            if (leaf.capability == LAB + "Loading")
                return leaf.duration;
        return schedule::Time{-1};
    };
    EXPECT_EQ(loading(reading), loading(f.reading));
    EXPECT_NE(loading(reading), 99000);
}

// ── Rescheduling (D67): the order run through on the line's graph, its schedule solved again as things happen ──

namespace
{
    using exec::scheduling::Running;

    /// The compiled tree's own node names: what the traces of running units hold.
    std::map<std::string, std::string> stepsOf(const Fixture &f)
    {
        std::map<std::string, std::string> found;
        for (const auto &[path, attributes] : exec::compile::compile(f.graph, f.line, f.reading, f.info.product).leaves)
            found[path] = attributes.at("node");
        return found;
    }

    /// Runs units on the graph as the controller's trees do (each leaf once its predecessors on the branch taken have
    /// run, an Occupying at its turn and once the instance is free), 100 ms a step, with the controller's own functions
    /// for admission, triggers and the remaining problem. Knows roles and leaves only, not what they are.
    struct Line
    {
        explicit Line(const Fixture &of = fixture()) : f(of) {}

        const Fixture &f;
        std::map<std::string, std::vector<std::string>> eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
        exec::scheduling::Positions positions = labPositions();
        std::map<std::string, std::string> steps = stepsOf(f); // leaf -> the node its Step has in the trace
        std::map<std::string, std::string> answers;        // "<task> <node>" -> the outcome it answers
        std::map<std::string, double> slower;              // "<task> <node>" -> how many times its planned duration
        std::string fails;                                 // "<task> <node>" that fails; the instances its unit holds are out
        std::set<std::string> out;                         // instances taken out
        std::vector<std::string> triggers, finished, failed;
        schedule::Time solving = 0;                        // how long a solve takes, the line going on meanwhile
        std::size_t window = 0;                            // how many units to come one schedule plans; 0: all
        std::size_t widest = 0;                            // the most one did
        bool keeps = true;                                 // whether the next unit is kept, and admitted meanwhile (D72)
        std::size_t kept_admitted = 0;                     // those admitted while it was solved
        std::function<void(Line &)> shuffle;               // what stands where before a unit starts; set: it takes the soonest
        std::size_t exchanged = 0;                         // those that started on another instance than scheduled (D78)
        schedule::Time waited = 0;                         // the longest a unit held one opening claim without the next
        std::size_t ahead = 0;                             // the leaves begun while their place still served another unit (D82)
        std::size_t most_ahead = 0;                        // the most of them at once for one place
        std::map<std::string, std::map<std::string, std::string>> instances; // task -> role -> instance, as admitted
        std::map<std::string, schedule::Time> admitted_at;
        std::map<std::string, schedule::Time> begun;       // "<task> <node>" -> how long it takes
        schedule::Schedule schedule;
        bt_nodes::TurnLedger turns;
        std::vector<Running> running;
        std::vector<std::string> pending;
        std::set<std::string> noticed;
        schedule::Time now = 0;
        struct Answer
        {
            std::string trigger;
            schedule::Problem problem;
            schedule::Schedule schedule;
            schedule::Time at; // when it is there
        };
        std::optional<Answer> answer;
        std::vector<std::string> kept;
        std::string wanted; // while one is solved

        const exec::scheduling::Ran *ran(const Running &unit, const std::string &path) const
        {
            for (const auto &r : unit.ran)
                if (r.node == steps.at(path))
                    return &r;
            return nullptr;
        }

        void solve(const std::string &trigger)
        {
            auto open = eligible;
            for (auto &[_, ids] : open)
                std::erase_if(ids, [&](const std::string &id) { return out.count(id) > 0; });
            for (auto &unit : running)
                unit.passing = turns.passing(unit.task);
            const auto next = exec::scheduling::ahead(pending, window);
            widest = std::max(widest, next.size());
            auto problem = exec::scheduling::remaining(f.graph, f.line, f.reading, open, running, next, positions, now);
            problem.time_limit = 1.0;
            kept.clear();
            if (keeps && solving > 0 && trigger != "start" && trigger != "failure")
                kept = exec::scheduling::nextUp(f.graph, schedule, turns.order(), exec::scheduling::taken(f.graph, running), open,
                                                next);
            exec::scheduling::keep(problem, f.graph, schedule, kept);
            if (trigger != "start")
                for (auto &unit : problem.units)
                    if (std::count(pending.begin(), pending.end(), unit.task) && !std::count(kept.begin(), kept.end(), unit.task))
                        unit.release = now + solving;
            turns.mark();
            auto found = schedule::solve(problem);
            ASSERT_TRUE(found.solved()) << trigger << " at " << now << ": " << found.status
                                        << (found.conflicts.empty() ? "" : " " + found.conflicts.front());
            answer = {trigger, std::move(problem), std::move(found), trigger == "start" ? now : now + solving};
            if (answer->at <= now)
                apply();
        }

        void apply()
        {
            auto [trigger, problem, found, at] = std::move(*answer);
            answer.reset();
            kept.clear();
            ASSERT_TRUE(turns.replace(exec::scheduling::turns(found, problem))) << trigger;
            pending = exec::scheduling::startOrder(found, pending);
            for (const auto &unit : problem.units) // ended while it was solved
                if (std::count(finished.begin(), finished.end(), unit.task) || std::count(failed.begin(), failed.end(), unit.task))
                    turns.drop(unit.task);
            for (const auto &unit : running)
                for (const auto &[role, instance] : unit.assigned)
                    ASSERT_EQ(found.assignments.at(unit.task).at(role), instance) << "a running unit keeps its instances";
            schedule = std::move(found);
            triggers.push_back(trigger);
        }

        void run(std::vector<std::string> tasks)
        {
            pending = std::move(tasks);
            solve("start");
            for (; (!pending.empty() || !running.empty()) && now < 1000000 && !::testing::Test::HasFatalFailure(); now += 100)
            {
                if (answer && now >= answer->at)
                    apply();
                std::string want = answer ? "" : std::exchange(wanted, "");
                const auto taken = [&]
                {
                    for (auto &unit : running)
                        unit.passing = turns.passing(unit.task);
                    return exec::scheduling::taken(f.graph, running);
                };
                while (!pending.empty() && want.empty() && schedule.assignments.count(pending.front()) &&
                       (!answer || (wanted != "failure" && std::count(kept.begin(), kept.end(), pending.front()))) &&
                       (running.empty() || exec::scheduling::mayStart(f.graph, schedule, turns.order(),
                                                                      taken(), pending.front())))
                {
                    const auto task = pending.front();
                    kept_admitted += answer.has_value();
                    if (shuffle && !answer)
                        takeSoonest(task, taken());
                    pending.erase(pending.begin());
                    instances[task] = schedule.assignments.at(task);
                    admitted_at[task] = now;
                    running.push_back({task, instances[task], {}, {}});
                    turns.admit(task);
                }
                for (std::size_t i = 0; i < running.size();)
                {
                    const auto state = tick(running[i]);
                    if (state.empty())
                    {
                        ++i;
                        continue;
                    }
                    if (state == "failed")
                        for (const auto &[instance, task] : exec::scheduling::held(f.graph, running))
                            if (task == running[i].task && eligible.at(roleOf(running[i], instance)).size() > 1)
                                out.insert(instance);
                    (state == "failed" ? failed : finished).push_back(running[i].task);
                    std::vector<schedule::Time> opened;
                    for (const auto &path : exec::scheduling::openingClaims(f.graph))
                        if (const auto *r = ran(running[i], path); r && r->end)
                            opened.push_back(*r->end);
                    if (!opened.empty())
                        waited = std::max(waited, *std::max_element(opened.begin(), opened.end()) -
                                                      *std::min_element(opened.begin(), opened.end()));
                    turns.drop(running[i].task);
                    running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
                    want = state == "failed" ? "failure" : state;
                }
                if (want.empty() && !answer)
                    for (const auto &[why, what] : {std::pair{"outcome", exec::scheduling::unassumed(f.graph, f.reading, schedule, running, noticed)},
                                                    std::pair{"drift", exec::scheduling::late(f.graph, f.reading, schedule, running, now, noticed, 3000)}})
                        if (!what.empty())
                        {
                            noticed.insert(what);
                            want = why;
                        }
                if (want.empty() && !answer && exec::scheduling::runsOut(schedule, pending, window))
                    want = "window";
                if (answer)
                    wanted = want.empty() || wanted == "failure" ? wanted : want;
                else if (!want.empty() && (!pending.empty() || (want != "ended" && !running.empty())))
                    solve(want);
            }
        }

        void takeSoonest(const std::string &task, const std::map<std::string, std::string> &held)
        {
            shuffle(*this);
            const auto present = exec::scheduling::problem(f.graph, f.line, f.reading, eligible, {task}, positions);
            const auto other = exec::scheduling::sooner(present.processes.front(), schedule, turns.order(), eligible, pending, held,
                                                        task, sharedRole());
            if (!other)
                return;
            const auto given = schedule.assignments.at(task).at(sharedRole());
            exec::scheduling::exchange(schedule, pending, given, *other);
            turns.exchange(given, *other);
            ++exchanged;
        }

        static std::string roleOf(const Running &unit, const std::string &instance)
        {
            for (const auto &[role, id] : unit.assigned)
                if (id == instance)
                    return role;
            return "";
        }

        /// "" while the unit runs, else ended or failed.
        std::string tick(Running &unit)
        {
            const auto outcomes = exec::scheduling::outcomesOf(f.graph, f.reading, unit);
            const auto leaves = exec::scheduling::assumedLeaves(f.graph, outcomes);
            for (auto &r : unit.ran)
                if (!r.end)
                {
                    const auto key = unit.task + " " + exec::compile::leafName(r.node);
                    const auto path = std::find_if(f.graph.processes.begin(), f.graph.processes.end(),
                                                   [&](const auto &p) { return steps.at(p.first) == r.node; })->first;
                    const auto &p = f.graph.processes.at(path);
                    if (p.capability == exec::scheduling::OCCUPYING)
                    {
                        const auto &instance = unit.assigned.at(p.binding->role);
                        if (!turns.passing(unit.task).count(instance))
                        {
                            if (!turns.mayOccupy(instance, unit.task))
                                continue;
                            turns.passes(instance, unit.task);
                        }
                        if (exec::scheduling::held(f.graph, running).count(instance))
                            continue;
                        turns.taken(instance, unit.task);
                    }
                    else
                    {
                        if (std::any_of(f.graph.edges.begin(), f.graph.edges.end(), [&](const auto &e)
                                        { return e.second == path && !e.decides() && leaves.count(e.first) &&
                                                 !(ran(unit, e.first) && ran(unit, e.first)->end); }))
                            continue; // it ends no earlier than its place is its own
                        const auto *planned = schedule.at(unit.task, path);
                        // as planned when it began: a schedule made meanwhile plans it as long as it already runs
                        const auto usual = begun.try_emplace(key, planned ? planned->duration : 1000).first->second;
                        const auto takes = usual * (slower.count(key) ? slower.at(key) : 1.0);
                        if (now - r.start < takes)
                            continue;
                        if (fails == key)
                            return "failed";
                    }
                    r.end = now;
                    r.status = "succeeded";
                    for (const auto &[leaf, outcome] : exec::scheduling::assumedOutcomes(f.graph))
                        if (leaf == path)
                            r.outcome = idOf(p.capability, answers.count(key) ? answers.at(key) : outcome);
                }
            bool all = true;
            for (const auto &path : leaves)
            {
                if (const auto *r = ran(unit, path))
                {
                    all = all && r->end.has_value();
                    continue;
                }
                all = false;
                bool ready = true;
                for (const auto &edge : f.graph.edges)
                {
                    if (edge.second != path || !edge.decides() || !leaves.count(edge.first))
                        continue;
                    const auto *r = ran(unit, edge.first);
                    ready = ready && r && (r->end || (edge.relation == exec::graph::Relation::StartToStart && begins(unit, edge.first)));
                }
                if (!ready)
                    continue;
                for (const auto &edge : f.graph.edges)
                    if (edge.second == path && !edge.decides() && !ran(unit, edge.first)->end)
                    {
                        ++ahead;
                        const auto &place = unit.assigned.at(f.graph.processes.at(edge.first).binding->role);
                        std::size_t there = 0;
                        for (const auto &other : running)
                            there += begins(other, edge.first) && turns.passing(other.task).count(place);
                        most_ahead = std::max(most_ahead, there);
                    }
                unit.ran.push_back({steps.at(path), now, std::nullopt, "", ""});
            }
            return all ? "ended" : "";
        }

        /// Whether what waits for the claim's turn may begin: it has come.
        bool begins(const Running &unit, const std::string &claim) const
        {
            const auto &p = f.graph.processes.at(claim);
            return ran(unit, claim) && (p.capability != exec::scheduling::OCCUPYING ||
                                        turns.passing(unit.task).count(unit.assigned.at(p.binding->role)));
        }

        /// What the call answers for an outcome's meaning.
        std::string idOf(const std::string &capability, const std::string &meaning) const
        {
            for (const auto &c : f.reading.capabilities)
                if (c.meaning == capability)
                    for (const auto &t : c.end)
                        for (const auto &o : t.outcomes)
                            if (o.meaning == meaning)
                                return o.id;
            return "";
        }

        /// The role more than one instance can fill.
        std::string sharedRole() const
        {
            for (const auto &[role, ids] : eligible)
                if (ids.size() > 1)
                    return role;
            return "";
        }
    };

    /// claimsFirst's line with six carriers: the first place holds the units up, not the carriers.
    const Fixture &sixCarriers()
    {
        static const Fixture found = []
        {
            Fixture f = claimsFirst();
            auto line = nlohmann::json::array();
            for (const auto &env : load("line_envs.json"))
            {
                const auto &shell = env["assetAdministrationShells"][0];
                if (shell["assetInformation"].value("assetType", "") == "https://smartproductionlab.aau.dk/Process")
                    continue;
                line.push_back(env);
                const std::string name = "PlanarShuttle3";
                if (last(shell.value("id", "")) == name)
                    for (const std::string copy : {"PlanarShuttle4", "PlanarShuttle5", "PlanarShuttle6"})
                    {
                        auto text = env.dump();
                        for (auto at = text.find(name); at != std::string::npos; at = text.find(name, at + copy.size()))
                            text.replace(at, name.size(), copy);
                        line.push_back(nlohmann::json::parse(text));
                    }
            }
            f.line = exec::reading::Environment::fromEnvironments(line);
            f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
            return f;
        }();
        return found;
    }

    /// sixCarriers' line where each place is claimed before the way there: the carrier sets off once its unit is the next
    /// there and arrives no earlier than the place is its own (`ahead`, D82), or sets off once it is.
    Fixture placesFirst(bool ahead)
    {
        using exec::graph::Relation;
        Fixture f = sixCarriers();
        for (auto &c : f.reading.capabilities)
            if (c.meaning == LAB + "Stoppering") // the units wait for a place on their way, not for the first
                c.duration = 13.0;
        const auto graph = fixture().graph;
        const auto name = [&](const std::string &path) { return graph.processes.at(path).name; };
        const auto moves = [&](const std::string &path) { return name(path).rfind("MoveToPosition", 0) == 0; };
        std::map<std::string, std::string> way; // the claim of a place -> the move there
        for (const auto &e : graph.edges)
            if (moves(e.first) && graph.processes.at(e.second).capability == exec::scheduling::OCCUPYING)
                way[e.second] = e.first;
        std::map<std::string, std::string> claim;
        for (const auto &[claimed, move] : way)
            claim[move] = claimed;
        f.graph.edges.clear();
        for (auto e : graph.edges)
        {
            if (way.count(e.second) && way.at(e.second) == e.first)
            {
                std::swap(e.first, e.second);
                if (ahead)
                {
                    auto end = e;
                    end.path += "_EndToEnd";
                    end.relation = Relation::EndToEnd;
                    f.graph.edges.push_back(end);
                    e.path += "_StartToStart";
                    e.relation = Relation::StartToStart;
                }
            }
            else
            {
                if (claim.count(e.second))
                    e.second = claim.at(e.second);
                if (way.count(e.first))
                    e.first = way.at(e.first);
            }
            f.graph.edges.push_back(e);
        }
        return f;
    }

    /// The lab's line with a product filled and stoppered twice, planned without claims, its uses derived (D93).
    Fixture filledTwice(int carriers)
    {
        Fixture f;
        auto process = nlohmann::json::array(), line = nlohmann::json::array();
        const std::string name = "PlanarShuttle1";
        const auto given = load("two_fills_envs.json"), planned = load("two_fills_unclaimed.json");
        process.push_back(planned["envs"][0]);
        for (const auto &env : given["envs"])
        {
            const auto &shell = env["assetAdministrationShells"][0];
            if (last(shell.value("id", "")) != "Order0001Process")
                line.push_back(env);
            if (last(shell.value("id", "")) == name)
                for (int k = 2; k <= carriers; ++k)
                {
                    const auto copy = "PlanarShuttle" + std::to_string(k);
                    auto text = env.dump();
                    for (auto at = text.find(name); at != std::string::npos; at = text.find(name, at + copy.size()))
                        text.replace(at, name.size(), copy);
                    line.push_back(nlohmann::json::parse(text));
                }
        }
        f.process = exec::reading::Environment::fromEnvironments(process);
        f.line = exec::reading::Environment::fromEnvironments(line);
        f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
        f.info = exec::compile::processInformation(f.process);
        for (const auto &sm : f.process.submodels())
            if (sm.value("idShort", "") == "ProcessStructures")
                f.graph = exec::graph::readGraph(sm, f.process.shells()[0]["id"]);
        f.graph = exec::use::withUses(f.graph, f.reading, exec::compile::eligibleInstances(f.graph, f.line, f.reading));
        return f;
    }

    const std::vector<std::string> FIVE{"urn:t:1", "urn:t:2", "urn:t:3", "urn:t:4", "urn:t:5"};
}

TEST(Rescheduling, AUnitIsAdmittedOnceWhatItStartsOnIsFreeAndTheBatchRunsThrough)
{
    Line line;
    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), 5u);
    std::size_t at_once = 0;
    for (const auto &[_, at] : line.admitted_at)
        at_once += at == 0;
    EXPECT_EQ(at_once, line.eligible.at(line.sharedRole()).size()) << "one per instance, the others once one is free";
}

TEST(Rescheduling, AUnitSetsOffForAPlaceThatServesAnotherWhereItsWayMayOverlapTheWait)
{
    const std::vector<std::string> tasks{"urn:t:1", "urn:t:2", "urn:t:3", "urn:t:4", "urn:t:5", "urn:t:6", "urn:t:7", "urn:t:8"};
    static const Fixture ahead = placesFirst(true), after = placesFirst(false);
    Line early(ahead), late(after);
    early.run(tasks);
    ASSERT_FALSE(HasFatalFailure());
    late.run(tasks);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(early.finished.size(), tasks.size());
    EXPECT_EQ(late.finished.size(), tasks.size());
    EXPECT_GT(early.ahead, 0u);
    EXPECT_EQ(early.most_ahead, 1u) << "one at a time to each place";
    EXPECT_EQ(late.ahead, 0u);
    EXPECT_LT(early.now, late.now);
}

// The two visits of a unit to a place are two turns, and another unit's may come in between (Order0116, D93).
TEST(Rescheduling, UnitsThatComeBackToAPlaceRunThrough)
{
    // With as many carriers as units each of two places can have a unit on it and one waiting for it, whose ways on are the
    // other place: a circle, which no schedule may lead into.
    for (const int carriers : {3, 4, 6})
    {
        const auto fixture = filledTwice(carriers);
        std::vector<std::string> tasks;
        for (int i = 1; i <= std::max(carriers, 5); ++i)
            tasks.push_back("urn:t:" + std::to_string(i));
        for (const auto solving : {schedule::Time{0}, schedule::Time{1500}})
        {
            Line line(fixture);
            line.solving = solving;
            line.run(tasks);
            ASSERT_FALSE(HasFatalFailure()) << carriers << " carriers, " << solving;
            EXPECT_EQ(line.finished.size(), tasks.size()) << carriers << " carriers, " << solving;
            EXPECT_GT(line.ahead, 0u);
            EXPECT_EQ(line.most_ahead, 1u) << "one at a time to each place";
        }
    }
}

TEST(Scheduling, TheProblemKeepsWhichEndsAnEdgeOrders)
{
    static const Fixture f = placesFirst(true);
    const auto problem = exec::scheduling::problem(f.graph, f.line, f.reading, exec::compile::eligibleInstances(f.graph, f.line, f.reading), {"urn:t:1"});
    std::map<schedule::Relation, int> found;
    for (const auto &p : problem.processes[0].precedes)
        ++found[p.relation];
    EXPECT_GT(found[schedule::Relation::StartToStart], 0);
    EXPECT_EQ(found[schedule::Relation::StartToStart], found[schedule::Relation::EndToEnd]);
}

TEST(Rescheduling, AUnitTakesAllItStartsWithOrWaitsWithNone)
{
    const auto names = [](const exec::graph::Graph &graph)
    {
        std::vector<std::string> found;
        for (const auto &path : exec::scheduling::openingClaims(graph))
            found.push_back(last(path));
        return found;
    };
    EXPECT_EQ(names(fixture().graph), (std::vector<std::string>{"Occupying_PlanarShuttle1"})); // the next is after a move
    EXPECT_EQ(names(claimsFirst().graph), (std::vector<std::string>{"Occupying_PlanarShuttle1", "Occupying_LoadingModule"}));

    Line line(claimsFirst());
    const auto problem = exec::scheduling::problem(line.f.graph, line.f.line, line.f.reading, line.eligible, {"urn:t:1"}, line.positions);
    int together = 0;
    for (const auto &span : problem.processes[0].spans)
        together += last(span.first) == "Occupying_PlanarShuttle1";
    EXPECT_EQ(together, 2) << "the schedule holds both from the first one's start";

    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), 5u);
    std::size_t at_once = 0;
    for (const auto &[_, at] : line.admitted_at)
        at_once += at == 0;
    EXPECT_EQ(at_once, 1u) << "the others wait for the first place without a carrier";
    EXPECT_LE(line.waited, 300) << "none holds a carrier while another is in the first place";
}

TEST(Rescheduling, TheNextUnitStartsWhileAScheduleIsMade)
{
    std::map<bool, schedule::Time> took;
    for (const bool keeps : {false, true})
    {
        Line line(sixCarriers());
        ASSERT_EQ(line.eligible.at(line.sharedRole()).size(), 6u);
        line.solving = 4000;
        line.keeps = keeps;
        std::vector<std::string> tasks;
        for (int i = 1; i <= 12; ++i)
            tasks.push_back("urn:t:" + std::to_string(i));
        line.run(tasks);
        ASSERT_FALSE(HasFatalFailure());
        EXPECT_EQ(line.finished.size(), tasks.size());
        EXPECT_EQ(line.kept_admitted > 0, keeps);
        took[keeps] = line.now;
    }
    EXPECT_LT(took.at(true), took.at(false));
}

TEST(Rescheduling, OnlyAUnitThatCanStartAsItIsIsKept)
{
    const auto &f = claimsFirst();
    Line line(f);
    line.pending = FIVE;
    line.solve("start");
    ASSERT_FALSE(HasFatalFailure());
    const auto first = line.pending.front();
    const auto carrier = line.schedule.assignments.at(first).at(line.sharedRole());
    std::string place; // what else it starts on, of which there is one
    for (const auto &path : exec::scheduling::openingClaims(f.graph))
        if (const auto &role = f.graph.processes.at(path).binding->role; role != line.sharedRole())
            place = line.schedule.assignments.at(first).at(role);
    const auto next = [&](const std::map<std::string, std::string> &held)
    { return exec::scheduling::nextUp(f.graph, line.schedule, line.turns.order(), held, line.eligible, line.pending); };
    EXPECT_EQ(next({}), std::vector<std::string>{first}) << "the second is not first in the place they share";
    EXPECT_EQ(next({{place, "urn:t:0"}}), std::vector<std::string>{first}) << "there is no other to wait for";
    EXPECT_TRUE(next({{carrier, "urn:t:0"}}).empty()) << "another may be free: the new schedule decides";
    std::erase(line.eligible.at(line.sharedRole()), carrier);
    EXPECT_TRUE(next({}).empty()) << "its carrier is out of production";
}

TEST(Rescheduling, AFailedUnitFreesWhatTheNextStartsWithAndTheOthersFinish)
{
    Line line(claimsFirst());
    for (const auto &[path, p] : line.f.graph.processes)
        if (exec::scheduling::assumedOutcomes(line.f.graph).front().first == path)
            line.fails = "urn:t:1 " + p.name;
    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.failed, (std::vector<std::string>{"urn:t:1"}));
    EXPECT_EQ(line.finished.size(), 4u);
}

TEST(Rescheduling, OfUnitsThatStartTogetherTheOneDueFirstIsAdmittedFirst)
{
    schedule::Schedule s;
    for (const auto &[task, leaf, start] : std::vector<std::tuple<std::string, std::string, schedule::Time>>{
             {"a", "x", 0}, {"a", "y", 900}, {"b", "x", 0}, {"b", "y", 300}, {"c", "x", 5000}, {"c", "y", 5001}})
    {
        schedule::Planned p{};
        p.task = task, p.leaf = leaf, p.start = start;
        s.planned.push_back(p);
    }
    EXPECT_EQ(exec::scheduling::startOrder(s, {"c", "a", "b"}), (std::vector<std::string>{"b", "a", "c"}));
}

TEST(Rescheduling, AFailedUnitsInstanceIsNotUsedAgainAndTheOthersFinish)
{
    Line line;
    for (const auto &[path, p] : line.f.graph.processes)
        if (!exec::scheduling::assumedOutcomes(line.f.graph).empty() && exec::scheduling::assumedOutcomes(line.f.graph).front().first == path)
            line.fails = "urn:t:1 " + p.name;
    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.failed, (std::vector<std::string>{"urn:t:1"}));
    EXPECT_EQ(line.finished.size(), 4u);
    ASSERT_EQ(line.out.size(), 1u);
    EXPECT_TRUE(std::count(line.triggers.begin(), line.triggers.end(), "failure"));
    schedule::Time failed_at = 0; // no unit admitted after it on the instance left out
    for (const auto &[task, roles] : line.instances)
        if (task != "urn:t:1" && roles.at(line.sharedRole()) == *line.out.begin())
            failed_at = std::max(failed_at, line.admitted_at.at(task));
    EXPECT_LE(failed_at, line.admitted_at.at("urn:t:1"));
}

TEST(Rescheduling, AUnitJustAdmittedIsNextOnWhatItStartsWith)
{
    Line line(claimsFirst());
    std::map<std::string, std::string> assigned;
    for (const auto &[role, ids] : line.eligible)
        assigned[role] = ids.front();
    const auto committed = [&](std::vector<exec::scheduling::Ran> ran)
    {
        const auto problem = exec::scheduling::remaining(line.f.graph, line.f.line, line.f.reading, line.eligible,
                                                         {{"urn:t:1", assigned, std::move(ran), {}}}, {"urn:t:2"}, line.positions, 100);
        std::vector<std::string> found;
        for (const auto &unit : problem.units)
            for (const auto &path : unit.committed)
                found.push_back(unit.task + " " + last(path));
        std::sort(found.begin(), found.end());
        return found;
    };
    using Found = std::vector<std::string>;
    EXPECT_EQ(committed({}), (Found{"urn:t:1 Occupying_LoadingModule", "urn:t:1 Occupying_PlanarShuttle1"}))
        << "none of its steps has begun";
    const auto claims = exec::scheduling::openingClaims(line.f.graph);
    EXPECT_EQ(committed({{line.steps.at(claims.front()), 0, 100, "succeeded", ""}}), (Found{"urn:t:1 Occupying_LoadingModule"}));
}

TEST(Rescheduling, OneSchedulePlansTheNextUnitsAndTheOthersKeepTheirOrder)
{
    using exec::scheduling::ahead;
    using exec::scheduling::runsOut;
    using Tasks = std::vector<std::string>;
    EXPECT_EQ(ahead(FIVE, 2), (Tasks{"urn:t:1", "urn:t:2"}));
    EXPECT_EQ(ahead(FIVE, 5), FIVE);
    EXPECT_EQ(ahead(FIVE, 0), FIVE) << "0: all";

    schedule::Schedule schedule;
    for (const auto &[task, start] : std::map<std::string, schedule::Time>{{"urn:t:1", 2000}, {"urn:t:2", 0}, {"urn:t:3", 1000}, {"urn:t:4", 3000}})
    {
        schedule.assignments[task] = {};
        schedule.planned.push_back({task, "leaf", start, start + 1000, std::nullopt, 1000, ""});
    }
    EXPECT_EQ(exec::scheduling::startOrder(schedule, {"urn:t:9", "urn:t:1", "urn:t:2", "urn:t:8", "urn:t:3"}),
              (Tasks{"urn:t:2", "urn:t:3", "urn:t:1", "urn:t:9", "urn:t:8"}));

    EXPECT_FALSE(runsOut(schedule, {"urn:t:1", "urn:t:2", "urn:t:3", "urn:t:9"}, 4));
    EXPECT_TRUE(runsOut(schedule, {"urn:t:2", "urn:t:3", "urn:t:9"}, 4)) << "half of it has started";
    EXPECT_FALSE(runsOut(schedule, {"urn:t:3"}, 4)) << "none left to plan";
    EXPECT_FALSE(runsOut(schedule, {}, 4));
}

TEST(Rescheduling, AnOrderLargerThanTheWindowRunsThrough)
{
    std::vector<std::string> tasks = FIVE;
    for (const std::string more : {"urn:t:6", "urn:t:7", "urn:t:8"})
        tasks.push_back(more);
    Line line(sixCarriers());
    line.window = 3;
    line.solving = 1000;
    line.run(tasks);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), tasks.size());
    EXPECT_EQ(line.widest, 3u);
}

TEST(Rescheduling, TheWindowMovesOnBeforeTheFirstUnitEnds)
{
    Line line; // each unit starts on a carrier of its own, three at once
    line.window = 2;
    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), 5u);
    ASSERT_GT(line.triggers.size(), 1u);
    EXPECT_EQ(line.triggers[1], "window");
    std::size_t before_any_ended = 0;
    for (const auto &[_, at] : line.admitted_at)
        before_any_ended += at <= 1000;
    EXPECT_EQ(before_any_ended, line.eligible.at(line.sharedRole()).size()) << "no carrier waits for the next schedule";
}

TEST(Rescheduling, AnUnassumedOutcomeAndALateStepAreAnsweredOnce)
{
    Line line;
    const auto assumed = exec::scheduling::assumedOutcomes(line.f.graph);
    const auto &[leaf, taken] = assumed.front();
    for (const auto &edge : line.f.graph.edges)
        if (edge.first == leaf && edge.outcome && *edge.outcome != taken)
            line.answers["urn:t:2 " + line.f.graph.processes.at(leaf).name] = *edge.outcome;
    line.slower["urn:t:1 " + line.f.graph.processes.at(assumed.back().first).name] = 20.0;
    line.run(FIVE);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), 5u);
    EXPECT_EQ(std::count(line.triggers.begin(), line.triggers.end(), "outcome"), 1);
    EXPECT_GE(std::count(line.triggers.begin(), line.triggers.end(), "drift"), 1);
    EXPECT_LE(line.triggers.size(), 12u) << "not solved again every tick";
}

TEST(Rescheduling, AfterAFailureNoUnitIsAdmittedUntilAScheduleReadAfterItHolds)
{
    using exec::scheduling::Agenda;
    using Answer = Agenda::Answer;
    Agenda agenda;
    EXPECT_TRUE(agenda.open());
    agenda.want("ended");
    ASSERT_EQ(agenda.take(0), "ended");
    EXPECT_FALSE(agenda.open()) << "a solve is under way";
    EXPECT_TRUE(agenda.holds()) << "a unit the new schedule keeps may start";
    agenda.want("failure"); // while it is solved
    EXPECT_FALSE(agenda.holds());
    agenda.want("ended");
    EXPECT_TRUE(agenda.failed());
    EXPECT_FALSE(agenda.answered(Answer::Superseded, "ended", true, 1000));
    ASSERT_EQ(agenda.take(1000), "failure");
    EXPECT_FALSE(agenda.answered(Answer::Infeasible, "failure", true, 2000));
    EXPECT_FALSE(agenda.open()) << "the schedule that stands may name what went out of production";
    EXPECT_FALSE(agenda.take(2100)) << "not every tick";
    ASSERT_EQ(agenda.take(2000 + Agenda::RETRY), "failure");
    EXPECT_FALSE(agenda.answered(Answer::Applied, "failure", true, 8000));
    EXPECT_TRUE(agenda.open());
}

TEST(Rescheduling, WhereNoneRunsAndNoneCanBeMadeTheBatchIsClosedNotHeldForEver)
{
    using exec::scheduling::Agenda;
    using Answer = Agenda::Answer;
    Agenda agenda;
    agenda.want("ended");
    agenda.take(0);
    EXPECT_FALSE(agenda.answered(Answer::NoInstance, "ended", true, 0)) << "one runs: asked again";
    EXPECT_FALSE(agenda.open());
    for (int i = 1; i <= Agenda::TRIES; ++i) // held for a moment, it is there again at the next try
    {
        ASSERT_TRUE(agenda.take(i * Agenda::RETRY));
        EXPECT_EQ(agenda.answered(Answer::NoInstance, "failure", false, i * Agenda::RETRY), i == Agenda::TRIES);
    }
    Agenda silent;
    silent.want("failure");
    for (int i = 1; i <= Agenda::TRIES; ++i)
    {
        ASSERT_TRUE(silent.take(i * 2 * Agenda::RETRY));
        EXPECT_EQ(silent.answered(Answer::None, "failure", false, i * 2 * Agenda::RETRY), i == Agenda::TRIES);
    }
    Agenda window; // the schedule that stands has no unit left to come, and no new one can be made
    window.want("window");
    window.take(0);
    EXPECT_FALSE(window.answered(Answer::Infeasible, "window", true, 0, false)) << "one runs";
    EXPECT_FALSE(window.rested(100)) << "not asked again every tick";
    ASSERT_TRUE(window.rested(Agenda::RETRY));
    window.want("window");
    window.take(Agenda::RETRY);
    EXPECT_TRUE(window.answered(Answer::Infeasible, "window", false, Agenda::RETRY, false));
}

// ── Which of several alike a unit takes, decided when it starts (D78) ──

TEST(LateChoice, OfThoseAlikeAndFreeTheOneDoneSoonestFromWhereItIsNow)
{
    const auto &f = fixture();
    Line line;
    line.pending = {"urn:t:1", "urn:t:2", "urn:t:3"};
    line.solve("start");
    ASSERT_FALSE(HasFatalFailure());
    const auto role = line.sharedRole();
    const auto task = line.pending.front();
    const auto given = line.schedule.assignments.at(task).at(role);
    std::string near;
    for (const auto &instance : line.eligible.at(role))
        if (instance != given)
            near = instance;
    auto positions = labPositions();
    positions[near] = {{LAB + "AbsoluteX", 60}, {LAB + "AbsoluteY", 60}, {LAB + "AbsoluteYaw", 0}};
    positions[given] = {{LAB + "AbsoluteX", 660}, {LAB + "AbsoluteY", 900}, {LAB + "AbsoluteYaw", 0}};
    auto present = exec::scheduling::problem(f.graph, f.line, f.reading, line.eligible, {task}, positions).processes.front();
    const auto choice = [&](const std::map<std::string, std::string> &held)
    {
        return exec::scheduling::sooner(present, line.schedule, line.turns.order(), line.eligible, line.pending, held, task, role);
    };
    EXPECT_EQ(choice({}), near);
    EXPECT_NE(choice({{near, "urn:t:0"}}), near) << "a unit has it";
    EXPECT_EQ(choice({{given, "urn:t:0"}}), std::nullopt) << "the unit waits for its own: nothing to exchange";

    const auto before = line.schedule;
    exec::scheduling::exchange(line.schedule, line.pending, given, near);
    EXPECT_EQ(line.schedule.assignments.at(task).at(role), near);
    for (std::size_t i = 0; i < before.planned.size(); ++i)
        EXPECT_EQ(before.planned[i].start, line.schedule.planned[i].start) << "the times stand";
    exec::scheduling::exchange(line.schedule, line.pending, given, near);
    EXPECT_EQ(line.schedule.assignments, before.assignments) << "twice is none";

    for (auto &leaf : present.leaves) // one that is slower at what it does is not alike: the scheduler's to choose
        if (leaf.role == role)
            leaf.durations[near] = leaf.duration + 1;
    EXPECT_NE(choice({}), near);
}

TEST(LateChoice, ABatchRunsThroughWhereTheFreeOnesAreMovedAboutBeforeEveryStart)
{
    Line line(sixCarriers());
    std::size_t turn = 0;
    line.shuffle = [&](Line &l)
    {
        const auto held = exec::scheduling::held(l.f.graph, l.running);
        std::vector<std::string> free;
        for (const auto &instance : l.eligible.at(l.sharedRole()))
            if (!held.count(instance))
                free.push_back(instance);
        ++turn;
        for (std::size_t i = 0; i < free.size(); ++i) // the front passes on
            l.positions[free[(i + turn) % free.size()]] = {{LAB + "AbsoluteX", 60.0 + 120.0 * static_cast<double>(i)}, {LAB + "AbsoluteY", 60}, {LAB + "AbsoluteYaw", 0}};
    };
    std::vector<std::string> tasks;
    for (int i = 1; i <= 12; ++i)
        tasks.push_back("urn:t:" + std::to_string(i));
    line.run(tasks);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(line.finished.size(), tasks.size());
    EXPECT_GT(line.exchanged, 0u);
}
