// The compilation of a Process AAS's graph (exec/compile.h, plan 4.14 step 7): the lab's first planned order on its
// line (tests/fixtures/line_envs.json), each leaf and the tree they make held to graph_tree.json. pddl-planner's tree.py
// first wrote it and is gone: a change to the compilation is checked by hand (COMPILE_DUMP writes the new one) and the
// file replaced.
#include "exec/compile.h"
#include "exec/line_reader.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <mutex>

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
        const auto at = std::find(compiled.order.begin(), compiled.order.end(), "ProcessStructures/Main/Processes/" + name);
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

TEST(Compile, WhatTwoBranchesShareRunsAfterEitherAndAfterBothWhereItsJoinIsAll)
{
    // the shuttle's release after Unloading, made the rejected unit's too: one process for both branches (17.7)
    const auto &f = fixture();
    auto graph = f.graph;
    const auto of = [&](const std::string &capability)
    {
        for (const auto &[path, p] : graph.processes)
            if (p.capability == LAB + capability)
                return path;
        return std::string();
    };
    const auto unloading = of("Unloading"), rejecting = of("Rejecting");
    std::string shared;
    for (const auto &e : graph.edges)
        if (e.first == unloading && graph.processes.at(e.second).capability == LAB + "Releasing")
            shared = e.second;
    ASSERT_FALSE(shared.empty());
    graph.edges.push_back({"ProcessStructures/Main/Precedes/shared", rejecting, shared, std::nullopt, std::nullopt});
    const auto after = [&](const std::string &xml)
    {
        const auto at = xml.find("<After after=\"", xml.rfind("<After", xml.find("name=\"After " + graph.processes.at(shared).name + "\"")));
        return xml.substr(at, xml.find('>', at) - at);
    };
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.info.product);
    const auto ran = [&](const std::string &path)
    {
        char buffer[16];
        std::snprintf(buffer, sizeof buffer, "done_%02zu=ran", static_cast<size_t>(
                          std::find(compiled.order.begin(), compiled.order.end(), path) - compiled.order.begin()));
        return std::string(buffer);
    };
    const auto either = after(compiled.xml);
    EXPECT_NE(either.find("join=\"Any\""), std::string::npos) << either;
    EXPECT_NE(either.find(ran(unloading)), std::string::npos) << either;
    EXPECT_NE(either.find(ran(rejecting)), std::string::npos) << either;
    graph.processes.at(shared).join = "All";
    const auto both = after(exec::compile::compile(graph, f.line, f.reading, f.info.product).xml);
    EXPECT_EQ(both.find("join="), std::string::npos) << both;
    EXPECT_EQ(both.find("=ran"), std::string::npos) << both;
}

TEST(Compile, ALeafMayStartWithTheClaimBeforeItAndEndsNoEarlier)
{
    // the filling place claimed before the way there, which overlaps the wait for it (execution model 17.1, D82)
    const auto &f = fixture();
    auto graph = f.graph;
    const auto path = [](const std::string &name) { return "ProcessStructures/Main/Processes/" + name; };
    const auto claim = path("Occupying_FillingModule"), move = path("MoveToPosition_2"), step = path("Filling");
    for (auto &e : graph.edges)
        if (e.first == move && e.second == claim)
            e = {"ProcessStructures/Main/Precedes/ss", claim, move, std::nullopt, std::nullopt, exec::graph::Relation::StartToStart};
        else if (e.second == move)
            e.second = claim;
        else if (e.first == claim && e.second == step)
            e.first = move;
    graph.edges.push_back({"ProcessStructures/Main/Precedes/ee", claim, move, std::nullopt, std::nullopt, exec::graph::Relation::EndToEnd});
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.info.product);
    const auto two = [&](const std::string &of)
    {
        char buffer[16];
        std::snprintf(buffer, sizeof buffer, "%02zu", static_cast<size_t>(
                          std::find(compiled.order.begin(), compiled.order.end(), of) - compiled.order.begin()));
        return std::string(buffer);
    };
    const auto &xml = compiled.xml;
    const auto tag = [&](const std::string &start, const std::string &holding)
    {
        for (auto at = xml.find(start); at != std::string::npos; at = xml.find(start, at + 1))
            if (const auto text = xml.substr(at, xml.find('>', at) - at); text.find(holding) != std::string::npos)
                return text;
        return std::string();
    };
    const auto claims = tag("<After", "name=\"After Occupying_FillingModule\""), goes = tag("<After", "name=\"After MoveToPosition_2\"");
    EXPECT_NE(claims.find("begun=\"begun_" + two(claim) + "\""), std::string::npos) << claims;
    EXPECT_NE(claims.find("turn=\"true\""), std::string::npos) << claims;
    EXPECT_NE(goes.find("after=\"begun_" + two(claim) + "\""), std::string::npos) << goes << ": not its done flag, which only its end waits for";
    const auto leaf = tag("<SubTree", "node=\"" + compiled.leaves.at(move).at("node") + "\"");
    EXPECT_NE(leaf.find("ends_after=\"done_" + two(claim) + "\""), std::string::npos) << leaf;
    const auto occupy = tag("<SubTree", "node=\"" + compiled.leaves.at(claim).at("node") + "\"");
    EXPECT_NE(occupy.find("begun=\"{begun_" + two(claim) + "}\""), std::string::npos) << occupy;
    EXPECT_NE(occupy.find("held=\"{held_" + two(claim) + "}\""), std::string::npos) << occupy;
    EXPECT_NE(leaf.find("ahead_of=\"held_" + two(claim) + "\""), std::string::npos) << leaf;
    EXPECT_NE(occupy.find("approach=\"SELECT "), std::string::npos) << occupy;
    const auto other = tag("<SubTree", "node=\"" + compiled.leaves.at(path("Occupying_CappingModule")).at("node") + "\"");
    EXPECT_NE(other.find("approach=\"\""), std::string::npos) << other << ": nothing waits for its turn, nothing is asked";
}

