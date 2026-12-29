#pragma once

#include <string>
#include <atomic>
#include <memory>
#include <optional>
#include <chrono>
#include <deque>
#include <future>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>

#include <behaviortree_cpp/bt_factory.h>
#include <behaviortree_cpp/basic_types.h>
#include "bt/batch.h"
#include "exec/agenda.h"
#include "exec/compile.h"
#include "exec/graph.h"
#include "exec/reading.h"
#include "exec/scheduling.h"
#include "schedule/schedule.h"
#include "bt/run_metrics.h"
#include "controller_config.h"
#include "timing.h"
#include "trace/trace.h"

#include <nlohmann/json.hpp>
#include "utils.h"

class ControllerRestApi;
class AASClient;
namespace state
{
    class SparqlStore;
}
namespace exec
{
    class AasInvoker;
    class AasCapabilityResolver;
    class OpenCalls;
    class StoreJournal;
    struct JournalDeviation;
}
namespace bt_nodes
{
    struct NodeContext;
}

class BehaviorTreeController;
extern BehaviorTreeController *g_controller_instance;
void signalHandler(int signum);

namespace BT
{
    class Groot2Publisher;
}

class BehaviorTreeController
{
public:
    /// What the tree was compiled from (a Process AAS with ProcessStructures), kept for the schedule (step 8).
    struct CompiledProcess
    {
        exec::graph::Graph graph;
        exec::reading::Environment line;
        exec::reading::Reading reading;
        std::string product;
        /// The instances the order says may fill each role (its Eligibility, plan D76); none where it does not say.
        std::optional<std::map<std::string, std::vector<std::string>>> declared;
        /// The tree as compiled first: a unit's own may have other instances, its steps and branches are the same.
        exec::compile::Compiled tree;
    };
    BehaviorTreeController(int argc, char *argv[]);
    ~BehaviorTreeController();

    int run();

    // ── PackML trigger methods (called by REST API / signal handler)
    void Abort();
    void Clear();
    void Stop();
    void Reset();
    /// Start a batch of the process: `quantity` units, at most `instances` at once (defaults: 1 and the configured
    /// instances, BT_INSTANCES).
    /// `task_kind` (ISA-95's operation type: production, maintenance, ...) and `batch` (the Batch AAS id) are the
    /// trace's (D48); the kind defaults to the configured BT_TASK_KIND.
    /// `frees`: tasks that failed on `unit` before, whose release never ran (a Stop, an Abort, a controller started anew):
    /// what they still hold is let go in their names first; with `quantity` 0 that is all it does.
    void Start(const std::string &process_id, std::optional<std::size_t> quantity = std::nullopt,
               std::optional<std::size_t> instances = std::nullopt, std::optional<std::string> task_kind = std::nullopt,
               std::optional<std::string> batch = std::nullopt, std::optional<std::string> unit = std::nullopt,
               std::vector<std::string> frees = {});
    void Hold();
    void Unhold();
    void Suspend();
    void Unsuspend();
    /// End the batch early, PackML's Complete: no more units are admitted, those running go on to their end, then COMPLETE.
    /// False, and nothing asked for, where no batch runs (EXECUTE, HELD, SUSPENDED).
    bool Complete();
    /// A person has looked at the resource of a call that got no answer (plan 4.19 (i)): the call keeps the release of
    /// its unit waiting no longer. The HTTP status and what to answer: 404 for a call that is not in question, 409 for
    /// one whose answer is still waited for, 503 where the journal did not take it. The answer's `release` says whether
    /// the release follows.
    std::pair<int, nlohmann::json> Confirm(const std::string &call);
    /// A person is to have a module the run keeps (D93): released once the unit that uses it is done there, and no other gets its turn
    /// until it is taken back. The HTTP status and what to answer: 404 for one the run does not keep, 409 while none runs, or
    /// where another has it already.
    std::pair<int, nlohmann::json> HandOver(const std::string &resource, const std::string &by);
    std::pair<int, nlohmann::json> TakeBack(const std::string &resource);
    bool isRunning() const;
    /// The state and the batch's units, for /health.
    nlohmann::json status() const;
    /// Where each unit is, what it waits for with what the store has of it, whose turn comes next, the last schedules, for /units.
    nlohmann::json units() const;

private:
    BtControllerParameters app_params_;
    std::unique_ptr<BT::BehaviorTreeFactory> bt_factory_;

