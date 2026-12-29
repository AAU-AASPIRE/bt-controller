/// Node registration and the BT initialization pipeline.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include <algorithm>
#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

#include "bt/nodes.h"
#include "bt/tree_view.h"
#include "exec/capability.h"
#include "exec/claim.h"
#include "exec/compile.h"
#include "exec/line_reader.h"
#include "exec/scheduling.h"
#include "exec/use.h"
#include "backends/aas/aas_client.h"
#include "timing.h"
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
    constexpr const char *TASK = "https://smartproductionlab.aau.dk/Task"; // the asset type of a task AAS (D64 (4))
    const std::string OCCUPIED_BY = "https://smartproductionlab.aau.dk/semantics/OccupiedBy";

    /// The unit's tree compiled from the Process AAS's graph (plan 4.14 step 7) on its line's AASs, the properties the
    /// store's vocabulary derives read from it; "" where the Process AAS has no ProcessStructures (a tree in its Policy).
    std::string compiledTree(AASClient &aas, state::StateStore *store, const std::string &pid,
                             std::optional<std::map<std::string, std::vector<std::string>>> declared,
                             std::shared_ptr<BehaviorTreeController::CompiledProcess> &kept)
    {
        const auto shell = aas.fetchShell(pid);
        std::vector<nlohmann::json> submodels;
        for (const auto &reference : shell.value("submodels", nlohmann::json::array()))
            if (const auto &keys = reference.value("keys", nlohmann::json::array()); !keys.empty())
                submodels.push_back(aas.fetchSubmodel(keys[0].value("value", "")));
        const exec::reading::Environment process({shell}, std::move(submodels));
        const nlohmann::json *structures = nullptr;
        for (const auto &submodel : process.submodels())
            if (exec::graph::holdsGraphs(submodel) &&
                (!structures || exec::reading::semanticId(submodel) == exec::graph::PROCESS_STRUCTURES))
                structures = &submodel;
        if (!structures)
            return "";
        auto graph = exec::graph::withoutGoingAheadOfAReturn(exec::graph::readGraph(*structures, pid));
        const auto info = exec::compile::processInformation(process);
        if (info.line.empty() || info.product.empty())
            throw std::runtime_error(pid + "'s ProcessInformation names no Line or no Product");
        const auto line = exec::reading::lineEnvironment(
            {[&aas] { return aas.listAll("shells"); }, [&aas](const std::string &id) { return aas.findSubmodel(id); }},
            process, info.line, info.product, declared);
        std::set<std::string> derived;
        if (store)
            for (const auto &row : store->select(
                     "SELECT ?p WHERE { GRAPH <https://smartproductionlab.aau.dk/state/vocabulary> { "
                     "?p <https://smartproductionlab.aau.dk/semantics/derived> ?d } FILTER(?d = true) }"))
                if (auto p = row.find("p"); p != row.end())
                    derived.insert(p->second.value);
        auto reading = exec::reading::read(line, derived);
        if (declared) // checked now: a role the order says nothing of, or no instance for, stops it before any unit
            for (const auto &[role, instances] : exec::compile::eligibleInstances(graph, line, reading, *declared))
            {
                if (instances.empty())
                    throw std::runtime_error("no instance the order names may fill the role " + role);
                std::cerr << "  " << role << " may be filled by";
                for (const auto &instance : instances)
                    std::cerr << " " << instance.substr(instance.rfind('/') + 1);
                std::cerr << std::endl;
            }
        // A product's graph says what is done, not when each resource is occupied: that follows from it (D93). A task's says it itself.
        // Whichever says it, what is needed no longer is told so (D94).
        const auto *product = line.shell(info.product);
        const bool task = product && product->value("assetInformation", nlohmann::json::object()).value("assetType", "") == TASK;
        const auto may = declared ? exec::compile::eligibleInstances(graph, line, reading, *declared)
                                  : exec::compile::eligibleInstances(graph, line, reading);
        graph = !product || task ? exec::use::withDismissals(std::move(graph), reading, may)
                                 : exec::use::withUses(std::move(graph), reading, may);
        const auto compiled = exec::compile::compile(graph, line, reading, info.product, {},
                                                     declared.value_or(std::map<std::string, std::vector<std::string>>{}));
        kept = std::make_shared<BehaviorTreeController::CompiledProcess>(
            BehaviorTreeController::CompiledProcess{graph, line, std::move(reading), info.product, std::move(declared), compiled});
        std::cerr << pid << ": compiled " << compiled.leaves.size() << " leaves of its graph on " << info.line << ":";
        for (const auto &[role, instance] : compiled.roles)
            std::cerr << " " << role << "=" << instance;
        std::cerr << std::endl;
        for (const auto &path : compiled.unwritten)
            std::cerr << "  not written before its call: " << path << std::endl;
        return compiled.xml;
    }
}

