// That a task needs a resource no longer (plan D94): said to a resource that offers to be told (its Dismissing), as the task's use of it ends,
// and to no other. The rule is the same whatever the task is about and whatever the line is made of: the lab's line, whose
// carriers offer it or do not (tests/dismissing.h), a line without anything that moves, a recovery and a changeover.
#include "dismissing.h"
#include "exec/compile.h"
#include "exec/scheduling.h"
#include "exec/use.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace
{
    using exec::graph::Graph;
    using exec::reading::Capability;
    using exec::reading::Environment;
    using exec::reading::Operand;
    using exec::reading::Reading;
    using exec::reading::Subject;
    using exec::reading::Term;

    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/";
    const std::string DISMISSING = exec::scheduling::DISMISSING;

    nlohmann::json given(const std::string &file)
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/" + file);
        const auto found = nlohmann::json::parse(in);
        return found.is_object() ? found["envs"] : found;
    }

    Graph graphOf(const Environment &process)
    {
        for (const auto &sm : process.submodels())
            if (sm.value("idShort", "") == "ProcessStructures")
                return exec::graph::readGraph(sm, process.shells()[0]["id"]);
        throw std::runtime_error("no graph");
    }

    struct Line
    {
        Environment line;
        Reading reading;
        std::string product;
        Graph graph; // as planned
        std::map<std::string, std::vector<std::string>> eligible;
    };

    /// The product filled twice on the lab's line, whose shuttles offer it, or those of `only`.
    Line twoFills(const std::set<std::string> &only = {})
    {
        Line f;
        auto line = nlohmann::json::array();
        for (const auto &env : given("two_fills_envs.json"))
            if (env["assetAdministrationShells"][0]["id"] != AAS + "Order0001Process")
            {
                line.push_back(env);
                if (env["assetAdministrationShells"][0]["idShort"] == "PlanarShuttle1") // a second one
                {
                    auto text = env.dump();
                    dismissing::replaceAll(text, "PlanarShuttle1", "PlanarShuttle2");
                    line.push_back(nlohmann::json::parse(text));
                }
            }
        const auto process = Environment::fromEnvironments(given("two_fills_unclaimed.json"));
        f.product = exec::compile::processInformation(process).product;
        f.graph = graphOf(process);
        f.line = Environment::fromEnvironments(dismissing::offered(line, only));
        f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
        f.eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
        return f;
    }

    /// A task as modorder plans it: its Process and Task AAS first, then what it is about.
    Line task(const std::string &file, bool offered)
    {
        Line f;
        auto process = nlohmann::json::array(), line = nlohmann::json::array();
        for (const auto &env : given(file))
            (process.empty() ? process : line).push_back(env);
        const auto made = Environment::fromEnvironments(process);
        f.product = exec::compile::processInformation(made).product;
        f.graph = graphOf(made);
        f.line = Environment::fromEnvironments(offered ? dismissing::offered(line) : line);
        f.reading = exec::reading::read(f.line, {LAB + "Free", LAB + "Location"});
        f.eligible = exec::compile::eligibleInstances(f.graph, f.line, f.reading);
        return f;
    }

    std::string name(const std::string &p) { return p.substr(p.rfind('/') + 1); }

    std::vector<std::string> leavesOf(const Graph &graph, const std::string &capability)
    {
        std::vector<std::string> found;
        for (const auto &[path, process] : graph.processes)
            if (process.capability == capability)
                found.push_back(path);
        return found;
    }

    std::size_t count(const std::string &text, const std::string &part)
    {
        std::size_t n = 0;
        for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
            ++n;
        return n;
    }

    // ── A line of another kind: a feeder hands blanks to a press, and nothing moves about ──

    const std::string EX = "https://example.org/works/", FEEDER = EX + "Feeder", PRESS = EX + "Press", MAGAZINE = EX + "Magazine",
                      BLANK = EX + "Blank";

    Term is(int subject, const std::string &property, Operand operand, const std::string &op = "eq", Term::Kind kind = Term::Kind::Condition)
    {
        Term term;
        term.kind = kind;
        term.path = "Term";
        term.subject = subject;
        term.property = property;
        term.op = op;
        term.operand = std::move(operand);
        return term;
    }

    Operand about(int subject)
    {
        Operand operand;
        operand.kind = Operand::Kind::Subject;
        operand.index = subject;
        return operand;
    }

    Operand value(const nlohmann::json &literal, const std::string &type)
    {
        Operand operand;
        operand.kind = Operand::Kind::Literal;
        operand.type = type;
        operand.value = literal;
        return operand;
    }

    Capability capability(const std::string &aas, const std::string &meaning, std::vector<Subject> more = {})
    {
        Capability c;
        c.aas = aas;
        c.path = "CapabilityDescription/Capabilities/" + name(meaning);
        c.meaning = meaning;
        c.subjects = {{Subject::Kind::Fixed, "Resource", aas}, {Subject::Kind::Runtime, "Task", LAB + "Task"}};
        c.subjects.insert(c.subjects.end(), more.begin(), more.end());
        return c;
    }

    Line works(bool told)
    {
        const auto effect = [](int subject, const std::string &property, const std::string &op, Operand operand = {})
        { return is(subject, property, std::move(operand), op, Term::Kind::Effect); };
        Line f;
        for (const auto &aas : {FEEDER, PRESS})
        {
            auto occupying = capability(aas, exec::scheduling::OCCUPYING), releasing = capability(aas, exec::scheduling::RELEASING);
            occupying.end = {effect(0, LAB + "OccupiedBy", "assign", about(1))};
            releasing.pre = {is(0, LAB + "OccupiedBy", about(1))};
            releasing.end = {effect(0, LAB + "OccupiedBy", "clear")};
            f.reading.capabilities.insert(f.reading.capabilities.end(), {occupying, releasing});
        }
        const Subject unit{Subject::Kind::Runtime, "Unit", "https://smartproductionlab.aau.dk/Product"};
        auto feeding = capability(FEEDER, EX + "Feeding", {unit, {Subject::Kind::Fixed, "Magazine", MAGAZINE}});
        feeding.pre = {is(2, LAB + "HeldBy", about(3)), is(0, LAB + "OccupiedBy", about(1))};
        feeding.start = {effect(0, LAB + "MaterialAmount", "decrease", value(1.0, "number"))};
        feeding.end = {effect(2, LAB + "HeldBy", "assign", about(0))};
        auto pressing = capability(PRESS, EX + "Pressing", {unit, {Subject::Kind::Runtime, "From", EX + "Feeders"}});
        pressing.pre = {is(2, LAB + "HeldBy", about(3)), is(0, LAB + "OccupiedBy", about(1))};
        pressing.end = {effect(2, LAB + "HeldBy", "assign", about(0))};
        auto dropping = capability(PRESS, EX + "Dropping", {unit});
        dropping.pre = {is(2, LAB + "HeldBy", about(0)), is(0, LAB + "OccupiedBy", about(1))};
        dropping.end = {effect(2, LAB + "HeldBy", "clear")};
        f.reading.capabilities.insert(f.reading.capabilities.end(), {feeding, pressing, dropping});
        if (told) // the press cools down once nobody needs it
        {
            auto dismissing = capability(PRESS, DISMISSING);
            dismissing.pre = {is(0, LAB + "OccupiedBy", about(1))};
            dismissing.end = {effect(0, EX + "Hot", "assign", value(false, "boolean"))};
            f.reading.capabilities.push_back(dismissing);
        }
        for (const auto &aas : {FEEDER, PRESS})
            f.reading.knowledge.push_back({aas, "Variables/Knowledge/OccupiedBy", aas, LAB + "OccupiedBy", "reference", std::nullopt, "observed", std::nullopt});
        std::vector<nlohmann::json> shells;
        std::vector<nlohmann::json> submodels;
        for (const auto &[id, type] : std::map<std::string, std::string>{{FEEDER, "Feeders"}, {PRESS, "Presses"}, {MAGAZINE, "Magazines"}, {BLANK, "Blanks"}})
        {
            const auto reference = [](const std::string &kind, const std::string &to)
            { return nlohmann::json{{"keys", nlohmann::json::array({{{"type", kind}, {"value", to}}})}}; };
            auto offered = nlohmann::json::array();
            for (const auto &c : f.reading.capabilities)
                if (c.aas == id)
                    offered.push_back({{"modelType", "SubmodelElementCollection"}, {"idShort", name(c.path)}, {"value", nlohmann::json::array()}});
            const auto description = id + "/submodels/CapabilityDescription";
            submodels.push_back({{"modelType", "Submodel"}, {"id", description}, {"idShort", "CapabilityDescription"},
                                 {"submodelElements", nlohmann::json::array({{{"modelType", "SubmodelElementCollection"}, {"idShort", "Capabilities"}, {"value", offered}}})}});
            shells.push_back({{"id", id}, {"idShort", name(id)}, {"assetInformation", {{"assetKind", id == BLANK ? "Type" : "Instance"}}},
                              {"derivedFrom", reference("AssetAdministrationShell", EX + type)},
                              {"submodels", nlohmann::json::array({reference("Submodel", description)})}});
        }
        f.line = Environment(shells, submodels);
        f.product = BLANK;
        f.graph.aas = EX + "Process";
        f.graph.name = "ProcessStructures/Main";
        const auto step = [&](const std::string &what, const std::string &role, std::map<int, exec::graph::BoundSubject> subjects)
        {
            exec::graph::Process process;
            process.name = what;
            process.path = f.graph.name + "/Processes/" + what;
            process.capability = EX + what;
            process.binding = exec::graph::Binding{role, std::move(subjects), {}};
            f.graph.processes[process.path] = process;
            return process.path;
        };
        const auto feed = step("Feeding", "Feeder", {}), press = step("Pressing", "Press", {{3, {"Feeder", std::nullopt}}}), drop = step("Dropping", "Press", {});
        f.graph.edges = {{"e1", feed, press, std::nullopt, std::nullopt}, {"e2", press, drop, std::nullopt, std::nullopt}};
        for (const auto &[role, type] : std::map<std::string, std::string>{{"Feeder", "Feeders"}, {"Press", "Presses"}})
        {
            f.graph.roles[role].type = EX + type;
            f.eligible[role] = {EX + role};
        }
        return f;
    }
}

