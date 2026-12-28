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
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/";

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

    const std::set<std::string> JSON_PORTS = {"capability", "subjects", "outcomes", "parameters"};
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
    // the good branch after Filling waits for it and its outcome InTolerance; the reject branch for OutOfTolerance
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Filling") + "=InTolerance\""), std::string::npos);
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Filling") + "=OutOfTolerance\""), std::string::npos);
    EXPECT_NE(compiled.xml.find("when=\"outcome_" + index("Inspection") + "=Passed\""), std::string::npos);
    // a chain of leaves, one Sequence named after its first and its last (a move, the claim there, ...)
    EXPECT_NE(compiled.xml.find("<Sequence name=\"MoveToPosition"), std::string::npos);
    EXPECT_NE(compiled.xml.find(" to "), std::string::npos);
    // each leaf's outcome is its own
    EXPECT_NE(compiled.xml.find("outcome=\"{outcome_" + index("Filling") + "}\""), std::string::npos);
    EXPECT_EQ(compiled.xml.find("<BehaviorTree ID=\"Unit\""), compiled.xml.find("<BehaviorTree"));
    // the branches told are the tree's: each leaf in one, as many as it has Afters
    std::multiset<std::string> told;
    for (const auto &branch : compiled.branches)
        told.insert(branch.begin(), branch.end());
    EXPECT_EQ(told, std::multiset<std::string>(compiled.order.begin(), compiled.order.end()));
    std::size_t afters = 0;
    for (auto at = compiled.xml.find("<After "); at != std::string::npos; at = compiled.xml.find("<After ", at + 1))
        ++afters;
    EXPECT_EQ(compiled.branches.size(), afters);
    const auto &filling = compiled.given.at("ProcessStructures/Main/Processes/Filling");
    EXPECT_TRUE(filling.count("pre") && !filling.count("ends_after"));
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

namespace
{
    std::string path(const std::string &name) { return "ProcessStructures/Main/Processes/" + name; }

    /// The graph with the filling place claimed before the way there, which overlaps the wait for it (execution model 17.1,
    /// D82).
    exec::graph::Graph overlapping()
    {
        auto graph = fixture().graph;
        const auto claim = path("Occupying_FillingModule"), move = path("MoveToPosition_2"), step = path("Filling");
        for (auto &e : graph.edges)
            if (e.first == move && e.second == claim)
                e = {"ProcessStructures/Main/Precedes/ss", claim, move, std::nullopt, std::nullopt, exec::graph::Relation::StartToStart};
            else if (e.second == move)
                e.second = claim;
            else if (e.first == claim && e.second == step)
                e.first = move;
        graph.edges.push_back({"ProcessStructures/Main/Precedes/ee", claim, move, std::nullopt, std::nullopt, exec::graph::Relation::EndToEnd});
        return graph;
    }
}

TEST(Compile, ALeafMayStartWithTheClaimBeforeItAndEndsNoEarlier)
{
    const auto &f = fixture();
    const auto graph = overlapping();
    const auto claim = path("Occupying_FillingModule"), move = path("MoveToPosition_2");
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
    EXPECT_NE(leaf.find("arrives_at=\"" + compiled.leaves.at(claim).at("occupies") + "\""), std::string::npos) << leaf;
    EXPECT_NE(occupy.find("coming=\"true\""), std::string::npos) << occupy << ": the next one's turn comes once this one is there";
    const auto other = tag("<SubTree", "node=\"" + compiled.leaves.at(path("Occupying_CappingModule")).at("node") + "\"");
    EXPECT_NE(other.find("approach=\"\""), std::string::npos) << other << ": nothing waits for its turn, nothing is asked";
    EXPECT_NE(other.find("coming=\"\""), std::string::npos) << other;
}

namespace
{
    /// The reading with a module let go once the shuttle has left it (D86): the moves clear the shuttle's Location as they
    /// start, and the Releasing of the stoppering module needs the shuttle (its subject 1) not to be at its Process.
    exec::reading::Reading leaving(const exec::reading::Reading &before)
    {
        using exec::reading::Operand;
        using exec::reading::Term;
        auto reading = before;
        for (auto &c : reading.capabilities)
            if (c.path.find("MoveToPosition") != std::string::npos)
            {
                Term left;
                left.kind = Term::Kind::Effect;
                left.path = "Start/Term_00";
                left.property = LAB + "Location";
                left.subject = 0;
                left.op = "clear";
                c.start.push_back(left);
            }
            else if (c.meaning == LAB + "Releasing" && c.aas.find("StopperingModule") != std::string::npos)
            {
                exec::reading::Subject place;
                place.name = "Place";
                place.kind = exec::reading::Subject::Kind::Fixed;
                place.target = c.aas + "/submodels/Variables#Measurements.Coordinates.Process";
                c.subjects.push_back(place);
                Term there, gone;
                there.kind = Term::Kind::Condition;
                there.path = "Pre/Term_02/Term_00";
                there.property = LAB + "Location";
                there.subject = 1;
                there.op = "eq";
                there.operand.kind = Operand::Kind::Subject;
                there.operand.index = static_cast<int>(c.subjects.size()) - 1;
                gone.kind = Term::Kind::Not;
                gone.path = "Pre/Term_02";
                gone.terms.push_back(there);
                c.pre.push_back(gone);
            }
        return reading;
    }
}

