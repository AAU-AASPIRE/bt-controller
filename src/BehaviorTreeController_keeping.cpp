/// What a run keeps (plans D93, D94): the resources its units use, occupied for the run from before its first unit to after its last.
///
/// One controller commands the line while a run lasts, so its units need not each occupy and release what they use: which of them uses
/// it when is the turn ledger's. Occupied for the run, a resource still refuses everybody else. It is given back as the run ends, also
/// where that is stopped, less what a unit that failed is still at; and to a person who asks for it (HandOver) once the unit that uses
/// it is done there, while the others wait for their turn. That a unit needs it no longer is said as the unit's use of it ends, by
/// the capability the resource offers for that, if any (Dismissing); as the run begins and ends, of what nobody uses.

#include "BehaviorTreeController.h"

#include "bt/nodes.h"
#include "exec/compile.h"
#include "exec/journal.h"
#include "state/state_store.h"
#include "timing.h"
#include "utils.h"

#include <algorithm>
#include <iostream>

namespace
{
    const std::string STATE = "https://smartproductionlab.aau.dk/state", LAB = "https://smartproductionlab.aau.dk/semantics/";
    constexpr std::chrono::milliseconds TICK{50};

    std::string shortened(const std::string &iri) { return iri.substr(iri.rfind('/') + 1); }

    std::string named(const std::vector<std::string> &resources)
    {
        std::string names;
        for (const auto &r : resources)
            names += " " + shortened(r);
        return names.empty() ? " nothing" : names;
    }

    bool in(const std::vector<std::string> &all, const std::string &one) { return std::find(all.begin(), all.end(), one) != all.end(); }
}