TEST(Dismissing, TheCodeNamesNothingOfOneLine)
{
    // What a line is made of the controller reads from its AASs. The comments may name examples, the code may not.
    const std::vector<std::string> names = {"shuttle", "planar", "vial", "syringe", "stopper", "crimp", "capping", "filling", "xbot", "conveyor", "robot"};
    const std::string root = std::string(FIXTURES_DIR) + "/../../";
    std::size_t files = 0;
    for (const auto *dir : {"src", "include"})
        for (const auto &entry : std::filesystem::recursive_directory_iterator(root + dir))
        {
            if (!entry.is_regular_file() || (entry.path().extension() != ".cpp" && entry.path().extension() != ".h"))
                continue;
            ++files;
            std::ifstream in(entry.path());
            std::string line;
            for (int number = 1; std::getline(in, line); ++number)
            {
                for (auto at = line.find("//"); at != std::string::npos; at = line.find("//", at + 1))
                    if (at == 0 || line[at - 1] != ':') // not an address
                    {
                        line.erase(at);
                        break;
                    }
                std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                for (const auto &word : names)
                    EXPECT_EQ(line.find(word), std::string::npos) << entry.path().filename() << ":" << number << " names a " << word << ": " << line;
            }
        }
    EXPECT_GT(files, 30u);
}