TEST(Compile, WhatNeedsAPlaceLeftStartsWithTheMoveAndWaitsForItsPre)
{
    const auto &f = fixture();
    const auto reading = leaving(f.reading);
    // the release of the stoppering module with the move out of it, whichever comes before it in the graph
    auto graph = f.graph;
    const auto release = path("Releasing_StopperingModule");
    std::string move;
    for (const auto &e : graph.edges)
        if (e.second == path("Occupying_CappingModule") && e.first.find("MoveToPosition") != std::string::npos)
            move = e.first;
    ASSERT_FALSE(move.empty());
    std::erase_if(graph.edges, [&](const auto &e) { return e.second == release; });
    graph.edges.push_back({"ProcessStructures/Main/Precedes/ss", move, release, std::nullopt, std::nullopt, exec::graph::Relation::StartToStart});
    const auto compiled = exec::compile::compile(graph, f.line, reading, f.info.product);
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
            if (const auto text = xml.substr(at, xml.find("/>", at) - at); text.find(holding) != std::string::npos)
                return text;
        return std::string();
    };
    // the move writes nothing as it starts and nothing is awaited before its call: the shuttle leaves by it
    EXPECT_EQ(compiled.leaves.at(move).at("start"), "");
    const auto goes = tag("<SubTree", "node=\"" + compiled.leaves.at(move).at("node") + "\"");
    EXPECT_NE(goes.find("pre_awaited=\"\""), std::string::npos) << goes;
    const auto lets = tag("<SubTree", "node=\"" + compiled.leaves.at(release).at("node") + "\"");
    EXPECT_NE(lets.find("started_with=\"done_" + two(move) + "\""), std::string::npos) << lets;
    EXPECT_NE(lets.find("pre_awaited=\"ASK { "), std::string::npos) << lets;
    EXPECT_NE(compiled.leaves.at(release).at("pre").find("FILTER NOT EXISTS"), std::string::npos);
    EXPECT_NE(xml.find("after=\"begun_" + two(move) + "\""), std::string::npos) << "it starts once the move has";

    // A failed unit's shuttle stands there and will not leave by itself: the module is let go all the same (17.4).
    const std::string shuttle = compiled.roles.at("PlanarShuttle"), module = compiled.leaves.at(release).at("resource");
    for (const auto &failed : {exec::compile::releases(compiled, graph, {module}), exec::compile::frees(f.line, reading, {module}, shuttle)})
    {
        EXPECT_NE(failed.find("Release StopperingModule"), std::string::npos) << failed;
        EXPECT_NE(failed.find("HeldBy"), std::string::npos) << failed;
        EXPECT_EQ(failed.find("AbsoluteX"), std::string::npos) << failed << ": not where the shuttle is";
    }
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

