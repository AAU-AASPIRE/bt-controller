#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

/// The calls that are open (plan 4.19 (i)): those on their way, by the task they are for, and those that got no answer,
/// so that nobody knows what the resource did. A failed unit's release waits for its task's: what it would let go (the
/// station, the shuttle at it) may still be at work. In memory, for this controller's own calls; the journal has them
/// too. Every call runs on a thread of its own, so it is locked.
namespace exec
{
    struct CallSpec;
    struct CallResult;

    struct UnansweredCall
    {
        std::string invocation, task, unit, capability, operation, message;
    };

    class OpenCalls
    {
    public:
        /// A call begins (before its thread does, so that none is missed), and ends, with its result.
        void begin(const CallSpec &spec);
        void end(const CallSpec &spec, const CallResult &result);
        /// The call that began has no thread.
        void drop(const std::string &task, const std::string &unit);

        /// How many of the task's calls are on their way: a halted one goes on to its answer and its End effects.
        std::size_t running(const std::string &task) const;
        bool runningForUnit(const std::string &unit) const;
        /// The calls without an answer that nobody has confirmed: the task's, or every one, also of a unit that has ended.
        std::vector<UnansweredCall> unanswered(const std::string &task) const;
        std::vector<UnansweredCall> unanswered() const;
        bool open(const std::string &task) const { return running(task) > 0 || !unanswered(task).empty(); }

        /// A person has looked at the resource: the call keeps nothing waiting any more.
        void confirm(const std::string &invocation);
        bool confirmed(const std::string &invocation) const;

        /// Whether a release of the task waits for its calls; none does once the batch is gone.
        void releaseWaits(const std::string &task, bool waits);
        bool releaseWaits(const std::string &task) const;
        void noReleases();

    private:
        mutable std::mutex mutex_;
        std::map<std::pair<std::string, std::string>, std::size_t> running_; // (task, unit) -> how many
        std::vector<UnansweredCall> unanswered_;
        std::set<std::string> confirmed_, waiting_;
    };

    /// What is in question, for /health: `earlier`, what the journal held at Start ({units, calls}), less the calls
    /// confirmed since, and the open calls without an answer. Empty where nothing is.
    nlohmann::json inQuestion(const nlohmann::json &earlier, const OpenCalls &open);
}
