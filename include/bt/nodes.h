#pragma once

#include "exec/call_cycle.h"
#include "exec/capability.h"
#include "exec/journal.h"
#include "state/state_store.h"
#include "bt/turns.h"
#include "timing.h"
#include "trace/trace.h"

#include <behaviortree_cpp/bt_factory.h>

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

/// The behaviour tree's nodes on the execution model (plan 4.8): conditions and lookups as compiled queries on the
/// state store, calls as the cycle of D34, units minted by the instance (D35).
///
/// Bindings (provisional, open question 5): a node's `bindings` port lists `name=value` pairs separated by `;`,
/// each binding the query's `$name`. A value `{key}` is what the blackboard holds under `key`: text as an IRI,
/// a number or a boolean (a call's output) as a literal; any other value is an IRI as written. (Not JSON: BehaviorTree.CPP reads an attribute in braces as a blackboard pointer.)
namespace bt_nodes
{
    /// What the nodes run against; it outlives the trees built with it.
    struct NodeContext
    {
        state::StateStore *store = nullptr;
        exec::Invoker *invoker = nullptr;
        exec::CapabilityResolver *capabilities = nullptr;
        exec::Journal *journal = nullptr; // when given: calls recorded, writes settle the unit's calls (plan 4.9)
        std::string writer; // bt:<instance>
        std::shared_ptr<exec::OpenCalls> open_calls; // when given: the calls open, by task (plan 4.19 (i))
        /// The graph of the current state (spec 13): where a subject's state is read for the SkillInvocation.
        std::string state_graph = "https://smartproductionlab.aau.dk/state";
        /// When given: the nodes record the trace (D48) of the task whose TaskTrace the blackboard holds under
        /// TRACE_KEY; checks that are false read their evidence from the store.
        trace::Tracer *tracer = nullptr;
    };

    /// The blackboard entry holding an instance's std::shared_ptr<trace::TaskTrace>.
    inline constexpr const char *TRACE_KEY = "trace_task";

    /// The instance's trace, or null when there is none (no tracer, or a tree built without one).
    std::shared_ptr<trace::TaskTrace> taskTrace(const BT::TreeNode &node);
    /// The span of the graph node (Step) `node` runs in: the leaf's SubTree keeps it as `_trace_span` (private, so
    /// each leaf has its own while several run at once); empty outside a Step.
    std::string traceSpan(const BT::TreeNode &node);
    inline constexpr const char *TRACE_SPAN_KEY = "_trace_span";

    /// Parse a `bindings` port and resolve it against the blackboard.
    state::Bindings resolveBindings(const std::string &text, const BT::Blackboard &blackboard);

    /// The leaf templates (plan 4.14 step 7 (c)), SubTrees every leaf of a compiled tree is one of, with `_autoremap`:
    /// `Leaf` (Pre, Start effects, the call while the Invariant holds, the planned outcome, Post) and `OccupyLeaf` (the
    /// same, the call made once the resource is free of other tasks and again while it refuses; `occupies`).
    std::string leafTemplates(const std::string &state_graph);

    /// Register MintUnit, Predicate, Bind, Update, AwaitQuery, Pause, Skill and Step with the factory, and the leaf templates.
    void registerNodes(BT::BehaviorTreeFactory &factory, NodeContext &context);

    /// <MintUnit unit="{unit}"/>: a new unit IRI, urn:uuid:<uuid> (D35).
    class MintUnit : public BT::SyncActionNode
    {
    public:
        MintUnit(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
    };

    /// <Pause msec="1000"/>: RUNNING for so long on the line's clock (D80), then SUCCESS. Instead of BT.CPP's Sleep,
    /// whose timer runs on real time.
    class Pause : public BT::StatefulActionNode
    {
    public:
        Pause(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override {}

    private:
        std::chrono::steady_clock::time_point until_;
    };

    /// <Predicate query="ASK ..." bindings="..." check="Pre"/>: SUCCESS when the ASK holds; FAILURE when it does not, or the
    /// store cannot answer (unknown is not true). Traced as a check of kind `check` (by default the node's name when it
    /// is Pre, Invariant, Post, Guard or Until, else Condition): the first evaluation of an episode, and every change of
    /// its result while it is ticked again within a second (an Invariant under a ReactiveSequence), each with the polls
    /// since the last record.
    class Predicate : public BT::ConditionNode
    {
    public:
        Predicate(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;

    private:
        NodeContext &context_;
        std::optional<bool> last_; // the result of this episode's last evaluation
        long long polls_ = 0;      // evaluations since the last record
        trace::Clock::time_point last_time_;
        static constexpr std::chrono::seconds EPISODE_GAP{1};
    };