TEST(Dismissing, ACarrierIsToldAsTheUnitsUseOfItEndsAndAModuleThatOffersNothingIsNot)
{
    const auto f = twoFills();
    const auto graph = exec::use::withUses(f.graph, f.reading, f.eligible);
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.product);
    std::size_t told = 0, given_back = 0;
    for (const auto &use : graph.uses)
        for (const auto &free : use.frees)
        {
            const auto &leaf = compiled.leaves.at(free);
            const bool carrier = use.role == "PlanarShuttle";
            EXPECT_EQ(graph.processes.at(free).capability, carrier ? DISMISSING : exec::scheduling::RELEASING) << free;
            EXPECT_EQ(leaf.at("ID"), carrier ? "FreeLeaf" : "GiveLeaf") << free;
            ++(carrier ? told : given_back);
            if (!carrier)
                continue;
            EXPECT_NE(leaf.at("pre").find("Occupancy"), std::string::npos) << "with nothing on it\n" << leaf.at("pre");
            EXPECT_NE(leaf.at("gone").find("HeldBy"), std::string::npos) << "the use ends once this unit is off it\n" << leaf.at("gone");
            EXPECT_EQ(leaf.at("gone").find("Occupancy"), std::string::npos) << leaf.at("gone");
            EXPECT_EQ(leaf.at("gone").find("$ "), std::string::npos) << "a variable without a name: " << leaf.at("gone");
            EXPECT_NE(leaf.at("gone_bindings").find("={unit}"), std::string::npos) << leaf.at("gone_bindings");
            EXPECT_EQ(leaf.at("subjects").find("\"task\""), std::string::npos) << "in the run's session: " << leaf.at("subjects");
            EXPECT_NE(leaf.at("outcomes").find("KeepsPlace"), std::string::npos) << leaf.at("outcomes");
        }
    EXPECT_GT(told, 1u) << "on each branch";
    EXPECT_GT(given_back, 4u);
    EXPECT_EQ(compiled.xml.find("Releasing_PlanarShuttle"), std::string::npos) << "occupied for the run, it is not released for a unit";
    EXPECT_NO_THROW(exec::scheduling::problem(graph, f.line, f.reading, f.eligible, {"urn:t:1", "urn:t:2"}));

    // A unit that failed: the same step where nothing is on it any more, so a loaded one stays where it is.
    const auto carrier = compiled.roles.at("PlanarShuttle");
    const auto released = exec::compile::releases(compiled, graph, {carrier, AAS + "FillingModule"});
    EXPECT_EQ(count(released, "ID=\"FreeLeaf\""), 1u) << released;
    EXPECT_NE(released.find("Occupancy"), std::string::npos) << released;
    EXPECT_NE(released.find("gone=\"ASK"), std::string::npos) << released;
}

