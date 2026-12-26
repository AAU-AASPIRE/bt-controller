// What GET /units tells of a batch (exec/units.h): the process as its units run it, and one unit in it.
#include "exec/units.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>

using namespace std::chrono_literals;

namespace
{
    using Ran = trace::TaskTrace::NodeRun;
    const trace::Clock::time_point BEGAN{std::chrono::seconds(1000)};
}

TEST(Units, AProcessIsItsStepsByNameAndTheEdgesBetweenThem)
{
    exec::graph::Graph graph;
    graph.aas = "urn:aas:Process";
    graph.processes["P/Filling"] = {"P/Filling", "Filling", "urn:c#Filling", exec::graph::Binding{"Filler", {}, {}}, "urn:bop/Step_1", std::nullopt};
    graph.processes["P/Rejecting"] = {"P/Rejecting", "Rejecting", "urn:c#Rejecting", exec::graph::Binding{"Rejecter", {}, {}}, std::nullopt, std::nullopt};
    graph.edges = {{"E/1", "P/Filling", "P/Rejecting", "urn:o#OutOfTolerance", std::nullopt},
                   {"E/2", "P/Filling", "P/Rejecting", std::nullopt, std::nullopt, exec::graph::Relation::StartToStart}};
    EXPECT_EQ(exec::units::process(graph),
              nlohmann::json::parse(R"({"process": "urn:aas:Process",
                "steps": [{"name": "Filling", "capability": "urn:c#Filling", "role": "Filler", "refines": true},
                          {"name": "Rejecting", "capability": "urn:c#Rejecting", "role": "Rejecter"}],
                "edges": [{"first": "Filling", "second": "Rejecting", "outcome": "urn:o#OutOfTolerance"},
                          {"first": "Filling", "second": "Rejecting", "relation": "StartToStart"}]})"));
}

TEST(Units, TheProductIsToldByItsAasAndOnlyWhereItIsOne)
{
    const exec::reading::Environment line(
        {nlohmann::json::parse(R"({"id": "urn:Vial2mL", "idShort": "Vial2mL", "displayName": [{"language": "de", "text": "Fläschchen"}, {"language": "en", "text": "Vial 2 mL"}],
                                   "assetInformation": {"assetType": "https://smartproductionlab.aau.dk/Product/VialProduct"}})"),
         nlohmann::json::parse(R"({"id": "urn:Plain", "idShort": "Plain", "assetInformation": {"assetType": "https://smartproductionlab.aau.dk/Product/Gear"}})"),
         nlohmann::json::parse(R"({"id": "urn:Changeover01", "idShort": "Changeover01", "assetInformation": {"assetKind": "Instance"}})")},
        {});
    EXPECT_EQ(exec::units::product(line, "urn:Vial2mL"),
              nlohmann::json::parse(R"({"id": "urn:Vial2mL", "name": "Vial 2 mL", "type": "https://smartproductionlab.aau.dk/Product/VialProduct"})"));
    EXPECT_EQ(exec::units::product(line, "urn:Plain")["name"], "Plain");
    EXPECT_TRUE(exec::units::product(line, "urn:Changeover01").is_null());
    EXPECT_TRUE(exec::units::product(line, "").is_null());
}

TEST(Units, WithItsTreeTheStepsAreInTheTreesOrderAndTheBranchesAreTold)
{
    exec::graph::Graph graph;
    for (const std::string name : {"Filling", "Moving", "Opening"})
        graph.processes["P/" + name] = {"P/" + name, name, "urn:c#" + name, std::nullopt, std::nullopt, std::nullopt};
    exec::compile::Compiled compiled;
    compiled.order = {"P/Opening", "P/Moving", "P/Filling"};
    compiled.branches = {{"P/Opening"}, {"P/Moving", "P/Filling"}};
    compiled.leaves = {{"P/Opening", {{"ID", "OccupyLeaf"}}}, {"P/Moving", {{"ID", "Leaf"}}}, {"P/Filling", {{"ID", "Leaf"}}}};
    compiled.given = {{"P/Filling", {"ID", "bindings", "post", "pre"}}};
    const auto told = exec::units::process(graph, &compiled);
    EXPECT_EQ(told["branches"], nlohmann::json::parse(R"([["Opening"], ["Moving", "Filling"]])"));
    EXPECT_EQ(told["steps"], nlohmann::json::parse(R"([
        {"name": "Opening", "capability": "urn:c#Opening", "number": 0, "leaf": "OccupyLeaf", "has": []},
        {"name": "Moving", "capability": "urn:c#Moving", "number": 1, "leaf": "Leaf", "has": []},
        {"name": "Filling", "capability": "urn:c#Filling", "number": 2, "leaf": "Leaf", "has": ["pre", "post"]}])"));
}

TEST(Units, AUnitIsWhatItHasDoneAndWhatIsOpenWithWhatEachWaitsFor)
{
    trace::TaskTrace::Waiting turn;
    turn.what = trace::TaskTrace::Waiting::For::Turn;
    turn.since = BEGAN + 1500ms;
    turn.resource = "urn:Filler";
    turn.task = "urn:task:2";
    trace::TaskTrace::Waiting shown;
    shown.since = BEGAN + 2s;
    shown.check = "Await";
    shown.query = "ASK {}";
    shown.subjects = {"urn:Shuttle"};
    const exec::units::Unit unit{"urn:unit:1", "urn:task:1", 3, "running", "", {{"Filler", "urn:Filler"}},
                                 {Ran{{"01 Loading", "", "", ""}, BEGAN, BEGAN + 1s, "succeeded", "Loaded", std::nullopt},
                                  Ran{{"02 Rejecting", "", "", ""}, BEGAN, BEGAN, "skipped", "", std::nullopt},
                                  Ran{{"03 Occupying_Filler", "", "urn:Filler", ""}, BEGAN + 1s, std::nullopt, "", "", turn},
                                  Ran{{"04 Move", "", "urn:Shuttle", ""}, BEGAN + 1s, std::nullopt, "", "", shown},
                                  Ran{{"05 Turning", "", "urn:Shuttle", ""}, BEGAN + 2s, std::nullopt, "", "", std::nullopt},
                                  Ran{{"06 Weighing", "", "urn:Scale", ""}, BEGAN + 1s, BEGAN + 2s, "failed", "", std::nullopt}},
                                 {{"05 Turning", "RSI"}}, {"Unloading"}};
    EXPECT_EQ(exec::units::unit(unit),
              nlohmann::json::parse(R"({"unit": "urn:unit:1", "task": "urn:task:1", "ordinal": 3, "state": "running",
                "assigned": {"Filler": "urn:Filler"}, "began": 1000.0, "done": ["Loading"], "times": [[0.0, 1.0]], "outcomes": {"Loading": "Loaded"},
                "failed": ["Weighing"], "skipped": ["Unloading"],
                "open": [{"step": "Occupying_Filler", "resource": "urn:Filler", "since": 1001.0,
                          "waits": {"for": "turn", "resource": "urn:Filler", "task": "urn:task:2", "since": 1001.5}},
                         {"step": "Move", "resource": "urn:Shuttle", "since": 1001.0,
                          "waits": {"for": "condition", "check": "Await", "query": "ASK {}", "subjects": ["urn:Shuttle"], "since": 1002.0}},
                         {"step": "Turning", "resource": "urn:Shuttle", "since": 1002.0, "nodes": "RSI"}]})"));
}