    // What the nodes run against (plan 4.8): the AAS, the state store, the Operations.
    std::unique_ptr<AASClient> aas_client_;
    std::unique_ptr<state::SparqlStore> state_store_;
    std::unique_ptr<exec::AasInvoker> invoker_;
    std::unique_ptr<exec::AasCapabilityResolver> capabilities_;
    std::unique_ptr<exec::StoreJournal> journal_; // plan 4.9: units and calls, in the state store
    nlohmann::json in_question_ = nlohmann::json::object(); // what the journal held from earlier runs at Start
    std::shared_ptr<exec::OpenCalls> open_calls_; // this controller's calls, on their way or without an answer
    /// Whether nothing is open that a failed unit's release waits for; what it waits for is logged when it changes.
    bool mayRelease(const bt_run::UnitRecord &unit);
    std::map<std::string, std::string> release_waits_; // task -> what its release was last said to wait for
    /// From the store: the resources occupied by the task; what the unit is on or in.
    std::vector<std::string> heldBy(const std::string &task);
    /// What the run has down for a failed unit (TurnLedger::hold) and no resource shows: a taking that was broken off, or a
    /// resource nothing is called of. What a resource still serves it stays down for.
    void letGoOf(const bt_run::UnitRecord &unit);
    std::optional<std::string> holderOf(const std::string &unit);

    // ── What failed tasks of runs that are gone still hold (Start's `frees`, BehaviorTreeController_freeing.cpp) ──
    struct Freeing
    {
        std::string unit;                // what they failed on
        std::deque<std::string> tasks;   // those to come, the first under way
        std::optional<BT::Tree> tree;    // its release, built once it is its turn
    };
    std::optional<Freeing> freeing_;
    /// Confirms the unit's calls without an answer (whoever starts this has looked at the resources) and queues the tasks.
    void beginFreeing(const std::vector<std::string> &tasks, const std::string &unit);
    /// Ticks the release under way; false once there is none.
    bool tickFreeing();
    std::optional<BT::Tree> freeingTree(const std::string &task, const std::string &unit);
    void haltFreeing();

    // ── What the run keeps (D93, D94, BehaviorTreeController_keeping.cpp) ──
    std::string session_;         // whom it is occupied for; empty where the graph says itself what each task occupies
    std::string run_unit_;        // stands for the unit in the run's own calls, which are about none
    std::set<std::string> keeps_; // the instances its units may use
    /// Names the run's session, where it keeps anything, and releases what runs that are gone still have.
    void beginKeeping(const std::string &process_id);
    void releaseLeftBehind();
    /// What of the instances each role may get the run keeps.
    void keep(const std::map<std::string, std::vector<std::string>> &eligible);
    /// Occupies it, before the first unit; and releases it, less what a unit that did not end is at.
    void occupyKept();
    void releaseKept(std::chrono::seconds limit, int attempts);
    /// What the unit made by this task has: what is occupied for the task (where its graph says so), and what it uses of the run's.
    std::vector<std::string> inUseBy(const std::string &task);
    struct Handed
    {
        std::string by;
        bool given = false; // released: they may occupy it
    };
    std::map<std::string, Handed> handed_; // by resource; the REST thread's too
    mutable std::mutex handed_mutex_;
    std::map<std::string, Handed> handedOver() const;
    std::map<std::string, BT::Tree> giving_; // the releases under way for them
    /// Each tick: set aside what is to be handed over, release it once it is idle, and give turns again where it was taken back.
    void handOver();
    BT::Tree treeOf(const std::string &xml, const std::string &session); // of the run's own calls, made in `session`
    /// Ticks a tree to its end, at most `limit` long; `commands`: a Stop or an Abort ends it too. Whether it ended.
    bool runThrough(BT::Tree tree, std::chrono::seconds limit, bool commands);

    std::unique_ptr<bt_nodes::NodeContext> nodes_;
    // The execution trace (D48): the sink, the run's tags, and each running unit's trace
    std::unique_ptr<trace::Tracer> tracer_;
    std::map<std::string, std::shared_ptr<trace::TaskTrace>> task_traces_;
    void endTaskTraces(const std::string &result); // the units a Stop or Abort halted
    /// Record that a unit's task failed, as an open deviation (D66): where it failed (its trace), and what is left in
    /// question (the unit, its holder, the resource the failed step ran on). One that cannot be recorded is logged.
    void raiseDeviation(const bt_run::UnitRecord &unit, const std::optional<std::string> &holder);
    exec::JournalDeviation deviationOf(const bt_run::UnitRecord &unit) const; // whose, and of which run
    void raise(const exec::JournalDeviation &deviation);
    /// The units a Stop or an Abort halted, each an open deviation as well: nobody goes on with them, and what they hold
    /// stays held. `how`: "stopped" or "aborted". Those that had failed before have theirs; it gets what they still hold.
    void leaveUnits(const std::string &how);

