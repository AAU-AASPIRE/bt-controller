/// Node registration and the BT initialization pipeline.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

#include "bt/register_all_nodes.h"
#include "bt/execution_refs.h"
#include "backends/aas/aas_client.h"
#include "backends/backend_registry.h"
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
        registerAllNodes(*bt_factory_);

        BackendRegistry::instance().initializeAll();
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
        auto u = BackendRegistry::instance().getAasClient()->fetchPolicyBTUrl(pid);
        if (!u.has_value())
            return false;
        std::string url = u.value();

        std::string xml;
        {
            const std::string &dir = app_params_.bt_local_descriptions_dir;
            const std::string &gp = app_params_.bt_description_base_url;
            if (!dir.empty() && url.rfind(gp, 0) == 0)
            {
                std::string fn = url.substr(gp.size());
                std::ifstream fs(dir + "/" + fn);
                if (fs.is_open())
                {
                    std::stringstream ss;
                    ss << fs.rdbuf();
                    xml = ss.str();
                }
            }
        }
        if (xml.empty())
            xml = http_utils::fetchContentFromUrl(url);
        if (xml.empty())
            return false;

        auto bb = BT::Blackboard::create();
        bb->set("ProcessAASId", pid);

        // With inlined refs, BT.CPP handles all port values directly —
        // no TreeNodesModel defaults need manual application.
        bt_tree_ = bt_factory_->createTreeFromText(xml, bb);

        return true;
    }
    catch (const BT::RuntimeError &e)
    {
        return false;
    }
}

