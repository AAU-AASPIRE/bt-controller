/// Rescheduling while a batch runs (plan D67): a unit admitted once what it starts on is free, and the units left
/// scheduled again when one ends or fails, takes a branch the schedule did not assume, or runs late. What has run and
/// the running units' instances stay; the order on every instance and the instances of the units not admitted may change.
/// Of those only the next are planned, a window that moves on as they start: a solve's time does not reach for more.
/// Part of the BehaviorTreeController implementation split.

#include "BehaviorTreeController.h"

#include "exec/compile.h"
#include "exec/scheduling.h"
#include "timing.h"

#include <algorithm>
#include <iostream>
#include <thread>

namespace
{
    timing::Clock::duration timeOf(double seconds)
    {
        return std::chrono::duration_cast<timing::Clock::duration>(std::chrono::duration<double>(seconds));
    }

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
    if (!schedule_->assignments.count(task))
        return false; // not planned yet
    const bool kept = resolving_ && agenda_.holds() &&
                      std::find(resolving_->kept.begin(), resolving_->kept.end(), task) != resolving_->kept.end();
    if ((!agenda_.open() && !kept) || batch_->working().size() != batch_->running())
        return false; // its instances may change, or be going out of production with the unit being released
    // with none running, nothing is left that could free what it waits for
    if (batch_->running() > 0 &&
        !exec::scheduling::mayStart(compiled_process_->graph, *schedule_, batch_->turns().order(),
                                    exec::scheduling::taken(compiled_process_->graph, runningUnits(true)), task))
        return false;
    if (!resolving_) // the schedule being made has the kept one on its instances
        takeSoonest(task);
    return true;
}