TEST(Dismissing, OfACarrierThatOffersNothingOnlyTheUseEnds)
{
    const auto f = twoFills({"PlanarShuttle1"}); // of two
    const auto graph = exec::use::withUses(f.graph, f.reading, f.eligible);
    for (const auto *instance : {"PlanarShuttle1", "PlanarShuttle2"})
    {
        const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.product, {{"PlanarShuttle", AAS + instance}});
        for (const auto &use : graph.uses)
            if (use.role == "PlanarShuttle")
                for (const auto &free : use.frees)
                    EXPECT_EQ(compiled.leaves.at(free).at("ID"), std::string(instance) == "PlanarShuttle1" ? "FreeLeaf" : "GiveLeaf") << instance;
    }
    const auto start = exec::compile::occupies(f.line, f.reading, {AAS + "PlanarShuttle1", AAS + "PlanarShuttle2", AAS + "FillingModule"});
    EXPECT_EQ(count(start, "<ForceSuccess name=\"Occupy "), 3u);
    EXPECT_EQ(count(start, "name=\"Dismiss "), 1u) << start;
}

TEST(Dismissing, ARunTellsWhatNobodyUsesAsItBeginsAndAsItEnds)
{
    const auto f = twoFills();
    const auto start = exec::compile::occupies(f.line, f.reading, {AAS + "PlanarShuttle1", AAS + "FillingModule"});
    const auto occupied = start.find("name=\"Occupy PlanarShuttle1\""), told = start.find("name=\"Dismiss PlanarShuttle1\"");
    ASSERT_NE(told, std::string::npos) << start;
    EXPECT_LT(occupied, told) << "it takes that from its occupant only";
    EXPECT_NE(start.find("Is so already"), std::string::npos) << "one that keeps no place is not called";
    EXPECT_EQ(start.find("Dismiss FillingModule"), std::string::npos);

    const auto end = exec::compile::frees(f.line, f.reading, {AAS + "PlanarShuttle1"}, "", 1, 250, true, true);
    EXPECT_LT(end.find("name=\"Dismiss PlanarShuttle1\""), end.find("name=\"Release PlanarShuttle1\"")) << end;
    const auto before_a_recovery = exec::compile::frees(f.line, f.reading, {AAS + "PlanarShuttle1"}, "", 1, 250, true);
    EXPECT_EQ(before_a_recovery.find("Dismiss "), std::string::npos) << "its plan does it, from how the line is";
}

