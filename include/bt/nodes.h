#pragma once

#include "exec/call_cycle.h"
#include "exec/capability.h"
#include "exec/journal.h"
#include "state/state_store.h"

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
        /// The graph of the current state (spec 13): where a subject's state is read for the Call.
        std::string state_graph = "https://smartproductionlab.aau.dk/state";
    };

    /// Parse a `bindings` port and resolve it against the blackboard.
    state::Bindings resolveBindings(const std::string &text, const BT::Blackboard &blackboard);

    /// Register MintUnit, Predicate, Bind, Update, AwaitQuery and Skill with the factory.
    void registerNodes(BT::BehaviorTreeFactory &factory, NodeContext &context);

    /// <MintUnit unit="{unit}"/>: a new unit IRI, urn:uuid:<uuid> (D35).
    class MintUnit : public BT::SyncActionNode
    {
    public:
        MintUnit(const std::string &name, const BT::NodeConfig &config);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;
    };

    /// <Predicate query="ASK ..." bindings="..."/>: SUCCESS when the ASK holds; FAILURE when it does not, or the
    /// store cannot answer (unknown is not true).
    class Predicate : public BT::ConditionNode
    {
    public:
        Predicate(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;

    private:
        NodeContext &context_;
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

    /// <AwaitQuery query="ASK ..." bindings="..." timeout_ms="30000" poll_ms="200"/>: RUNNING until the ASK holds
    /// (SUCCESS) or the timeout passes (FAILURE): an effect on an observed or derived variable the store must show (D36).
    class AwaitQuery : public BT::StatefulActionNode
    {
    public:
        AwaitQuery(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override {}

    private:
        NodeContext &context_;
        std::string query_;
        std::chrono::steady_clock::time_point deadline_, next_poll_;
        std::chrono::milliseconds poll_{200};
        BT::NodeStatus poll();
    };

    /// <Skill capability='[ModelReference keys]' subjects='[...]' call="<sha256>" outcome="{outcome}"
    ///        error="{error}"/>
    /// Runs the capability (D34): its subjects bound, its Call's inputs, the Operation of the skill it is realized
    /// by, the Call's reading of the answer (D40). Conditions and effects are the tree's own nodes around it. The capability, its Call and
    /// Operation are read from the resource's AAS when the tree is built (prepare); `call`, when given, must
    /// be the hash of the Call the planner checked (callHash). `subjects` lists the capability's Subjects in order, each
    /// {"id": IRI} or {"key": blackboard key}, with "value" (a constant) or "element" (ModelReference keys, read once
    /// from the AAS) for what the subject is bound to. The call runs on a thread of its own; SUCCESS with the outcome
    /// on `outcome`, FAILURE otherwise, a skill's error on `error`. With `results="<prefix>"`, once the call was made,
    /// each output of the answer is put on the blackboard as `<prefix><idShort>` and the call's IRI as
    /// `<prefix>invocation`, for the effects the tree writes after it (`FillWeight := Weight`) and their provenance.
    class Skill : public BT::StatefulActionNode
    {
    public:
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
        NodeContext &context_;
        std::shared_ptr<const exec::ResolvedCapability> capability_;
        std::vector<SubjectBinding> subjects_;
        std::unique_ptr<exec::AsyncCall> call_;
        std::optional<exec::CallResult> last_;
    };
}
