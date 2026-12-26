#pragma once

#include "exec/graph.h"
#include "exec/reading.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

/// Which instances may be used now (execution model 17.5, "Usable now"), read from the capability a role does first on its
/// instance: its claim, the Occupying of the resource. Nothing here knows what a resource is or which modes it has.
namespace exec::claim
{
    /// What the store shows: subject -> variable -> its values, as text.
    using State = std::map<std::string, std::map<std::string, std::vector<std::string>>>;

    /// The terms of `capability`'s Pre that are about its own resource alone: on its variables, with values the
    /// capability gives. Those on a variable of `changing` are left out.
    std::vector<const reading::Term *> ownTerms(const reading::Capability &capability, const std::set<std::string> &changing = {});

    /// The variables of the instance filling `role` that the graph's processes change: what the store shows of them while a
    /// unit has the instance is not how that unit leaves it.
    std::set<std::string> changes(const graph::Graph &graph, const reading::Reading &reading, const std::string &role);

    /// What `role` does first on `instance`: the capabilities of its processes that no other process of the role precedes.
    std::vector<const reading::Capability *> first(const graph::Graph &graph, const reading::Reading &reading,
                                                   const std::string &role, const std::string &instance);

    /// Whether a term about `resource` alone holds; none where the store has no value to tell it by.
    std::optional<bool> holds(const reading::Term &term, const std::string &resource, const State &state);

    /// Whether nothing but its PackML state may keep `resource` from being claimed, as the store shows it: no other term about the
    /// resource itself in its Occupying's Pre is false (not in Production, something still on it). False where it offers none.
    bool butForItsState(const reading::Reading &reading, const std::string &resource, const State &state);

    /// The variables `usable` asks the store for.
    std::set<std::string> asked(const graph::Graph &graph, const reading::Reading &reading,
                                const std::map<std::string, std::vector<std::string>> &eligible);

    struct LeftOut
    {
        std::string role, instance, why;
    };

    /// `eligible` without the instances that cannot be claimed as the store shows them: whose claim has a Pre term about the
    /// resource itself that is false, or that another task holds than the `running` ones, which leave it by themselves. Of
    /// what one of those holds, the terms on what the graph changes are not asked. `left`, where given, gets the others.
    std::map<std::string, std::vector<std::string>> usable(const graph::Graph &graph, const reading::Reading &reading,
                                                           std::map<std::string, std::vector<std::string>> eligible,
                                                           const State &state, const std::set<std::string> &running,
                                                           std::vector<LeftOut> *left = nullptr);
}
