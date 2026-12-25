// The process graph's reader (exec/graph.h): the lab's first planned order's ProcessStructure, read as aaspire-tools'
// modplan.execution.graph reads it (its reading of the same fixture in process_structure.reading.json).
#include "exec/graph.h"

#include <gtest/gtest.h>

#include <fstream>

namespace
{
    nlohmann::json load(const std::string &name)
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/" + name);
        return nlohmann::json::parse(in);
    }

    nlohmann::json optional(const std::optional<std::string> &value)
    {
        return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
    }

    nlohmann::json reading(const exec::graph::Graph &g)
    {
        nlohmann::json out = {{"aas", g.aas}, {"name", g.name}, {"processes", nlohmann::json::object()},
                              {"edges", nlohmann::json::array()}, {"roles", nlohmann::json::object()},
                              {"findings", g.findings}};
        for (const auto &[path, p] : g.processes)
        {
            nlohmann::json binding = nullptr;
            if (p.binding)
            {
                binding = {{"role", p.binding->role}, {"subjects", nlohmann::json::object()},
                           {"inputs", nlohmann::json::array()}};
                for (const auto &[i, s] : p.binding->subjects)
                    binding["subjects"][std::to_string(i)] = {{"role", s.role}, {"path", optional(s.path)}};
                for (const auto &input : p.binding->inputs)
                {
                    auto source = nlohmann::json::array();
                    for (const auto &[type, value] : input.source)
                        source.push_back({type, value});
                    binding["inputs"].push_back({{"name", input.name}, {"variable", input.variable},
                                                 {"value", optional(input.value)}, {"source", source}});
                }
            }
            out["processes"][path] = {{"name", p.name}, {"capability", p.capability}, {"refines", optional(p.refines)},
                                      {"binding", binding}};
        }
        for (const auto &e : g.edges)
            out["edges"].push_back({{"path", e.path}, {"first", e.first}, {"second", e.second},
                                    {"outcome", optional(e.outcome)}, {"condition", optional(e.condition)}});
        for (const auto &[name, r] : g.roles)
            out["roles"][name] = {{"type", optional(r.type)}, {"only", r.only}, {"distinct_from", r.distinct_from}};
        return out;
    }
}

TEST(Graph, ReadsAProcessStructureAsModplanDoes)
{
    const auto graph = exec::graph::readGraph(load("process_structure.json"),
                                              "https://smartproductionlab.aau.dk/aas/Order0004Process");
    const auto expected = load("process_structure.reading.json");
    const auto found = reading(graph);
    for (const auto *key : {"aas", "name", "roles", "edges", "findings"})
        EXPECT_EQ(found[key], expected[key]) << key;
    ASSERT_EQ(found["processes"].size(), expected["processes"].size());
    for (const auto &[path, process] : expected["processes"].items())
        EXPECT_EQ(found["processes"][path], process) << path;
}

TEST(Graph, KnowsWhatComesBeforeAndAfterAProcess)
{
    const auto graph = exec::graph::readGraph(load("process_structure.json"), "p");
    const auto after = graph.after(), before = graph.before();
    const std::string filling = "ProcessStructures/Main/Processes/Filling";
    ASSERT_TRUE(after.count(filling));
    for (const auto &next : after.at(filling))
        EXPECT_TRUE(before.at(next).count(filling));
}

TEST(Graph, RefusesASubmodelThatIsNoProcessStructures)
{
    EXPECT_THROW(exec::graph::readGraph({{"idShort", "Policy"}}, "p"), std::invalid_argument);
    EXPECT_FALSE(exec::graph::holdsGraphs({{"idShort", "Policy"}}));
    // A graph of before D77 is a graph, refused: not a Process AAS without one.
    auto old = load("process_structure.json");
    EXPECT_TRUE(exec::graph::holdsGraphs(old));
    old["semanticId"]["keys"][0]["value"] = "https://smartproductionlab.aau.dk/ProcessStructure/2/0/Submodel";
    EXPECT_TRUE(exec::graph::holdsGraphs(old));
    EXPECT_THROW(exec::graph::readGraph(old, "p"), std::invalid_argument);
}

TEST(Graph, TakesOneStructureAndItsOwnElementsOnly)
{
    auto sm = load("process_structure.json");
    auto other = sm["submodelElements"][0];
    other["idShort"] = "Other"; // its references still name Main's processes and roles
    auto two = sm, stray = sm;
    two["submodelElements"].push_back(other);
    EXPECT_THROW(exec::graph::readGraph(two, "p"), std::invalid_argument);
    stray["submodelElements"][0] = other;
    const auto graph = exec::graph::readGraph(stray, "p");
    EXPECT_EQ(graph.name, "ProcessStructures/Other");
    EXPECT_FALSE(graph.findings.empty());
    sm["submodelElements"] = nlohmann::json::array();
    EXPECT_THROW(exec::graph::readGraph(sm, "p"), std::invalid_argument);
}

