#include "exec/open_calls.h"

#include "exec/call_cycle.h"

#include <algorithm>
#include <iterator>

namespace exec
{
    void OpenCalls::begin(const CallSpec &spec)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++running_[{spec.task, spec.unit}];
    }

    void OpenCalls::drop(const std::string &task, const std::string &unit)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto found = running_.find({task, unit}); found != running_.end() && --found->second == 0)
            running_.erase(found);
    }

    void OpenCalls::end(const CallSpec &spec, const CallResult &result)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // both at once: between them the task would seem to have no open call
        if (result.status == CallStatus::Unanswered && !confirmed_.count(result.invocation)) // the journal had it first
            unanswered_.push_back({result.invocation, spec.task, spec.unit, spec.capability,
                                   spec.operation.submodel_id + "#" + idShortPath(spec.operation.id_short_path), result.message});
        if (const auto found = running_.find({spec.task, spec.unit}); found != running_.end() && --found->second == 0)
            running_.erase(found);
    }

    std::size_t OpenCalls::running(const std::string &task) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t n = 0;
        for (const auto &[of, count] : running_)
            n += of.first == task ? count : 0;
        return n;
    }

    bool OpenCalls::runningForUnit(const std::string &unit) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::any_of(running_.begin(), running_.end(), [&](const auto &entry) { return entry.first.second == unit; });
    }

    std::vector<UnansweredCall> OpenCalls::unanswered(const std::string &task) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<UnansweredCall> found;
        std::copy_if(unanswered_.begin(), unanswered_.end(), std::back_inserter(found),
                     [&](const auto &call) { return call.task == task; });
        return found;
    }

    std::vector<UnansweredCall> OpenCalls::unanswered() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return unanswered_;
    }

    void OpenCalls::confirm(const std::string &invocation)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        confirmed_.insert(invocation);
        std::erase_if(unanswered_, [&](const auto &call) { return call.invocation == invocation; });
    }

    bool OpenCalls::confirmed(const std::string &invocation) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return confirmed_.count(invocation) > 0;
    }

    void OpenCalls::releaseWaits(const std::string &task, bool waits)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (waits)
            waiting_.insert(task);
        else
            waiting_.erase(task);
    }

    bool OpenCalls::releaseWaits(const std::string &task) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return waiting_.count(task) > 0;
    }

    void OpenCalls::noReleases()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
    }

    nlohmann::json inQuestion(const nlohmann::json &earlier, const OpenCalls &open)
    {
        auto calls = nlohmann::json::array();
        std::set<std::string> listed;
        for (const auto &call : open.unanswered())
        {
            calls.push_back({{"call", call.invocation}, {"task", call.task}, {"unit", call.unit},
                             {"capability", call.capability}, {"operation", call.operation}, {"answered", false},
                             {"message", call.message}});
            listed.insert(call.invocation);
        }
        for (const auto &call : earlier.value("calls", nlohmann::json::array()))
            if (const auto id = call.value("call", ""); !open.confirmed(id) && !listed.count(id))
                calls.push_back(call);
        const auto units = earlier.value("units", nlohmann::json::array());
        if (calls.empty() && units.empty())
            return nlohmann::json::object();
        return {{"units", units}, {"calls", calls}};
    }
}
