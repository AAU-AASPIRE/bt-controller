#include "bt/turns.h"

#include <algorithm>

namespace bt_nodes
{
    bool TurnLedger::mayOccupy(const std::string &resource, const std::string &task) const
    {
        const auto found = order_.find(resource);
        if (found == order_.end())
            return true;
        const auto &queue = found->second;
        if (std::find(queue.begin(), queue.end(), task) == queue.end())
            return true;
        return queue.front() == task;
    }

    std::string TurnLedger::next(const std::string &resource) const
    {
        const auto found = order_.find(resource);
        return found == order_.end() || found->second.empty() ? "" : found->second.front();
    }

    void TurnLedger::taken(const std::string &resource, const std::string &task)
    {
        const auto found = order_.find(resource);
        if (found == order_.end())
            return;
        auto &queue = found->second;
        if (const auto at = std::find(queue.begin(), queue.end(), task); at != queue.end())
            queue.erase(at);
    }

    void TurnLedger::drop(const std::string &task)
    {
        for (auto &[resource, queue] : order_)
            queue.erase(std::remove(queue.begin(), queue.end(), task), queue.end());
    }
}
