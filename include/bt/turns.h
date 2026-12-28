#pragma once

#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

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
        void set(Order order)
        {
            order_ = std::move(order);
            overtaken_ = false;
        }
        /// Rescheduling (D67): `mark` when the line's state is read for a new schedule; `replace` with its order, less the
        /// turns taken since. False, and nothing changed, where a turn taken or passed since contradicts the new order:
        /// it answers a state that is gone, and following it could have two tasks wait for each other.
        void mark() { since_.clear(); }
        bool replace(Order order);
        /// The turns at `a` become those at `b` and the other way round (two instances alike, no task on either).
        void exchange(const std::string &a, const std::string &b) { std::swap(order_[a], order_[b]); }
        /// The task's turn at the resource has come and its call begins: it is next there until it is on it (taken).
        void passes(const std::string &resource, const std::string &task);
        /// Whether a task has passed ahead of one the order has before it (not admitted then) since the order was set: that
        /// one's later turns would now have others wait for it, so the order is to be made anew.
        bool overtaken() const { return overtaken_; }
        /// The resources the task is next on.
        std::set<std::string> passing(const std::string &task) const;
        const Order &order() const { return order_; }

        /// Whether the task may occupy the resource now: it is first in the resource's order among the tasks admitted,
        /// or the order does not name it there (a leaf the schedule did not assume, an unplanned branch: the resource's
        /// own queue decides). A task not yet admitted holds no turn: the run drifts from the schedule, and a unit
        /// waiting for one that is not spawned would wait for ever (18 Dec, Order0017). One at a time: while another task has
        /// passed there and is not on it yet, no turn comes, not even one the order does not name. That one may be on its way
        /// there already (a StartToStart edge from its Occupying, D82), and whoever took the resource before it would stand in
        /// each other's way: so until it is there, though it has the resource (`taken` as it comes, `arrived`). No turn comes where a unit that failed still has the resource, nor where it is set aside: it has
        /// to be put right, or given back, first.
        bool mayOccupy(const std::string &resource, const std::string &task) const;
        /// The task is spawned: its turns count from now.
        void admit(const std::string &task) { admitted_.insert(task); }
        /// The task the others wait for there: who it is set aside for, the failed one that has it, the one next on it, else the
        /// first in the resource's order among the admitted; "" when none.
        std::string next(const std::string &resource) const;
        /// The task occupied the resource: its turn there is over. `coming`: it is on its way there still, and the next one's turn
        /// comes once it has `arrived`.
        void taken(const std::string &resource, const std::string &task, bool coming = false);
        void arrived(const std::string &resource, const std::string &task);
        /// The task ended: its remaining turns pass to the tasks after it. What it has it keeps until it is let go.
        void drop(const std::string &task);

        // Who has each resource (D93): the unit whose use of it has begun and not ended, by the graph's uses (exec/use.h). The
        // resource itself knows at most which run it serves, not which of its units.

        /// The task has the resource from now, where no other has: whether it does.
        bool hold(const std::string &resource, const std::string &task);
        void free(const std::string &resource, const std::string &task);
        /// The task that has it; "" when none.
        std::string holder(const std::string &resource) const;
        std::set<std::string> heldBy(const std::string &task) const;
        const std::map<std::string, std::string> &holders() const { return holders_; }

        /// `who`, no unit of the run, is to have the resource: nobody gets a turn there any more, whoever has it or is on the way there
        /// goes on until its use ends (`idle`).
        void setAside(const std::string &resource, const std::string &who) { aside_[resource] = who; }
        void giveBack(const std::string &resource) { aside_.erase(resource); }
        bool idle(const std::string &resource) const { return holder(resource).empty() && other(resource, "").empty(); }

    private:
        const std::string *first(const std::string &resource) const;
        /// Who has it and does not leave it by themselves; "" when none.
        std::string stays(const std::string &resource) const;
        /// Another task than this one that has passed there and is not on it, or not there, yet; "" when none.
        std::string other(const std::string &resource, const std::string &task) const;

        Order order_;
        std::map<std::string, std::set<std::string>> passing_;     // resource -> tasks next on it
        std::vector<std::pair<std::string, std::string>> since_;   // (resource, task) taken since the mark
        bool overtaken_ = false;
        std::set<std::string> admitted_;
        std::map<std::string, std::string> coming_;  // resource -> the task that has it and is not there yet
        std::map<std::string, std::string> holders_; // resource -> task
        std::map<std::string, std::string> aside_;   // resource -> who is to have it
    };

    /// The batch blackboard's entry holding its std::shared_ptr<TurnLedger>; `@turns` from a task's tree.
    inline constexpr const char *TURNS_KEY = "turns";
}
