/// What `GET /units` tells: the batch's units where they are now, whose turn comes next at each resource, and the last
/// schedules. A picture taken by the thread that ticks the trees, read by the REST API's.

#include "BehaviorTreeController.h"

#include "bt/nodes.h"
#include "bt/tree_view.h"
#include "exec/units.h"
#include "state/state_store.h"
#include "timing.h"

#include <algorithm>

namespace
{
    constexpr std::size_t SOLVES = 10; // the last schedules kept
    constexpr std::size_t NEXT = 3;    // of the units to come, those told of one by one
    constexpr std::chrono::milliseconds UNITS_EVERY{200}; // how old the picture may be while the trees are ticked
}

nlohmann::json BehaviorTreeController::unitNow(const bt_run::UnitRecord &record, const std::string &state) const
{
    exec::units::Unit unit{record.unit, record.task, record.ordinal, state, record.error, {}, {}, {}, {}};
    if (schedule_)
        if (const auto it = schedule_->assignments.find(record.task); it != schedule_->assignments.end())
            unit.assigned = it->second;
    if (const auto trace = task_traces_.find(record.task); trace != task_traces_.end())
        unit.runs = trace->second->runs();
    if (const auto *tree = batch_ ? batch_->tree(record.task) : nullptr)
    {
        unit.nodes = bt_run::openLeaves(*tree);
        if (compiled_process_)
            for (const auto branch : bt_run::skippedBranches(*tree))
                for (const auto &path : compiled_process_->tree.branches.at(branch))
                    unit.skipped.push_back(compiled_process_->graph.processes.at(path).name);
    }
    auto out = exec::units::unit(unit);
    if (const auto waits = release_waits_.find(record.task); waits != release_waits_.end() && !waits->second.empty())
        out["release_waits"] = waits->second;
    return out;
}

void BehaviorTreeController::updateUnits(bool now)
{
    const auto when = std::chrono::steady_clock::now(); // the computer's time: simulated, a batch is over in seconds
    if (!now && when - units_taken_ < UNITS_EVERY)
        return;
    units_taken_ = when;
    auto units = nlohmann::json::array(), next = nlohmann::json::array();
    auto turns = nlohmann::json::object(), held = nlohmann::json::object();
    nlohmann::json out{{"to_come", 0}, {"solves", solves_}};
    if (batch_)
    {
        const auto working = batch_->working();
        for (const auto &unit : batch_->units())
            if (const auto ended = ended_units_.find(unit.task); ended != ended_units_.end())
                units.push_back(ended->second);
            else
                units.push_back(unitNow(unit, unit.status == BT::NodeStatus::SUCCESS   ? "succeeded"
                                              : unit.status == BT::NodeStatus::FAILURE ? "failed"
                                              : std::find(working.begin(), working.end(), unit.task) != working.end()
                                                  ? "running"
                                                  : "releasing"));
        for (const auto &[resource, tasks] : batch_->turns().order())
            if (!tasks.empty())
                turns[resource] = tasks;
        const auto pending = batch_->pending();
        out["to_come"] = pending.size();
        out["quantity"] = batch_->options().quantity;
        const auto run = tracer_ ? tracer_->run() : trace::RunInfo{};
        out["run"] = run.run;
        out["order"] = run.batch;
        out["kind"] = run.task_kind;
        if (compiled_process_)
        {
            const auto &graph = compiled_process_->graph;
            out.update(exec::units::process(graph, &compiled_process_->tree));
            out["leaves"] = leaf_shapes_;
            if (auto product = exec::units::product(compiled_process_->line, compiled_process_->product); !product.is_null())
                out["product"] = std::move(product);
            for (const auto &[resource, task] : exec::scheduling::held(graph, runningUnits(true)))
                held[resource] = task;
            if (!session_.empty())
            {
                out["session"] = session_;
                out["keeps"] = keeps_;
                out["handed"] = nlohmann::json::object(); // set aside for a person: given once it is released
                for (const auto &[resource, to] : handedOver())
                    out["handed"][resource] = {{"by", to.by}, {"given", to.given}};
            }
            for (std::size_t i = 0; i < std::min(NEXT, pending.size()); ++i)
            {
                nlohmann::json one{{"task", pending[i]}, {"starts_on", nlohmann::json::array()}};
                if (schedule_)
                    if (const auto it = schedule_->assignments.find(pending[i]); it != schedule_->assignments.end())
                        for (const auto &path : exec::scheduling::openingClaims(graph))
                            if (const auto role = it->second.find(graph.processes.at(path).binding->role); role != it->second.end())
                                one["starts_on"].push_back(role->second);
                next.push_back(std::move(one));
            }
        }
    }
    out.update({{"units", std::move(units)}, {"next", std::move(next)}, {"turns", std::move(turns)}, {"held", std::move(held)}});
    std::lock_guard<std::mutex> lock(status_mutex_);
    units_ = std::move(out);
}

void BehaviorTreeController::noteSolve(const std::string &trigger, const schedule::Schedule &schedule, timing::Clock::time_point when,
                                       std::size_t units, const std::string &result, nlohmann::json changed)
{
    nlohmann::json solve{{"at", exec::units::seconds(when)}, {"trigger", trigger}, {"status", schedule.status},
                         {"took", schedule.solve_time}, {"units", units}, {"result", result}, {"changed", std::move(changed)}};
    if (schedule.makespan) // of the units it plans, on the line's clock
        solve["ends"] = exec::units::seconds(origin_ + std::chrono::milliseconds(*schedule.makespan));
    solves_.push_back(std::move(solve));
    if (solves_.size() > SOLVES)
        solves_.erase(solves_.begin());
}

nlohmann::json BehaviorTreeController::units() const
{
    nlohmann::json out;
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        out = units_;
    }
    out["state"] = PackML::stateToString(current_packml_state_);
    out["at"] = exec::units::seconds(timing::Clock::now()); // the clock the times below are told by
    // Why a condition waited for does not hold: read now, for the one who asks, and not for every wait of every unit.
    if (state_store_ && out.contains("units"))
        for (auto &unit : out["units"])
            for (auto &step : unit["open"])
            {
                if (!step.contains("waits") || !step["waits"].contains("subjects"))
                    continue;
                state::Bindings subjects;
                for (const auto &iri : step["waits"]["subjects"])
                    subjects.emplace("s" + std::to_string(subjects.size()), state::Term::iri(iri.get<std::string>()));
                step["waits"]["evidence"] = trace::collectEvidence(*state_store_, nodes_->state_graph, subjects);
            }
    return out;
}
