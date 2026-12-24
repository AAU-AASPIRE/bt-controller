#pragma once

#include "exec/journal.h"
#include "exec/open_calls.h"
#include "exec/operation.h"
#include "exec/call.h"
#include "state/state_store.h"
#include "trace/trace.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

/// One call node of the behaviour tree (plan D34): it executes a capability around the call of the skill that
/// realizes it. What it runs is what the line planner compiled for the node (4.7, call compilation); how the
/// planner writes that into the Process AAS is phase 6's, so here it is a struct.
namespace exec
{
    /// A subject as the node bound it (D19, D34): its IRI or reference, the value-only form of the element it is
    /// bound to (null: none), and the query that reads its state.
    struct SubjectSpec
    {
        std::string name;          // its pre-bound variable in the queries and updates: `$name`
        state::Term id;            // the bound IRI
        nlohmann::json value;      // null when the subject is bound to no element
        std::string state_query;   // SELECT ?property ?value; empty: the subject has no state for the SkillInvocation
    };

    /// The effects of one phase: one SPARQL update for the asserted variables (empty: none), and for each effect on
    /// an observed or derived variable an ASK that holds once the store shows it (D36).
    struct EffectPhase
    {
        std::string update;
        std::vector<std::string> awaits;
        /// Variables of the update and the awaits beyond the cycle's own (the subjects, $invocation, $writer, $time):
        /// bound before the call (a unit, a subject by its planner's name), or to an output of the answer by name
        /// (FillWeight := Weight), bound once the call has answered.
        state::Bindings bindings;
        std::map<std::string, std::string> outputs; // variable -> the Operation's output variable
    };

    struct CallSpec
    {
        std::string node;                                 // for messages
        std::string unit;                                 // the unit the call is for (the journal's); empty: none
        std::string task;                                 // the task it is made for: its release waits for the call
        std::string capability;                           // what it runs, for the journal
        std::vector<SubjectSpec> subjects;
        std::string pre;                                  // ASK of the Pre conditions; empty: none
        EffectPhase start;
        std::shared_ptr<const CallModel> call;            // its SkillInvocation (D40): what to send, how to read the answer
        nlohmann::json parameters = nlohmann::json::object(); // inputs the plan gives (by idShort), sent as given
        OperationRef operation;
        std::map<std::string, EffectPhase> outcomes;      // End effects by Outcome idShort; "" without a OneOf
        std::string post;                                 // ASK of the Post conditions; empty: none
        std::chrono::milliseconds await_timeout{30000};
        std::chrono::milliseconds poll_interval{50};
    };

    enum class CallStatus
    {
        Succeeded,          // the outcome's End effects applied, observed ones seen, Post holds
        PreconditionFailed, // Pre did not hold: nothing was written or called
        SkillFailed,        // the SkillInvocation read the answer as a failure, naming an error of the skill or none
        TimedOut,           // an observed or derived effect did not show in time
        PostconditionFailed,
        Cancelled,          // halted before the call was sent
        Unanswered,         // the call was sent and got no answer: what the resource did is not known; it stays in question
        Failed,             // the host failed: the store, the SkillInvocation's evaluation, the call, or an outcome the capability does not declare
    };

    const char *toString(CallStatus status);

    struct CallResult
    {
        CallStatus status = CallStatus::Failed;
        std::optional<std::string> outcome;
        std::optional<std::string> error;
        std::string message;
        bool invoked = false;          // the call was sent (the device may have acted)
        bool answered = false;         // its answer is in the journal (recorded before its End effects, which settle it)
        std::string invocation;        // the call's IRI ($invocation)
        nlohmann::json inputs;         // what the SkillInvocation sent
        nlohmann::json outputs;        // what the Operation answered
        nlohmann::json subjects;       // the subjects' ids and state as read for the call (a Duration's Arguments among them)
        std::vector<std::string> steps; // what was done, in order, for the log (and the journal, phase 8)
        std::vector<trace::PhaseRecord> phases; // the cycle's phases as they ran, for the trace (D48)
        std::vector<trace::CheckRecord> checks; // its Pre, Post and awaits, a false one with its evidence
    };

    /// Who runs the call: the store, the invoker, and the host's own bindings: `$invocation` (an IRI minted per
    /// call), `$writer` (bt:<instance>) and `$time` (xsd:dateTime), for the provenance the updates write (spec 13).
    struct CallHost
    {
        state::StateStore &store;
        Invoker &invoker;
        std::string writer;
        /// When given: the call is recorded as sent before it is made (and not made if that fails), and its answer after.
        Journal *journal = nullptr;
        /// When given: what the store holds of a false check's subjects (trace::collectEvidence), read at once (D48).
        std::function<nlohmann::json(const state::Bindings &)> evidence;
        /// When given: an AsyncCall is among them from its start to its end, and after it where it got no answer.
        std::shared_ptr<OpenCalls> open;
    };

    /// Run one call to its end: Pre, Start effects, the subjects' state, the SkillInvocation's inputs, invoke, the SkillInvocation's reading of
    /// the answer, the End effects of the outcome its Condition selects (or none on a failure), awaiting the observed ones, Post. Blocks.
    /// `cancelled` is read before the call is sent; once it has been, the cycle goes on to write what the device
    /// did (its reading and the End effects) and then stops.
    CallResult runCall(const CallSpec &spec, CallHost host, const std::atomic<bool> *cancelled = nullptr);

    /// runCall on a thread of its own, so the tree keeps ticking while a skill runs. Halting it lets the thread
    /// finish what runCall does after a halt; its result is then dropped.
    class AsyncCall
    {
    public:
        AsyncCall(CallSpec spec, CallHost host);
        ~AsyncCall();
        AsyncCall(const AsyncCall &) = delete;
        AsyncCall &operator=(const AsyncCall &) = delete;

        /// The result once the call has ended.
        std::optional<CallResult> poll();
        /// Halts the call: one not yet sent is not made; one sent goes on to its answer, its End effects and the
        /// journal, on its own thread. after: given that result when it comes (or now, if it has come unread).
        void halt(std::function<void(const CallResult &)> after = {});

    private:
        struct Shared
        {
            std::mutex mutex;
            std::optional<CallResult> result;
            std::atomic<bool> cancelled{false};
            std::function<void(const CallResult &)> after;
        };
        std::shared_ptr<Shared> shared_;
        std::thread thread_;
    };
}