std::map<std::string, std::vector<std::string>> BehaviorTreeController::instancesNow(const std::set<std::string> &running)
{
    no_instance_.clear();
    const auto &process = *compiled_process_;
    auto eligible = process.declared
                        ? exec::compile::eligibleInstances(process.graph, process.line, process.reading, *process.declared)
                        : exec::compile::eligibleInstances(process.graph, process.line, process.reading);
    // Only what the unit could claim now (17.5): as the store shows it, by the capability each role does first on it (D82
    // (3)). Not for a task's graph (D64 (4)): a task is about resources that are not in production (the readiness task
    // brings them up), and names its own.
    const auto *product = process.line.shell(process.product);
    const bool task = product && product->value("assetInformation", nlohmann::json::object()).value("assetType", "") == TASK;
    if (!state_store_ || task)
        return eligible;
    exec::claim::State state;
    for (const auto &row : shownNow(exec::claim::asked(process.graph, process.reading, eligible)))
        state[row.at("s").value][row.at("p").value].push_back(row.at("v").value);
    // What the run keeps is one unit's while it uses it (the ledger), else free.
    if (batch_ && !session_.empty())
        for (auto &[resource, variables] : state)
            if (const auto by = variables.find(OCCUPIED_BY); by != variables.end() && by->second == std::vector<std::string>{session_})
            {
                const auto unit = batch_->turns().holder(resource);
                by->second = unit.empty() ? std::vector<std::string>{} : std::vector<std::string>{unit};
            }
    std::vector<exec::claim::LeftOut> left;
    const auto able = eligible;
    eligible = exec::claim::usable(process.graph, process.reading, std::move(eligible), state, running, &left);
    // What is handed over is nobody's to use; where a role has nothing else, the units of a run that goes on wait for it.
    const auto handed = handedOver();
    const auto aside = [&](const std::string &instance) { return handed.count(instance) > 0; };
    for (auto &[role, instances] : eligible)
    {
        std::erase_if(instances, aside);
        if (instances.empty() && batch_)
            std::copy_if(able.at(role).begin(), able.at(role).end(), std::back_inserter(instances), aside);
        else if (instances.empty())
            for (const auto &instance : able.at(role))
                if (aside(instance))
                    left.push_back({role, instance, "handed over to " + handed.at(instance).by});
    }
    for (const auto &[role, instance, why] : left)
        std::cerr << "  " << role << ": " << instance.substr(instance.rfind('/') + 1) << " left out: " << why << std::endl;
    for (const auto &[role, instances] : eligible)
        if (instances.empty())
            no_instance_ = role;
    return eligible;
}

std::vector<state::Row> BehaviorTreeController::shownNow(const std::set<std::string> &variables)
{
    if (!state_store_ || variables.empty())
        return {};
    std::string listed;
    for (const auto &variable : variables)
        listed += (listed.empty() ? "<" : ", <") + variable + ">";
    return state_store_->select("SELECT ?s ?p ?v WHERE { GRAPH <https://smartproductionlab.aau.dk/state> { ?s ?p ?v FILTER(?p IN (" +
                                listed + ")) } }");
}

exec::scheduling::Positions BehaviorTreeController::positionsNow()
{
    exec::scheduling::Positions positions;
    for (const auto &row : shownNow(exec::scheduling::positionVariables(compiled_process_->graph, compiled_process_->reading)))
        try
        {
            positions[row.at("s").value][row.at("p").value] = std::stod(row.at("v").value);
        }
        catch (const std::exception &)
        {
        }
    return positions;
}

