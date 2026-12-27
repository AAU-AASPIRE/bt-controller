/// PackML state machine — ISA-88 compliant control loop, state actions,
/// BT initialization pipeline, and API callbacks.
///
/// Command  → Transition
///  Start   → IDLE → STARTING → EXECUTE
///  Stop    → any  → STOPPING → STOPPED
///  Reset   → STOPPED/COMPLETE/ABORTED → RESETTING → IDLE
///  Abort   → any  → ABORTING → ABORTED  (SIGINT maps here)
///  Clear   → ABORTED/STOPPED → CLEARING → STOPPED
///  Complete → EXECUTE, HELD, SUSPENDED: no more units admitted, COMPLETE once those running have ended

#include "BehaviorTreeController.h"
#include "bt/nodes.h"
#include "exec/claim.h"
#include "exec/compile.h"
#include "exec/journal.h"
#include "exec/scheduling.h"

#include "timing.h"
#include "utils.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

#include <algorithm>
#include <iostream>
#include <fstream>
#include <sstream>
#include <mutex>
#include <thread>
#include <chrono>

// ═══════════════════════════════════════════════════════════════════════
// Main PackML control loop
// ═══════════════════════════════════════════════════════════════════════

int BehaviorTreeController::run()
{
    if (handleGenerateXmlModelsOption())
        return 0;

    timing::Working working; // the line's time goes on only while this thread waits (D80)
    while (true)
    {
        // ── Command dispatch ─────────────────────────────────────
        if (abort_command_.load())
        {
            Aborting();
            abort_command_ = false;
            break;
        }
        else if (clear_command_.load() &&
                 (current_packml_state_ == PackML::State::ABORTED))
        {
            Clearing();
            clear_command_ = false;
        }
        else if (stop_command_.load())
        {
            Stopping();
            stop_command_ = false;
        }
        else if (reset_command_.load() &&
                 (current_packml_state_ == PackML::State::STOPPED ||
                  current_packml_state_ == PackML::State::COMPLETE))
        {
            Resetting();
            reset_command_ = false;
        }
        else if (start_command_.load() &&
                 current_packml_state_ == PackML::State::IDLE)
        {
            Starting();
            start_command_ = false;
        }
        else if (hold_command_.load() &&
                 current_packml_state_ == PackML::State::EXECUTE)
        {
            Holding();
            hold_command_ = false;
        }
        else if (unhold_command_.load() &&
                 current_packml_state_ == PackML::State::HELD)
        {
            Unholding();
            unhold_command_ = false;
        }
        else if (suspend_command_.load() &&
                 current_packml_state_ == PackML::State::EXECUTE)
        {
            Suspending();
            suspend_command_ = false;
        }
        else if (unsuspend_command_.load() &&
                 current_packml_state_ == PackML::State::SUSPENDED)
        {
            Unsuspending();
            unsuspend_command_ = false;
        }
        else if (complete_command_.load() && inBatch())
        {
            batch_->complete();
            complete_command_ = false;
            updateStatus();
            std::cout << "Completing: " << batch_->running() << " unit(s) running, no more are admitted" << std::endl;
        }

        // ── State actions ────────────────────────────────────────
        if (current_packml_state_ == PackML::State::EXECUTE)
            Execute();
        else
        {
            timing::Away away; // waiting for a command, in real time; the calls under way go on in the line's
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    timing::current()->finish(); // a call still out is not answered into a controller that is being taken down
    return 0;
}

// ═══════════════════════════════════════════════════════════════════════
// PackML commands
// ═══════════════════════════════════════════════════════════════════════

void BehaviorTreeController::Abort() { abort_command_ = true; }
void BehaviorTreeController::Clear() { clear_command_ = true; }
void BehaviorTreeController::Stop() { stop_command_ = true; }
void BehaviorTreeController::Reset() { reset_command_ = true; }
void BehaviorTreeController::Hold() { hold_command_ = true; }
void BehaviorTreeController::Unhold() { unhold_command_ = true; }
void BehaviorTreeController::Suspend() { suspend_command_ = true; }
void BehaviorTreeController::Unsuspend() { unsuspend_command_ = true; }

bool BehaviorTreeController::inBatch() const
{
    const PackML::State state = current_packml_state_;
    return state == PackML::State::EXECUTE || state == PackML::State::HELD || state == PackML::State::SUSPENDED;
}

bool BehaviorTreeController::Complete()
{
    if (!inBatch())
        return false;
    complete_command_ = true;
    return true;
}

void BehaviorTreeController::Start(const std::string &process_id, std::optional<std::size_t> quantity,
                                   std::optional<std::size_t> instances, std::optional<std::string> task_kind,
                                   std::optional<std::string> batch, std::optional<std::string> unit,
                                   std::vector<std::string> frees)
{
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        process_aas_id_ = process_id;
        requested_ = {};
        requested_.quantity = quantity.value_or(1);
        requested_.instances = instances.value_or(app_params_.instances);
        requested_task_kind_ = task_kind.value_or(app_params_.task_kind);
        requested_batch_ = batch.value_or("");
        requested_unit_ = unit.value_or("");
        requested_frees_ = std::move(frees);
    }
    start_command_ = true;
}

bool BehaviorTreeController::isRunning() const
{
    return current_packml_state_ == PackML::State::EXECUTE;
}

nlohmann::json BehaviorTreeController::status() const
{
    std::lock_guard<std::mutex> lock(status_mutex_);
    nlohmann::json out = status_;
    if (auto question = exec::inQuestion(out.value("in_question", nlohmann::json::object()), *open_calls_); !question.empty())
        out["in_question"] = std::move(question);
    else
        out.erase("in_question");
    out["state"] = PackML::stateToString(current_packml_state_);
    out["running"] = current_packml_state_ == PackML::State::EXECUTE;
    return out;
}

std::pair<int, nlohmann::json> BehaviorTreeController::Confirm(const std::string &call)
{
    const auto open = open_calls_->unanswered();
    const auto own = std::find_if(open.begin(), open.end(), [&](const auto &c) { return c.invocation == call; });
    try
    {
        if (const auto found = journal_->unansweredCall(call))
        {
            if (own == open.end() && !found->given_up)
            {
                if (found->writer != nodes_->writer)
                    return {409, {{"error", found->writer + " made " + call + " and may still wait for its answer"}}};
                if (open_calls_->runningForUnit(found->unit))
                    return {409, {{"error", "the answer to " + call + " is still waited for"}}};
            }
            journal_->callConfirmed(call);
        }
        else if (open_calls_->confirmed(call))
            return {200, {{"status", "confirmed already"}, {"call", call}}};
        else if (own == open.end())
            return {404, {{"error", "no call " + call + " is in question"}}};
        // else it is settled there already: a confirmation whose reply was lost, asked for again
    }
    catch (const std::exception &e)
    {
        return {503, {{"error", std::string("the journal did not take it: ask again: ") + e.what()}}};
    }
    const bool waits = own != open.end() && open_calls_->releaseWaits(own->task); // before it may go on
    open_calls_->confirm(call);
    // A release waits only in the run that made the call: after a Stop, or in a controller started anew, nothing follows
    // until a run is started that frees the task (Start's Frees, a recovery's).
    std::string release = "none: no release waits for it, so what its unit still holds stays held";
    if (waits)
        release = open_calls_->open(own->task) ? "waits for the unit's other open calls" : "follows";
    return {200, {{"status", "confirmed"}, {"call", call}, {"release", release}}};
}

bool BehaviorTreeController::mayRelease(const bt_run::UnitRecord &unit)
{
    std::string waits;
    if (const auto running = open_calls_->running(unit.task); running > 0)
        waits = std::to_string(running) + " call(s) on their way";
    else if (const auto open = open_calls_->unanswered(unit.task); !open.empty())
    {
        waits = "somebody to look at the resource and to confirm (POST /operations/Confirm)";
        for (const auto &call : open)
            waits += " " + call.invocation + " (" + call.capability + ")";
    }
    open_calls_->releaseWaits(unit.task, !waits.empty());
    if (auto &told = release_waits_[unit.task]; told != waits)
    {
        told = waits;
        std::cerr << "unit " << unit.ordinal
                  << (waits.empty() ? ": its calls have ended; it is released" : " keeps what it holds: its release waits for " + waits)
                  << std::endl;
    }
    if (waits.empty())
        release_waits_.erase(unit.task);
    return waits.empty();
}

// ═══════════════════════════════════════════════════════════════════════
// PackML state actions
// ═══════════════════════════════════════════════════════════════════════

void BehaviorTreeController::Starting()
{
    std::cout << "====== Starting ======" << std::endl;
    current_packml_state_ = PackML::State::STARTING;

    std::string pid, task_kind, batch_id, given_unit;
    std::vector<std::string> frees;
    bt_run::BatchOptions options;
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        pid = process_aas_id_;
        options = requested_;
        task_kind = requested_task_kind_.empty() ? app_params_.task_kind : requested_task_kind_;
        batch_id = requested_batch_;
        given_unit = requested_unit_;
        frees = requested_frees_;
    }
    stop_command_ = reset_command_ = abort_command_ = false;
    // one sent while nothing ran was for the batch before, not for this one
    hold_command_ = unhold_command_ = suspend_command_ = unsuspend_command_ = complete_command_ = false;
    haltFreeing();
    if (pid.empty() || (options.quantity == 0 && frees.empty()) || !setupEquipmentAndNodes(pid) ||
        !createBehaviorTree(pid, batch_id))
    {
        Aborting();
        return;
    }
    if (options.quantity == 0) // nothing to run: only what the tasks hold is let go
    {
        batch_.reset();
        schedule_.reset();
        beginFreeing(frees, given_unit);
        updateStatus(true);
        current_packml_state_ = PackML::State::EXECUTE;
        std::cout << "State: " << PackML::stateToString(PackML::State::EXECUTE) << std::endl;
        return;
    }
    // The schedule (step 8): which instances each unit's roles get, the order on each, how many at once.
    const bool scheduled = scheduleBatch(pid, options);
    if (!no_instance_.empty())
    {
        Aborting();
        return;
    }

    // The unit the task is about, where it exists already (a recovery's, D66 (5)): its first task's.
    if (!given_unit.empty())
    {
        if (options.tasks.empty())
            options.tasks.push_back(bt_run::taskIri(pid, bt_utils::generateUuid()));
        options.units[options.tasks.front()] = given_unit;
    }

    // What the journal holds of earlier runs of this process: units not ended, calls not settled (plan 4.9). They
    // are reported, not yet reconciled (phase 8): the batch admits new units beside them.
    in_question_ = nlohmann::json::object();
    try
    {
        const auto units = journal_->unfinishedUnits(pid);
        const auto calls = journal_->openCalls(pid);
        if (!units.empty() || !calls.empty())
        {
            in_question_["units"] = units;
            in_question_["calls"] = nlohmann::json::array();
            for (const auto &call : calls)
                in_question_["calls"].push_back({{"call", call.invocation}, {"unit", call.unit},
                                                 {"capability", call.capability}, {"answered", call.answered},
                                                 {"outcome", call.outcome}, {"error", call.error}});
            std::cerr << "The journal holds " << units.size() << " unfinished unit(s) and " << calls.size()
                      << " call(s) in question from earlier runs of " << pid << std::endl;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "Cannot read the journal: " << e.what() << std::endl;
    }

    batch_ = std::make_unique<bt_run::Batch>([this](BT::Blackboard::Ptr bb) { return makeInstance(std::move(bb)); },
                                             options, pid);
    resolving_.reset();
    agenda_ = {};
    noticed_.clear();
    strikes_ = {};
    why_closed_.clear();
    ended_units_.clear();
    solves_ = nlohmann::json::array();
    if (scheduled)
    {
        batch_->turns().set(exec::scheduling::turns(*schedule_));
        if (app_params_.reschedule_time_limit > 0)
            batch_->may_admit = [this](const std::string &task) { return mayAdmit(task); };
    }
    metrics_.begin("", pid, app_params_.controller_id, options);
    task_traces_.clear();
    tracer_->setRun({pid, metrics_.runId(), task_kind, nodes_->writer, batch_id, orderSeries(batch_id)});
    origin_ = timing::Clock::now(); // the schedule's time 0: the batch admits its first units next
    recordSchedule();
    batch_->on_admitted = [this, pid](const bt_run::UnitRecord &unit, BT::Tree &tree)
    {
        try
        {
            if (!unit.given) // its admission and its end are the task's that made it
                journal_->unitAdmitted(unit.unit, pid, metrics_.runId(), nodes_->writer);
        }
        catch (const std::exception &e)
        {
            std::cerr << "The journal did not record unit " << unit.unit << ": " << e.what() << std::endl;
        }
        metrics_.unitAdmitted(unit, tree);
        if (auto found = task_traces_.find(unit.task); found != task_traces_.end())
            found->second->begin();
        if (unit.slot == 0)
        {
            bt_publisher_.reset();
            try
            {
                bt_publisher_ = std::make_unique<BT::Groot2Publisher>(tree, app_params_.groot2_port);
            }
            catch (const std::exception &e)
            {
                std::cerr << "Groot2 publisher not started: " << e.what() << std::endl;
            }
        }
    };
    // Release on failure (spec 17.4, D62): what the failed task still holds, from the store, released by a tree built
    // now; what the model does not let go in production (the shuttle the vial is still on) the task takes out of
    // production (ToMaintenance, D64 (7)) and holds until an operator or the recovery releases it.
    // Said at once, though the release may have to wait: for the unit's calls still on their way, whose End effects say
    // what it holds, and for a person where one got no answer, since the resource may still be at work (plan 4.19 (i)).
    release_waits_.clear();
    open_calls_->noReleases();
    batch_->on_failed = [this](const bt_run::UnitRecord &unit)
    {
        std::optional<std::string> holder;
        try
        {
            holder = holderOf(unit.unit);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Where unit " << unit.ordinal << " is cannot be read: " << e.what() << std::endl;
        }
        raiseDeviation(unit, holder);
        noteFailure(unit);
    };
    batch_->may_release = [this](const bt_run::UnitRecord &unit) { return mayRelease(unit); };
    batch_->make_release = [this](const bt_run::UnitRecord &unit, BT::Blackboard::Ptr blackboard) -> std::optional<BT::Tree>
    {
        if (!state_store_)
            return std::nullopt;
        const auto held = heldBy(unit.task);
        const auto holder = holderOf(unit.unit);
        std::string names;
        for (const auto &r : held)
            names += " " + r.substr(r.rfind('/') + 1);
        std::cerr << "unit " << unit.ordinal << " failed holding" << (names.empty() ? " nothing" : names)
                  << (holder ? ", the unit held by " + holder->substr(holder->rfind('/') + 1) : "") << std::endl;
        if (holder) // a call that ended after the failure may have moved the unit
            try
            {
                journal_->deviationConcerns(unit.task + "/deviation", nodes_->writer, {*holder});
            }
            catch (const std::exception &e)
            {
                std::cerr << "The deviation of " << unit.task << " does not name what holds the unit: " << e.what() << std::endl;
            }
        if (!compiled_process_)
            return std::nullopt;
        // What the unit is on is taken out of production even where the claim is gone (a restarted device forgets it).
        auto holding = held;
        if (holder && std::find(holding.begin(), holding.end(), *holder) == holding.end())
            holding.push_back(*holder);
        // the unit's own compilation, with the instances the schedule gave its task: its planned Releasings
        const auto &process = *compiled_process_;
        std::map<std::string, std::string> assigned;
        if (schedule_)
            if (auto it = schedule_->assignments.find(unit.task); it != schedule_->assignments.end())
                assigned = it->second;
        const auto compiled = exec::compile::compile(process.graph, process.line, process.reading, process.product, assigned,
                                                     process.declared.value_or(std::map<std::string, std::vector<std::string>>{}));
        const auto takeout = exec::compile::takeouts(process.line, process.reading, holding);
        // What a fault took out of its cycle comes back (D87), so that the batch goes on with it: what the task holds before it is
        // let go, and what else a unit could be given and nothing but its state keeps from it (a carrier that ran into the
        // one that stopped). Also what gets no unit any more (strikes_): where it stands it is in the way. Not in a task,
        // which says itself what it brings back.
        std::map<std::string, std::string> back;
        if (!ofTask())
        try
        {
            const auto able = ableInstances();
            std::set<std::string> pool(held.begin(), held.end());
            for (const auto &[_, instances] : able)
                pool.insert(instances.begin(), instances.end());
            exec::claim::State state;
            for (const auto &row : shownNow(exec::claim::asked(process.graph, process.reading, able)))
                state[row.at("s").value][row.at("p").value].push_back(row.at("v").value);
            std::erase_if(pool, [&](const auto &resource)
                          { return resource == holder || !exec::claim::butForItsState(process.reading, resource, state); });
            back = exec::compile::comebacks(process.line, process.reading, {pool.begin(), pool.end()});
        }
        catch (const std::exception &e) // that it lets go what it holds counts more
        {
            std::cerr << "unit " << unit.ordinal << ": nothing is brought back: " << e.what() << std::endl;
        }
        const auto xml = exec::compile::releases(compiled, process.graph, held, 6, 5000, takeout, back);
        if (xml.empty())
            return std::nullopt;
        auto tree = bt_factory_->createTreeFromText(xml, std::move(blackboard));
        tree.applyVisitor([](BT::TreeNode *node)
                          { if (auto *skill = dynamic_cast<bt_nodes::Skill *>(node)) skill->prepare(); });
        return tree;
    };
    batch_->on_released = [this](const bt_run::UnitRecord &unit, BT::NodeStatus)
    {
        std::string names;
        const auto left = heldBy(unit.task);
        for (const auto &r : left)
            names += " " + r.substr(r.rfind('/') + 1);
        try
        {
            journal_->deviationConcerns(unit.task + "/deviation", nodes_->writer, left);
        }
        catch (const std::exception &e)
        {
            std::cerr << "The deviation of " << unit.task << " does not say what is still held: " << e.what() << std::endl;
        }
        if (!names.empty())
            std::cerr << "unit " << unit.ordinal << " still holds" << names
                      << ": held by the failed task until an operator releases it" << std::endl;
        else
            std::cerr << "unit " << unit.ordinal << " released everything it held" << std::endl;
    };
    batch_->on_ended = [this](const bt_run::UnitRecord &unit, BT::Tree &tree)
    {
        if (unit.slot == 0)
            bt_publisher_.reset(); // before its tree goes
        metrics_.unitEnded(unit, tree);
        if (auto found = task_traces_.find(unit.task); found != task_traces_.end())
        {
            std::map<std::string, trace::Field> why;
            if (!unit.error.empty())
                why["error"] = unit.error;
            if (!unit.error_node.empty())
                why["error_node"] = unit.error_node;
            found->second->end(unit.status == BT::NodeStatus::SUCCESS ? "succeeded" : "failed", std::move(why));
            ended_units_[unit.task] = unitNow(unit, unit.status == BT::NodeStatus::SUCCESS ? "succeeded" : "failed");
            noteEnd(unit);
            task_traces_.erase(found);
        }
        try
        {
            if (unit.given)
                journal_->unitLeft(unit.unit);
            else
                journal_->unitEnded(unit.unit, BT::toStr(unit.status));
        }
        catch (const std::exception &e)
        {
            std::cerr << "The journal did not record the end of unit " << unit.unit << ": " << e.what() << std::endl;
        }
        agenda_.want(unit.status == BT::NodeStatus::SUCCESS ? "ended" : "failure");
    };
    std::cout << "Batch of " << options.quantity << " unit(s), "
              << (options.instances == 0 ? std::string("all") : "at most " + std::to_string(options.instances))
              << " at once" << (batch_->may_admit ? ", each once what it starts on is free" : "") << std::endl;
    beginFreeing(frees, given_unit);

    updateStatus();
    current_packml_state_ = PackML::State::EXECUTE;
    current_bt_tick_status_ = BT::NodeStatus::IDLE;
    std::cout << "State: " << PackML::stateToString(PackML::State::EXECUTE) << std::endl;
}

exec::JournalDeviation BehaviorTreeController::deviationOf(const bt_run::UnitRecord &unit) const
{
    exec::JournalDeviation deviation;
    deviation.task = unit.task;
    if (unit.given)
        deviation.unit = unit.unit;
    const auto run = tracer_->run();
    deviation.process = run.process;
    deviation.batch = run.batch;
    deviation.run = run.run;
    deviation.writer = nodes_->writer;
    return deviation;
}

void BehaviorTreeController::raise(const exec::JournalDeviation &deviation)
{
    try
    {
        std::cerr << "Deviation raised: " << journal_->deviationRaised(deviation) << std::endl;
    }
    catch (const std::exception &e)
    {
        std::cerr << "The deviation of " << deviation.task << " is not recorded: " << e.what() << std::endl;
    }
}

void BehaviorTreeController::leaveUnits(const std::string &how)
{
    if (!batch_ || !state_store_)
        return;
    const auto working = batch_->working();
    try
    {
        for (const auto &unit : batch_->units())
        {
            const auto trace = task_traces_.find(unit.task);
            if (trace == task_traces_.end())
                continue; // it had ended
            auto held = heldBy(unit.task);
            if (std::find(working.begin(), working.end(), unit.task) == working.end())
            {
                journal_->deviationConcerns(unit.task + "/deviation", nodes_->writer, held); // its release does not come now
                continue;
            }
            const auto calls = journal_->unansweredCalls(unit.unit);
            if (const auto holder = holderOf(unit.unit); holder && std::find(held.begin(), held.end(), *holder) == held.end())
                held.push_back(*holder);
            if (held.empty() && calls.empty())
                continue; // nothing of it is on the line yet
            auto deviation = deviationOf(unit);
            deviation.concerns = held;
            deviation.cause["callStatus"] = exec::toString(exec::CallStatus::Cancelled);
            deviation.cause["message"] = "the run was " + how + " between two of its steps";
            if (!calls.empty())
            {
                // The resource goes on with it, and this controller may not be there for its answer.
                const auto &call = calls.back();
                deviation.invocation = call.invocation;
                deviation.cause["capability"] = call.capability;
                deviation.cause["message"] = "still under way when the run was " + how + ": look whether it was done";
                for (const auto &run : trace->second->runs())
                    if ((!run.end || run.status == "halted") && run.node.capability == trace::shortName(call.capability))
                    {
                        deviation.cause["node"] = run.node.node;
                        deviation.resource = run.node.resource;
                    }
            }
            raise(deviation);
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "Not every unit under way has its deviation: " << e.what() << std::endl;
    }
}

void BehaviorTreeController::raiseDeviation(const bt_run::UnitRecord &unit, const std::optional<std::string> &holder)
{
    auto deviation = deviationOf(unit);
    if (holder)
        deviation.concerns.push_back(*holder);
    if (auto found = task_traces_.find(unit.task); found != task_traces_.end())
        if (const auto &failure = found->second->failure())
        {
            deviation.resource = failure->node.resource;
            if (!failure->node.resource.empty() && failure->node.resource != holder)
                deviation.concerns.push_back(failure->node.resource);
            deviation.cause["node"] = failure->node.node;
            deviation.cause["check"] = failure->check;
            for (const auto &[field, term] : {std::pair{"capability_path", "capability"}, {"call_status", "callStatus"},
                                              {"error", "error"}, {"message", "message"}})
                if (auto it = failure->fields.find(field); it != failure->fields.end())
                    deviation.cause[term] = it->second;
            if (auto it = failure->fields.find("invocation"); it != failure->fields.end())
                deviation.invocation = it->second;
        }
    if (!unit.error.empty()) // a node that threw: its step has not ended
    {
        deviation.cause["message"] = unit.error;
        deviation.cause["node"] = unit.error_node;
    }
    std::erase_if(deviation.cause, [](const auto &item) { return item.second.empty(); });
    raise(deviation);
}

void BehaviorTreeController::noteWork(const std::string &ended)
{
    for (const auto &[task, trace] : task_traces_)
        for (const auto &[resource, when] : exec::didWell(compiled_process_->graph, trace->runs(),
                                                          trace->failure() ? trace->failure()->node.resource : "", task == ended))
            strikes_.worked(resource, when);
}

void BehaviorTreeController::noteFailure(const bt_run::UnitRecord &unit)
{
    const auto found = task_traces_.find(unit.task);
    if (!compiled_process_ || ofTask() || found == task_traces_.end() || !found->second->failure())
        return;
    noteWork(); // of every unit under way: one may have done well there since the last failure
    const auto &resource = found->second->failure()->node.resource;
    strikes_.failed(resource, timing::Clock::now());
    if (strikes_.out(resource))
        std::cerr << resource.substr(resource.rfind('/') + 1) << ": " << exec::Strikes::RESOURCE
                  << " units in a row failed on it: no unit of the batch gets it any more" << std::endl;
}

void BehaviorTreeController::noteEnd(const bt_run::UnitRecord &unit)
{
    if (!compiled_process_ || ofTask())
        return;
    noteWork(unit.task);
    if (strikes_.ended(unit.status == BT::NodeStatus::SUCCESS) && batch_ && batch_->toCome() > 0)
        closeBatch(std::to_string(exec::Strikes::BATCH) + " units in a row failed");
}

void BehaviorTreeController::closeBatch(const std::string &why)
{
    why_closed_ = why + ": " + std::to_string(batch_->toCome()) + " unit(s) not made";
    std::cerr << why_closed_ << std::endl;
    batch_->close();
}

void BehaviorTreeController::Execute()
{
    if (freeing_)
    {
        if (tickFreeing())
        {
            timing::sleepFor(std::chrono::milliseconds(100));
            return;
        }
        if (!batch_)
        {
            current_packml_state_ = PackML::State::COMPLETE;
            std::cout << "State: " << PackML::stateToString(PackML::State::COMPLETE) << std::endl;
            return;
        }
    }
    if (!batch_)
    {
        current_packml_state_ = PackML::State::IDLE;
        return;
    }
    BT::NodeStatus r;
    try
    {
        r = batch_->tick();
        if (r == BT::NodeStatus::RUNNING)
            reschedule();
    }
    catch (const std::exception &e)
    {
        // a tree that cannot be built or ticked (a node throws): the batch cannot go on
        std::cerr << "The batch failed: " << e.what() << std::endl;
        Aborting();
        return;
    }
    updateStatus(BT::isStatusCompleted(r));
    current_bt_tick_status_ = r;
    if (BT::isStatusCompleted(r))
    {
        Completing();
        current_packml_state_ = PackML::State::COMPLETE;
        std::cout << "State: " << PackML::stateToString(PackML::State::COMPLETE) << std::endl;
        return;
    }
    timing::sleepFor(std::chrono::milliseconds(100));
}

void BehaviorTreeController::Completing()
{
    std::cout << "Batch completed: " << BT::toStr(current_bt_tick_status_) << " (" << batch_->succeeded() << " of "
              << batch_->admitted() << " units succeeded)" << std::endl;
    writeRunMetrics(current_bt_tick_status_);
}

void BehaviorTreeController::Resetting()
{
    std::cout << "====== Resetting ======" << std::endl;
    current_packml_state_ = PackML::State::RESETTING;
    start_command_ = reset_command_ = stop_command_ = abort_command_ = false;
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        process_aas_id_.clear();
    }
    bt_publisher_.reset();
    resolving_.reset();
    haltFreeing();
    batch_.reset();
    bt_factory_ = std::make_unique<BT::BehaviorTreeFactory>();
    nodes_registered_ = false;
    updateStatus();
    current_packml_state_ = PackML::State::IDLE;
    std::cout << "State: " << PackML::stateToString(PackML::State::IDLE) << std::endl;
}

void BehaviorTreeController::Stopping()
{
    current_packml_state_ = PackML::State::STOPPING;
    haltFreeing();
    if (batch_)
        batch_->halt();
    leaveUnits("stopped");
    open_calls_->noReleases();
    resolving_.reset(); // after the halt: it waits for a solve under way
    endTaskTraces("halted");
    updateStatus();
    current_packml_state_ = PackML::State::STOPPED;
    std::cout << "State: " << PackML::stateToString(PackML::State::STOPPED) << std::endl;
}

void BehaviorTreeController::Aborting()
{
    current_packml_state_ = PackML::State::ABORTING;
    haltFreeing();
    if (batch_)
        batch_->halt();
    leaveUnits("aborted");
    open_calls_->noReleases();
    resolving_.reset(); // after the halt: it waits for a solve under way
    endTaskTraces("halted");
    updateStatus();
    current_packml_state_ = PackML::State::ABORTED;
    std::cout << "State: " << PackML::stateToString(PackML::State::ABORTED) << std::endl;
}

void BehaviorTreeController::Clearing()
{
    std::cout << "====== Clearing ======" << std::endl;
    current_packml_state_ = PackML::State::CLEARING;
    start_command_ = reset_command_ = stop_command_ = abort_command_ = false;
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        process_aas_id_.clear();
    }
    current_packml_state_ = PackML::State::STOPPED;
    std::cout << "State: " << PackML::stateToString(PackML::State::STOPPED) << std::endl;
}

// Hold and Suspend stop the ticking and halt nothing: a call in flight finishes on its own thread, and the trees go
// on where they stopped. (Halting would make a tree start again from its root, repeating what its unit has had done.)

void BehaviorTreeController::Holding()
{
    std::cout << "====== Holding ======" << std::endl;
    current_packml_state_ = PackML::State::HELD;
    std::cout << "State: " << PackML::stateToString(PackML::State::HELD) << std::endl;
}

void BehaviorTreeController::Unholding()
{
    std::cout << "====== Unholding ======" << std::endl;
    current_packml_state_ = PackML::State::EXECUTE;
    std::cout << "State: " << PackML::stateToString(PackML::State::EXECUTE) << std::endl;
}

void BehaviorTreeController::Suspending()
{
    std::cout << "====== Suspending ======" << std::endl;
    current_packml_state_ = PackML::State::SUSPENDED;
    std::cout << "State: " << PackML::stateToString(PackML::State::SUSPENDED) << std::endl;
}

void BehaviorTreeController::Unsuspending()
{
    std::cout << "====== Unsuspending ======" << std::endl;
    current_packml_state_ = PackML::State::EXECUTE;
    std::cout << "State: " << PackML::stateToString(PackML::State::EXECUTE) << std::endl;
}
