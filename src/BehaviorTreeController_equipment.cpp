/// Node registration and the BT initialization pipeline.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

#include "bt/nodes.h"
#include "exec/capability.h"
#include "backends/aas/aas_client.h"
#include "utils.h"

#include <iostream>
#include <fstream>
#include <sstream>
#include <chrono>

// ── Node registration ─────────────────────────────────────────────────

bool BehaviorTreeController::registerNodesWithAASConfig()
{
    try
    {
        bt_nodes::registerNodes(*bt_factory_, *nodes_);

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Exception during node registration: " << e.what() << std::endl;
        return false;
    }
}

// ═══════════════════════════════════════════════════════════════════════
// BT initialization pipeline
// ═══════════════════════════════════════════════════════════════════════

bool BehaviorTreeController::setupEquipmentAndNodes(const std::string &)
{
    if (!registerNodesWithAASConfig())
    {
        nodes_registered_ = false;
        return false;
    }
    nodes_registered_ = true;
    return true;
}

bool BehaviorTreeController::createBehaviorTree(const std::string &pid)
{
    try
    {
        // A new run reads the resources' capabilities again: they may have changed since the last.
        capabilities_->clear();
        const std::string xml = aas_client_->fetchBehaviourTree(pid);
        auto bb = BT::Blackboard::create();
        bb->set("ProcessAASId", pid);
        bt_tree_ = bt_factory_->createTreeFromText(xml, bb);

        // Every Skill is checked against its capability now, so a tree that does not fit stops before it runs.
        bt_tree_.applyVisitor([](BT::TreeNode *node)
                              { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Cannot build the behaviour tree of " << pid << ": " << e.what() << std::endl;
        bt_tree_ = BT::Tree();
        return false;
    }
}