bool BehaviorTreeController::scheduleBatch(const std::string &pid, bt_run::BatchOptions &options)
{
    no_instance_.clear();
    if (!compiled_process_)
        return false;
    try
    {
        const auto &process = *compiled_process_;
        std::vector<std::string> tasks;
        for (std::size_t i = 0; i < options.quantity; ++i)
            tasks.push_back(bt_run::taskIri(pid, bt_utils::generateUuid()));
        const auto eligible = instancesNow({});
        if (!no_instance_.empty())
        {
            std::cerr << pid << ": no instance that can be claimed for the role " << no_instance_ << ": not started" << std::endl;
            return false;
        }
        keep(eligible);
        const auto ahead = exec::scheduling::ahead(tasks, scheduleWindow()); // the others are planned as these start
        const auto later = tasks.size() - ahead.size();
        auto problem = exec::scheduling::problem(process.graph, process.line, process.reading, eligible, ahead, positionsNow());
        std::cerr << "  durations (s):";
        for (const auto &leaf : problem.processes.front().leaves)
            std::cerr << " " << leaf.path.substr(leaf.path.rfind('/') + 1) << "=" << leaf.duration / 1000.0;
        std::cerr << std::endl;
        for (const auto &instance : problem.instances)
            if (instance.available > 0)
                std::cerr << "  " << instance.id << " available after " << instance.available / 1000.0 << " s" << std::endl;
        problem.time_limit = app_params_.schedule_time_limit;
        auto found = schedule::solve(problem);
        pending_solve_ = PendingSolve{problem, found, timing::Clock::now(), later};
        std::cerr << pid << ": schedule " << found.status << " in " << found.solve_time << " s";
        if (found.makespan)
            std::cerr << ", makespan " << *found.makespan / 1000.0 << " s";
        if (found.n)
            std::cerr << ", N " << *found.n;
        if (later > 0)
            std::cerr << ", of the first " << ahead.size() << " of " << tasks.size() << " units";
        std::cerr << std::endl;
        if (!found.solved())
        {
            for (const auto &conflict : found.conflicts)
                std::cerr << "  conflict: " << conflict << std::endl;
            return false;
        }
        std::map<std::map<std::string, std::string>, std::string> compiled; // an assignment's tree, compiled once
        std::map<std::string, std::string> trees;
        for (const auto &task : ahead)
        {
            const auto &assigned = found.assignments[task];
            auto it = compiled.find(assigned);
            if (it == compiled.end())
                it = compiled.emplace(assigned, exec::compile::compile(process.graph, process.line, process.reading,
                                                                        process.product, assigned).xml).first;
            trees[task] = it->second;
            std::cerr << "  " << task.substr(task.rfind('/') + 1) << ":";
            for (const auto &[role, instance] : assigned)
                if (eligible.count(role) && eligible.at(role).size() > 1)
                    std::cerr << " " << role << "=" << instance.substr(instance.rfind('/') + 1);
            std::cerr << std::endl;
        }
        unit_xml_ = std::move(trees);
        // Admitted in the order the schedule starts them, not the order they were named in (18 Dec, Order0017).
        options.tasks = exec::scheduling::startOrder(found, tasks);
        // Each unit once what it starts on is free (mayAdmit), not a number at once.
        if (app_params_.reschedule_time_limit > 0)
            options.instances = options.quantity;
        else if (found.n && *found.n > 0)
            options.instances = static_cast<std::size_t>(*found.n);
        schedule_ = std::move(found);
        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "No schedule for " << pid << ": " << e.what() << "; every unit on the same instances" << std::endl;
        unit_xml_.clear();
        schedule_.reset();
        return false;
    }
}

void BehaviorTreeController::recordSchedule()
{
    if (!pending_solve_ || !compiled_process_ || !tracer_)
        return;
    exec::scheduling::record(*tracer_, compiled_process_->graph, pending_solve_->problem, pending_solve_->schedule,
                             pending_solve_->solved, origin_, "start", pending_solve_->later);
    noteSolve("start", pending_solve_->schedule, pending_solve_->solved, pending_solve_->problem.units.size(), "taken");
    pending_solve_.reset();
}