TEST(Dismissing, ALineWithoutAnythingThatMovesRunsAndIsToldNothing)
{
    const auto f = works(false);
    const auto graph = exec::use::withUses(f.graph, f.reading, f.eligible);
    EXPECT_TRUE(leavesOf(graph, DISMISSING).empty());
    EXPECT_EQ(graph.uses.size(), 2u) << "the feeder and the press, each once";
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.product);
    EXPECT_EQ(count(compiled.xml, "ID=\"TakeLeaf\""), 2u) << compiled.xml;
    EXPECT_EQ(count(compiled.xml, "ID=\"GiveLeaf\""), 2u) << compiled.xml;
    EXPECT_EQ(compiled.xml.find("ismiss"), std::string::npos) << compiled.xml;
    const auto start = exec::compile::occupies(f.line, f.reading, {FEEDER, PRESS});
    EXPECT_EQ(count(start, "<ForceSuccess name=\"Occupy "), 2u) << start;
    EXPECT_EQ(start.find("ismiss"), std::string::npos) << start;
    EXPECT_EQ(exec::compile::frees(f.line, f.reading, {FEEDER, PRESS}, "", 1, 250, true, true).find("ismiss"), std::string::npos);
}

TEST(Dismissing, AnyResourceMayOfferItNotOnlyOneThatMoves)
{
    const auto f = works(true);
    const auto graph = exec::use::withUses(f.graph, f.reading, f.eligible);
    ASSERT_EQ(leavesOf(graph, DISMISSING).size(), 1u);
    const auto told = leavesOf(graph, DISMISSING).front();
    EXPECT_EQ(graph.processes.at(told).binding->role, "Press");
    const auto after = graph.before().at(told);
    EXPECT_EQ(after.size(), 1u);
    EXPECT_EQ(name(*after.begin()), "Dropping") << "once the last step there has ended";
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.product);
    EXPECT_EQ(compiled.leaves.at(told).at("ID"), "FreeLeaf");
    EXPECT_EQ(compiled.xml.find("$ "), std::string::npos) << compiled.xml;
}

TEST(Dismissing, ARecoveryTellsWhatItUsedUnlessItsPlanDoes)
{
    const auto f = task("recovery_envs.json", true);
    ASSERT_TRUE(leavesOf(f.graph, DISMISSING).empty()) << "planned before there was one";
    const auto graph = exec::use::withDismissals(f.graph, f.reading, f.eligible);
    const auto told = leavesOf(graph, DISMISSING);
    ASSERT_EQ(told.size(), 1u) << "the shuttle; the operator offers nothing";
    const auto &leaf = graph.processes.at(told.front());
    const auto after = graph.after().at(told.front());
    ASSERT_EQ(after.size(), 1u);
    EXPECT_EQ(graph.processes.at(*after.begin()).capability, exec::scheduling::RELEASING);
    EXPECT_EQ(graph.processes.at(*after.begin()).binding->role, leaf.binding->role);
    EXPECT_EQ(graph.before().at(*after.begin()).size(), 1u) << "what the Releasing waited for the other waits for now";
    EXPECT_EQ(graph.before().at(told.front()), f.graph.before().at(*after.begin()));
    const auto compiled = exec::compile::compile(graph, f.line, f.reading, f.product);
    EXPECT_EQ(compiled.leaves.at(told.front()).at("ID"), "TellLeaf") << "the task does not depend on it";
    EXPECT_NE(compiled.leaves.at(told.front()).at("subjects").find("\"task\""), std::string::npos) << "occupied for the task";

    EXPECT_EQ(exec::use::withDismissals(graph, f.reading, f.eligible).processes.size(), graph.processes.size()) << "once";
    const auto without = task("recovery_envs.json", false);
    EXPECT_EQ(exec::use::withDismissals(without.graph, without.reading, without.eligible).processes.size(), without.graph.processes.size());
}

TEST(Dismissing, AChangeoverOfModulesThatOfferNothingIsRunAsPlanned)
{
    const auto f = task("changeover_envs.json", true);
    const auto graph = exec::use::withDismissals(f.graph, f.reading, f.eligible);
    EXPECT_EQ(graph.processes.size(), f.graph.processes.size());
    EXPECT_EQ(graph.edges.size(), f.graph.edges.size());
}
