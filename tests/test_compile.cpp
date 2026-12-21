// The compilation of a Process AAS's graph (exec/compile.h, plan 4.14 step 7): the lab's first planned order on its
// line (tests/fixtures/line_envs.json), each leaf and the tree they make held to graph_tree.json. pddl-planner's tree.py
// first wrote it and is gone: a change to the compilation is checked by hand (COMPILE_DUMP writes the new one) and the
// file replaced.
#include "exec/compile.h"

#include <gtest/gtest.h>

#include <cstdlib>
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

    const std::set<std::string> JSON_PORTS = {"capability", "subjects", "outcomes", "parameters", "start_awaits"};
}

TEST(Compile, WritesFloatsAsPythonDoes)
{
    using exec::compile::pyFloat;
    EXPECT_EQ(pyFloat(40.0), "40.0");
    EXPECT_EQ(pyFloat(0.0), "0.0");
    EXPECT_EQ(pyFloat(-2.5), "-2.5");
    EXPECT_EQ(pyFloat(0.0001), "0.0001");
    EXPECT_EQ(pyFloat(0.00001), "1e-05");
    EXPECT_EQ(pyFloat(1e16), "1e+16");
    EXPECT_EQ(pyFloat(123456789012345.0), "123456789012345.0");
    EXPECT_EQ(pyFloat(0.1), "0.1");
    EXPECT_EQ(exec::compile::literal(true), "true");
    EXPECT_EQ(exec::compile::literal("https://x/y"), "<https://x/y>");
    EXPECT_EQ(exec::compile::literal("plain"), "\"plain\"");
}

TEST(Compile, ReadsWhatTheProcessIsFor)
{
    EXPECT_EQ(fixture().info.line, "https://smartproductionlab.aau.dk/aas/AAUFillingLine");
    EXPECT_EQ(fixture().info.product, "https://smartproductionlab.aau.dk/aas/Vial2mL");
    EXPECT_EQ(exec::compile::onLine(fixture().line, fixture().info.line).size(), fixture().line.shells().size());
}

TEST(Compile, CompilesEachLeafAsTreePyDoes)
{
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const auto expected = load("graph_tree.json");
    if (const char *dump = std::getenv("COMPILE_DUMP"))   // to compare by hand: the compilation as graph_tree.json is
        std::ofstream(dump) << nlohmann::json({{"roles", compiled.roles}, {"order", compiled.order}, {"admit", compiled.admit}, {"xml", compiled.xml},
                                               {"leaves", compiled.leaves}, {"unwritten", compiled.unwritten}}).dump(1);
    EXPECT_EQ(nlohmann::json(compiled.roles), expected["roles"]);
    EXPECT_EQ(nlohmann::json(compiled.order), expected["order"]);
    EXPECT_EQ(nlohmann::json(compiled.unwritten), expected["unwritten"]);
    EXPECT_EQ(nlohmann::json(compiled.admit), expected["admit"]);
    ASSERT_EQ(compiled.leaves.size(), expected["leaves"].size());
    for (const auto &[path, attrib] : expected["leaves"].items())
    {
        const auto &found = compiled.leaves.at(path);
        for (const auto &[port, value] : attrib.items())
        {
            if (port == "role")
                continue; // the controller names the role (trace); tree.py did not
            ASSERT_TRUE(found.count(port)) << path << " " << port;
            if (JSON_PORTS.count(port) && !value.get<std::string>().empty())
                EXPECT_EQ(nlohmann::json::parse(found.at(port)), nlohmann::json::parse(value.get<std::string>())) << path << " " << port;
            else
                EXPECT_EQ(found.at(port), value.get<std::string>()) << path << " " << port;
        }
        EXPECT_EQ(found.size(), attrib.size()) << path;
    }
}