TEST(Graph, SaysWhatBreaksTheGraphsOwnRules)
{
    auto sm = load("process_structure.json");
    for (auto &top : sm["submodelElements"][0]["value"])
        if (top["idShort"] == "Precedes")
        {
            auto edge = top["value"][0];               // an edge back from its second to its first: a cycle
            std::swap(edge["first"], edge["second"]);
            edge["idShort"] = "ZZ_back";
            top["value"].push_back(edge);
        }
    const auto graph = exec::graph::readGraph(sm, "p");
    EXPECT_NE(std::find(graph.findings.begin(), graph.findings.end(), "graph.cycle ProcessStructures/Main"), graph.findings.end());
}

namespace
{
    /// The graph of process_structure.json with its first plain edge given the relations `kinds`, each an edge of its own.
    exec::graph::Graph related(const std::vector<std::string> &kinds, bool guarded = false)
    {
        const std::string S = "https://smartproductionlab.aau.dk/ProcessStructure/Precedes";
        const auto sid = [](const std::string &id) { return nlohmann::json{{"keys", {{{"type", "GlobalReference"}, {"value", id}}}}}; };
        auto sm = load("process_structure.json");
        for (auto &top : sm["submodelElements"][0]["value"])
            if (top["idShort"] == "Precedes")
                for (auto &edge : top["value"])
                    if (edge["modelType"] == "RelationshipElement")
                    {
                        const auto plain = edge;
                        const std::string name = plain["idShort"];
                        edge["idShort"] = "Removed";
                        for (const auto &kind : kinds)
                        {
                            auto timed = plain;
                            timed["idShort"] = name + "_" + kind;
                            timed["modelType"] = "AnnotatedRelationshipElement";
                            timed["annotations"] = nlohmann::json::array();
                            timed["annotations"].push_back({{"idShort", "Relation"}, {"modelType", "Property"}, {"valueType", "xs:string"},
                                                            {"semanticId", sid(S + "/Relation/1/0")}, {"value", kind}});
                            if (guarded)
                                timed["annotations"].push_back({{"idShort", "Outcome"}, {"modelType", "ReferenceElement"},
                                                                {"semanticId", sid(S + "/Outcome/1/0")}, {"value", sid("urn:o")}});
                            top["value"].push_back(timed);
                        }
                        auto &all = top["value"];
                        all.erase(std::find_if(all.begin(), all.end(), [](const auto &e) { return e["idShort"] == "Removed"; }));
                        return exec::graph::readGraph(sm, "p");
                    }
        throw std::runtime_error("no plain edge");
    }

    std::vector<std::string> relationFindings(const exec::graph::Graph &graph)
    {
        std::vector<std::string> found;
        for (const auto &finding : graph.findings)
            if (finding.rfind("graph.", 0) == 0)
                found.push_back(finding.substr(0, finding.find(' ')));
        return found;
    }
}

TEST(Graph, AnEdgesRelationSaysWhichEndsItOrders)
{
    using exec::graph::Relation;
    using V = std::vector<std::string>;
    const auto graph = related({"StartToStart", "EndToEnd"});
    EXPECT_EQ(relationFindings(graph), V{});
    std::vector<exec::graph::Edge> timed;
    for (const auto &edge : graph.edges)
        if (edge.relation != Relation::EndToStart)
            timed.push_back(edge);
    ASSERT_EQ(timed.size(), 2u);
    EXPECT_EQ(timed[0].relation, Relation::EndToEnd);
    EXPECT_FALSE(timed[0].decides()) << "it says nothing of whether its second runs";
    EXPECT_EQ(timed[1].relation, Relation::StartToStart);
    EXPECT_TRUE(timed[1].decides());
    EXPECT_TRUE(graph.startsBefore(timed[1].first, timed[1].second));
    EXPECT_FALSE(graph.startsBefore(timed[1].second, timed[1].first));

    EXPECT_EQ(relationFindings(related({"StartToEnd"})), V{"graph.relation"}) << "neither of the two";
    EXPECT_EQ(relationFindings(related({"StartToStart"}, true)), V{"graph.relation"}) << "a relation has no guard";
    const auto alone = relationFindings(related({"EndToEnd"}));
    EXPECT_TRUE(std::count(alone.begin(), alone.end(), "graph.relation")) << "nothing has its first start before its second";
}