    // BT infrastructure owned by controller.
    std::unique_ptr<ControllerRestApi> rest_api_;
    // The batch (plan D31): one tree per unit, built from the process's tree.
    std::string tree_xml_;
    std::unique_ptr<bt_run::Batch> batch_;
    std::shared_ptr<CompiledProcess> compiled_process_;
    std::optional<schedule::Schedule> schedule_;   // the batch's, where one was found
    // The batch's solve, recorded in the trace once the run's tags are set (plan 4.15 step 3).
    struct PendingSolve
    {
        schedule::Problem problem;
        schedule::Schedule schedule;
        std::chrono::system_clock::time_point solved;
        std::size_t later; // units it does not plan yet
    };
    std::optional<PendingSolve> pending_solve_;
    void recordSchedule();
    /// Where the order declares its trace goes (its Variables/Log, spec 17.10); empty without an order or a declaration.
    std::map<std::string, trace::Series> orderSeries(const std::string &order_aas_id);
    /// The instances the order's AAS says may fill each role (its Eligibility, plan D76); none where it has none (a task's
    /// Process AAS, an order of before). Throws where it cannot be read: which instances may run it is then not known.
    std::optional<std::map<std::string, std::vector<std::string>>> orderInstances(const std::string &order_aas_id);
    std::map<std::string, std::string> unit_xml_;  // task -> its tree, compiled with its instances by the schedule
    /// The batch's schedule: its tasks named, the scheduler's problem solved, each task's tree compiled with the
    /// instances it assigns and `options` given the tasks and the schedule's N. False, and nothing changed, where there
    /// is no graph or no schedule: the batch then runs as compiled, every unit on the same instances.
    bool scheduleBatch(const std::string &process_id, bt_run::BatchOptions &options);
    /// Set by scheduleBatch where a role has no instance that can be claimed (D64 (2)): the batch is not started at all,
    /// not run on whatever instance unscheduled.
    std::string no_instance_;
    /// The instances each role may get now: those able to, less what could not be claimed as the store shows it
    /// (exec/claim.h; `running`: the tasks that leave what they hold). no_instance_ names a role left with none.
    std::map<std::string, std::vector<std::string>> instancesNow(const std::set<std::string> &running);
    /// Where the places and the instances are (D60).
    exec::scheduling::Positions positionsNow();
    /// What the store has of these state variables, of every subject: rows of ?s, ?p and ?v.
    std::vector<state::Row> shownNow(const std::set<std::string> &variables);

