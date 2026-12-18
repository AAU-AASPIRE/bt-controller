/// PackML state machine — ISA-88 compliant control loop, state actions,
/// BT initialization pipeline, and API callbacks.
///
/// Command  → Transition
///  Start   → IDLE → STARTING → EXECUTE
///  Stop    → any  → STOPPING → STOPPED
///  Reset   → STOPPED/COMPLETE/ABORTED → RESETTING → IDLE
///  Abort   → any  → ABORTING → ABORTED  (SIGINT maps here)
///  Clear   → ABORTED/STOPPED → CLEARING → STOPPED

#include "BehaviorTreeController.h"
#include "bt/nodes.h"
#include "exec/journal.h"
#include "exec/scheduling.h"

#include "utils.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/xml_parsing.h>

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

        // ── State actions ────────────────────────────────────────
        if (current_packml_state_ == PackML::State::EXECUTE)
            Execute();
        else if (current_packml_state_ == PackML::State::COMPLETE ||
                 current_packml_state_ == PackML::State::HELD ||
                 current_packml_state_ == PackML::State::SUSPENDED)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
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

void BehaviorTreeController::Start(const std::string &process_id, std::optional<std::size_t> quantity,
                                   std::optional<std::size_t> instances, std::optional<std::string> task_kind,
                                   std::optional<std::string> batch)
{
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        process_aas_id_ = process_id;
        requested_ = {};
        requested_.quantity = quantity.value_or(1);
        requested_.instances = instances.value_or(app_params_.instances);
        requested_task_kind_ = task_kind.value_or(app_params_.task_kind);
        requested_batch_ = batch.value_or("");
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
    out["state"] = PackML::stateToString(current_packml_state_);
    out["running"] = current_packml_state_ == PackML::State::EXECUTE;
    return out;
}

// ═══════════════════════════════════════════════════════════════════════
// PackML state actions
// ═══════════════════════════════════════════════════════════════════════

void BehaviorTreeController::Starting()
{
    std::cout << "====== Starting ======" << std::endl;
    current_packml_state_ = PackML::State::STARTING;

    std::string pid, task_kind, batch_id;
    bt_run::BatchOptions options;
    {
        std::lock_guard<std::mutex> lk(process_aas_id_mutex_);
        pid = process_aas_id_;
        options = requested_;
        task_kind = requested_task_kind_.empty() ? app_params_.task_kind : requested_task_kind_;
        batch_id = requested_batch_;
    }
    stop_command_ = reset_command_ = abort_command_ = false;
    if (pid.empty() || options.quantity == 0 || !setupEquipmentAndNodes(pid) ||
        !createBehaviorTree(pid))
    {
        Aborting();
        return;
    }
    // The schedule (step 8): which instances each unit's roles get, the order on each, how many at once.
    const bool scheduled = scheduleBatch(pid, options);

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
    if (scheduled)
        batch_->turns().set(exec::scheduling::turns(*schedule_));
    metrics_.begin("", pid, app_params_.controller_id, options);
    task_traces_.clear();
    tracer_->setRun({pid, metrics_.runId(), task_kind, nodes_->writer, batch_id});
    batch_->on_admitted = [this, pid](const bt_run::UnitRecord &unit, BT::Tree &tree)
    {
        try
        {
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
            task_traces_.erase(found);
        }
        try
        {
            journal_->unitEnded(unit.unit, BT::toStr(unit.status));
        }
        catch (const std::exception &e)
        {
            std::cerr << "The journal did not record the end of unit " << unit.unit << ": " << e.what() << std::endl;
        }
    };
    std::cout << "Batch of " << options.quantity << " unit(s), "
              << (options.instances == 0 ? std::string("all") : "at most " + std::to_string(options.instances))
              << " spawned at once" << std::endl;

    updateStatus();
    current_packml_state_ = PackML::State::EXECUTE;
    current_bt_tick_status_ = BT::NodeStatus::IDLE;
    std::cout << "State: " << PackML::stateToString(PackML::State::EXECUTE) << std::endl;
}

void BehaviorTreeController::Execute()
{
    if (!batch_)
    {
        current_packml_state_ = PackML::State::IDLE;
        return;
    }
    BT::NodeStatus r;
    try
    {
        r = batch_->tick();
    }
    catch (const std::exception &e)
    {
        // a tree that cannot be built or ticked (a node throws): the batch cannot go on
        std::cerr << "The batch failed: " << e.what() << std::endl;
        Aborting();
        return;
    }
    updateStatus();
    current_bt_tick_status_ = r;
    if (BT::isStatusCompleted(r))
    {
        Completing();
        current_packml_state_ = PackML::State::COMPLETE;
        std::cout << "State: " << PackML::stateToString(PackML::State::COMPLETE) << std::endl;
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

void BehaviorTreeController::Completing()
{
    std::cout << "Batch completed: " << BT::toStr(current_bt_tick_status_) << " (" << batch_->succeeded() << " of "
              << batch_->admitted() << " units succeeded)" << std::endl;
    writeRunMetrics(current_bt_tick_status_);
}

void BehaviorTreeController::Complete()
{
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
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
    if (batch_)
        batch_->halt();
    endTaskTraces("halted");
    current_packml_state_ = PackML::State::STOPPED;
    std::cout << "State: " << PackML::stateToString(PackML::State::STOPPED) << std::endl;
}

void BehaviorTreeController::Aborting()
{
    current_packml_state_ = PackML::State::ABORTING;
    if (batch_)
        batch_->halt();
    endTaskTraces("halted");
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
