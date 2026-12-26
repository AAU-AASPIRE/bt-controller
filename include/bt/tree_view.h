#pragma once

#include <behaviortree_cpp/bt_factory.h>
#include <nlohmann/json.hpp>

#include <map>
#include <set>
#include <string>

/// A unit's tree as it stands, for whoever looks at it (`GET /units`): what every leaf's template looks like, told once, and
/// how the nodes of the leaves under way stand. Read by the thread that ticks the tree.
namespace bt_run
{
    /// The templates of the tree's leaves by their ID: {"Leaf": node}, a node {"name", "type", "kind", "of", "children"}. `type`:
    /// what it is registered as; `kind`: control, decorator, condition, action. `of`: the leaf's port it lives by ("pre" of a
    /// Predicate on "{pre}"), so that where a step leaves that empty, the node has nothing to do.
    nlohmann::json leafShapes(const BT::Tree &tree);

    /// Of each leaf under way, by its Step's node ("08 Filling"), a letter for each node of its template, in the order of
    /// `leafShapes` (a node, then its children): I idle, R running, S succeeded, F failed, K skipped.
    std::map<std::string, std::string> openLeaves(const BT::Tree &tree);

    /// Of the tree's branches (`After`), counted from 0 in their order, those the unit does not take.
    std::set<std::size_t> skippedBranches(const BT::Tree &tree);
}
