#pragma once

#include "schedule/schedule.h"

#include <optional>
#include <string>

namespace exec::scheduling
{
    /// When a batch's schedule is solved again, and whether units may be admitted meanwhile (D67). After a failure, or
    /// where a role has no instance left, the schedule that stands may name what is out of production: no unit is admitted
    /// until one read after it holds, asked for again every RETRY; where nothing runs that could change the answer, the
    /// batch is closed instead of waiting for ever.
    class Agenda
    {
    public:
        static constexpr schedule::Time RETRY = 5000; // ms
        static constexpr int TRIES = 3;

        enum class Answer
        {
            Applied,
            Superseded,   // a unit failed while it was solved: read before that
            Contradicted, // the line had gone on otherwise
            NoInstance,   // a role of the units to come has none that can be claimed
            Infeasible,
            None,         // no answer in time, or an error
        };

        /// A new schedule is wanted: "ended", "failure", "outcome", "drift", "overtaken", "window"; a failure stays one.
        void want(const std::string &trigger)
        {
            if (wanted_ != "failure")
                wanted_ = trigger;
            blocked_ = blocked_ || trigger == "failure";
        }
        /// Whether units may be admitted on the schedule that stands.
        bool open() const { return wanted_.empty() && !solving_ && !blocked_; }
        bool failed() const { return wanted_ == "failure"; }
        /// Whether what the schedule that stands names is still in production: a unit the new one keeps may be admitted
        /// while it is made (D72).
        bool holds() const { return !blocked_; }
        /// Whether what keeps being so may be asked for: not every tick where the last answer did not change it.
        bool rested(schedule::Time now) const { return now >= retry_at_; }
        /// The trigger to solve for now, if any; the solve is under way until `answered` or `cancel`.
        std::optional<std::string> take(schedule::Time now)
        {
            if (solving_ || (wanted_.empty() && !(blocked_ && now >= retry_at_)))
                return std::nullopt;
            const std::string trigger = wanted_.empty() ? "failure" : wanted_;
            wanted_.clear();
            solving_ = true;
            return trigger;
        }
        /// Nothing was left to decide.
        void cancel() { solving_ = false; }
        /// What came of it; true: close the batch, no unit to come can be made. `running`: whether any unit still runs;
        /// `planned`: whether the schedule that stands has a unit to come (it plans a window of them only).
        bool answered(Answer answer, const std::string &trigger, bool running, schedule::Time now, bool planned = true)
        {
            solving_ = false;
            retry_at_ = now + RETRY;
            switch (answer)
            {
            case Answer::Applied:
                contradicted_ = unanswered_ = missing_ = 0;
                blocked_ = false;
                retry_at_ = now;
                return false;
            case Answer::Superseded:
                return false;
            case Answer::Contradicted:
                if (++contradicted_ < TRIES)
                    want(trigger);
                else
                    contradicted_ = 0;
                return false;
            case Answer::NoInstance:
                blocked_ = true;
                return !running && ++missing_ >= TRIES; // it may be held for a moment only
            case Answer::Infeasible:
                return (blocked_ || !planned) && !running;
            case Answer::None:
                return (blocked_ || !planned) && !running && ++unanswered_ >= TRIES;
            }
            return false;
        }

    private:
        std::string wanted_;
        bool solving_ = false;
        bool blocked_ = false;
        schedule::Time retry_at_ = 0;
        int contradicted_ = 0, unanswered_ = 0, missing_ = 0;
    };
}