    // ── Rescheduling (D67, BehaviorTreeController_reschedule.cpp) ──
    /// A solve that runs beside the trees: the problem read at its start, its answer and the trees of the units it may
    /// still give other instances.
    struct Resolve
    {
        struct Answer
        {
            schedule::Schedule schedule;
            std::map<std::string, std::string> trees;
            std::chrono::system_clock::time_point solved;
        };
        std::string trigger;
        schedule::Problem problem;
        std::vector<std::string> pending; // the units to come it plans
        std::size_t later;                // those it does not plan yet
        std::vector<std::string> kept;    // the first of the pending, left as they were: admitted meanwhile (D72)
        std::future<Answer> answer;
        std::shared_ptr<const double> took; // the solve's time, s: there once the answer is
        std::chrono::steady_clock::time_point asked;
        std::future<void> solving; // its thread: destroyed, it is waited for
        /// The answer is there, and the solve's time has passed on the line's clock too: simulated time stands still
        /// while the solver computes, and solving is not free on the line (D80).
        bool ready() const;
    };
    std::optional<Resolve> resolving_;
    exec::scheduling::Agenda agenda_;                  // when to solve again, and whether to admit meanwhile
    std::set<std::string> noticed_;                    // the late leaves and unassumed outcomes answered already
    std::string why_closed_;                           // why the batch makes no more units; "": it goes on, or was asked to end
    /// Make no more units, and say why.
    void closeBatch(const std::string &why);
    std::chrono::system_clock::time_point origin_;     // the schedule's time 0
    /// How many units to come one schedule plans (0: all): all where no other follows it.
    std::size_t scheduleWindow() const { return app_params_.reschedule_time_limit > 0 ? app_params_.schedule_window : 0; }
    /// The units whose trees run, as the scheduler reads them; `failed`: those being released too.
    std::vector<exec::scheduling::Running> runningUnits(bool failed);
    /// Whether the next unit may be admitted: what it starts on is free, and no new schedule is under way that
    /// may change it.
    bool mayAdmit(const std::string &task);
    /// The unit about to start takes, of the instances alike and free, the one done soonest as things are now (D78).
    void takeSoonest(const std::string &task);
    /// After each tick: ask for a new schedule where one is wanted, take the one that is ready.
    void reschedule();
    void applyResolve();
    /// Tell the agenda what came of a solve; close the batch where no unit to come can be made.
    void answered(exec::scheduling::Agenda::Answer answer, const std::string &trigger);
    bt_run::RunMetrics metrics_;
    std::unique_ptr<BT::Groot2Publisher> bt_publisher_; // follows the unit in slot 0
    mutable std::mutex status_mutex_;
    nlohmann::json status_ = nlohmann::json::object();
    nlohmann::json units_ = nlohmann::json::object(); // for /units (BehaviorTreeController_units.cpp); status_mutex_'s too
    std::chrono::steady_clock::time_point units_taken_;
    std::map<std::string, nlohmann::json> ended_units_; // task -> the unit as its tree ended
    nlohmann::json leaf_shapes_ = nlohmann::json::object(); // what is inside a step of the process's tree, by its template
    nlohmann::json solves_ = nlohmann::json::array();   // the last schedules, the newest last
    nlohmann::json unitNow(const bt_run::UnitRecord &record, const std::string &state) const;
    /// The picture /units tells, taken anew: `now`, or where the last one is old enough.
    void updateUnits(bool now);
    /// A schedule asked for at `when` of so many units to come: what became of it (taken, contradicted, superseded, none) and
    /// the instances it changed, [{"task", "role", "from", "to"}].
    void noteSolve(const std::string &trigger, const schedule::Schedule &schedule, timing::Clock::time_point when, std::size_t units,
                   const std::string &result, nlohmann::json changed = nlohmann::json::array());

    std::atomic<bool> nodes_registered_;

    // What Start asked for
    std::string process_aas_id_;
    bt_run::BatchOptions requested_;
    std::string requested_task_kind_, requested_batch_, requested_unit_;
    std::vector<std::string> requested_frees_;
    std::mutex process_aas_id_mutex_;

    std::atomic<PackML::State> current_packml_state_; // read by the REST thread
    BT::NodeStatus current_bt_tick_status_;

    void loadAppConfiguration(int argc, char *argv[]);
    bool handleGenerateXmlModelsOption();

    // ── PackML command flags (set by REST API / SIGINT) ─────────
    std::atomic<bool> start_command_;
    std::atomic<bool> reset_command_;
    std::atomic<bool> stop_command_;
    std::atomic<bool> abort_command_;
    std::atomic<bool> clear_command_;
    std::atomic<bool> hold_command_;
    std::atomic<bool> unhold_command_;
    std::atomic<bool> suspend_command_;
    std::atomic<bool> unsuspend_command_;
    std::atomic<bool> complete_command_;

    bool inBatch() const; // a batch runs, or waits where it is: EXECUTE, HELD, SUSPENDED

    // ── PackML state methods ────────────────────────────────────
    void Starting();     // IDLE → STARTING → EXECUTE
    void Execute();      // tick loop, → COMPLETE / STOPPED / HELD / SUSPENDED
    void Completing();   // publish metrics, → COMPLETE
    void Resetting();    // cleanup, → IDLE
    void Stopping();     // halt tree, → STOPPED
    void Aborting();     // halt tree (SIGINT), → ABORTED
    void Clearing();     // cleanup after abort, → STOPPED
    void Holding();      // stop ticking (calls in flight finish), → HELD
    void Unholding();    // tick again where the trees stopped, → EXECUTE
    void Suspending();   // as Holding, → SUSPENDED
    void Unsuspending(); // as Unholding, → EXECUTE

    // ── BT initialization pipeline helpers ──────────────────────
    bool setupEquipmentAndNodes(const std::string &process_id);
    bool createBehaviorTree(const std::string &process_id, const std::string &order_aas_id);
    BT::Tree makeInstance(BT::Blackboard::Ptr blackboard);

    // Methods for node registration
    bool registerNodesWithAASConfig();

    // Run metrics and status
    void writeRunMetrics(BT::NodeStatus final_status);
    void updateStatus(bool now = true); // `now`: what /units tells too, however old it is
};