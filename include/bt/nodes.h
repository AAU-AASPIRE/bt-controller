#pragma once

#include "exec/call_cycle.h"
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
/// each binding the query's `$name`. A value `{key}` is the IRI on the blackboard under `key`; any other value
/// is an IRI as written. (Not JSON: BehaviorTree.CPP reads an attribute in braces as a blackboard pointer.)
namespace bt_nodes
{
    /// What the line planner compiled for each call node, by the id the tree's `Skill` nodes name. Subjects whose
    /// id is empty are bound by the node's `bindings`. Filled by the Process AAS loader (phase 7) or a test.
    class CallRegistry
    {
    public:
        void put(const std::string &id, exec::CallSpec spec);
        std::optional<exec::CallSpec> get(const std::string &id) const;

    private:
        mutable std::mutex mutex_;
        std::map<std::string, exec::CallSpec> calls_;
    };

    /// What the nodes run against; it outlives the trees built with it.
    struct NodeContext
    {
        state::StateStore *store = nullptr;
        exec::Invoker *invoker = nullptr;
        std::string writer; // bt:<instance>
        CallRegistry calls;
    };

    /// Parse a `bindings` port and resolve it against the blackboard.
    state::Bindings resolveBindings(const std::string &text, const BT::Blackboard &blackboard);

    /// Register MintUnit, Predicate, Bind, Update and Skill with the factory.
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

    /// <Update update="..." bindings="..."/>: one compiled update outside a call (a unit's admission, D35).
    class Update : public BT::SyncActionNode
    {
    public:
        Update(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus tick() override;

    private:
        NodeContext &context_;
    };

    /// <Skill call="<id>" bindings="..." outcome="{outcome}" error="{error}"/>: runs the call cycle of the
    /// compiled call `id` on a thread of its own and stays RUNNING meanwhile. SUCCESS when it succeeded (the
    /// outcome on the `outcome` port, for the tree's branches); FAILURE otherwise, a skill's error on `error`.
    class Skill : public BT::StatefulActionNode
    {
    public:
        Skill(const std::string &name, const BT::NodeConfig &config, NodeContext &context);
        static BT::PortsList providedPorts();
        BT::NodeStatus onStart() override;
        BT::NodeStatus onRunning() override;
        void onHalted() override;

        /// The last call's result, for the log and tests.
        const std::optional<exec::CallResult> &lastResult() const { return last_; }

    private:
        NodeContext &context_;
        std::unique_ptr<exec::AsyncCall> call_;
        std::optional<exec::CallResult> last_;
    };
}
