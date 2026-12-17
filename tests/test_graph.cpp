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
                                              "https://smartproductionlab.aau.dk/aas/Order0004ProcessAAS");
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
    const std::string filling = "ProcessStructure/Processes/Filling";
    ASSERT_TRUE(after.count(filling));
    for (const auto &next : after.at(filling))
        EXPECT_TRUE(before.at(next).count(filling));
}

TEST(Graph, RefusesASubmodelThatIsNoProcessStructure)
{
    EXPECT_THROW(exec::graph::readGraph({{"idShort", "Policy"}}, "p"), std::invalid_argument);
}

TEST(Graph, SaysWhatBreaksTheGraphsOwnRules)
{
    auto sm = load("process_structure.json");
    for (auto &top : sm["submodelElements"])
        if (top["idShort"] == "Precedes")
        {
            auto edge = top["value"][0];               // an edge back from its second to its first: a cycle
            std::swap(edge["first"], edge["second"]);
            edge["idShort"] = "ZZ_back";
            top["value"].push_back(edge);
        }
    const auto graph = exec::graph::readGraph(sm, "p");
    EXPECT_NE(std::find(graph.findings.begin(), graph.findings.end(), "graph.cycle ProcessStructure"), graph.findings.end());
}

TEST(Graph, WritesAnElementsIdentityAsTheReaderDoes)
{
    EXPECT_EQ(exec::graph::elementIdentity("sm", {"Steps", "0", "Value"}), "sm#Steps[0].Value");
    EXPECT_EQ(exec::graph::elementIdentity("sm", {}), "sm");
}