std::map<std::string, trace::Series> BehaviorTreeController::orderSeries(const std::string &order_aas_id)
{
    if (order_aas_id.empty() || !aas_client_ || !tracer_ || !tracer_->enabled())
        return {};
    try
    {
        const auto shell = aas_client_->fetchShell(order_aas_id);
        for (const auto &ref : shell.value("submodels", nlohmann::json::array()))
        {
            const auto &keys = ref.value("keys", nlohmann::json::array());
            if (keys.empty())
                continue;
            const auto id = keys.back().value("value", "");
            if (id.size() < 10 || id.compare(id.size() - 10, 10, "/Variables") != 0)
                continue;
            auto series = trace::declaredSeries(aas_client_->fetchSubmodel(id));
            std::cout << "The order " << order_aas_id << " declares " << series.size() << " trace series" << std::endl;
            return series;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "Cannot read the trace " << order_aas_id << " declares: " << e.what() << std::endl;
    }
    return {};
}

std::optional<std::map<std::string, std::vector<std::string>>> BehaviorTreeController::orderInstances(const std::string &order_aas_id)
{
    if (order_aas_id.empty() || !aas_client_)
        return std::nullopt;
    const auto shell = aas_client_->fetchShell(order_aas_id);
    for (const auto &ref : shell.value("submodels", nlohmann::json::array()))
        if (const auto &keys = ref.value("keys", nlohmann::json::array()); !keys.empty())
        {
            const auto id = keys.back().value("value", "");
            const std::string name = "/Eligibility";
            if (id.size() < name.size() || id.compare(id.size() - name.size(), name.size(), name) != 0)
                continue;
            const auto submodel = aas_client_->fetchSubmodel(id);
            if (exec::reading::semanticId(submodel) == exec::compile::ELIGIBILITY)
                return exec::compile::declaredInstances(submodel);
        }
    return std::nullopt;
}

bool BehaviorTreeController::createBehaviorTree(const std::string &pid, const std::string &order_aas_id)
{
    try
    {
        // A new run reads the resources' capabilities and Operations again: they may have changed since the last.
        capabilities_->clear();
        invoker_->forget();
        compiled_process_.reset();
        schedule_.reset();
        pending_solve_.reset();
        unit_xml_.clear();
        tree_xml_ = compiledTree(*aas_client_, state_store_.get(), pid, orderInstances(order_aas_id), compiled_process_);
        if (tree_xml_.empty())
            tree_xml_ = aas_client_->fetchBehaviourTree(pid);
        else
            capabilities_->keep(compiled_process_->line.submodels());
        // One tree built and checked now, so a tree that does not fit stops before any unit is admitted.
        auto bb = BT::Blackboard::create();
        bb->set("unit", std::string("urn:uuid:00000000-0000-0000-0000-000000000000"));
        bb->set("task", bt_run::taskIri(pid, "00000000-0000-0000-0000-000000000000"));
        bb->set("session", bb->get<std::string>("task"));
        bb->set("ProcessAASId", pid);
        leaf_shapes_ = bt_run::leafShapes(makeInstance(bb));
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
    // IRI (D50), the Session of its calls, so the DMP's log joins it; the unit it makes is a field. Kept without a sink
    // too: where the task failed is its deviation's (D66).
    if (tracer_)
        if (auto task_iri = blackboard->getAnyLocked("task"); task_iri && !task_iri->empty())
        {
            std::string unit;
            if (auto found = blackboard->getAnyLocked("unit"); found && !found->empty())
                unit = found->cast<std::string>();
            auto task = std::make_shared<trace::TaskTrace>(*tracer_, task_iri->cast<std::string>(), unit);
            blackboard->set(bt_nodes::TRACE_KEY, task);
            task_traces_[task->task()] = task;
        }
    // the unit's own tree where the schedule gave its task instances of its own (step 8), else the process's
    const std::string *xml = &tree_xml_;
    if (auto task = blackboard->getAnyLocked("task"); task && !task->empty())
        if (auto own = unit_xml_.find(task->cast<std::string>()); own != unit_xml_.end())
            xml = &own->second;
    auto tree = bt_factory_->createTreeFromText(*xml, std::move(blackboard));
    // Every Skill checked against its capability (read once per run, then cached).
    tree.applyVisitor([](BT::TreeNode *node)
                      { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
    return tree;
}

