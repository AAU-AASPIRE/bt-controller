#pragma once

#include <deque>
#include <map>
#include <string>

namespace bt_nodes
{
    /// The order on each resource instance the schedule gives (plan 4.14 step 7 (b)): per resource, the tasks in the
    /// order they are to occupy it. The schedule as data: a new schedule changes the ledger, never a tree. One per
    /// batch, on the batch's blackboard (TURNS_KEY), which every task's blackboard has as its parent, so a task's tree
    /// reads it as `@turns`. The trees are ticked from one thread, so it needs no lock.
    class TurnLedger
    {
    public:
        using Order = std::map<std::string, std::deque<std::string>>; // resource -> tasks, first to occupy first

        /// A new schedule's order, in place of the last.
        void set(Order order) { order_ = std::move(order); }
        const Order &order() const { return order_; }

        /// Whether the task may occupy the resource now: it is first in the resource's order, or the order does not
        /// name it there (a leaf the schedule did not assume, an unplanned branch: the resource's own queue decides).
        bool mayOccupy(const std::string &resource, const std::string &task) const;
        /// The task first in the resource's order, "" when none.
        std::string next(const std::string &resource) const;
        /// The task occupied the resource: its turn there is over.
        void taken(const std::string &resource, const std::string &task);
        /// The task ended: its remaining turns pass to the tasks after it.
        void drop(const std::string &task);

    private:
        Order order_;
    };

    /// The batch blackboard's entry holding its std::shared_ptr<TurnLedger>; `@turns` from a task's tree.
    inline constexpr const char *TURNS_KEY = "turns";
}