TEST(Compile, WhatTheCallMeasuredIsCountedByAFormula)
{
    using exec::reading::Operand;
    using exec::reading::Term;
    const auto &f = fixture();
    auto reading = f.reading;
    const std::string module = "https://smartproductionlab.aau.dk/aas/FillingModule", amount = LAB + "MaterialAmount";
    for (auto &capability : reading.capabilities) // the volume ordered when the call starts, corrected by the weight it answers
        if (capability.aas == module && capability.meaning == LAB + "Filling")
        {
            Operand weight, volume, density, beyond;
            for (const auto &t : capability.end)
                if (t.operand.kind == Operand::Kind::Parameter)
                    (t.operand.output ? weight : volume) = t.operand;
            ASSERT_EQ(weight.kind, Operand::Kind::Parameter);
            ASSERT_EQ(volume.kind, Operand::Kind::Parameter);
            exec::reading::Subject required;
            required.name = "RequiredDensity";
            required.kind = exec::reading::Subject::Kind::Requirement;
            required.target = LAB + "Density";
            capability.subjects.push_back(required);
            density.kind = Operand::Kind::Subject;
            density.index = static_cast<int>(capability.subjects.size()) - 1;
            beyond.kind = Operand::Kind::Formula;
            beyond.text = "$0 / $1 - $2";
            beyond.arguments = {weight, density, volume};
            Term used;
            used.kind = Term::Kind::Effect;
            used.property = amount;
            used.op = "decrease";
            for (size_t i = 0; i < capability.subjects.size(); ++i)
                if (capability.subjects[i].kind == exec::reading::Subject::Kind::Fixed && capability.subjects[i].target == module)
                    used.subject = static_cast<int>(i);
            used.operand = volume;
            capability.start.push_back(used);
            used.operand = beyond;
            capability.end.push_back(used);
        }
    exec::reading::Knowledge left;
    left.aas = module;
    left.property = amount;
    left.value_type = "number";
    left.kind = "asserted";
    reading.knowledge.push_back(left);
    const auto compiled = exec::compile::compile(f.graph, f.line, reading, f.info.product);
    const auto &leaf = compiled.leaves.at("ProcessStructures/Main/Processes/Filling");
    const auto ordered = exec::compile::literal(2.0), density = exec::compile::literal(1.0); // as the product states them
    EXPECT_NE(leaf.at("start").find(" - " + ordered + " AS "), std::string::npos) << leaf.at("start");
    const auto endings = nlohmann::json::parse(leaf.at("outcomes"));
    ASSERT_FALSE(endings.empty());
    for (const auto &ending : endings) // in tolerance or not
    {
        const auto update = ending.at("update").get<std::string>();
        EXPECT_NE(update.find("<" + amount + "> "), std::string::npos) << update;
        EXPECT_NE(update.find(" - ($out_fillweight / " + density + " - " + ordered + ") AS "), std::string::npos) << update;
    }
}

namespace
{
    exec::reading::Operand number(double value)
    {
        exec::reading::Operand found;
        found.kind = exec::reading::Operand::Kind::Literal;
        found.type = "number";
        found.value = value;
        return found;
    }

    exec::reading::Term asked(const std::string &property, const std::string &op, exec::reading::Operand operand, int subject = 0)
    {
        exec::reading::Term t;
        t.kind = exec::reading::Term::Kind::Condition;
        t.property = property;
        t.subject = subject;
        t.op = op;
        t.operand = std::move(operand);
        return t;
    }

    /// The fixture's reading with `terms` as the Post of the shuttles' move, and that leaf compiled.
    std::map<std::string, std::string> moveWithPost(exec::reading::Reading reading, const std::vector<exec::reading::Term> &terms)
    {
        const auto &f = fixture();
        for (auto &capability : reading.capabilities)
            if (capability.meaning == LAB + "Transporting" && capability.path.find("MoveToPosition") != std::string::npos)
                capability.post = terms;
        return exec::compile::compile(f.graph, f.line, reading, f.info.product).leaves.at("ProcessStructures/Main/Processes/MoveToPosition_2");
    }

    /// A Derivation of `property` on every shuttle, which its AAS declares it of.
    exec::reading::Reading deriving(const std::string &property, const std::vector<exec::reading::Term> &holds)
    {
        auto reading = fixture().reading;
        std::vector<exec::reading::Knowledge> added;
        for (const auto &k : reading.knowledge)
            if (k.property == LAB + "Location")
            {
                auto variable = k;
                variable.property = property;
                variable.derivation = exec::reading::Derivation{{{exec::reading::Subject::Kind::Fixed, "It", k.aas}}, holds};
                added.push_back(variable);
            }
        reading.knowledge.insert(reading.knowledge.end(), added.begin(), added.end());
        return reading;
    }
}