BT::Tree BehaviorTreeController::treeOf(const std::string &xml, const std::string &session)
{
    auto blackboard = BT::Blackboard::create();
    blackboard->set("unit", run_unit_);
    blackboard->set("task", session);
    blackboard->set("session", session);
    auto tree = bt_factory_->createTreeFromText(xml, std::move(blackboard));
    tree.applyVisitor([](BT::TreeNode *node)
                      { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
    return tree;
}

bool BehaviorTreeController::runThrough(BT::Tree tree, std::chrono::seconds limit, bool commands)
{
    const auto until = timing::Steady::now() + limit;
    while (!BT::isStatusCompleted(tree.tickOnce()))
    {
        if (timing::Steady::now() >= until || (commands && (stop_command_ || abort_command_)))
        {
            tree.haltTree();
            return false;
        }
        timing::sleepFor(TICK);
    }
    return true;
}

void BehaviorTreeController::beginKeeping(const std::string &pid)
{
    session_.clear();
    keeps_.clear();
    giving_.clear();
    run_unit_ = "urn:uuid:" + bt_utils::generateUuid();
    if (!compiled_process_)
        return;
    if (!compiled_process_->graph.occupiedByRun())
        return;
    session_ = bt_run::runIri(pid, bt_utils::generateUuid());
    releaseLeftBehind();
}

void BehaviorTreeController::releaseLeftBehind()
{
    if (!state_store_)
        return;
    try
    {
        // A resource a deviation is about, or a unit is in, is put right first.
        std::map<std::string, std::vector<std::string>> left;
        for (const auto &row : state_store_->select(
                 "SELECT ?r ?by WHERE { GRAPH <" + STATE + "> { ?r <" + LAB + "OccupiedBy> ?by } FILTER NOT EXISTS { GRAPH <" + STATE + "> { ?d <" + LAB +
                 "Concerns> ?r ; <" + LAB + "DeviationState> ?state FILTER(?state != <" + LAB + "DeviationClosed>) } } FILTER NOT EXISTS { GRAPH <" + STATE + "> { ?unit <" + LAB + "HeldBy> ?r } } } ORDER BY ?r"))
            if (const auto &by = row.at("by").value; bt_run::isRun(by))
                left[by].push_back(row.at("r").value);
        for (const auto &[session, resources] : left)
        {
            const auto calls = journal_->openCalls(session.substr(0, session.rfind("/runs/")));
            if (std::any_of(calls.begin(), calls.end(), [](const auto &call) { return !call.answered; }))
            {
                std::cerr << session << " is over and still has" << named(resources)
                          << ": not released, calls of it got no answer (somebody has to look at the resource)" << std::endl;
                continue;
            }
            const auto xml = exec::compile::frees(compiled_process_->line, compiled_process_->reading, resources, "", 1, 1000, true, true);
            if (xml.empty())
                continue;
            runThrough(treeOf(xml, session), std::chrono::seconds(10), true);
            std::cerr << session << " is over and had" << named(resources) << ": it now has" << named(heldBy(session)) << std::endl;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "What earlier runs still have cannot be released: " << e.what() << std::endl;
    }
}

void BehaviorTreeController::keep(const std::map<std::string, std::vector<std::string>> &eligible)
{
    keeps_.clear();
    if (!session_.empty())
        for (const auto &[role, instances] : eligible)
            keeps_.insert(instances.begin(), instances.end());
}

void BehaviorTreeController::occupyKept()
{
    if (keeps_.empty())
        return;
    try
    {
        const auto xml = exec::compile::occupies(compiled_process_->line, compiled_process_->reading, {keeps_.begin(), keeps_.end()});
        if (xml.empty())
            return;
        runThrough(treeOf(xml, session_), std::chrono::seconds(10), true);
        const auto held = heldBy(session_);
        std::cerr << "The run has" << named(held) << std::endl;
        for (const auto &resource : keeps_)
            if (!in(held, resource))
                std::cerr << "  " << shortened(resource) << " not yet: the first unit there occupies it" << std::endl;
    }
    catch (const std::exception &e)
    {
        std::cerr << "What the run uses is not occupied ahead: " << e.what() << "; the first unit at each occupies it" << std::endl;
    }
}

void BehaviorTreeController::releaseKept(std::chrono::seconds limit, int attempts)
{
    const auto session = std::exchange(session_, "");
    giving_.clear();
    if (session.empty() || !compiled_process_)
        return;
    try
    {
        std::vector<std::string> done, stay;
        for (const auto &resource : heldBy(session))
            (batch_ && !batch_->turns().holder(resource).empty() ? stay : done).push_back(resource);
        if (!stay.empty())
            std::cerr << "The run keeps" << named(stay) << ": a unit that did not end is there" << std::endl;
        const auto xml = exec::compile::frees(compiled_process_->line, compiled_process_->reading, done, "", attempts, 1000, true, true);
        if (!xml.empty())
        {
            runThrough(treeOf(xml, session), limit, false);
            const auto held = heldBy(session);
            std::erase_if(done, [&](const auto &resource) { return !in(held, resource); });
            std::cerr << "The run has ended" << (!done.empty() ? "; it still has" + named(done) : stay.empty() ? " and gave everything back" : " and gave the rest back") << std::endl;
        }
        journal_->unitLeft(run_unit_); // the run's own calls are settled
    }
    catch (const std::exception &e)
    {
        std::cerr << "What the run has cannot be released: " << e.what() << std::endl;
    }
}

std::vector<std::string> BehaviorTreeController::inUseBy(const std::string &task)
{
    auto held = heldBy(task);
    if (batch_ && !session_.empty())
    {
        const auto kept = heldBy(session_);
        for (const auto &resource : batch_->turns().heldBy(task))
            if (in(kept, resource) && !in(held, resource))
                held.push_back(resource);
    }
    return held;
}

std::pair<int, nlohmann::json> BehaviorTreeController::HandOver(const std::string &resource, const std::string &by)
{
    if (by.empty())
        return {400, {{"error", "By: who is to have it"}}};
    if (!inBatch())
        return {409, {{"error", "no run has anything now: " + shortened(resource) + " is free to be occupied"}}};
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        const auto keeps = units_.value("keeps", nlohmann::json::array());
        if (std::find(keeps.begin(), keeps.end(), nlohmann::json(resource)) == keeps.end())
            return {404, {{"error", "the run does not have " + resource}}};
    }
    std::lock_guard<std::mutex> lock(handed_mutex_);
    const auto [at, added] = handed_.emplace(resource, Handed{by, false});
    if (!added && at->second.by != by)
        return {409, {{"error", shortened(resource) + " is handed over to " + at->second.by + " already"}}};
    return {200, {{"resource", resource}, {"by", by}, {"status", at->second.given ? "handed over" : "once the unit there is done"}}};
}

std::pair<int, nlohmann::json> BehaviorTreeController::TakeBack(const std::string &resource)
{
    std::lock_guard<std::mutex> lock(handed_mutex_);
    if (!handed_.erase(resource))
        return {404, {{"error", resource + " is not handed over"}}};
    return {200, {{"resource", resource}, {"status", "taken back"}}};
}

std::map<std::string, BehaviorTreeController::Handed> BehaviorTreeController::handedOver() const
{
    std::lock_guard<std::mutex> lock(handed_mutex_);
    return handed_;
}

void BehaviorTreeController::handOver()
{
    if (!batch_ || session_.empty())
        return;
    const auto handed = handedOver();
    auto &turns = batch_->turns();
    for (const auto &resource : keeps_)
    {
        const auto to = handed.find(resource);
        if (to == handed.end())
        {
            turns.giveBack(resource); // the next unit there occupies it again
            if (const auto under_way = giving_.find(resource); under_way != giving_.end())
            {
                under_way->second.haltTree();
                giving_.erase(under_way);
            }
            continue;
        }
        turns.setAside(resource, to->second.by);
        if (to->second.given || !turns.idle(resource))
            continue;
        try
        {
            auto under_way = giving_.find(resource);
            if (under_way == giving_.end() && in(heldBy(session_), resource))
            {
                const auto xml = exec::compile::frees(compiled_process_->line, compiled_process_->reading, {resource}, "", 3, 2000, true, true);
                if (!xml.empty())
                    under_way = giving_.emplace(resource, treeOf(xml, session_)).first;
            }
            if (under_way != giving_.end())
            {
                if (!BT::isStatusCompleted(under_way->second.tickOnce()))
                    continue;
                giving_.erase(under_way);
                if (in(heldBy(session_), resource))
                    continue; // asked again
            }
        }
        catch (const std::exception &e)
        {
            giving_.erase(resource);
            std::cerr << shortened(resource) << " cannot be handed over: " << e.what() << std::endl;
            continue;
        }
        std::cerr << shortened(resource) << " is handed over to " << to->second.by << std::endl;
        std::lock_guard<std::mutex> lock(handed_mutex_);
        if (const auto at = handed_.find(resource); at != handed_.end())
            at->second.given = true;
    }
}
