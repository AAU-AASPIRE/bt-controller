#pragma once

#include "exec/graph.h"
#include "exec/reading.h"

#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

/// The compilation of a Process AAS's graph into one unit's behaviour tree (plan 4.14 step 7), when the controller builds
/// the run: each role grounded to an instance of the line, each leaf one of the leaf templates (`Leaf`, `OccupyLeaf`,
/// schema/templates.xml) with its conditions and effects compiled to SPARQL over the state store (tests/test_compile.cpp
/// holds the compilation of the lab's first order to graph_tree.json), the unit's admission first. A task's graph (its
/// process names a task AAS as what it is for, D64 (4): resources brought up after a restart) makes no unit and admits none.
///
/// The tree: the graph's maximal chains (a leaf whose one successor has it as its one predecessor, by an unguarded
/// edge) each a Sequence, all in one Parallel; a chain starts once the chains before it have ended (`After`, on their
/// done flags), and is skipped where no edge into it is true, or, where its Join is All, not every one (section 17.2 (3)): an
/// edge is true where the leaf before it ran and its guard holds (the outcome that leaf answered, `outcome_NN`). An edge
/// with a Relation (17.1, D82) joins no chain: a leaf that starts with another waits for that one's begun flag, which for
/// a claim is its turn (17.4), and one that ends no earlier than another waits for it at its own end (`EndsAfter`).
/// Several units run one tree each.
namespace exec::compile
{
    struct Refused : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    inline constexpr const char *UNIT_KEY = "{unit}";
    inline constexpr const char *TASK_KEY = "{task}";
    /// Whoever the resources a run keeps are occupied for (graph::Use::kept, D93): the run, not each unit's task.
    inline constexpr const char *SESSION_KEY = "{session}";

    /// A float as Python's repr writes it (40.0, 0.0001, 1e-05).
    std::string pyFloat(double value);
    /// A SPARQL term of a value as tree.py's `literal`: a bool, a number ("40.0"^^xsd:double), an IRI-like string, a
    /// string (JSON).
    std::string literal(const nlohmann::json &value);

    /// What the Process AAS says the graph is for: its line and its product (ProcessInformation).
    struct ProcessInformation
    {
        std::string line;
        std::string product;
    };
    ProcessInformation processInformation(const reading::Environment &process);

    /// The AASs an order on `line` is planned on (modorder's `on_line`): no type of the catalog nor resource type; of
    /// the AASs in a hierarchy only those in the line's; every other one. Without the line, only the types are left out.
    std::set<std::string> onLine(const reading::Environment &environment, const std::string &line);

    /// The node name of a leaf's Step, its span in the trace: its place among the leaves, then the leaf's name; and the
    /// leaf's name of such a node.
    std::string stepName(std::size_t index, const std::string &leaf);
    std::string leafName(const std::string &step);

    /// Of the capabilities `instance` offers with one meaning (Occupying and OccupyingInMaintenance), the one the process
    /// was planned with: the exporter names it after the capability's idShort, `_<resource>` or `_<n>` behind it. The
    /// first by path where none is named so; null where it offers none.
    const reading::Capability *planned(const reading::Reading &reading, const std::string &instance, const std::string &meaning,
                                       const std::string &process);

    struct Compiled
    {
        std::string xml;                                          // <root BTCPP_format="4">, the tree "Unit"
        std::map<std::string, std::string> roles;                 // role -> instance
        std::vector<std::string> order;                           // the leaves (paths), in their index's order
        std::map<std::string, std::string> admit;                 // the admission's Update, its attributes
        std::map<std::string, std::map<std::string, std::string>> leaves; // path -> the SubTree's attributes
        std::vector<std::string> unwritten;                       // effects not written before the call (paths)
        std::map<std::string, std::string> let_go;                // a Releasing's path -> its Pre once its unit has failed (17.4)
        std::vector<std::vector<std::string>> branches;          // of the tree's Parallel, in its order: the leaves (paths) each runs in turn
        std::map<std::string, std::set<std::string>> given;      // path -> the ports of its SubTree that are not empty
    };

    /// What a unit is held by at its admission (spec 8.4, plan D89): where the capability takes it from that makes it of a piece of
    /// what its resource is loaded with, of the resources `among` (those the graph's roles are filled with): the resource itself, or
    /// the holder whose asserted values are what its Pre asks. Refused where there is none or more than one. What the pieces
    /// are is not asked here: the order manager does, before it releases the order.
    std::string start(const reading::Reading &reading, const std::set<std::string> &among);

