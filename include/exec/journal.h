#pragma once

#include "state/state_store.h"

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

/// The controller's journal of its units and calls (plan 4.9, open question 4): what it would need after a crash to
/// know which units and calls are in question. Kept in the state store, in a graph of its own, so that marking a
/// call settled goes in the same update request, and so the same transaction, as the state the unit's tree writes.
///
/// Per unit: admitted (process, run, writer), ended (its tree's result). Per call: sent (before the Operation is
/// invoked: a call that cannot be recorded is not made), answered (status, outcome or error, outputs), settled (the
/// unit wrote state or called again after the answer, or ended). After a crash, a call sent or answered but not
/// settled, of a unit not ended, is in question. One that got no answer (unanswered) is so without a crash, until a
/// person confirms that they have looked at the resource: nothing the unit writes settles it.
///
/// Per task that failed: its deviation (D66), the record of it here and what conditions ask of it (lab:DeviationState,
/// lab:Concerns) in the state graph, in one request.
namespace exec
{
    struct JournalSent
    {
        std::string invocation; // urn:uuid:<uuid>, the call's IRI
        std::string unit;
        std::string writer;     // bt:<controller>
        std::string capability; // what the call runs (its container's path)
        std::string operation;  // <submodel id>#<idShort path>
        std::vector<std::string> subjects;
        nlohmann::json inputs;
    };

    struct JournalAnswer
    {
        std::string status; // the call's CallStatus
        std::string outcome, error, message;
        nlohmann::json outputs;
    };

    /// A call in question: sent and not answered (did the device act?), or answered and not settled (are its effects
    /// in the store?).
    struct OpenCall
    {
        std::string invocation, unit, capability;
        bool answered = false;
        std::string status, outcome, error;
    };

    /// A deviation as the controller raises it: a task that failed (D66).
    struct JournalDeviation
    {
        std::string task, process, batch, run, writer;
        std::vector<std::string> concerns;        // the resources in question; the unit the task serves is added from the store
        std::map<std::string, std::string> cause; // the step that failed: node, capability, callStatus, error, message, ...
        std::string resource;                     // the resource it ran on, where known
        std::string invocation;                   // its call, where it made one
        std::string unit = {};                    // the unit it was about, where the store has none it serves (a recovery's)
    };

    class Journal
    {
    public:
        virtual ~Journal() = default;
        virtual void unitAdmitted(const std::string &unit, const std::string &process, const std::string &run,
                                  const std::string &writer) = 0;
        /// Ends the unit and settles its calls.
        virtual void unitEnded(const std::string &unit, const std::string &result) = 0;
        /// A task that worked on a unit made before is done with it (a recovery, plan D66 (5)): its calls are settled, the
        /// unit's own record stays as it is.
        virtual void unitLeft(const std::string &unit) = 0;
        /// Before the call is made; throws when it cannot be recorded. Settles the unit's earlier calls.
        virtual void callSent(const JournalSent &sent) = 0;
        virtual void callAnswered(const std::string &invocation, const JournalAnswer &answer) = 0;
        /// The controller waits for the call's answer no longer: it stays in question.
        virtual void callUnanswered(const std::string &invocation, const std::string &message) = 0;
        /// An update operation that settles the unit's answered calls, to run in the same request as a write.
        virtual std::string settle(const std::string &unit) const = 0;
        /// The process's calls in question, oldest first (those without an answer also of a unit that has ended), and its
        /// units admitted and not ended.
        virtual std::vector<OpenCall> openCalls(const std::string &process) = 0;
        virtual std::vector<std::string> unfinishedUnits(const std::string &process) = 0;
    };

    class StoreJournal : public Journal
    {
    public:
        static constexpr const char *GRAPH = "https://smartproductionlab.aau.dk/state/journal";
        static constexpr const char *NS = "https://smartproductionlab.aau.dk/execution/journal#";

        static constexpr const char *STATE_GRAPH = "https://smartproductionlab.aau.dk/state";

        explicit StoreJournal(state::StateStore &store, std::string graph = GRAPH, std::string state_graph = STATE_GRAPH);

        void unitAdmitted(const std::string &unit, const std::string &process, const std::string &run,
                          const std::string &writer) override;
        void unitEnded(const std::string &unit, const std::string &result) override;
        void unitLeft(const std::string &unit) override;
        void callSent(const JournalSent &sent) override;
        void callAnswered(const std::string &invocation, const JournalAnswer &answer) override;
        void callUnanswered(const std::string &invocation, const std::string &message) override;
        std::string settle(const std::string &unit) const override;
        std::vector<OpenCall> openCalls(const std::string &process) override;
        std::vector<std::string> unfinishedUnits(const std::string &process) override;
        // The controller's own (the nodes know nothing of confirmations and deviations):
        /// The unit of a call that was sent and not answered, who made it, and whether they wait no longer; nothing where
        /// the call is not known, answered or settled.
        struct Waiting
        {
            std::string unit, writer;
            bool given_up = false; // recorded as unanswered
        };
        std::optional<Waiting> unansweredCall(const std::string &invocation);
        /// The unit's calls sent and not answered that nobody has confirmed, oldest first, whoever made them.
        std::vector<std::string> unansweredCalls(const std::string &unit);
        /// A person has looked at the resource: the call is settled, without an answer.
        void callConfirmed(const std::string &invocation);
        /// Raise the deviation of a task that failed: open, once per task. Its IRI: <task>/deviation.
        std::string deviationRaised(const JournalDeviation &deviation);
        /// What the deviation concerns besides: what the task's release left held.
        void deviationConcerns(const std::string &deviation, const std::string &writer,
                               const std::vector<std::string> &resources);

    private:
        state::StateStore &store_;
        std::string graph_, state_graph_;
        /// The provenance record of a state variable of the deviation (spec 13), as an update operation.
        std::string provenance(const std::string &deviation, const std::string &property, const std::string &writer) const;
    };
}
