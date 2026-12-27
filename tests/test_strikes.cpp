// What fails again and again in a batch (exec/strikes.h, plan D87).
#include "exec/strikes.h"
#include "exec/reading.h"

#include <gtest/gtest.h>

using exec::Strikes;

namespace
{
    Strikes::Time at(int seconds) { return Strikes::Time{} + std::chrono::seconds(seconds); }

    /// A truck is claimed, brings the unit to the dock, which loads it, and both are let go.
    exec::graph::Graph yard()
    {
        exec::graph::Graph graph;
        const std::string lab = exec::reading::LAB;
        for (const auto &[name, capability] : std::map<std::string, std::string>{{"Occupying_Truck", lab + "Occupying"},
                                                                                 {"Driving", "urn:Driving"},
                                                                                 {"Occupying_Dock", lab + "Occupying"},
                                                                                 {"Loading", "urn:Loading"},
                                                                                 {"Releasing_Dock", lab + "Releasing"},
                                                                                 {"Releasing_Truck", lab + "Releasing"}})
        {
            exec::graph::Process process;
            process.name = name;
            process.path = "ProcessStructures/Main/Processes/" + name; // as a graph read from an AAS has it
            process.capability = capability;
            graph.processes[process.path] = process;
        }
        return graph;
    }

    trace::TaskTrace::NodeRun ran(const std::string &node, const std::string &resource, int end, const std::string &status = "succeeded")
    {
        trace::TaskTrace::NodeRun run;
        run.node.node = node;
        run.node.resource = resource;
        run.start = at(end - 1);
        run.end = at(end);
        run.status = status;
        return run;
    }
}

TEST(Strikes, AUnitDidWellOnWhatItHasLetGo)
{
    const auto graph = yard();
    std::vector<trace::TaskTrace::NodeRun> runs = {ran("01 Occupying_Truck", "truck", 1), ran("02 Driving", "truck", 5),
                                                   ran("03 Occupying_Dock", "dock", 6), ran("04 Loading", "dock", 9)};
    EXPECT_TRUE(exec::didWell(graph, runs, "", false).empty()) << "both can still fail there";
    runs.push_back(ran("05 Releasing_Dock", "dock", 10));
    const std::map<std::string, Strikes::Time> dock = {{"dock", at(9)}}, both = {{"dock", at(9)}, {"truck", at(5)}};
    EXPECT_EQ(exec::didWell(graph, runs, "", false), dock);
    EXPECT_EQ(exec::didWell(graph, runs, "", true), both);
    EXPECT_EQ(exec::didWell(graph, runs, "truck", true), dock) << "it came, and then would not go on";
    runs[3].status = "failed";
    EXPECT_TRUE(exec::didWell(graph, runs, "", false).empty());
    EXPECT_TRUE(exec::didWell(graph, {ran("01 Occupying_Truck", "truck", 1), ran("06 Releasing_Truck", "truck", 2)}, "", true).empty())
        << "to be claimed and let go is no work";
}

TEST(Strikes, AUnitThatDidWellInBetweenCountsAlthoughItHasNotEnded)
{
    // One dock, several units under way: the first failed there, the second was loaded and has driven on, the third fails.
    const auto graph = yard();
    Strikes strikes;
    strikes.failed("dock", at(10));
    for (const auto &[resource, when] : exec::didWell(graph, {ran("04 Loading", "dock", 30), ran("05 Releasing_Dock", "dock", 31)}, "", false))
        strikes.worked(resource, when);
    strikes.failed("dock", at(45));
    EXPECT_FALSE(strikes.out("dock"));
}

TEST(Strikes, AResourceTwoUnitsInARowFailedOnGetsNoneMore)
{
    Strikes strikes;
    strikes.failed("truck", at(10));
    EXPECT_FALSE(strikes.out("truck")) << "once can be the unit's own";
    strikes.failed("other", at(11));
    EXPECT_FALSE(strikes.out("other")) << "each is counted for itself";
    strikes.failed("truck", at(20));
    EXPECT_TRUE(strikes.out("truck"));
    EXPECT_FALSE(strikes.out("other"));
    strikes.failed("", at(21));
    strikes.failed("", at(22));
    EXPECT_FALSE(strikes.out("")) << "a failure on nothing is no resource's";
}

TEST(Strikes, WhatItDidWellInBetweenEndsTheRow)
{
    Strikes strikes;
    strikes.failed("truck", at(10));
    strikes.worked("truck", at(15));
    strikes.failed("truck", at(20));
    EXPECT_FALSE(strikes.out("truck"));
    strikes.worked("truck", at(19)); // said when the unit ends, done before the failure
    strikes.failed("truck", at(30));
    EXPECT_TRUE(strikes.out("truck"));
}

TEST(Strikes, ThreeFailedUnitsInARowEndTheBatch)
{
    Strikes strikes;
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(true));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_TRUE(strikes.ended(false));
}
