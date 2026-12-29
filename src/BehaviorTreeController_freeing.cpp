/// What tasks that failed before still hold, let go in their names before a run begins (Start's `Frees`).
///
/// A failed task's release (spec 17.4, D62, D64 (7)) runs in the batch it failed in, once its calls have ended and a
/// person has confirmed those without an answer. A Stop, an Abort or a controller started anew takes that batch away, and
/// the resources, which take commands only from their occupant, then refuse the recovery's. So the recovery, a task of its
/// own, is started with the tasks it follows on: what each still holds is released, and what the unit is on is taken out
/// of production, as each task would have done it.

#include "BehaviorTreeController.h"

#include "bt/nodes.h"
#include "exec/compile.h"
#include "exec/journal.h"
#include "state/state_store.h"
#include "utils.h"

#include <algorithm>
#include <iostream>
#include <set>

namespace
{
    const std::string STATE = "https://smartproductionlab.aau.dk/state", LAB = "https://smartproductionlab.aau.dk/semantics/";

    std::string named(const std::vector<std::string> &resources)
    {
        std::string names;
        for (const auto &r : resources)
            names += " " + r.substr(r.rfind('/') + 1);
        return names.empty() ? " nothing" : names;
    }
}

std::vector<std::string> BehaviorTreeController::heldBy(const std::string &task)
{
    std::vector<std::string> held;
    if (state_store_ && !task.empty())
        for (const auto &row : state_store_->select("SELECT ?r WHERE { GRAPH <" + STATE + "> { ?r <" + LAB + "OccupiedBy> <" + task +
                                                    "> } } ORDER BY ?r"))
            held.push_back(row.at("r").value);
    return held;
}

void BehaviorTreeController::letGoOf(const bt_run::UnitRecord &unit)
{
    try
    {
        const auto shown = inUseBy(unit.task);
        const auto holder = holderOf(unit.unit);
        for (const auto &resource : batch_->turns().heldBy(unit.task))
            if (resource != holder && std::find(shown.begin(), shown.end(), resource) == shown.end())
                batch_->turns().free(resource, unit.task);
    }
    catch (const std::exception &e) // it stays down for the unit: nobody else is sent there
    {
        std::cerr << "What " << unit.task << " still holds cannot be read: " << e.what() << std::endl;
    }
}

std::optional<std::string> BehaviorTreeController::holderOf(const std::string &unit)
{
    std::optional<std::string> holder;
    if (state_store_)
        for (const auto &row : state_store_->select("SELECT ?h WHERE { GRAPH <" + STATE + "> { <" + unit + "> <" + LAB + "HeldBy> ?h } }"))
            holder = row.at("h").value;
    return holder;
}

void BehaviorTreeController::beginFreeing(const std::vector<std::string> &tasks, const std::string &unit)
{
    if (tasks.empty())
        return;
    if (!unit.empty())
        try
        {
            for (const auto &call : journal_->unansweredCalls(unit))
            {
                const auto [status, answer] = Confirm(call.invocation);
                std::cerr << "Call " << call.invocation << " without an answer: " << (status == 200 ? "confirmed" : answer.dump()) << std::endl;
            }
        }
        catch (const std::exception &e)
        {
            std::cerr << "The calls of " << unit << " without an answer cannot be read: " << e.what() << std::endl;
        }
    // a task about no unit has none on anything: one that nothing holds stands for it in the conditions
    freeing_ = Freeing{unit.empty() ? "urn:uuid:" + bt_utils::generateUuid() : unit, {tasks.begin(), tasks.end()}, std::nullopt};
}

std::optional<BT::Tree> BehaviorTreeController::freeingTree(const std::string &task, const std::string &unit)
{
    const auto holder = holderOf(unit);
    auto held = heldBy(task);
    // What another unit is on stays occupied until that one is taken off: a run has the carriers of all its units (D94).
    std::set<std::string> loaded;
    if (state_store_)
        for (const auto &row : state_store_->select("SELECT DISTINCT ?h WHERE { GRAPH <" + STATE + "> { ?u <" + LAB + "HeldBy> ?h } }"))
            loaded.insert(row.at("h").value);
    std::erase_if(held, [&](const auto &r) { return r != holder && loaded.count(r); });
    std::cerr << task << " failed before and holds" << named(held)
              << (holder ? ", its unit held by" + named({*holder}) : "") << std::endl;
    if (!compiled_process_)
        return std::nullopt;
    const auto xml = exec::compile::frees(compiled_process_->line, compiled_process_->reading, held, holder.value_or(""), 3, 2000,
                                          bt_run::isRun(task));
    if (xml.empty())
        return std::nullopt;
    auto blackboard = BT::Blackboard::create();
    blackboard->set("unit", unit);
    blackboard->set("task", task); // the occupant the devices know, and the Session of every call: a task, or a run
    auto tree = bt_factory_->createTreeFromText(xml, std::move(blackboard));
    tree.applyVisitor([](BT::TreeNode *node)
                      { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
    return tree;
}

bool BehaviorTreeController::tickFreeing()
{
    while (!freeing_->tasks.empty())
    {
        const auto &task = freeing_->tasks.front();
        try
        {
            if (!freeing_->tree) // now: what the task before let go is let go
                freeing_->tree = freeingTree(task, freeing_->unit);
            if (freeing_->tree)
            {
                if (!BT::isStatusCompleted(freeing_->tree->tickOnce()))
                    return true;
                std::cerr << task << " now holds" << named(heldBy(task)) << std::endl;
            }
        }
        catch (const std::exception &e) // what it did not let go the run finds held, and fails there
        {
            std::cerr << "What " << task << " holds cannot be let go: " << e.what() << std::endl;
        }
        freeing_->tree.reset();
        freeing_->tasks.pop_front();
    }
    try
    {
        journal_->unitLeft(freeing_->unit); // the calls made here are settled
    }
    catch (const std::exception &e)
    {
        std::cerr << "The journal did not settle the calls of " << freeing_->unit << ": " << e.what() << std::endl;
    }
    freeing_.reset();
    return false;
}

void BehaviorTreeController::haltFreeing()
{
    if (freeing_ && freeing_->tree)
        try
        {
            freeing_->tree->haltTree();
        }
        catch (const std::exception &e)
        {
            std::cerr << "Halting a release: " << e.what() << std::endl;
        }
    freeing_.reset();
}