    /// <Bind query="SELECT ..." bindings="..."/>: writes each column of the first row to the blackboard under the
    /// column's name (an IRI as its text, a literal as its value); FAILURE without a row.
    class Bind : public BT::SyncActionNode
    {
    public:
        Bind(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;

    private:
        NodeContext &context_;
    };

    /// <Update update="..." bindings="..."/>: one compiled update outside a call (a unit's admission, D35, an effect
    /// set). Besides its bindings it binds `$writer` (bt:<instance>) and `$time` (now, xsd:dateTime) for the
    /// provenance record the update writes, unless its bindings name them.
    class Update : public BT::SyncActionNode
    {
    public:
        Update(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;

    private:
        NodeContext &context_;
    };

    /// <AwaitQuery query="ASK ..." bindings="..." timeout_ms="30000" poll_ms="50" phase="await" check="Await"/>:
    /// RUNNING until the ASK holds (SUCCESS) or the timeout passes (FAILURE): an effect on an observed or derived
    /// variable the store must show (D36), or a condition waited for (an Occupying's wait for its resource: phase
    /// cond-wait, check Pre). `until="<done flags>"`: once all of them are set nothing more can bring it about, and what does
    /// not hold then fails. Traced as one phase and one check episode with its polls; a timeout with its evidence.
    class AwaitQuery : public BT::StatefulActionNode
    {
    public:
        AwaitQuery(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override;

    private:
        NodeContext &context_;
        std::vector<std::string> queries_; // bound; awaited in turn, each its own episode in the trace
        std::size_t index_ = 0;
        std::string query_;
        std::chrono::steady_clock::time_point deadline_, next_poll_;
        std::chrono::milliseconds poll_{50};
        state::Bindings bindings_;
        trace::CheckRecord record_;
        BT::NodeStatus poll();
        void traced(bool result, bool halted = false);
        void waiting(); // the node's step waits for the query from now on (TaskTrace::waits); over when it is traced
    };

    /// <Skill capability='[ModelReference keys]' subjects='[...]' call="<sha256>" outcome="{outcome}"
    ///        error="{error}"/>
    /// Runs the capability (D34): its subjects bound, its SkillInvocation's inputs, the Operation of the skill it is realized
    /// by, the SkillInvocation's reading of the answer (D40). Conditions and effects are the tree's own nodes around it. The capability, its SkillInvocation and
    /// Operation are read from the resource's AAS when the tree is built (prepare); `call`, when given, must
    /// be the hash of the SkillInvocation the planner checked (callHash). `subjects` lists the capability's Subjects in order, each
    /// {"id": IRI} or {"key": blackboard key}, with "value" (a constant) or "element" (ModelReference keys, read once
    /// from the AAS) for what the subject is bound to. The call runs on a thread of its own; SUCCESS with the outcome
    /// on `outcome`, FAILURE otherwise, a skill's error on `error`. With `results="<prefix>"`, once the call was made,
    /// each output of the answer is put on the blackboard as `<prefix><idShort>` and the call's IRI as
    /// `<prefix>invocation`, for the effects the tree writes after it (`FillWeight := Weight`) and their provenance.
    class Skill : public BT::StatefulActionNode
    {
    public:
        /// A call's fields on its node's span: its status, outcome, invocation, and what it sent, answered and read (JSON).
        static std::map<std::string, trace::Field> callFields(const exec::CallResult &result, const std::string &container);
        Skill(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        /// Resolve the capability and check the node against it; throws BT::RuntimeError when it does not fit.
        void prepare();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override;

        const std::optional<exec::CallResult> &lastResult() const { return last_; }

    private:
        struct SubjectBinding
        {
            std::string iri;           // or
            std::string key;           // a blackboard key
            nlohmann::json value;      // what it is bound to (null: none)
        };
        /// An outcome's End effects as the node gives them; their bindings are resolved when the call starts.
        struct Ending
        {
            std::string update;
            std::vector<std::string> awaits;
            std::string bindings;
        };
        NodeContext &context_;
        std::shared_ptr<const exec::ResolvedCapability> capability_;
        std::vector<SubjectBinding> subjects_;
        std::map<std::string, Ending> endings_; // by outcome ("" without a OneOf); empty: the tree writes them
        exec::EffectPhase ending(const Ending &given) const;
        std::unique_ptr<exec::AsyncCall> call_;
        std::optional<exec::CallResult> last_;
        std::optional<trace::TaskTrace::NodeSpan> span_; // the node's span when the call started: for a late answer
        void traced(const exec::CallResult &result);
    };

