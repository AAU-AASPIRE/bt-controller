/// Rescheduling while a batch runs (plan D67): a unit admitted once what it starts on is free, and the units left
/// scheduled again when one ends or fails, takes a branch the schedule did not assume, or runs late. What has run and
/// the running units' instances stay; the order on every instance and the instances of the units not admitted may change.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include "exec/compile.h"
#include "exec/scheduling.h"

#include <algorithm>
#include <iostream>
#include <thread>

namespace
{
    schedule::Time since(std::chrono::system_clock::time_point origin, std::chrono::system_clock::time_point t)
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t - origin).count();
    }
}

std::vector<exec::scheduling::Running> BehaviorTreeController::runningUnits(bool failed)
{
    std::vector<exec::scheduling::Running> found;
    if (!batch_ || !schedule_)
        return found;
    const auto working = batch_->working();
    for (const auto &unit : batch_->units())
    {
        if (unit.status != BT::NodeStatus::RUNNING ||
            (!failed && std::find(working.begin(), working.end(), unit.task) == working.end()))
            continue;
        exec::scheduling::Running running{unit.task, {}, {}, batch_->turns().passing(unit.task)};
        if (const auto it = schedule_->assignments.find(unit.task); it != schedule_->assignments.end())
            running.assigned = it->second;
        if (const auto trace = task_traces_.find(unit.task); trace != task_traces_.end())
            for (const auto &run : trace->second->runs())
                running.ran.push_back({run.node.node, since(origin_, run.start),
                                       run.end ? std::optional(since(origin_, *run.end)) : std::nullopt, run.status, run.outcome});
        found.push_back(std::move(running));
    }
    return found;
}

bool BehaviorTreeController::mayAdmit(const std::string &task)
{
    if (!schedule_ || !compiled_process_)
        return true;
    const bool kept = resolving_ && agenda_.holds() &&
                      std::find(resolving_->kept.begin(), resolving_->kept.end(), task) != resolving_->kept.end();
    if ((!agenda_.open() && !kept) || batch_->working().size() != batch_->running())
        return false; // its instances may change, or be going out of production with the unit being released
    if (batch_->running() == 0)
        return true; // nothing left that could free what it waits for
    return exec::scheduling::mayStart(compiled_process_->graph, *schedule_, batch_->turns().order(),
                                      exec::scheduling::taken(compiled_process_->graph, runningUnits(true)), task);
}