void BehaviorTreeController::takeSoonest(const std::string &task)
{
    try
    {
        const auto &process = *compiled_process_;
        const auto running = runningUnits(true);
        std::set<std::string> tasks;
        for (const auto &unit : running)
            tasks.insert(unit.task);
        const auto eligible = instancesNow(tasks);
        no_instance_.clear(); // a schedule's to answer
        std::set<std::string> roles;
        for (const auto &path : exec::scheduling::openingClaims(process.graph))
            if (const auto &role = process.graph.processes.at(path).binding->role; eligible.count(role) && eligible.at(role).size() > 1)
                roles.insert(role);
        if (roles.empty())
            return;
        const auto now = exec::scheduling::problem(process.graph, process.line, process.reading, eligible, {task}, positionsNow());
        const auto pending = batch_->pending();
        for (const auto &role : roles)
        {
            const auto other = exec::scheduling::sooner(now.processes.front(), *schedule_, batch_->turns().order(), eligible, pending,
                                                        exec::scheduling::taken(process.graph, running), task, role);
            if (!other)
                continue;
            const auto given = schedule_->assignments.at(task).at(role);
            auto changed = *schedule_;
            std::map<std::string, std::string> trees;
            for (const auto &t : exec::scheduling::exchange(changed, pending, given, *other))
                trees[t] = exec::compile::compile(process.graph, process.line, process.reading, process.product,
                                                  changed.assignments.at(t)).xml;
            schedule_ = std::move(changed); // all of it or nothing: a tree that does not compile leaves the plan as it is
            batch_->turns().exchange(given, *other);
            for (auto &[t, xml] : trees)
                unit_xml_[t] = std::move(xml);
            std::cerr << "  " << task.substr(task.rfind('/') + 1) << " starts: " << role << " "
                      << given.substr(given.rfind('/') + 1) << " -> " << other->substr(other->rfind('/') + 1)
                      << ", done sooner from where it is" << std::endl;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "The unit starts on what the schedule gave it: " << e.what() << std::endl;
    }
}

bool BehaviorTreeController::Resolve::ready() const
{
    return answer.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
           timing::Steady::now() >= asked + timeOf(*took);
}

void BehaviorTreeController::reschedule()
{
    if (!batch_ || !schedule_ || !compiled_process_ || app_params_.reschedule_time_limit <= 0)
        return;
    if (resolving_)
    {
        if (resolving_->ready())
            applyResolve();
        return;
    }
    const auto process = compiled_process_;
    const auto now = since(origin_, timing::Clock::now());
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
        if (agenda_.open() && agenda_.rested(now) && exec::scheduling::runsOut(*schedule_, batch_->pending(), scheduleWindow()))
            agenda_.want("window");
    }
    const auto taken = agenda_.take(now);
    if (!taken)
        return;
    const std::string trigger = *taken;
    const auto all = batch_->pending();
    const auto pending = exec::scheduling::ahead(all, scheduleWindow());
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
            return closeBatch("No instance is left that can be claimed for the role " + role);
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
        if (!kept.empty())
            takeSoonest(kept.front());
        exec::scheduling::keep(problem, process->graph, *schedule_, kept);
        const auto in = [](const std::vector<std::string> &tasks, const std::string &task)
        { return std::find(tasks.begin(), tasks.end(), task) != tasks.end(); };
        for (auto &unit : problem.units)
            if (in(pending, unit.task) && !in(kept, unit.task))
                unit.release = now + static_cast<schedule::Time>(app_params_.reschedule_time_limit * 1000.0);
        problem.workers = static_cast<int>(std::max(1u, std::thread::hardware_concurrency() / 2)); // the trees go on
        batch_->turns().mark();
        const auto took = std::make_shared<double>(0.0);
        std::packaged_task<Resolve::Answer()> solve([process, problem, pending, kept, in, took, asked = timing::Clock::now()]
                                                    {
            const auto began = std::chrono::steady_clock::now(); // the computer's own time, all of it
            Resolve::Answer found{schedule::solve(problem), {}, {}};
            *took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            found.solved = std::max(timing::Clock::now(), asked + timeOf(*took));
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
        auto answer = solve.get_future();
        const auto asked = timing::Steady::now();
        auto solving = std::async(std::launch::async, [solve = std::move(solve), working = timing::Working()]() mutable
                                  {
            solve();
            working.done(); }); // the answer is there before time goes on
        resolving_.emplace(Resolve{trigger, std::move(problem), pending, all.size() - pending.size(), kept, std::move(answer), took, asked, std::move(solving)});
    }
    catch (const std::exception &e)
    {
        std::cerr << "No new schedule (" << trigger << "): " << e.what() << std::endl;
        answered(exec::scheduling::Agenda::Answer::None, trigger);
    }
}

void BehaviorTreeController::answered(exec::scheduling::Agenda::Answer answer, const std::string &trigger)
{
    const auto pending = batch_->pending();
    const bool planned = std::any_of(pending.begin(), pending.end(), [this](const auto &task) { return schedule_->assignments.count(task) > 0; });
    if (!agenda_.answered(answer, trigger, batch_->running() > 0, since(origin_, timing::Clock::now()), planned))
        return;
    closeBatch("No schedule for the units to come and none running");
}

void BehaviorTreeController::closeBatch(const std::string &why)
{
    why_closed_ = why + ": " + std::to_string(batch_->pending().size()) + " unit(s) not made";
    std::cerr << why_closed_ << std::endl;
    batch_->close();
}

void BehaviorTreeController::applyResolve()
{
    using Answer = exec::scheduling::Agenda::Answer;
    auto resolve = std::move(*resolving_);
    resolving_.reset();
    auto result = Answer::None;
    auto changed = nlohmann::json::array(); // the instances a unit to come gets in place of others
    try
    {
        auto answer = resolve.answer.get();
        auto &found = answer.schedule;
        std::cerr << "Rescheduled (" << resolve.trigger << "): " << found.status << " in " << found.solve_time << " s, "
                  << resolve.pending.size() << " unit(s) to come";
        if (!resolve.kept.empty())
            std::cerr << " (" << resolve.kept.size() << " kept)";
        if (resolve.later > 0)
            std::cerr << " and " << resolve.later << " later";
        if (found.makespan)
            std::cerr << (resolve.later > 0 ? ", they end at " : ", the batch ends at ") << *found.makespan / 1000.0 << " s";
        std::cerr << std::endl;
        const auto note = [&](const std::string &what)
        { noteSolve(resolve.trigger, found, answer.solved, resolve.pending.size(), what, changed); };
        if (agenda_.failed() || (batch_->closed() && !resolve.pending.empty()))
        {
            // read before that unit failed, or before the batch was closed (Complete), for units that do not come: the next one answers
            note("superseded");
            return answered(Answer::Superseded, resolve.trigger);
        }
        if (!found.solved())
        {
            note("none");
            for (const auto &conflict : found.conflicts)
                std::cerr << "  conflict: " << conflict << std::endl;
            exec::scheduling::record(*tracer_, compiled_process_->graph, resolve.problem, found, answer.solved, origin_, resolve.trigger, resolve.later);
            return answered(found.status == "infeasible" ? Answer::Infeasible : Answer::None, resolve.trigger);
        }
        if (!batch_->turns().replace(exec::scheduling::turns(found, resolve.problem)))
        {
            std::cerr << "  the line went on otherwise meanwhile: not taken" << std::endl;
            note("contradicted");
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
            const auto assigned = found.assignments.find(task);
            const auto old = schedule_->assignments.find(task);
            if (assigned == found.assignments.end() || old == schedule_->assignments.end())
                continue; // planned later, or for the first time
            const auto &before = old->second;
            for (const auto &[role, instance] : assigned->second)
                if (const auto it = before.find(role); it != before.end() && it->second != instance)
                {
                    changed.push_back({{"task", task}, {"role", role}, {"from", it->second}, {"to", instance}});
                    std::cerr << "  " << task.substr(task.rfind('/') + 1) << ": " << role << " "
                              << it->second.substr(it->second.rfind('/') + 1) << " -> " << instance.substr(instance.rfind('/') + 1)
                              << std::endl;
                }
        }
        note("taken");
        found.assignments.merge(schedule_->assignments); // of the units not scheduled again: one being released needs its own
        schedule_ = std::move(found);
        result = Answer::Applied;
        exec::scheduling::record(*tracer_, compiled_process_->graph, resolve.problem, *schedule_, answer.solved, origin_, resolve.trigger, resolve.later);
    }
    catch (const std::exception &e)
    {
        std::cerr << "No new schedule (" << resolve.trigger << "): " << e.what() << std::endl;
    }
    answered(result, resolve.trigger);
}
