#pragma once

#include "exec/graph.h"
#include "exec/reading.h"

#include <map>
#include <string>
#include <vector>

/// When a unit has each resource to itself (execution model 17.4, plan D93): derived from what the graph's leaves do, where the
/// graph does not say it by Occupyings and Releasings of its own. Three rules, none of which knows a kind of resource:
///
/// 1. a resource is in use while one of its skills runs, or a skill of another that takes part of it (the shuttle a module
///    puts the vial on);
/// 2. a place is in use, and with it the resource it is of, from the leaf that brings something there on (it must be free by
///    that leaf's end) until that something leaves it (as a leaf that says so in its Start begins), and a carrier while it
///    holds the unit;
/// 3. a resource is in use from a leaf that brings it into a state on, until the last leaf that needs that state or puts it back
///    as the unit found it. A quantity used up is no such state.
///
/// What is left in use at the end of a branch is in use until its last leaf there. Everything between is in use too; where nothing
/// holds a resource between two of these it is free for another unit, which is how a unit comes back to a module it had left.
namespace exec::use
{
    /// Whether the graph says itself when each resource is occupied and released: it is run as it is, but for `withDismissals`.
    bool stated(const graph::Graph &graph);

    /// `graph` with a leaf before each use of a resource, which waits until the unit may have it, and one after it on each branch,
    /// which gives it back: named and bound like the Occupying and Releasing of the resource, whose capabilities say what is asked of
    /// it then (its state, its mode, that nothing is left there); `derived`, as no plan has them. Where the resource offers Dismissing
    /// (D94) its use ends with that one instead: the resource is told that it is needed no longer. Its `uses` say which belong
    /// together. `eligible`: of each role, the instances that may fill it; the first one's capabilities are read. Where `stated`, only
    /// `withDismissals`.
    graph::Graph withUses(graph::Graph graph, const reading::Reading &reading,
                          const std::map<std::string, std::vector<std::string>> &eligible);

    /// A graph that says itself when each resource is occupied and released, whatever its task is about (a recovery, a changeover), with
    /// the Dismissing of what offers one before its Releasing (D94), where the graph has none before it itself.
    graph::Graph withDismissals(graph::Graph graph, const reading::Reading &reading,
                                const std::map<std::string, std::vector<std::string>> &eligible);
}