TEST(Compile, WhatMayBeginWithAClaimIsAskedAsTheClaimAsksItsResource)
{
    // 17.4: somebody serving a unit may be on the filling module still, but it is not in a state in which nobody could claim it
    const auto &f = fixture();
    const auto approach = [&](const std::vector<exec::reading::Term> &pre)
    {
        auto reading = f.reading;
        for (auto &capability : reading.capabilities)
            if (capability.aas == "https://smartproductionlab.aau.dk/aas/FillingModule" && capability.meaning == LAB + "Occupying")
                capability.pre = pre;
        const auto xml = exec::compile::compile(overlapping(), f.line, reading, f.info.product).xml;
        const auto at = xml.find("approach=\"SELECT ") + 10;
        return xml.substr(at, xml.find('"', at) - at);
    };
    const auto anything = approach({});
    EXPECT_NE(anything.find("$occupied &lt;" + LAB + "OccupiedBy&gt; ?on"), std::string::npos) << anything;
    EXPECT_NE(anything.find("?other &lt;" + LAB + "Serves&gt; ?unit } }) } }"), std::string::npos) << anything << ": nothing else asked";
    auto of_the_unit = asked("urn:Clean", "geq", number(1), 1);
    exec::reading::Term either;
    either.kind = exec::reading::Term::Kind::Or;
    either.terms = {asked("urn:Pressure", "geq", number(4)), asked("urn:Pressure", "lt", number(1))};
    exec::reading::Term negated;
    negated.kind = exec::reading::Term::Kind::Not;
    exec::reading::Operand mode;
    mode.kind = exec::reading::Operand::Kind::Literal;
    mode.type = "iri";
    mode.value = "urn:Repair";
    negated.terms = {asked("urn:Mode", "neq", mode)};
    const auto repair = std::string("GRAPH &lt;https://smartproductionlab.aau.dk/state&gt; { $occupied &lt;urn:Mode&gt; ");
    const auto unknown = approach({negated}); // a mode nobody has said contradicts nothing, however the term is put
    EXPECT_NE(unknown.find("|| (EXISTS { " + repair + "?known"), std::string::npos) << unknown;
    EXPECT_NE(unknown.find(" } } &amp;&amp; EXISTS { FILTER NOT EXISTS { " + repair), std::string::npos) << unknown;
    const auto two = approach({of_the_unit, either});
    EXPECT_EQ(two.find("urn:Clean"), std::string::npos) << two << ": the unit's, not the module's";
    // contradicted where the store has a value and neither of the two holds
    const auto pressure = std::string("GRAPH &lt;https://smartproductionlab.aau.dk/state&gt; { $occupied &lt;urn:Pressure&gt; ");
    EXPECT_NE(two.find("|| ((EXISTS { " + pressure), std::string::npos) << two;
    EXPECT_NE(two.find(") }) &amp;&amp; (EXISTS { " + pressure), std::string::npos) << two;
    EXPECT_NE(two.find("&amp;&amp; NOT EXISTS { " + pressure), std::string::npos) << two;
}

TEST(Compile, ALocationIsWhatItsDerivationHolds)
{
    // 7.2: the shuttle is at the place where its coordinates are within 5 mm of the place's, as its own AAS says
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const auto endings = nlohmann::json::parse(compiled.leaves.at("ProcessStructures/Main/Processes/MoveToPosition_2").at("outcomes"));
    const auto shown = endings[0]["awaits"][0].get<std::string>();
    for (const std::string axis : {"AbsoluteX", "AbsoluteY"})
    {
        EXPECT_NE(shown.find("$target_place <" + LAB + axis + ">"), std::string::npos) << shown;
        EXPECT_NE(shown.find("$this_shuttle <" + LAB + axis + ">"), std::string::npos) << shown;
    }
    EXPECT_NE(shown.find("- \"5.0\"^^"), std::string::npos) << shown;
    EXPECT_NE(shown.find("+ \"5.0\"^^"), std::string::npos) << shown;
    EXPECT_EQ(shown.find("vocabulary"), std::string::npos) << shown << ": nothing is read from the vocabulary";
    EXPECT_EQ(shown.find(LAB + "Location"), std::string::npos) << shown << ": the store has no Location";

    auto reading = f.reading;
    for (auto &k : reading.knowledge)
        k.derivation.reset();
    try
    {
        exec::compile::compile(f.graph, f.line, reading, f.info.product);
        FAIL() << "a Location that nothing derives";
    }
    catch (const exec::compile::Refused &refused)
    {
        EXPECT_NE(std::string(refused.what()).find("no Derivation"), std::string::npos) << refused.what();
    }
}

