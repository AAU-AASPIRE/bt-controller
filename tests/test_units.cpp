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
                                  Ran{{"05 Turning", "", "urn:Shuttle", ""}, BEGAN + 2s, std::nullopt, "", "", std::nullopt}}};
    EXPECT_EQ(exec::units::unit(unit),
              nlohmann::json::parse(R"({"unit": "urn:unit:1", "task": "urn:task:1", "ordinal": 3, "state": "running",
                "assigned": {"Filler": "urn:Filler"}, "done": ["Loading"], "outcomes": {"Loading": "Loaded"},
                "open": [{"step": "Occupying_Filler", "resource": "urn:Filler", "since": 1001.0,
                          "waits": {"for": "turn", "resource": "urn:Filler", "task": "urn:task:2", "since": 1001.5}},
                         {"step": "Move", "resource": "urn:Shuttle", "since": 1001.0,
                          "waits": {"for": "condition", "check": "Await", "query": "ASK {}", "subjects": ["urn:Shuttle"], "since": 1002.0}},
                         {"step": "Turning", "resource": "urn:Shuttle", "since": 1002.0}]})"));
}