TEST(Compile, ChainsTheGraphWithItsGuards)
{
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const auto index = [&](const std::string &name)
    {
        const auto at = std::find(compiled.order.begin(), compiled.order.end(), "ProcessStructure/Processes/" + name);
        char buffer[8];
        std::snprintf(buffer, sizeof buffer, "%02zu", static_cast<size_t>(at - compiled.order.begin()));
        return std::string(buffer);
    };
    // the good branch after Filling waits for it and its outcome InTolerance; the scrap branch for OutOfTolerance
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Filling") + "=InTolerance\""), std::string::npos);
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Filling") + "=OutOfTolerance\""), std::string::npos);
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Inspection") + "=Passed\""), std::string::npos);
    // a chain of leaves, one Sequence named after its first and its last (a move, the claim there, ...)
    EXPECT_NE(compiled.xml.find("<Sequence name=\"MoveToPosition"), std::string::npos);
    EXPECT_NE(compiled.xml.find(" to "), std::string::npos);
    // each leaf's outcome is its own
    EXPECT_NE(compiled.xml.find("outcome=\"{outcome_" + index("Filling") + "}\""), std::string::npos);
    EXPECT_EQ(compiled.xml.find("<BehaviorTree ID=\"Unit\""), compiled.xml.find("<BehaviorTree"));
}

TEST(Compile, RefusesAGraphThatBreaksItsRules)
{
    auto graph = fixture().graph;
    graph.findings.push_back("graph.cycle ProcessStructure");
    EXPECT_THROW(exec::compile::compile(graph, fixture().line, fixture().reading, fixture().info.product), exec::compile::Refused);
}

TEST(Compile, RefusesARoleNoInstanceFills)
{
    auto graph = fixture().graph;
    graph.roles.begin()->second.type = "https://smartproductionlab.aau.dk/aas/types/Nothing";
    EXPECT_THROW(exec::compile::compile(graph, fixture().line, fixture().reading, fixture().info.product), exec::compile::Refused);
}

TEST(Compile, AdmitsAUnitIntoTheSupplyNestOfItsMaterial)
{
    const auto &f = fixture();
    EXPECT_EQ(exec::compile::supplyNest(f.line, f.reading, f.info.product), "https://smartproductionlab.aau.dk/aas/InputNest");
    auto reading = f.reading;                                 // the nest emptied: no unit can start
    for (auto &k : reading.knowledge)
        if (k.property == LAB + "Material")
            k.initial.reset();
    EXPECT_THROW(exec::compile::supplyNest(f.line, reading, f.info.product), exec::compile::Refused);
}

TEST(Compile, ReleasesWhatAFailedTaskHoldsThroughTheReleasingsItsGraphPlanned)
{
    // Release on failure (spec 17.4, D62): built when a unit fails, from what the store shows its task holding.
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const std::string aas = "https://smartproductionlab.aau.dk/aas/";
    const std::string shuttle = compiled.roles.at("PlanarShuttle"), station = aas + "StopperingModule";
    const auto xml = exec::compile::releases(compiled, f.graph, {station, shuttle, "urn:planned:nothing"}, 4, 250);
    EXPECT_NE(xml.find("main_tree_to_execute=\"Release\""), std::string::npos);
    size_t leaves = 0;
    for (auto at = xml.find("ID=\"Leaf\""); at != std::string::npos; at = xml.find("ID=\"Leaf\"", at + 1))
        ++leaves;
    EXPECT_EQ(leaves, 2u) << "one per held resource its graph releases, once though its branches release it thrice\n" << xml;
    EXPECT_NE(xml.find("Release StopperingModule"), std::string::npos);
    EXPECT_NE(xml.find("num_attempts=\"4\""), std::string::npos);
    EXPECT_NE(xml.find("msec=\"250\""), std::string::npos);
    EXPECT_NE(xml.find("<Parallel"), std::string::npos) << "each resource released on its own, at once";
    // the leaf as planned: the same attributes as the unit's tree has for it
    for (const auto &[path, attrib] : compiled.leaves)
        if (attrib.at("resource") == station && path.find("Releasing") != std::string::npos)
        {
            EXPECT_NE(xml.find("name=\"" + attrib.at("name") + "\""), std::string::npos) << attrib.at("name");
            break;
        }
    EXPECT_EQ(exec::compile::releases(compiled, f.graph, {}), "") << "nothing to release";
}