TEST(Compile, APlaceIsOccupiedByWhatItsResourceIs)
{
    const auto &f = fixture();
    auto reading = f.reading;
    for (auto &capability : reading.capabilities) // the move's place must be occupied for the task when it ends
        if (capability.meaning == LAB + "Transporting" && capability.path.find("MoveToPosition") != std::string::npos)
        {
            exec::reading::Subject task;
            task.name = "Task";
            task.kind = exec::reading::Subject::Kind::Runtime;
            task.target = LAB + "Task";
            capability.subjects.push_back(task);
            exec::reading::Term held;
            held.kind = exec::reading::Term::Kind::Condition;
            held.property = LAB + "OccupiedBy";
            held.op = "eq";
            held.subject = 1;
            held.operand.kind = exec::reading::Operand::Kind::Subject;
            held.operand.index = static_cast<int>(capability.subjects.size()) - 1;
            capability.post.push_back(held);
        }
    const auto compiled = exec::compile::compile(f.graph, f.line, reading, f.info.product);
    const auto &leaf = compiled.leaves.at("ProcessStructures/Main/Processes/MoveToPosition_2");
    const auto holder = leaf.at("bindings").find("_holder=https://smartproductionlab.aau.dk/aas/FillingModule");
    EXPECT_NE(holder, std::string::npos) << leaf.at("bindings");
    EXPECT_NE(leaf.at("post").find("_holder <" + LAB + "OccupiedBy> $task"), std::string::npos) << leaf.at("post");
}

