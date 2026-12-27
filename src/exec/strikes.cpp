#include "exec/strikes.h"

#include "exec/compile.h"
#include "exec/reading.h"

#include <algorithm>

namespace exec
{
    std::map<std::string, Strikes::Time> didWell(const graph::Graph &graph, const std::vector<trace::TaskTrace::NodeRun> &runs,
                                                 const std::string &failed_on, bool ended)
    {
        std::map<std::string, std::string> capabilities; // a node is named by its process, the graph's are by path
        for (const auto &[_, process] : graph.processes)
            capabilities[process.name] = process.capability;
        std::map<std::string, Strikes::Time> worked, let_go;
        for (const auto &run : runs)
        {
            const auto &resource = run.node.resource;
            const auto capability = capabilities.find(compile::leafName(run.node.node));
            if (capability == capabilities.end() || !run.end || run.status != "succeeded" || resource.empty() || resource == failed_on)
                continue;
            const bool releases = capability->second == std::string(reading::LAB) + "Releasing";
            if (!releases && reading::ofModule(capability->second))
                continue;
            auto &when = (releases ? let_go : worked)[resource];
            when = std::max(when, *run.end);
        }
        if (!ended)
            std::erase_if(worked, [&](const auto &did)
                          { const auto gone = let_go.find(did.first); return gone == let_go.end() || gone->second < did.second; });
        return worked;
    }
}
