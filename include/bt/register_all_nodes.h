#pragma once

#include <behaviortree_cpp/bt_factory.h>
#include "bt/actions/execute_action_node.h"
#include "bt/conditions/fluent_check_node.h"

/// Register all BT node types. The nodes take their infrastructure from BackendRegistry.
inline void registerAllNodes(BT::BehaviorTreeFactory &factory)
{
    // ── Planner-driven nodes (backend-driven, no protocol deps) ──────
    factory.registerBuilder<Skill>(
        "Skill",
        [](const std::string &name, const BT::NodeConfig &config)
        {
            auto node = std::make_unique<Skill>(name, config);
            node->initialize();
            return node;
        });

    factory.registerBuilder<Predicate>(
        "Predicate",
        [](const std::string &name, const BT::NodeConfig &config)
        {
            auto node = std::make_unique<Predicate>(name, config);
            node->initialize();
            return node;
        });
}