TEST(Compile, ADerivedBooleanIsAskedByWhatItHolds)
{
    exec::reading::Operand formula;                            // half of the shuttle's own X, less 2
    formula.kind = exec::reading::Operand::Kind::Formula;
    formula.text = "($0 / 2) - 2e0";
    exec::reading::Operand x;
    x.kind = exec::reading::Operand::Kind::Fluent;
    x.property = LAB + "AbsoluteX";
    x.index = 0;
    formula.arguments = {x};
    const auto reading = deriving("urn:Charged", {asked("urn:Battery", "geq", number(20)), asked("urn:Range", "gt", formula)});
    exec::reading::Operand yes;
    yes.kind = exec::reading::Operand::Kind::Literal;
    yes.type = "boolean";
    yes.value = true;
    auto no = yes;
    no.value = false;
    const auto post = [&](const std::string &op, const exec::reading::Operand &value)
    { return moveWithPost(reading, {asked("urn:Charged", op, value)}).at("post"); };
    const auto charged = post("eq", yes);
    EXPECT_NE(charged.find("$this_shuttle <urn:Battery> ?v1 } FILTER(?v1 >= \"20.0\"^^"), std::string::npos) << charged;
    EXPECT_NE(charged.find("<" + LAB + "AbsoluteX> ?v2 }"), std::string::npos) << charged;
    EXPECT_NE(charged.find("(( ?v2 / \"2.0\"^^"), std::string::npos) << charged;
    EXPECT_EQ(charged.find("urn:Charged"), std::string::npos) << charged;
    EXPECT_EQ(charged.find("NOT EXISTS"), std::string::npos) << charged;
    EXPECT_EQ(post("neq", no), charged);
    EXPECT_NE(post("eq", no).find("ASK { FILTER NOT EXISTS { GRAPH"), std::string::npos) << post("eq", no);
    EXPECT_EQ(post("neq", yes), post("eq", no));

    formula.text = "max($0, 2)";
    EXPECT_THROW(moveWithPost(deriving("urn:Charged", {asked("urn:Range", "gt", formula)}), {asked("urn:Charged", "eq", yes)}),
                 exec::compile::Refused);
    EXPECT_THROW(moveWithPost(deriving("urn:Charged", {asked("urn:Charged", "eq", yes)}), {asked("urn:Charged", "eq", yes)}),
                 exec::compile::Refused) << "derived from itself";
    EXPECT_THROW(moveWithPost(deriving("urn:Charged", {}), {asked("urn:Charged", "eq", yes)}), exec::compile::Refused);
}

TEST(Compile, NothingGoesAheadToAPlaceThatTheUnitOnItComesBackTo)
{
    // The vial filled twice leaves the filling module for its first stopper and keeps it: a shuttle waiting there would be in
    // its way (Order0116). Where a unit goes once, as to inspection, and in a graph of such steps alone, nothing changes.
    auto process = nlohmann::json::array();
    const auto given = load("two_fills_envs.json");
    for (const auto &env : given["envs"])
        if (env["assetAdministrationShells"][0]["id"] == AAS + "Order0001Process")
            process.push_back(env);
    const auto made = exec::reading::Environment::fromEnvironments(process);
    exec::graph::Graph graph;
    for (const auto &sm : made.submodels())
        if (sm.value("idShort", "") == "ProcessStructures")
            graph = exec::graph::readGraph(sm, made.shells()[0]["id"]);
    using exec::graph::Relation;
    const auto between = [](const exec::graph::Graph &g, const std::string &first, const std::string &second)
    {
        std::multiset<Relation> found;
        for (const auto &e : g.edges)
            if (e.first == path(first) && e.second == path(second))
                found.insert(e.relation);
        return found;
    };
    const std::multiset<Relation> ahead = {Relation::StartToStart, Relation::EndToEnd}, once = {Relation::EndToStart};
    const auto changed = exec::graph::withoutGoingAheadOfAReturn(graph);
    for (const auto &[claim, move] : {std::pair{"Occupying_FillingModule", "MoveToPosition_2"}, {"Occupying_StopperingModule", "MoveToPosition_3"}})
    {
        EXPECT_EQ(between(graph, claim, move), ahead) << claim;
        EXPECT_EQ(between(changed, claim, move), once) << claim;
    }
    EXPECT_EQ(between(changed, "Occupying_InspectionModule", "MoveToPosition_6"), ahead);
    EXPECT_EQ(between(changed, "Occupying_UnloadingModule", "MoveToPosition_7"), ahead);

    const auto plain = overlapping();
    const auto same = exec::graph::withoutGoingAheadOfAReturn(plain);
    ASSERT_EQ(same.edges.size(), plain.edges.size());
    for (size_t i = 0; i < same.edges.size(); ++i)
        EXPECT_EQ(same.edges[i].relation, plain.edges[i].relation) << same.edges[i].path;
}