void BehaviorTreeController::reschedule()
{
    if (!batch_ || !schedule_ || !compiled_process_ || app_params_.reschedule_time_limit <= 0)
        return;
    if (resolving_)
    {
        if (resolving_->answer.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            applyResolve();
        return;
    }
    const auto process = compiled_process_;
    const auto now = since(origin_, std::chrono::system_clock::now());
    const auto running = runningUnits(false);
    if (agenda_.open())
    {
        const auto margin = static_cast<schedule::Time>(app_params_.late_margin * 1000.0);
        for (const auto &[why, what] : {std::pair{"outcome", exec::scheduling::unassumed(process->graph, process->reading, *schedule_, running, noticed_)},
                                        std::pair{"drift", exec::scheduling::late(process->graph, process->reading, *schedule_, running,
                                                                                now, noticed_, margin)}})
            if (!what.empty() && agenda_.open())
            {
                noticed_.insert(what);
                agenda_.want(why);
                std::cerr << "Rescheduling (" << why << "): " << what << std::endl;
            }
        if (agenda_.open() && batch_->turns().overtaken())
            agenda_.want("overtaken");
    }
    const auto taken = agenda_.take(now);
    if (!taken)
        return;
    const std::string trigger = *taken;
    const auto pending = batch_->pending();
    const auto &order = batch_->turns().order();
    const bool contended = std::any_of(order.begin(), order.end(), [](const auto &queue) { return queue.second.size() > 1; });
    if (pending.empty() && (trigger == "ended" || !contended))
    {
        agenda_.cancel(); // nothing left to decide
        return;
    }
    try
    {
        std::set<std::string> tasks;
        for (const auto &unit : running)
            tasks.insert(unit.task);
        const auto eligible = instancesNow(tasks);
        if (!pending.empty() && !no_instance_.empty())
        {
            const auto role = std::exchange(no_instance_, "");
            if (!agenda_.answered(exec::scheduling::Agenda::Answer::NoInstance, trigger, batch_->running() > 0, now))
                return;
            std::cerr << "No instance in production is left for the role " << role << ": " << pending.size()
                      << " unit(s) not made" << std::endl;
            batch_->close();
            return;
        }
        no_instance_.clear();
        auto problem = exec::scheduling::remaining(process->graph, process->line, process->reading, eligible, running, pending,
                                                   positionsNow(), now);
        problem.time_limit = app_params_.reschedule_time_limit;
        // The next goes on as it is and may start meanwhile (D72); the others wait for the answer, and planned from now,
        // each would be late by the solve.
        std::vector<std::string> kept;
        if (agenda_.holds())
            kept = exec::scheduling::nextUp(process->graph, *schedule_, order,
                                            exec::scheduling::taken(process->graph, runningUnits(true)), eligible, pending);
        exec::scheduling::keep(problem, process->graph, *schedule_, kept);
        const auto in = [](const std::vector<std::string> &tasks, const std::string &task)
        { return std::find(tasks.begin(), tasks.end(), task) != tasks.end(); };
        for (auto &unit : problem.units)
            if (in(pending, unit.task) && !in(kept, unit.task))
                unit.release = now + static_cast<schedule::Time>(app_params_.reschedule_time_limit * 1000.0);
        problem.workers = static_cast<int>(std::max(1u, std::thread::hardware_concurrency() / 2)); // the trees go on
        batch_->turns().mark();
        auto answer = std::async(std::launch::async, [process, problem, pending, kept, in]
                                 {
            Resolve::Answer found{schedule::solve(problem), {}, std::chrono::system_clock::now()};
            std::map<std::map<std::string, std::string>, std::string> compiled;
            if (found.schedule.solved())
                for (const auto &task : pending)
                {
                    if (in(kept, task))
                        continue; // its tree stands
                    const auto &assigned = found.schedule.assignments.at(task);
                    auto it = compiled.find(assigned);
                    if (it == compiled.end())
                        it = compiled.emplace(assigned, exec::compile::compile(process->graph, process->line, process->reading,
                                                                                process->product, assigned).xml).first;
                    found.trees[task] = it->second;
                }
            return found; });
        resolving_.emplace(Resolve{trigger, std::move(problem), pending, kept, std::move(answer)});
    }
    catch (const std::exception &e)
    {
        std::cerr << "No new schedule (" << trigger << "): " << e.what() << std::endl;
        answered(exec::scheduling::Agenda::Answer::None, trigger);
    }
}

void BehaviorTreeController::answered(exec::scheduling::Agenda::Answer answer, const std::string &trigger)
{
    if (!agenda_.answered(answer, trigger, batch_->running() > 0, since(origin_, std::chrono::system_clock::now())))
        return;
    std::cerr << "No schedule for the units to come and none running: " << batch_->pending().size() << " unit(s) not made" << std::endl;
    batch_->close();
}

void BehaviorTreeController::applyResolve()
{
    using Answer = exec::scheduling::Agenda::Answer;
    auto resolve = std::move(*resolving_);
    resolving_.reset();
    auto result = Answer::None;
    try
    {
        auto answer = resolve.answer.get();
        auto &found = answer.schedule;
        std::cerr << "Rescheduled (" << resolve.trigger << "): " << found.status << " in " << found.solve_time << " s, "
                  << resolve.pending.size() << " unit(s) to come";
        if (!resolve.kept.empty())
            std::cerr << " (" << resolve.kept.size() << " kept)";
        if (found.makespan)
            std::cerr << ", the batch ends at " << *found.makespan / 1000.0 << " s";
        std::cerr << std::endl;
        if (agenda_.failed())
            return answered(Answer::Superseded, resolve.trigger); // read before that unit failed: the next one answers
        if (!found.solved())
        {
            for (const auto &conflict : found.conflicts)
                std::cerr << "  conflict: " << conflict << std::endl;
            exec::scheduling::record(*tracer_, compiled_process_->graph, resolve.problem, found, answer.solved, origin_, resolve.trigger);
            return answered(found.status == "infeasible" ? Answer::Infeasible : Answer::None, resolve.trigger);
        }
        if (!batch_->turns().replace(exec::scheduling::turns(found, resolve.problem)))
        {
            std::cerr << "  the line went on otherwise meanwhile: not taken" << std::endl;
            return answered(Answer::Contradicted, resolve.trigger);
        }
        const auto working = batch_->working();
        const auto waiting = batch_->pending(); // without those kept and admitted while it was solved
        for (const auto &unit : resolve.problem.units) // ended while it was solved
            if (std::find(working.begin(), working.end(), unit.task) == working.end() &&
                std::find(waiting.begin(), waiting.end(), unit.task) == waiting.end())
                batch_->turns().drop(unit.task);
        const auto pending = exec::scheduling::startOrder(found, waiting);
        batch_->replan(pending);
        for (auto &[task, xml] : answer.trees)
            unit_xml_[task] = std::move(xml);
        for (const auto &task : pending)
        {
            const auto &assigned = found.assignments.at(task);
            const auto &before = schedule_->assignments[task];
            for (const auto &[role, instance] : assigned)
                if (const auto it = before.find(role); it != before.end() && it->second != instance)
                    std::cerr << "  " << task.substr(task.rfind('/') + 1) << ": " << role << " "
                              << it->second.substr(it->second.rfind('/') + 1) << " -> " << instance.substr(instance.rfind('/') + 1)
                              << std::endl;
        }
        found.assignments.merge(schedule_->assignments); // of the units not scheduled again: one being released needs its own
        schedule_ = std::move(found);
        result = Answer::Applied;
        exec::scheduling::record(*tracer_, compiled_process_->graph, resolve.problem, *schedule_, answer.solved, origin_, resolve.trigger);
    }
    catch (const std::exception &e)
    {
        std::cerr << "No new schedule (" << resolve.trigger << "): " << e.what() << std::endl;
    }
    answered(result, resolve.trigger);
}