namespace
{
    /// Two inspections in parallel, then Unload where both passed and Reject where one failed, each stating `joins` of it.
    nlohmann::json inspected(const std::map<std::string, std::string> &joins)
    {
        const std::string S = "https://smartproductionlab.aau.dk/ProcessStructure";
        const auto sid = [](const std::string &id) { return nlohmann::json{{"keys", {{{"type", "GlobalReference"}, {"value", id}}}}}; };
        const auto process = [&](const std::string &name)
        {
            return nlohmann::json{{"type", "ModelReference"}, {"keys", {{{"type", "Submodel"}, {"value", "urn:s"}},
                                                                        {{"type", "SubmodelElementCollection"}, {"value", "Main"}},
                                                                        {{"type", "SubmodelElementCollection"}, {"value", "Processes"}},
                                                                        {{"type", "SubmodelElementCollection"}, {"value", name}}}}};
        };
        auto processes = nlohmann::json::array(), edges = nlohmann::json::array();
        for (const std::string name : {"Reject", "Side", "Top", "Unload"})
        {
            nlohmann::json made = {{"idShort", name}, {"modelType", "SubmodelElementCollection"},
                                   {"semanticId", sid(S + "/Process/1/0")}, {"value", nlohmann::json::array()}};
            if (joins.count(name))
                made["value"].push_back({{"idShort", "Join"}, {"modelType", "Property"},
                                         {"semanticId", sid(S + "/Process/Join/1/0")}, {"value", joins.at(name)}});
            processes.push_back(made);
        }
        for (const std::string first : {"Side", "Top"})
            for (const auto &[second, outcome] : std::map<std::string, std::string>{{"Reject", "Failed"}, {"Unload", "Passed"}})
                edges.push_back({{"idShort", first + "_" + second}, {"modelType", "AnnotatedRelationshipElement"},
                                 {"semanticId", sid(S + "/Precedes/1/0")}, {"first", process(first)}, {"second", process(second)},
                                 {"annotations", {{{"idShort", "Outcome"}, {"modelType", "ReferenceElement"},
                                                   {"semanticId", sid(S + "/Precedes/Outcome/1/0")}, {"value", sid(outcome)}}}}});
        const nlohmann::json main = {{"idShort", "Main"}, {"modelType", "SubmodelElementCollection"},
                                     {"semanticId", sid(exec::graph::PROCESS_STRUCTURE)},
                                     {"value", {{{"idShort", "Processes"}, {"modelType", "SubmodelElementCollection"},
                                                 {"semanticId", sid(S + "/Processes/1/0")}, {"value", processes}},
                                                {{"idShort", "Precedes"}, {"modelType", "SubmodelElementCollection"},
                                                 {"semanticId", sid(S + "/PrecedesSet/1/0")}, {"value", edges}}}}};
        return {{"idShort", "S"}, {"id", "urn:s"}, {"semanticId", sid(exec::graph::PROCESS_STRUCTURES)},
                {"submodelElements", nlohmann::json::array({main})}};
    }

    std::vector<std::string> joinFindings(const exec::graph::Graph &graph)
    {
        std::vector<std::string> found;
        for (const auto &finding : graph.findings)
            if (finding.rfind("graph.join", 0) == 0)
                found.push_back(finding.substr(finding.rfind('/') + 1));
        return found;
    }
}

TEST(Graph, AJoinIsStatedWhereWhatWasDecidedBeforeLeavesItOpen)
{
    using V = std::vector<std::string>;
    const auto found = [](const std::map<std::string, std::string> &joins)
    { return joinFindings(exec::graph::readGraph(inspected(joins), "p")); };
    EXPECT_EQ(found({}), (V{"Reject", "Unload"}));
    EXPECT_EQ(found({{"Unload", "All"}}), (V{"Reject"}));
    EXPECT_EQ(found({{"Unload", "All"}, {"Reject", "Any"}}), V{});
    EXPECT_EQ(found({{"Unload", "Most"}, {"Reject", "Any"}}), (V{"Unload"})) << "neither Any nor All";
    // the planned graph: processes in parallel, and the branches of one outcome
    EXPECT_EQ(joinFindings(exec::graph::readGraph(load("process_structure.json"), "p")), V{});
}

TEST(Graph, AProcessRunsByItsJoin)
{
    const auto graph = exec::graph::readGraph(inspected({{"Unload", "All"}, {"Reject", "Any"}}), "p");
    const auto runs = [&](const std::string &top, const std::string &side)
    {
        const auto ran = graph.runs([&](const exec::graph::Edge &edge)
                                    { return *edge.outcome == (edge.first == "S/Main/Processes/Top" ? top : side); });
        return std::pair(ran.at("S/Main/Processes/Unload"), ran.at("S/Main/Processes/Reject"));
    };
    EXPECT_EQ(runs("Passed", "Passed"), std::pair(true, false));
    EXPECT_EQ(runs("Passed", "Failed"), std::pair(false, true));
    EXPECT_EQ(runs("Failed", "Failed"), std::pair(false, true));
    EXPECT_EQ(runs("Passed", "NotReported"), std::pair(false, false));
}

TEST(Graph, WritesAnElementsIdentityAsTheReaderDoes)
{
    EXPECT_EQ(exec::graph::elementIdentity("sm", {"Steps", "0", "Value"}), "sm#Steps[0].Value");
    EXPECT_EQ(exec::graph::elementIdentity("sm", {}), "sm");
}
