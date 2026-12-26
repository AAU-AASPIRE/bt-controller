#include "exec/units.h"

#include <algorithm>
#include <cmath>

namespace exec::units
{
    namespace
    {
        // The asset types of products (aas-model's types.ttl), as modorder lists them.
        constexpr const char *PRODUCT_TYPE = "https://smartproductionlab.aau.dk/Product/";

        // What a leaf may have beside its call; the other ports are its wiring.
        const std::vector<std::string> PARTS = {"pre", "pre_awaited", "start", "approach", "invariant", "ends_after", "planned", "post"};

        double after(trace::Clock::time_point when, trace::Clock::time_point began)
        {
            return std::round(std::chrono::duration<double>(when - began).count() * 1000) / 1000;
        }
    }

    double seconds(trace::Clock::time_point when)
    {
        return std::chrono::duration<double>(when.time_since_epoch()).count();
    }

    nlohmann::json product(const reading::Environment &line, const std::string &id)
    {
        const auto *shell = line.shell(id);
        const auto type = shell ? shell->value("assetInformation", nlohmann::json::object()).value("assetType", "") : "";
        if (type.rfind(PRODUCT_TYPE, 0) != 0)
            return nullptr;
        auto name = shell->value("idShort", "");
        for (const auto &text : shell->value("displayName", nlohmann::json::array()))
            if (text.value("language", "") == "en")
                name = text.value("text", name);
        return {{"id", id}, {"name", name}, {"type", type}};
    }

    nlohmann::json process(const graph::Graph &graph, const compile::Compiled *compiled)
    {
        auto steps = nlohmann::json::array(), edges = nlohmann::json::array(), branches = nlohmann::json::array();
        std::vector<std::string> paths;
        if (compiled)
            paths = compiled->order;
        else
            for (const auto &[path, _] : graph.processes)
                paths.push_back(path);
        for (const auto &path : paths)
        {
            const auto &process = graph.processes.at(path);
            nlohmann::json step{{"name", process.name}, {"capability", process.capability}};
            if (compiled)
            {
                step["number"] = steps.size();
                step["leaf"] = compiled->leaves.at(path).at("ID");
                step["has"] = nlohmann::json::array();
                if (const auto given = compiled->given.find(path); given != compiled->given.end())
                    for (const auto &part : PARTS)
                        if (given->second.count(part))
                            step["has"].push_back(part);
            }
            if (process.binding)
                step["role"] = process.binding->role;
            if (process.refines)
                step["refines"] = true;
            steps.push_back(std::move(step));
        }
        for (const auto &edge : graph.edges)
        {
            nlohmann::json out{{"first", graph.processes.at(edge.first).name}, {"second", graph.processes.at(edge.second).name}};
            if (edge.outcome)
                out["outcome"] = *edge.outcome;
            if (edge.relation != graph::Relation::EndToStart)
                out["relation"] = edge.relation == graph::Relation::StartToStart ? "StartToStart" : "EndToEnd";
            edges.push_back(std::move(out));
        }
        nlohmann::json out{{"process", graph.aas}, {"steps", std::move(steps)}, {"edges", std::move(edges)}};
        if (compiled)
        {
            for (const auto &branch : compiled->branches)
            {
                auto names = nlohmann::json::array();
                for (const auto &path : branch)
                    names.push_back(graph.processes.at(path).name);
                branches.push_back(std::move(names));
            }
            out["branches"] = std::move(branches);
        }
        return out;
    }

    namespace
    {
        nlohmann::json waits(const trace::TaskTrace::Waiting &waiting)
        {
            nlohmann::json out{{"since", seconds(waiting.since)}};
            if (waiting.what == trace::TaskTrace::Waiting::For::Turn)
                out.update({{"for", "turn"}, {"resource", waiting.resource}, {"task", waiting.task}});
            else
                out.update({{"for", "condition"}, {"check", waiting.check}, {"query", waiting.query}, {"subjects", waiting.subjects}});
            return out;
        }
    }

    nlohmann::json unit(const Unit &unit)
    {
        auto done = nlohmann::json::array(), times = nlohmann::json::array(), failed = nlohmann::json::array(), open = nlohmann::json::array();
        auto outcomes = nlohmann::json::object();
        const auto first = std::min_element(unit.runs.begin(), unit.runs.end(), [](const auto &a, const auto &b) { return a.start < b.start; });
        for (const auto &run : unit.runs)
        {
            const auto step = compile::leafName(run.node.node);
            if (!run.end)
            {
                nlohmann::json now{{"step", step}, {"resource", run.node.resource}, {"since", seconds(run.start)}};
                if (const auto nodes = unit.nodes.find(run.node.node); nodes != unit.nodes.end())
                    now["nodes"] = nodes->second;
                if (run.waiting)
                    now["waits"] = waits(*run.waiting);
                open.push_back(std::move(now));
            }
            else if (run.status == "succeeded")
            {
                done.push_back(step);
                times.push_back({after(run.start, first->start), after(*run.end, first->start)});
                if (!run.outcome.empty())
                    outcomes[step] = run.outcome;
            }
            else if (run.status == "failed" || run.status == "halted")
                failed.push_back(step);
        }
        nlohmann::json out{{"unit", unit.unit}, {"task", unit.task}, {"ordinal", unit.ordinal}, {"state", unit.state},
                           {"assigned", unit.assigned}, {"done", std::move(done)}, {"times", std::move(times)},
                           {"outcomes", std::move(outcomes)}, {"open", std::move(open)}};
        if (first != unit.runs.end())
            out["began"] = seconds(first->start);
        if (!failed.empty())
            out["failed"] = std::move(failed);
        if (!unit.skipped.empty())
            out["skipped"] = unit.skipped;
        if (!unit.error.empty())
            out["error"] = unit.error;
        return out;
    }
}
