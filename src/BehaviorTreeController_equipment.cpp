/// Node registration and the BT initialization pipeline.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

#include "bt/nodes.h"
#include "exec/capability.h"
#include "exec/compile.h"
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

namespace
{
    /// The unit's tree compiled from the Process AAS's graph (plan 4.14 step 7) on its line's AASs, the properties the
    /// store's vocabulary derives read from it; "" where the Process AAS has no ProcessStructure (a tree in its Policy).
    std::string compiledTree(AASClient &aas, state::StateStore *store, const std::string &pid)
    {
        const auto shell = aas.fetchShell(pid);
        std::vector<nlohmann::json> submodels;
        for (const auto &reference : shell.value("submodels", nlohmann::json::array()))
            if (const auto &keys = reference.value("keys", nlohmann::json::array()); !keys.empty())
                submodels.push_back(aas.fetchSubmodel(keys[0].value("value", "")));
        const exec::reading::Environment process({shell}, std::move(submodels));
        const nlohmann::json *structure = nullptr;
        for (const auto &submodel : process.submodels())
            if (exec::reading::semanticId(submodel) == exec::graph::PROCESS_STRUCTURE)
                structure = &submodel;
        if (!structure)
            return "";
        const auto graph = exec::graph::readGraph(*structure, pid);
        const auto info = exec::compile::processInformation(process);
        if (info.line.empty() || info.product.empty())
            throw std::runtime_error(pid + "'s ProcessInformation names no Line or no Product");
        const exec::reading::Environment all(aas.listAll("shells"), aas.listAll("submodels"));
        const auto line = all.only(exec::compile::onLine(all, info.line));
        std::set<std::string> derived;
        if (store)
            for (const auto &row : store->select(
                     "SELECT ?p WHERE { GRAPH <https://smartproductionlab.aau.dk/state/vocabulary> { "
                     "?p <https://smartproductionlab.aau.dk/semantics/derived> ?d } FILTER(?d = true) }"))
                if (auto p = row.find("p"); p != row.end())
                    derived.insert(p->second.value);
        const auto compiled = exec::compile::compile(graph, line, exec::reading::read(line, derived), info.product);
        std::cerr << pid << ": compiled " << compiled.leaves.size() << " leaves of its graph on " << info.line << ":";
        for (const auto &[role, instance] : compiled.roles)
            std::cerr << " " << role << "=" << instance;
        std::cerr << std::endl;
        for (const auto &path : compiled.unwritten)
            std::cerr << "  not written before its call: " << path << std::endl;
        return compiled.xml;
    }
}

bool BehaviorTreeController::createBehaviorTree(const std::string &pid)
{
    try
    {
        // A new run reads the resources' capabilities again: they may have changed since the last.
        capabilities_->clear();
        tree_xml_ = compiledTree(*aas_client_, state_store_.get(), pid);
        if (tree_xml_.empty())
            tree_xml_ = aas_client_->fetchBehaviourTree(pid);
        // One tree built and checked now, so a tree that does not fit stops before any unit is admitted.
        auto bb = BT::Blackboard::create();
        bb->set("unit", std::string("urn:uuid:00000000-0000-0000-0000-000000000000"));
        bb->set("task", bt_run::taskIri(pid, "00000000-0000-0000-0000-000000000000"));
        bb->set("ProcessAASId", pid);
        makeInstance(bb);
        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Cannot build the behaviour tree of " << pid << ": " << e.what() << std::endl;
        tree_xml_.clear();
        return false;
    }
}

BT::Tree BehaviorTreeController::makeInstance(BT::Blackboard::Ptr blackboard)
{
    // the task's trace (D48), for the nodes to record into; begun when the unit is admitted. Its id is the task's
    // IRI (D50), the Session of its calls, so the DMP's log joins it; the unit it makes is a field.
    if (tracer_ && tracer_->enabled())
        if (auto task_iri = blackboard->getAnyLocked("task"); task_iri && !task_iri->empty())
        {
            std::string unit;
            if (auto found = blackboard->getAnyLocked("unit"); found && !found->empty())
                unit = found->cast<std::string>();
            auto task = std::make_shared<trace::TaskTrace>(*tracer_, task_iri->cast<std::string>(), unit);
            blackboard->set(bt_nodes::TRACE_KEY, task);
            task_traces_[task->task()] = task;
        }
    auto tree = bt_factory_->createTreeFromText(tree_xml_, std::move(blackboard));
    // Every Skill checked against its capability (read once per run, then cached).
    tree.applyVisitor([](BT::TreeNode *node)
                      { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
    return tree;
}

