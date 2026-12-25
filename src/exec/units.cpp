#include "exec/units.h"

#include "exec/compile.h"

namespace exec::units
{
    double seconds(trace::Clock::time_point when)
    {
        return std::chrono::duration<double>(when.time_since_epoch()).count();
    }

    nlohmann::json process(const graph::Graph &graph)
    {
        auto steps = nlohmann::json::array(), edges = nlohmann::json::array();
        for (const auto &[path, process] : graph.processes)
        {
            nlohmann::json step{{"name", process.name}, {"capability", process.capability}};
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
        return {{"process", graph.aas}, {"steps", std::move(steps)}, {"edges", std::move(edges)}};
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
        auto done = nlohmann::json::array(), open = nlohmann::json::array();
        auto outcomes = nlohmann::json::object();
        for (const auto &run : unit.runs)
        {
            const auto step = compile::leafName(run.node.node);
            if (!run.end)
            {
                nlohmann::json now{{"step", step}, {"resource", run.node.resource}, {"since", seconds(run.start)}};
                if (run.waiting)
                    now["waits"] = waits(*run.waiting);
                open.push_back(std::move(now));
            }
            else if (run.status == "succeeded")
            {
                done.push_back(step);
                if (!run.outcome.empty())
                    outcomes[step] = run.outcome;
            }
        }
        nlohmann::json out{{"unit", unit.unit}, {"task", unit.task}, {"ordinal", unit.ordinal}, {"state", unit.state},
                           {"assigned", unit.assigned}, {"done", std::move(done)}, {"outcomes", std::move(outcomes)},
                           {"open", std::move(open)}};
        if (!unit.error.empty())
            out["error"] = unit.error;
        return out;
    }
}
