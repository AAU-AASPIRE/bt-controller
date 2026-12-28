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

    std::string TurnLedger::other(const std::string &resource, const std::string &task) const
    {
        if (const auto found = passing_.find(resource); found != passing_.end())
            for (const auto &passing : found->second)
                if (passing != task)
                    return passing;
        const auto coming = coming_.find(resource);
        return coming == coming_.end() || coming->second == task ? "" : coming->second;
    }

    std::string TurnLedger::stays(const std::string &resource) const
    {
        if (const auto aside = aside_.find(resource); aside != aside_.end())
            return aside->second;
        const auto has = holder(resource);
        return has.empty() || admitted_.count(has) ? "" : has;
    }

    bool TurnLedger::mayOccupy(const std::string &resource, const std::string &task) const
    {
        if (!other(resource, task).empty() || !stays(resource).empty())
            return false;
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
        if (const auto who = stays(resource); !who.empty())
            return who;
        if (const auto passing = other(resource, ""); !passing.empty())
            return passing;
        const auto *head = first(resource);
        return head ? *head : "";
    }

    std::set<std::string> TurnLedger::passing(const std::string &task) const
    {
        std::set<std::string> found;
        for (const auto &[resource, tasks] : passing_)
            if (tasks.count(task))
                found.insert(resource);
        return found;
    }

    void TurnLedger::passes(const std::string &resource, const std::string &task)
    {
        auto &passing = passing_[resource];
        passing.insert(task);
        if (const auto found = order_.find(resource); found != order_.end())
        {
            const auto &queue = found->second;
            const auto at = std::find(queue.begin(), queue.end(), task);
            if (at != queue.end())
                overtaken_ = overtaken_ || std::any_of(queue.begin(), at, [&](const auto &t) { return !passing.count(t); });
        }
    }

    bool TurnLedger::replace(Order order)
    {
        // Those past their WaitTurn at a resource reach it in whatever order they do: only one that has not passed must
        // not stand before one that has.
        std::map<std::string, std::set<std::string>> past = passing_;
        for (const auto &[resource, task] : since_)
            past[resource].insert(task);
        for (const auto &[resource, tasks] : past)
            if (const auto it = order.find(resource); it != order.end())
                for (const auto &task : tasks)
                {
                    const auto at = std::find(it->second.begin(), it->second.end(), task);
                    if (at != it->second.end() &&
                        std::any_of(it->second.begin(), at, [&](const auto &t) { return !tasks.count(t); }))
                        return false;
                }
        for (const auto &[resource, task] : since_)
            if (const auto it = order.find(resource); it != order.end())
                if (const auto at = std::find(it->second.begin(), it->second.end(), task); at != it->second.end())
                    it->second.erase(at);
        set(std::move(order));
        since_.clear();
        return true;
    }

    void TurnLedger::arrived(const std::string &resource, const std::string &task)
    {
        if (const auto at = coming_.find(resource); at != coming_.end() && at->second == task)
            coming_.erase(at);
    }

    void TurnLedger::taken(const std::string &resource, const std::string &task, bool coming)
    {
        if (coming)
            coming_[resource] = task;
        since_.emplace_back(resource, task);
        passing_[resource].erase(task);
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
        std::erase_if(coming_, [&](const auto &c) { return c.second == task; });
        for (auto &[resource, tasks] : passing_)
            tasks.erase(task);
        for (auto &[resource, queue] : order_)
            queue.erase(std::remove(queue.begin(), queue.end(), task), queue.end());
    }

    bool TurnLedger::hold(const std::string &resource, const std::string &task)
    {
        return holders_.emplace(resource, task).first->second == task;
    }

    void TurnLedger::free(const std::string &resource, const std::string &task)
    {
        if (const auto at = holders_.find(resource); at != holders_.end() && at->second == task)
            holders_.erase(at);
        arrived(resource, task);
    }

    std::string TurnLedger::holder(const std::string &resource) const
    {
        const auto at = holders_.find(resource);
        return at == holders_.end() ? "" : at->second;
    }

    std::set<std::string> TurnLedger::heldBy(const std::string &task) const
    {
        std::set<std::string> found;
        for (const auto &[resource, holder] : holders_)
            if (holder == task)
                found.insert(resource);
        return found;
    }
}
