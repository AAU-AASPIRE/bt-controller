/// Run metrics and status: the batch's units and the trees' node statistics (bt_run::RunMetrics), written to a file
/// per run; the status /health reports.

#include "BehaviorTreeController.h"

#include "utils.h"

#include <filesystem>
#include <fstream>
#include <iostream>

void BehaviorTreeController::writeRunMetrics(BT::NodeStatus final_status)
{
    const auto report = metrics_.report(final_status);
    try
    {
        const auto dir = std::filesystem::path(app_params_.metrics_dir) / sanitizeToken(metrics_.runId());
        std::filesystem::create_directories(dir);
        const auto path = dir / "bt_controller.json";
        std::ofstream out(path);
        out << report.dump(2);
        std::cout << "Saved run metrics to " << path << std::endl;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to save run metrics: " << e.what() << std::endl;
    }
}

void BehaviorTreeController::endTaskTraces(const std::string &result)
{
    if (batch_)
        for (const auto &unit : batch_->units()) // where they were, for who looks at them now
            if (task_traces_.count(unit.task))
                ended_units_[unit.task] = unitNow(unit, result);
    for (auto &[unit, task] : task_traces_)
        task->end(result);
    task_traces_.clear();
}

void BehaviorTreeController::updateStatus(bool now)
{
    updateUnits(now);
    nlohmann::json status = nlohmann::json::object();
    if (batch_)
        status["batch"] = {{"quantity", batch_->options().quantity},
                           {"instances", batch_->options().instances},
                           {"admitted", batch_->admitted()},
                           {"running", batch_->running()},
                           {"succeeded", batch_->succeeded()},
                           {"failed", batch_->failed()},
                           {"closed", batch_->closed()}};
    if (batch_ && !why_closed_.empty())
        status["batch"]["why_closed"] = why_closed_;
    if (!in_question_.empty())
        status["in_question"] = in_question_;
    if (tracer_ && tracer_->enabled())
        status["trace"] = tracer_->status();
    std::lock_guard<std::mutex> lock(status_mutex_);
    status_ = std::move(status);
}
