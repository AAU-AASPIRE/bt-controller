#pragma once

#include "exec/scheduling.h"

#include <algorithm>

namespace without_claims
{
    using exec::graph::Graph;
    using exec::graph::Relation;

    /// The graph as a plan without claims has it: what came before an Occupying or a Releasing comes before what came after it.
    inline Graph withoutClaims(Graph graph)
    {
        const auto claims = [&](const std::string &p)
        {
            const auto &capability = graph.processes.at(p).capability;
            return capability == exec::scheduling::OCCUPYING || capability == exec::scheduling::RELEASING;
        };
        for (;;)
        {
            const auto it = std::find_if(graph.processes.begin(), graph.processes.end(), [&](const auto &p) { return claims(p.first); });
            if (it == graph.processes.end())
                break;
            const auto gone = it->first;
            std::vector<exec::graph::Edge> into, out;
            for (const auto &e : graph.edges)
                if (e.second == gone)
                    into.push_back(e);
                else if (e.first == gone)
                    out.push_back(e);
            const bool releases = it->second.capability == exec::scheduling::RELEASING;
            std::erase_if(graph.edges, [&](const auto &e) { return e.first == gone || e.second == gone; });
            for (const auto &a : into)
                for (const auto &b : out)
                    if (!releases && b.relation != Relation::EndToEnd &&
                        std::none_of(graph.edges.begin(), graph.edges.end(), [&](const auto &e) { return e.first == a.first && e.second == b.second; }))
                        graph.edges.push_back({a.path + "_" + std::to_string(graph.edges.size()), a.first, b.second, a.outcome, a.condition, Relation::EndToStart});
            graph.processes.erase(it);
        }
        return graph;
    }
}
