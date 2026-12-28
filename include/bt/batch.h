#pragma once

#include "bt/turns.h"

#include <behaviortree_cpp/bt_factory.h>

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/// A batch as the controller runs it (plan D31, D35, 4.8): one tree per unit, up to `instances` of them at once,
/// units admitted until the batch's quantity is reached. The instances share the resources through the modules'
/// process queues (Occupy, D37), not through the controller.
namespace bt_run
{
    struct BatchOptions
    {
        std::size_t quantity = 1;   // units to make
        /// Task trees spawned at once, the horizon; 0: every unit's at once. With the schedule's turns (TurnLedger)
        /// a spawned tree waits for its turn at each resource, so the schedule, not this, limits the work in progress;
        /// without them the resources' own queues (the claims) do.
        std::size_t instances = 1;
        bool replace_failed = false; // admit another unit for each failed one (open question 3)
        /// The tasks the units are made by, in admission order, where named before (the schedule's, step 8); a unit
        /// past them, or every unit where none are named, gets a task minted at its admission.
        std::vector<std::string> tasks;
        /// The units that exist already, by the task that works on them (task IRI -> unit IRI): the failed vial a recovery
        /// takes off (plan D66 (5)). By task, since the order of admission may change; a task with none makes a unit, minted.
        std::map<std::string, std::string> units;
        /// Whom what the run keeps is occupied for (runIri, D93), every unit's `session`; empty: each unit's own task.
        std::string session;
    };

    /// One unit of the batch: its IRI, the task that makes it, its slot, how its tree ended.
    struct UnitRecord
    {
        std::string unit;
        bool given = false;      // it existed before (BatchOptions::units): not this batch's to admit or end
        std::string task;        // <process AAS id>/tasks/<uuid> (D50): the occupant of what it takes itself, the Session of the calls there
        std::size_t ordinal = 0; // 1 for the first unit admitted
        std::size_t slot = 0;
        BT::NodeStatus status = BT::NodeStatus::RUNNING; // SUCCESS or FAILURE once its tree ended
        std::chrono::steady_clock::time_point started, ended;
        /// When a node of its tree threw (a port it cannot read, a capability it cannot resolve): what, and the node's
        /// path in the tree. The unit fails; the batch's other units go on.
        std::string error, error_node;
    };

    /// The IRI of a task of the process (D50): `<process AAS id>/tasks/<uuid>`, a urn:uuid: with no process.
    std::string taskIri(const std::string &process_aas_id, const std::string &uuid);
    /// The IRI of a run of the process (D93): `<process AAS id>/runs/<uuid>`; and whether an occupant is one.
    std::string runIri(const std::string &process_aas_id, const std::string &uuid);
    bool isRun(const std::string &occupant);

    class Batch
    {
    public:
        /// Builds one instance's tree on the blackboard it is given.
        using MakeTree = std::function<BT::Tree(BT::Blackboard::Ptr)>;

        /// Each instance's blackboard holds, before its tree is built: `unit` (urn:uuid:<uuid>, minted here, D35),
        /// `task` (taskIri, D50), `session` (BatchOptions::session, else the task), `ordinal` and `ProcessAASId`.
        Batch(MakeTree make_tree, BatchOptions options, std::string process_aas_id);
        ~Batch();

        /// Called after an instance's tree is built, and before its tree is destroyed.
        std::function<void(const UnitRecord &, BT::Tree &)> on_admitted;
        std::function<void(const UnitRecord &, BT::Tree &)> on_ended;

        /// Release on failure (spec 17.4, plan D62): when a unit's tree fails, the tree that releases what its task still
        /// holds, built then (just in time: what it holds is the store's, not the graph's) on the unit's blackboard;
        /// nothing where there is nothing to release. The unit's slot runs it before the unit ends; the task's turns pass
        /// on at once. A release tree that throws or fails ends the unit as well: what it did not release stays held.
        using MakeRelease = std::function<std::optional<BT::Tree>(const UnitRecord &, BT::Blackboard::Ptr)>;
        MakeRelease make_release;
        /// Called at once when a unit's tree has failed, before its release is asked for.
        std::function<void(const UnitRecord &)> on_failed;
        /// Whether a failed unit's release may begin (plan 4.19 (i): not while a call of the unit is open, on its way or
        /// without an answer); until then the unit keeps its slot and all it holds. Without it, at once. Asked every tick.
        std::function<bool(const UnitRecord &)> may_release;
        /// Called when a failed unit's release tree has ended, before on_ended.
        std::function<void(const UnitRecord &, BT::NodeStatus)> on_released;

        /// Whether the next unit, made by this task, may be admitted now (D67: once what it starts on is free, so that until
        /// then its instances can still change); without it, as soon as a slot is free. Asked again every tick.
        std::function<bool(const std::string &task)> may_admit;

        /// The tasks of the units not admitted yet, in the order they are to be, in place of those named before.
        void replan(const std::vector<std::string> &tasks);
        /// Admit no more units: the batch ends with those it has, and did not make its quantity (FAILURE).
        void close() { closed_ = true; }
        bool closed() const { return closed_; }
        /// Finish early (Complete): close the batch, the turns of the units not admitted given up first.
        void complete();
        /// The tasks of the units not admitted yet; the units running, less those whose tree failed (being released, or
        /// waiting for it).
        std::vector<std::string> pending() const;
        std::vector<std::string> working() const;
        /// The tree that runs for a task, for whoever looks at it (the ticking thread's); null once its unit has ended.
        const BT::Tree *tree(const std::string &task) const;

        /// Admit units into free slots, then tick every running instance once; an instance that ends frees its slot.
        /// A node that throws fails its unit only (UnitRecord::error); a tree that cannot be built throws, since every
        /// unit's would fail the same way. RUNNING while units are running or to come; then SUCCESS if every unit
        /// succeeded, else FAILURE.
        BT::NodeStatus tick();

        /// Halt every running instance (Stop, Abort). Their units stay as they are (reconciliation, plan 4.9).
        void halt();

        std::size_t running() const;
        std::size_t admitted() const { return units_.size(); }
        std::size_t succeeded() const;
        std::size_t failed() const;
        bool done() const;
        const std::vector<UnitRecord> &units() const { return units_; }
        const BatchOptions &options() const { return options_; }
        /// The order on each resource the schedule gives (step 7 (b)), read by the trees' WaitTurn as `@turns`.
        bt_nodes::TurnLedger &turns() { return *turns_; }

    private:
        struct Instance
        {
            std::size_t unit; // index into units_
            BT::Tree tree;
            BT::Blackboard::Ptr blackboard;
            std::optional<BT::Tree> release; // running once the unit's tree failed (make_release)
            bool failed = false;             // its tree failed: it is ticked no more, its release may still wait
        };
        MakeTree make_tree_;
        BatchOptions options_;
        std::string process_aas_id_;
        std::vector<UnitRecord> units_;
        std::vector<std::unique_ptr<Instance>> slots_;
        BT::Blackboard::Ptr shared_;                   // every instance's blackboard's parent: the turns
        std::shared_ptr<bt_nodes::TurnLedger> turns_;

        bool closed_ = false;

        std::size_t target() const; // units to admit, counting replacements
        void admit(std::size_t slot);
        void end(std::size_t slot, BT::NodeStatus status);
        /// Tick a tree once; a node that throws fails it (the unit's record says what and where).
        BT::NodeStatus tickTree(BT::Tree &tree, UnitRecord &record);
        /// Start the failed unit's release tree; false where there is none.
        bool startRelease(std::size_t slot);
        /// The failed unit's release, once it may begin; the unit ends where it has none.
        void release(std::size_t slot);
    };
}