TEST(Compile, RefusesAGraphThatBreaksItsRules)
{
    auto graph = fixture().graph;
    graph.findings.push_back("graph.cycle ProcessStructures/Main");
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

namespace
{
    exec::reading::Term stateIs(const std::string &property, const std::string &value)
    {
        exec::reading::Term t;
        t.kind = exec::reading::Term::Kind::Condition;
        t.property = property;
        t.subject = 0;
        t.op = "eq";
        t.operand.kind = exec::reading::Operand::Kind::Literal;
        t.operand.type = "iri";
        t.operand.value = value;
        return t;
    }

    /// A PackML command's capability on `aas`, at the path of a container it has (`at`: the compiler reads its element).
    exec::reading::Capability command(const std::string &aas, const std::string &at, const std::string &name,
                                      std::vector<std::string> from, const std::string &property, const std::string &to)
    {
        exec::reading::Capability c;
        c.aas = aas;
        c.path = at;
        c.meaning = LAB + name;
        c.subjects = {{exec::reading::Subject::Kind::Fixed, "This shuttle", aas},
                      {exec::reading::Subject::Kind::Runtime, "Task it is done for", LAB + "Task"}};
        exec::reading::Term any;
        any.kind = exec::reading::Term::Kind::Or;
        for (const auto &state : from)
            any.terms.push_back(stateIs(LAB + "PackMLState", LAB + "PackML" + state));
        c.pre = {any};
        auto end = stateIs(property, to);
        end.kind = exec::reading::Term::Kind::Effect;
        end.op = "assign";
        c.end = {end};
        return c;
    }
}

TEST(Compile, TakesWhatAFailedTaskStillHoldsOutOfProductionByItsOwnCommands)
{
    // D64 (7): a resource the failed task still holds, put into Maintenance by that task, from the model's capabilities.
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const std::string shuttle = compiled.roles.at("PlanarShuttle");
    EXPECT_EQ(exec::compile::takeouts(f.line, f.reading, {shuttle}), "") << "a resource without ToMaintenance is left";
    auto reading = f.reading;
    std::map<std::string, std::string> at;                    // the shuttle's containers, by their meaning's name
    for (const auto &c : f.reading.capabilities)
        if (c.aas == shuttle)
            at[c.meaning.substr(c.meaning.rfind('/') + 1)] = c.path;
    ASSERT_TRUE(at.count("Occupying") && at.count("Releasing") && at.count("Transporting")) << at.size();
    reading.capabilities.push_back(command(shuttle, at["Occupying"], "ToMaintenance", {"Stopped", "Idle", "Aborted"},
                                           LAB + "UnitMode", LAB + "MaintenanceMode"));
    reading.capabilities.push_back(command(shuttle, at["Releasing"], "Clearing", {"Aborted"}, LAB + "PackMLState",
                                           LAB + "PackMLStopped"));
    reading.capabilities.push_back(command(shuttle, at["Transporting"], "Starting", {"Idle"}, LAB + "PackMLState",
                                           LAB + "PackMLExecute"));
    const auto fragment = exec::compile::takeouts(f.line, reading, {shuttle});
    EXPECT_NE(fragment.find("Still holds the failed unit"), std::string::npos) << fragment;
    EXPECT_NE(fragment.find("Into Maintenance"), std::string::npos);
    const auto after = fragment.find("name=\"After ");
    EXPECT_NE(after, std::string::npos) << "Clear leads to Stopped, which ToMaintenance takes\n" << fragment;
    EXPECT_EQ(fragment.find("name=\"After ", after + 1), std::string::npos) << "Start leads to Execute, which it does not";
    size_t leaves = 0;
    for (auto i = fragment.find("ID=\"Leaf\""); i != std::string::npos; i = fragment.find("ID=\"Leaf\"", i + 1))
        ++leaves;
    EXPECT_EQ(leaves, 3u) << "ToMaintenance; Clear, then ToMaintenance; no Releasing: the task holds it until the recovery";
    const auto xml = exec::compile::releases(compiled, f.graph, {shuttle}, 4, 250, fragment);
    EXPECT_LT(xml.find("Release what the failed task holds"), xml.find("Take what it still holds out of production"))
        << "the planned Releasings first\n" << xml;
}

TEST(Compile, ARecoveryRunsOnTheUnitItIsGivenAndAFailedShuttleIsStoppedFirst)
{
    // D66 (5): a recovery as modorder plans it (tests/fixtures/recovery_envs.json: its Process and Task AAS, the line's AAS,
    // the table, the shuttle, the operator, the vial), from the resources' own models.
    auto process = nlohmann::json::array(), all = nlohmann::json::array();
    for (const auto &env : load("recovery_envs.json"))
        (process.empty() ? process : all).push_back(env);
    const auto process_env = exec::reading::Environment::fromEnvironments(process);
    const auto line = exec::reading::Environment::fromEnvironments(all);
    const auto info = exec::compile::processInformation(process_env);
    EXPECT_EQ(exec::compile::onLine(line, info.line).size(), line.shells().size()) << "the operator, in no hierarchy, is kept";
    const auto reading = exec::reading::read(line, {LAB + "Free", LAB + "Location"});
    exec::graph::Graph graph;
    for (const auto &sm : process_env.submodels())
        if (sm.value("idShort", "") == "ProcessStructures")
            graph = exec::graph::readGraph(sm, process_env.shells()[0]["id"]);
    const auto compiled = exec::compile::compile(graph, line, reading, info.product);
    EXPECT_TRUE(compiled.admit.empty()) << "it makes no unit";
    bool removed = false;
    for (const auto &[path, leaf] : compiled.leaves)
        if (path.find("RemoveUnit") != std::string::npos)
        {
            removed = true;
            EXPECT_NE(nlohmann::json(leaf).dump().find("{unit}"), std::string::npos) << nlohmann::json(leaf).dump(1);
        }
    EXPECT_TRUE(removed);
    // Each leaf runs the capability it was planned with, also where its resource offers two of one meaning.
    for (const auto &[path, leaf] : compiled.leaves)
    {
        const auto name = path.substr(path.find_last_of('/') + 1);
        for (const std::string own : {"OccupyingInMaintenance", "StoppingInMaintenance", "RemoveUnit"})
            if (name.rfind(own, 0) == 0)
                EXPECT_NE(leaf.at("capability").find("\"" + own + "\""), std::string::npos) << path << ": " << leaf.at("capability");
    }
    const auto claim = std::find_if(compiled.leaves.begin(), compiled.leaves.end(), [](const auto &l)
                                    { return l.first.find("OccupyingInMaintenance") != std::string::npos; });
    ASSERT_NE(claim, compiled.leaves.end());
    EXPECT_EQ(nlohmann::json(claim->second).dump().find("ProductionMode"), std::string::npos) << "claimed in Maintenance";
    const std::string shuttle = "https://smartproductionlab.aau.dk/aas/PlanarShuttle2";
    const auto takeout = exec::compile::takeouts(line, reading, {shuttle});
    EXPECT_NE(takeout.find("name=\"After stopping\""), std::string::npos) << "in Execute: Stop, then ToMaintenance\n" << takeout;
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

namespace
{
    /// A repository holding the fixture's line and, beside it, orders that name the line and its product.
    struct Holding
    {
        std::vector<nlohmann::json> shells;
        std::mutex mutex;
        std::set<std::string> asked;
        exec::reading::Repository repository()
        {
            return {[this] { return shells; },
                    [this](const std::string &id) -> std::optional<nlohmann::json>
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        asked.insert(id);
                        const auto *found = fixture().line.submodel(id);
                        return found ? std::optional(*found) : std::nullopt;
                    }};
        }
        Holding() : shells(fixture().line.shells())
        {
            for (const std::string order : {"Order1", "Order2"})
                shells.push_back({{"id", "https://smartproductionlab.aau.dk/aas/" + order},
                                  {"idShort", order},
                                  {"assetInformation", {{"assetKind", "Instance"}, {"assetType", "https://smartproductionlab.aau.dk/Order"}}},
                                  {"submodels", nlohmann::json::array({nlohmann::json{
                                                    {"type", "ModelReference"},
                                                    {"keys", nlohmann::json::array({nlohmann::json{
                                                                 {"type", "Submodel"}, {"value", order + "/submodels/OrderStatus"}}})}}})}});
        }
    };
}

TEST(LineReader, ReadsWhatTheOrderNeedsAndCompilesTheSame)
{
    const auto &f = fixture();
    Holding holding;
    const auto line = exec::reading::lineEnvironment(holding.repository(), f.process, f.info.line, f.info.product);
    for (const auto &id : holding.asked)
    {
        EXPECT_EQ(id.find("OrderStatus"), std::string::npos) << "an order is not the line's: " << id;
        EXPECT_EQ(id.find("/AssetInterfacesDescription"), std::string::npos) << id;
        EXPECT_EQ(id.find("/Nameplate"), std::string::npos) << id;
    }
    ASSERT_NE(line.shell(f.info.product), nullptr);
    const auto reading = exec::reading::read(line, {LAB + "Free", LAB + "Location"});
    EXPECT_EQ(exec::compile::compile(f.graph, line, reading, f.info.product).xml,
              exec::compile::compile(f.graph, f.line, f.reading, f.info.product).xml);
    EXPECT_EQ(exec::compile::eligibleInstances(f.graph, line, reading),
              exec::compile::eligibleInstances(f.graph, f.line, f.reading));
}

TEST(LineReader, StartsFromTheInstancesTheOrderDeclares)
{
    const auto &f = fixture();
    auto declared = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
    Holding holding;
    const auto line = exec::reading::lineEnvironment(holding.repository(), f.process, f.info.line, f.info.product, declared);
    EXPECT_EQ(line.shell("https://smartproductionlab.aau.dk/aas/ProductionPlanner"), nullptr) << "nothing refers to it";
    const auto reading = exec::reading::read(line, {LAB + "Free", LAB + "Location"});
    EXPECT_EQ(exec::compile::compile(f.graph, line, reading, f.info.product, {}, declared).xml,
              exec::compile::compile(f.graph, f.line, f.reading, f.info.product, {}, declared).xml);
}

TEST(LineReader, AFailedReadIsThrown)
{
    const auto &f = fixture();
    Holding holding;
    auto repository = holding.repository();
    repository.submodel = [](const std::string &id) -> std::optional<nlohmann::json>
    { throw std::runtime_error("GET " + id + ": timeout"); };
    EXPECT_THROW(exec::reading::lineEnvironment(repository, f.process, f.info.line, f.info.product), std::runtime_error);
}