    /// Compile `graph` on `line` (the line's AASs, the product's among them; `reading` theirs); throws Refused with the
    /// reason where it cannot (a finding of the graph, a role no instance fills, a term not compiled).
    /// `assigned`: the instance the schedule gives a role (one unit's, step 8); a role it does not name is grounded as
    /// before, to the eligible instance named after it, else the first. Refused where an assigned instance cannot fill
    /// its role. `among`: of each role, the instances it may be grounded to (an order's Eligibility, plan D76); a role it
    /// does not name, any.
    Compiled compile(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                     const std::string &product, const std::map<std::string, std::string> &assigned = {},
                     const std::map<std::string, std::vector<std::string>> &among = {});

    /// The tree "Release" that releases what a failed unit's task still holds (spec 17.4, plan D62), built when the unit
    /// fails: for each resource of `held` (what the store shows OccupiedBy the task), the Releasing its graph planned for
    /// it, as `compiled` (the unit's own compilation) has it, so with the subjects the plan bound (the first in the
    /// leaves' order where the graph's branches release it more than once). They run at once, each tried `attempts` times
    /// `pause_ms` apart (a device that restarts comes back), and whatever each ends with the tree goes on: its Pre decides,
    /// from the model, and the resource that still has the unit (the shuttle the vial is on) is not released, held by the
    /// failed task until an operator releases it. A resource the graph plans no Releasing for is left out. Empty where
    /// nothing is left to release.
    std::string releases(const Compiled &compiled, const graph::Graph &graph, const std::vector<std::string> &held,
                         int attempts = 6, int pause_ms = 5000, const std::string &takeout = "");

    /// D64 (7): what a failed task still holds after its Releasings, taken out of production by the task (the device
    /// takes commands only from its occupant): for each of `held` that offers ToMaintenance, if the failed unit is still
    /// held there (HeldBy: a restarted device forgets its claims, the unit's place survives), its ToMaintenance where the Pre holds, else one of its PackML commands whose End gives a state that Pre takes
    /// and then ToMaintenance. Each from the model's capability, compiled as a leaf. The task keeps holding it: its
    /// Releasing needs the unit gone, which the recovery sees to. The fragment for `releases`' `takeout`; empty where none
    /// of `held` offers ToMaintenance.
    /// `kept`: those of `held` that are occupied for the run, not for the task.
    std::string takeouts(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &held,
                         const std::set<std::string> &kept = {});

    /// The tree "Occupy" by which a run occupies `resources` before its first unit (D93), each once and all at the same time, by
    /// its Occupying as its model has it, then told that no task needs it where it stands (its Dismissing, D94), where it offers that and
    /// nothing is on it. What it does not get a unit's own taking waits for. Empty where none offers one.
    std::string occupies(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &resources);

    /// The tree "Release" for a task that failed in a run that is gone (stopped, aborted, the controller started anew), so
    /// that its own release never ran: what `releases` and `takeouts` do, without the graph it ran. Each of `held` by its
    /// Releasing as the resource's model has it, the unit's `carrier` (what still has it; empty: nothing) as the other
    /// resource it names, and the carrier taken out of production, whether the task still holds it or not. Empty where
    /// there is nothing to do. `of_run`: what a run had occupied for itself (D93), about no unit. `dismiss`: each is told first that it
    /// is needed no longer, where it offers that (D94); not before a recovery, whose plan starts from how the line is.
    std::string frees(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &held,
                      const std::string &carrier, int attempts = 3, int pause_ms = 2000, bool of_run = false, bool dismiss = false);

    /// Each role of `graph` -> the line's instances that may fill it: of its type (or its Only), offering every
    /// capability its leaves require. What the scheduler chooses among (step 8).
    std::map<std::string, std::vector<std::string>> eligibleInstances(const graph::Graph &graph, const reading::Environment &line,
                                                                      const reading::Reading &reading);

    /// The instances an order says may fill each role (its AAS's Eligibility submodel, plan D76: what the order manager's
    /// matcher found against the product's requirements); throws where the submodel does not have that form.
    std::map<std::string, std::vector<std::string>> declaredInstances(const nlohmann::json &eligibility);

    /// `able` (eligibleInstances) as `declared` has it: of each role, the declared instances the line has, of the role's
    /// type and offering what its leaves require. The declared may be of another behaviour than the role's name says: which
    /// instances are interchangeable is the order manager's to tell. Throws where a role of `graph` is not declared.
    std::map<std::string, std::vector<std::string>> eligibleInstances(
        const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
        const std::map<std::string, std::vector<std::string>> &declared);

    const std::string ELIGIBILITY = "https://smartproductionlab.aau.dk/submodels/Eligibility/1/0";
}
