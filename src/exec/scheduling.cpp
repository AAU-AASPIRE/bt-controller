#include "exec/scheduling.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <set>

namespace exec::scheduling
{
    namespace
    {
        /// The leaves reached from `start` through the edges `follow` accepts (start included).
        std::set<std::string> reached(const graph::Graph &graph, const std::set<std::string> &start,
                                      const std::function<bool(const graph::Edge &)> &follow)
        {
            std::set<std::string> seen;
            std::deque<std::string> queue(start.begin(), start.end());
            while (!queue.empty())
            {
                const auto path = queue.front();
                queue.pop_front();
                if (!seen.insert(path).second)
                    continue;
                for (const auto &edge : graph.edges)
                    if (edge.first == path && follow(edge))
                        queue.push_back(edge.second);
            }
            return seen;
        }

        bool rejects(const graph::Graph &graph, const std::set<std::string> &leaves)
        {
            return std::any_of(leaves.begin(), leaves.end(), [&](const std::string &path)
                               { return graph.processes.at(path).capability == REJECTING; });
        }
    }

    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph)
    {
        std::map<std::string, std::set<std::string>> outcomes; // leaf -> the outcomes its edges are guarded by
        for (const auto &edge : graph.edges)
            if (edge.outcome)
                outcomes[edge.first].insert(*edge.outcome);
        std::vector<std::pair<std::string, std::string>> found;
        for (const auto &[leaf, options] : outcomes)
        {
            // what each outcome's edges reach, less what another outcome's reach too (a join after the branches)
            std::map<std::string, std::set<std::string>> branch;
            for (const auto &outcome : options)
            {
                std::set<std::string> first;
                for (const auto &edge : graph.edges)
                    if (edge.first == leaf && edge.outcome == outcome)
                        first.insert(edge.second);
                branch[outcome] = reached(graph, first, [](const graph::Edge &) { return true; });
            }
            std::string chosen = *options.begin();
            for (const auto &outcome : options)
            {
                std::set<std::string> own;
                for (const auto &path : branch[outcome])
                {
                    bool shared = false;
                    for (const auto &other : options)
                        if (other != outcome && branch[other].count(path))
                            shared = true;
                    if (!shared)
                        own.insert(path);
                }
                if (!rejects(graph, own))
                {
                    chosen = outcome;
                    break;
                }
            }
            found.emplace_back(leaf, chosen);
        }
        return found;
    }

    std::set<std::string> assumedLeaves(const graph::Graph &graph)
    {
        const auto assumed = assumedOutcomes(graph);
        const std::map<std::string, std::string> outcome_of(assumed.begin(), assumed.end());
        std::set<std::string> start;
        const auto before = graph.before();
        for (const auto &[path, _] : graph.processes)
            if (auto it = before.find(path); it == before.end() || it->second.empty())
                start.insert(path);
        return reached(graph, start, [&](const graph::Edge &edge)
                       {
                           if (edge.condition)
                               return false;
                           if (!edge.outcome)
                               return true;
                           auto it = outcome_of.find(edge.first);
                           return it != outcome_of.end() && it->second == *edge.outcome; });
    }

    schedule::Problem problem(const graph::Graph &graph, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks)
    {
        schedule::Problem found;
        schedule::Process process;
        process.name = graph.aas;
        process.assumed = assumedOutcomes(graph);
        const auto leaves = assumedLeaves(graph);

        std::set<std::string> listed;
        for (const auto &[name, role] : graph.roles)
        {
            const std::string type = role.type.value_or(name);
            const auto it = eligible.find(name);
            schedule::Role scheduled{name, type, it != eligible.end() ? it->second : std::vector<std::string>{}};
            for (const auto &id : scheduled.eligible)
                if (listed.insert(id).second)
                    found.instances.push_back({id, type, 0});
            process.roles.push_back(std::move(scheduled));
        }

        const auto duration = [&](const std::string &instance, const std::string &meaning) -> std::optional<schedule::Time>
        {
            for (const auto &c : reading.capabilities)
                if (c.aas == instance && c.meaning == meaning && c.duration)
                    return static_cast<schedule::Time>(std::llround(*c.duration * 1000.0));
            return std::nullopt;
        };
        for (const auto &path : leaves)
        {
            const auto &p = graph.processes.at(path);
            schedule::Leaf leaf{path, std::nullopt, DEFAULT_DURATION, {}, p.capability};
            if (p.binding)
            {
                leaf.role = p.binding->role;
                const auto it = eligible.find(p.binding->role);
                bool first = true;
                for (const auto &instance : it != eligible.end() ? it->second : std::vector<std::string>{})
                {
                    const auto d = duration(instance, p.capability).value_or(DEFAULT_DURATION);
                    if (first)
                        leaf.duration = d;
                    else if (d != leaf.duration)
                        leaf.durations[instance] = d;
                    first = false;
                }
            }
            process.leaves.push_back(std::move(leaf));
        }
        for (const auto &edge : graph.edges)
            if (leaves.count(edge.first) && leaves.count(edge.second))
                process.precedes.push_back({edge.first, edge.second, 0, std::nullopt});

        // Each Occupying's span: to the Releasing of the same role that it reaches on the assumed path.
        for (const auto &path : leaves)
        {
            const auto &occupying = graph.processes.at(path);
            if (occupying.capability != OCCUPYING || !occupying.binding)
                continue;
            const auto after = reached(graph, {path}, [&](const graph::Edge &edge)
                                       { return leaves.count(edge.second) > 0; });
            for (const auto &other : after)
            {
                const auto &releasing = graph.processes.at(other);
                if (releasing.capability == RELEASING && releasing.binding && releasing.binding->role == occupying.binding->role)
                {
                    process.spans.push_back({occupying.binding->role, path, other});
                    break;
                }
            }
        }
        found.processes.push_back(std::move(process));
        for (const auto &task : tasks)
            found.units.push_back({task, graph.aas, 0, std::nullopt, std::nullopt, {}, {}});
        return found;
    }

    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule)
    {
        std::map<std::string, std::deque<std::string>> found;
        for (const auto &[instance, held] : schedule.order)
            for (const auto &h : held)
                if (found[instance].empty() || found[instance].back() != h.task)
                    found[instance].push_back(h.task);
        return found;
    }
}
