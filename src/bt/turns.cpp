#include "bt/turns.h"

#include <algorithm>

namespace bt_nodes
{
    const std::string *TurnLedger::first(const std::string &resource) const
    {
        const auto found = order_.find(resource);
        if (found == order_.end())
            return nullptr;
        for (const auto &task : found->second)
            if (admitted_.count(task))
                return &task;
        return nullptr;
    }

    bool TurnLedger::mayOccupy(const std::string &resource, const std::string &task) const
    {
        const auto found = order_.find(resource);
        if (found == order_.end())
            return true;
        const auto &queue = found->second;
        if (std::find(queue.begin(), queue.end(), task) == queue.end())
            return true;
        const auto *head = first(resource);
        return head == nullptr || *head == task;
    }

    std::string TurnLedger::next(const std::string &resource) const
    {
        const auto *head = first(resource);
        return head ? *head : "";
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
        admitted_.erase(task);
        for (auto &[resource, queue] : order_)
            queue.erase(std::remove(queue.begin(), queue.end(), task), queue.end());
    }
}