TEST(Compile, WhatIsInAUnitFollowsFromTheEntryEachStepPutsIn)
{
    // A vial filled twice and stoppered twice, of the same liquid and the same stopper (D91; planned by pddl-planner on the lab's
    // line, tests/fixtures/two_fills_envs.json): two steps of one capability, each with its own entry of the bill of material.
    auto process = nlohmann::json::array(), line = nlohmann::json::array();
    const auto given = load("two_fills_envs.json");
    for (const auto &env : given["envs"])
        (env["assetAdministrationShells"][0]["id"] == AAS + "Order0001Process" ? process : line).push_back(env);
    const auto made = exec::reading::Environment::fromEnvironments(process), on = exec::reading::Environment::fromEnvironments(line);
    exec::graph::Graph graph;
    for (const auto &sm : made.submodels())
        if (sm.value("idShort", "") == "ProcessStructures")
            graph = exec::graph::readGraph(sm, made.shells()[0]["id"]);
    const auto compiled = exec::compile::compile(graph, on, exec::reading::read(on, {LAB + "Free", LAB + "Location"}),
                                                 exec::compile::processInformation(made).product);
    const auto state = [](const std::string &unit, const std::string &property, const std::string &value)
    { return "GRAPH <https://smartproductionlab.aau.dk/state> { $" + unit + " <" + LAB + property + "> " + value + " }"; };
    const auto count = [](const std::string &text, const std::string &part)
    {
        size_t n = 0;
        for (size_t at = 0; (at = text.find(part, at)) != std::string::npos; at += part.size())
            ++n;
        return n;
    };
    const struct
    {
        std::string step, unit, entry, closes;
    } steps[] = {{"Filling", "unit_being_filled", "FrontCompound", ""}, {"Stoppering", "unit_stoppered", "MiddleStopper", "false"},
                 {"Filling_2", "unit_being_filled", "RearCompound", ""}, {"Stoppering_2", "unit_stoppered", "EndStopper", "true"}};
    for (const auto &s : steps)
    {
        const auto &leaf = compiled.leaves.at("ProcessStructures/Main/Processes/" + s.step);
        const auto in = state(s.unit, "Incorporated", "<" + AAS + "Vial2mLTwoFills/submodels/HierarchicalStructures#EntryNode." + s.entry + ">");
        EXPECT_NE(leaf.at("pre").find("FILTER NOT EXISTS { " + in + " }"), std::string::npos) << s.step << " " << leaf.at("pre");
        EXPECT_NE(leaf.at("pre").find(state(s.unit, "Closed", "false")), std::string::npos) << s.step << " " << leaf.at("pre");
        for (const auto &outcome : nlohmann::json::parse(leaf.at("outcomes")))
        {
            // One entry goes in, and nothing that is in goes out: no other value of the property is named.
            const std::string update = outcome.value("update", "");
            EXPECT_EQ(count(update, "INSERT { " + in), 1u) << s.step << " " << update;
            EXPECT_EQ(count(update, state(s.unit, "Incorporated", "")), 0u) << s.step;
            EXPECT_EQ(count(update, "$" + s.unit + " <" + LAB + "Incorporated> "), 1u) << s.step << " " << update;
            if (!s.closes.empty())
                EXPECT_EQ(count(update, "INSERT { " + state(s.unit, "Closed", s.closes)), 1u) << s.step << " " << update;
        }
    }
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

TEST(Compile, AdmitsAUnitWhereTheLoadingModuleTakesItFrom)
{
    const auto &f = fixture();
    const std::string loading = AAS + "LoadingModule";
    EXPECT_EQ(exec::compile::start(f.reading, {loading, AAS + "StopperingModule", AAS + "UnloadingModule"}), AAS + "InputNest");
    EXPECT_THROW(exec::compile::start(f.reading, {AAS + "StopperingModule", AAS + "UnloadingModule"}), exec::compile::Refused);
    auto elsewhere = f.reading;                               // the nest carried away: there is nowhere to take one from
    for (auto &k : elsewhere.knowledge)
        if (k.aas == AAS + "InputNest" && k.property == LAB + "MountedAt")
            k.initial.reset();
    EXPECT_THROW(exec::compile::start(elsewhere, {loading}), exec::compile::Refused);
    auto by_hand = f.reading;                                 // a resource that hands in what it is loaded with itself: no nest
    for (auto &c : by_hand.capabilities)
        if (c.aas == loading)
            for (auto &s : c.subjects)
                if (s.target == AAS + "types/Nest")
                    s = {exec::reading::Subject::Kind::Fixed, s.name, loading};
    EXPECT_EQ(exec::compile::start(by_hand, {loading}), loading);
}

TEST(Compile, AUnitGivenToTheSecondLoadingModuleIsTakenFromThatOnesNest)
{
    // The line with a second loading module and nest, the first's described alike: the graph was planned on the first.
    const auto &f = fixture();
    auto line = nlohmann::json::array();
    for (const auto &env : load("line_envs.json"))
    {
        const std::string id = env["assetAdministrationShells"][0]["id"];
        if (id == f.process.shells()[0]["id"])
            continue;
        line.push_back(env);
        if (id != AAS + "LoadingModule" && id != AAS + "InputNest")
            continue;
        auto text = env.dump();
        for (const std::string name : {"LoadingModule", "InputNest"})
            for (size_t at = 0; (at = text.find(AAS + name, at)) != std::string::npos; at += AAS.size() + name.size() + 1)
                text.insert(at + AAS.size() + name.size(), "2");
        line.push_back(nlohmann::json::parse(text));
    }
    const auto both = exec::reading::Environment::fromEnvironments(line);
    const auto reading = exec::reading::read(both, {LAB + "Free", LAB + "Location"});
    const auto loading = [](const exec::compile::Compiled &compiled, const std::string &step)
    { return compiled.leaves.at("ProcessStructures/Main/Processes/" + step).at("bindings"); };
    const auto first = exec::compile::compile(f.graph, both, reading, f.info.product, {{"LoadingModule", AAS + "LoadingModule"}});
    EXPECT_EQ(first.roles.at("InputNest"), AAS + "InputNest");
    const auto second = exec::compile::compile(f.graph, both, reading, f.info.product, {{"LoadingModule", AAS + "LoadingModule2"}, {"InputNest", AAS + "InputNest"}});
    EXPECT_EQ(second.roles.at("InputNest"), AAS + "InputNest2");
    EXPECT_NE(loading(second, "Occupying_LoadingModule").find("=" + AAS + "InputNest2"), std::string::npos) << loading(second, "Occupying_LoadingModule");
    EXPECT_NE(second.admit.at("update").find("HeldBy"), std::string::npos);
}

TEST(Compile, OfTwoLoadingModulesAUnitStartsAtTheOneItsRoleIsFilledWith)
{
    auto reading = fixture().reading;
    const auto capabilities = reading.capabilities;
    const auto knowledge = reading.knowledge;
    const auto second = [](std::string &id)
    {
        if (id == AAS + "LoadingModule" || id == AAS + "InputNest")
            id += "2";
    };
    for (auto c : capabilities)
        if (c.aas == AAS + "LoadingModule")
        {
            second(c.aas);
            for (auto &s : c.subjects)
                second(s.target);
            reading.capabilities.push_back(c);
        }
    for (auto k : knowledge)
        if (k.aas == AAS + "InputNest")
        {
            second(k.aas);
            if (k.subject)
                second(*k.subject);
            if (k.initial && k.initial->is_string())
            {
                auto value = k.initial->get<std::string>();
                second(value);
                k.initial = value;
            }
            reading.knowledge.push_back(k);
        }
    EXPECT_EQ(exec::compile::start(reading, {AAS + "LoadingModule"}), AAS + "InputNest");
    EXPECT_EQ(exec::compile::start(reading, {AAS + "LoadingModule2"}), AAS + "InputNest2");
    EXPECT_THROW(exec::compile::start(reading, {AAS + "LoadingModule", AAS + "LoadingModule2"}), exec::compile::Refused);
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
    // What a task of a run that is gone holds: the operator let go, the shuttle with the vial on it taken out of production.
    const std::string person = "https://smartproductionlab.aau.dk/aas/Operator1";
    const auto freed = exec::compile::frees(line, reading, {person, shuttle}, shuttle);
    EXPECT_NE(freed.find("Release Operator1"), std::string::npos) << freed;
    EXPECT_EQ(freed.find("Release PlanarShuttle2"), std::string::npos) << "not with the vial on it";
    EXPECT_NE(freed.find("Take PlanarShuttle2 out of production"), std::string::npos);
    const auto emptied = exec::compile::frees(line, reading, {shuttle}, "");
    EXPECT_NE(emptied.find("Release PlanarShuttle2"), std::string::npos) << "with nothing on it, it is let go";
    EXPECT_EQ(emptied.find("out of production"), std::string::npos);
    EXPECT_NE(exec::compile::frees(line, reading, {}, shuttle).find("Take PlanarShuttle2 out of production"), std::string::npos)
        << "also where the device has forgotten the claim";
    EXPECT_EQ(exec::compile::frees(line, reading, {}, ""), "");
}

TEST(Compile, AChangeoverAsksForASidesStepsAtOnceAndPutsNoModuleWhereOneStands)
{
    // D85: a changeover as modorder plans it (tests/fixtures/changeover_envs.json: its Process and Task AAS, the vial, the modules, the
    // line with its places, the operator, the lots and parts): two modules change places, one leaves, two are refilled.
    auto process = nlohmann::json::array(), all = nlohmann::json::array();
    for (const auto &env : load("changeover_envs.json"))
        (process.empty() ? process : all).push_back(env);
    const auto process_env = exec::reading::Environment::fromEnvironments(process);
    const auto line = exec::reading::Environment::fromEnvironments(all);
    const auto info = exec::compile::processInformation(process_env);
    const auto reading = exec::reading::read(line, {LAB + "Free", LAB + "Location"});
    exec::graph::Graph graph;
    for (const auto &sm : process_env.submodels())
        if (sm.value("idShort", "") == "ProcessStructures")
            graph = exec::graph::readGraph(sm, process_env.shells()[0]["id"]);
    const auto compiled = exec::compile::compile(graph, line, reading, info.product);
    EXPECT_TRUE(compiled.admit.empty()) << "it makes no unit";
    std::map<std::string, int> steps;
    for (const auto &[path, leaf] : compiled.leaves)
    {
        const auto name = path.substr(path.find_last_of('/') + 1), text = nlohmann::json(leaf).dump();
        const auto kind = name.substr(0, name.find('_'));
        ++steps[kind];
        if (kind == "MountModule")
        {
            // Nothing stands there: no thing the store knows is installed at the place.
            EXPECT_NE(text.find("NOT EXISTS { "), std::string::npos) << nlohmann::json(leaf).dump(1);
            EXPECT_NE(text.find("?any0"), std::string::npos) << nlohmann::json(leaf).dump(1);
            EXPECT_NE(text.find("InstalledAt"), std::string::npos);
        }
        if (kind == "Replenish")
        {
            EXPECT_NE(text.find("AmountWanted"), std::string::npos) << nlohmann::json(leaf).dump(1);
            EXPECT_NE(text.find("Loaded"), std::string::npos) << "what the person says is in it";
            // Enough of it: the amount against the one wanted, both as the store has them.
            const auto post = leaf.count("post") ? nlohmann::json(leaf).at("post").dump() : "";
            EXPECT_NE(post.find("MaterialAmount"), std::string::npos) << post;
            EXPECT_NE(post.find("AmountWanted"), std::string::npos) << post;
            EXPECT_NE(post.find(">="), std::string::npos) << post;
        }
    }
    EXPECT_EQ(steps["DismountModule"], 3);
    EXPECT_EQ(steps["MountModule"], 2);
    EXPECT_EQ(steps["Replenish"], 2);
    // What does not wait for anything but the person is asked of them at once: the three to take off and the two to refill.
    EXPECT_NE(compiled.xml.find("<Parallel"), std::string::npos) << compiled.xml;
}

TEST(Compile, AModuleIsLetGoWithoutTheGraphOfTheTaskThatHeldIt)
{
    // The run whose task holds it is gone (an Abort): the module's own Releasing, the shuttle the vial is on as the one it names.
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const std::string shuttle = compiled.roles.at("PlanarShuttle"), module = "https://smartproductionlab.aau.dk/aas/StopperingModule";
    const auto xml = exec::compile::frees(f.line, f.reading, {module, shuttle, "urn:offers:nothing"}, shuttle, 2, 250);
    EXPECT_NE(xml.find("Release StopperingModule"), std::string::npos) << xml;
    EXPECT_NE(xml.find(shuttle), std::string::npos) << "its condition asks whether the vial is on the shuttle";
    EXPECT_NE(xml.find("num_attempts=\"2\""), std::string::npos);
    size_t leaves = 0;
    for (auto at = xml.find("ID=\"Leaf\""); at != std::string::npos; at = xml.find("ID=\"Leaf\"", at + 1))
        ++leaves;
    EXPECT_EQ(leaves, 1u) << "the module's alone\n" << xml;
}

TEST(Compile, ReleasesWhatAFailedTaskHoldsThroughTheReleasingsItsGraphPlanned)
{
    // Release on failure (spec 17.4, D62): built when a unit fails, from what the store shows its task holding.
    const auto &f = fixture();
    const auto compiled = exec::compile::compile(f.graph, f.line, f.reading, f.info.product);
    const std::string aas = "https://smartproductionlab.aau.dk/aas/";
    const std::string shuttle = compiled.roles.at("PlanarShuttle"), module = aas + "StopperingModule";
    const auto xml = exec::compile::releases(compiled, f.graph, {module, shuttle, "urn:planned:nothing"}, 4, 250);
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
        if (attrib.at("resource") == module && path.find("Releasing") != std::string::npos)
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
