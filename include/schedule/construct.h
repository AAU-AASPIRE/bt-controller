#pragma once

#include "schedule/schedule.h"

#include <map>
#include <optional>
#include <string>
#include <utility>

namespace schedule
{
    /// A schedule made without a search, for the solver to start from: a time per event and an instance per role.
    struct Constructed
    {
        using Key = std::pair<std::string, std::string>; // task and leaf, or task and role
        std::map<Key, Time> start, end, turn;            // turn: of the leaves another one starts with that occupy an instance
        std::map<Key, std::string> choice;               // (task, role) -> instance
        std::map<std::string, std::string> first;        // instance -> the unit that is its first of those not started
    };

    /// The units one after the other, those that run first and of them the one furthest on, then the others as listed; each
    /// leaf as early as its unit's graph and the units before it allow, each role on the instance on which its first leaf
    /// ends earliest. It holds every constraint of the model but a deadline, a timing limit and `wip`, which it does not
    /// look at. None where the running units wait for each other in a circle.
    std::optional<Constructed> construct(const Problem &problem);
}