    /// <Step node="Filling_1" capability="Filling" resource="..." role="Filler"> child </Step>: a leaf of the process
    /// graph (spec 17.1), the part of the tree that runs it: its span in the trace from its first tick to its end
    /// (succeeded, failed, halted), with the outcome, error and invocation of the Skill under it. Its child's status
    /// is its own. `node` defaults to the Step's name.
    /// <WaitTurn resource="IRI or {key}"> claim </WaitTurn> (plan 4.14 step 7 (b)): its child, the occupying of the
    /// resource, starts only when it is the task's turn there by the batch's TurnLedger (`@turns`); the wait is the
    /// step's `ready-wait` phase in the trace, with the task it waited for. Once the child has started, the ledger is not
    /// read again; when it succeeds, the task's turn there is over. Without a ledger (a tree run alone), it is its
    /// child.
    class WaitTurn : public BT::DecoratorNode
    {
    public:
        WaitTurn(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
        void halt() override;

    private:
        bool passed_ = false;
        bool waited_ = false;
        trace::Clock::time_point since_;
        std::string waited_for_;
    };

    /// <Hold resource="IRI or {key}" held="{held}" timeout_ms="..."/>: the task has the resource from now (TurnLedger::hold), once
    /// no other unit of the run has; until then it is RUNNING, the step's `cond-wait` phase in the trace, with the task it waited
    /// for, and FAILURE where that takes longer than `timeout_ms`. `held` is "true" where another had it. Without a ledger, SUCCESS.
    class Hold : public BT::StatefulActionNode
    {
    public:
        Hold(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override;

    private:
        void waited(bool halted);
        std::string for_;
        trace::Clock::time_point since_;
        timing::Steady::time_point deadline_;
    };

    /// <LetGo resource="IRI or {key}"/>: the task no longer has the resource (TurnLedger::free): the next unit may.
    class LetGo : public BT::SyncActionNode
    {
    public:
        LetGo(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
    };

    /// A chain of a graph compiled into a tree (exec/compile.h, plan 4.14 step 7): it starts once the leaves before it
    /// have ended (`after`: their done flags, blackboard keys, ';'-separated), and is skipped (its `done` flag
    /// "skipped", SUCCESS without its child) where one of them was or a guard does not hold (`when`: `key=value`
    /// pairs, the outcome the leaf before it answered); with `join` Any, only where none of the guards holds (each edge
    /// into it is one: an unguarded edge `done_NN=ran`). Its child run, its flag is "ran". `begun`: the flag another
    /// chain starts with (a StartToStart edge from the chain's first leaf): "ran" once its child starts, or, where the leaf
    /// has a `turn` to wait for (an OccupyLeaf, which then sets it), at its end at the latest.
    class After : public BT::DecoratorNode
    {
    public:
        After(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
        void halt() override;

    private:
        bool started_ = false;
    };

    /// <EndsAfter firsts="done_03;done_04"> call </EndsAfter>: what an EndToEnd edge orders (execution model 17.1): it ends
    /// once its child has succeeded and each leaf in `firsts` has ended or is skipped (their done flags). Its child is not
    /// run again while it waits. Where one of the `held` flags is "true" as it starts (the resource one of them occupies still
    /// served another task), how long it had run when the last of them ended is the node's `ahead_ms` in the trace. With its
    /// end the task is at the resources `arrives_at` (TurnLedger::arrived). Without `firsts` it is its child.
    class EndsAfter : public BT::DecoratorNode
    {
    public:
        EndsAfter(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
        void halt() override;

    private:
        bool started_ = false, met_ = false, ran_ = false, ahead_ = false;
        trace::Clock::time_point since_;
    };

    class Step : public BT::DecoratorNode
    {
    public:
        Step(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
        void halt() override;

    private:
        std::shared_ptr<trace::TaskTrace> trace_; // while the step runs
        std::string span_;                         // its span in trace_
        void ended(const std::string &status);
    };
}
