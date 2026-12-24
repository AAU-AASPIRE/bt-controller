#include "exec/call_cycle.h"

#include "timing.h"
#include "utils.h"

#include <ctime>
#include <iomanip>
#include <sstream>

namespace exec
{
    namespace
    {
        /// Abandons the cycle with a result.
        struct Stop
        {
            CallResult result;
        };

        std::string utcNow()
        {
            const auto now = timing::Clock::now();
            const std::time_t t = std::chrono::system_clock::to_time_t(now);
            std::tm tm{};
            gmtime_r(&t, &tm);
            std::ostringstream out;
            out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
            return out.str();
        }

        class Cycle
        {
        public:
            Cycle(const CallSpec &spec, CallHost &host, const std::atomic<bool> *cancelled)
                : spec_(spec), host_(host), cancelled_(cancelled) {}

            CallResult run()
            {
                try
                {
                    bind();
                    if (!spec_.pre.empty())
                    {
                        Timed timed(*this, "pre");
                        if (!check("Pre", spec_.pre))
                            stop(CallStatus::PreconditionFailed, "Pre does not hold");
                        step("pre");
                    }
                    apply("start", spec_.start);
                    nlohmann::json subjects;
                    {
                        Timed timed(*this, "call");
                        subjects = readSubjects();
                        subjects_ = subjects;
                        result_.subjects = subjects;
                        inputs();
                    }
                    {
                        Timed timed(*this, "invoke");
                        call();
                    }
                    CallReply reply;
                    std::optional<std::string> selected;
                    Timed replying(*this, "reply");
                    try
                    {
                        reply = callReply(*spec_.call, result_.outputs);
                        if (reply.ok)
                            selected = callOutcome(*spec_.call, result_.outputs, subjects);
                    }
                    catch (const std::exception &e)
                    {
                        stop(CallStatus::Failed, std::string("the SkillInvocation cannot read the answer: ") + e.what());
                    }
                    step("reply");
                    replying.done();
                    if (!reply.ok)
                    {
                        result_.error = reply.error;
                        stop(CallStatus::SkillFailed, "the skill failed" + (reply.error ? ": " + *reply.error : std::string()));
                    }
                    const std::string outcome = selected.value_or("");
                    const EffectPhase *end = nullptr;
                    if (auto found = spec_.outcomes.find(outcome); found != spec_.outcomes.end())
                        end = &found->second;
                    else if (!spec_.outcomes.empty() || selected)
                        stop(CallStatus::Failed, selected ? "the SkillInvocation selected the outcome " + outcome + ", which the capability does not declare"
                                                          : "the SkillInvocation selected no outcome; the capability's End effects hold a OneOf");
                    if (selected)
                        result_.outcome = selected;
                    answered();
                    if (end)
                    {
                        write("end", *end, true);
                        if (isCancelled())
                            stop(CallStatus::Cancelled, "halted after the call; its End effects written");
                        await("end", *end);
                    }
                    if (!spec_.post.empty())
                    {
                        Timed timed(*this, "post");
                        if (!check("Post", spec_.post))
                            stop(CallStatus::PostconditionFailed, "Post does not hold");
                        step("post");
                    }
                    result_.status = CallStatus::Succeeded;
                    return finish(std::move(result_));
                }
                catch (Stop &stopped)
                {
                    return finish(std::move(stopped.result));
                }
                catch (const std::exception &e)
                {
                    result_.status = CallStatus::Failed;
                    result_.message = e.what();
                    return finish(std::move(result_));
                }
            }

        private:
            const CallSpec &spec_;
            CallHost &host_;
            const std::atomic<bool> *cancelled_;
            state::Bindings bindings_;
            CallResult result_;
            // kept apart from result_, which a stop moves away: the phases end while the stop unwinds
            std::vector<trace::PhaseRecord> phases_;
            std::vector<trace::CheckRecord> checks_;

            /// A phase of the cycle, from its construction to done() or its destruction (a stop unwinding).
            class Timed
            {
            public:
                Timed(Cycle &cycle, std::string phase) : cycle_(cycle), phase_(std::move(phase)), start_(trace::Clock::now()) {}
                ~Timed() { done(); }
                void done()
                {
                    if (!open_)
                        return;
                    open_ = false;
                    cycle_.phases_.push_back({phase_, start_, trace::Clock::now()});
                }

            private:
                Cycle &cycle_;
                std::string phase_;
                trace::Clock::time_point start_;
                bool open_ = true;
            };

            CallResult finish(CallResult result)
            {
                result.phases = std::move(phases_);
                result.checks = std::move(checks_);
                return result;
            }

            nlohmann::json evidence()
            {
                if (!host_.evidence)
                    return nullptr;
                try
                {
                    return host_.evidence(bindings_);
                }
                catch (const std::exception &e)
                {
                    return nlohmann::json{{"error", e.what()}};
                }
            }

            /// One evaluation of a condition, recorded; a false one with its evidence.
            bool check(const std::string &kind, const std::string &query)
            {
                trace::CheckRecord record;
                record.kind = kind;
                record.query = state::bindQuery(query, bindings_);
                record.start = trace::Clock::now();
                try
                {
                    record.result = host_.store.ask(record.query);
                }
                catch (const std::exception &e)
                {
                    record.end = trace::Clock::now();
                    record.error = e.what();
                    checks_.push_back(std::move(record));
                    throw;
                }
                record.end = trace::Clock::now();
                if (!record.result)
                    record.evidence = evidence();
                checks_.push_back(std::move(record));
                return checks_.back().result;
            }

            bool isCancelled() const { return cancelled_ && cancelled_->load(); }

            [[noreturn]] void stop(CallStatus status, const std::string &message)
            {
                result_.status = status;
                result_.message = spec_.node + ": " + message;
                throw Stop{std::move(result_)};
            }

            void step(const std::string &what) { result_.steps.push_back(what); }

            void bind()
            {
                for (const auto &subject : spec_.subjects)
                    if (!bindings_.emplace(subject.name, subject.id).second)
                        stop(CallStatus::Failed, "two subjects are named " + subject.name);
                for (const auto &[name, term] : std::map<std::string, state::Term>{
                         {"invocation", state::Term::iri("urn:uuid:" + bt_utils::generateUuid())},
                         {"writer", state::Term::literal(host_.writer)},
                         {"time", state::Term{state::Term::Kind::Literal, utcNow(),
                                              "http://www.w3.org/2001/XMLSchema#dateTime", ""}}})
                    if (!bindings_.emplace(name, term).second)
                        stop(CallStatus::Failed, "a subject is named " + name + ", which the host binds");
            }

            /// The cycle's bindings with the phase's own: those bound before the call, and the answer's outputs.
            state::Bindings phaseBindings(const EffectPhase &effects)
            {
                if (effects.bindings.empty() && effects.outputs.empty())
                    return bindings_;
                auto found = bindings_;
                for (const auto &[name, term] : effects.bindings)
                    if (!found.emplace(name, term).second && found.at(name).value != term.value)
                        stop(CallStatus::Failed, "$" + name + " is bound twice");
                for (const auto &[name, output] : effects.outputs)
                {
                    if (!result_.outputs.is_object() || !result_.outputs.contains(output))
                        stop(CallStatus::Failed, "the answer has no output " + output + " for $" + name);
                    // as the tree binds an output from its blackboard: a number or a boolean as a literal, text as an IRI
                    const auto &value = result_.outputs.at(output);
                    const auto term = value.is_boolean() || value.is_number() ? state::Term::literal(value)
                                                                              : state::Term::iri(value.is_string() ? value.get<std::string>() : value.dump());
                    if (!found.emplace(name, term).second)
                        stop(CallStatus::Failed, "$" + name + " is bound twice");
                }
                return found;
            }

            /// The device's answer into the journal, before the End effects: their write settles it, in one request.
            void answered()
            {
                if (!host_.journal || spec_.unit.empty())
                    return;
                JournalAnswer answer{toString(CallStatus::Succeeded), result_.outcome.value_or(""), "", "", result_.outputs};
                try
                {
                    host_.journal->callAnswered(result_.invocation, answer);
                    result_.answered = true;
                    step("journal answered");
                }
                catch (const std::exception &e)
                {
                    // the call was made; only the record of its answer is missing, so it stays in question
                    result_.message = std::string("the journal did not record the answer: ") + e.what();
                }
            }

            /// settles: the write settles the unit's answered calls (this one), so that a crash after it does not
            /// leave the call in question, and one before it does. Only with effects of its own: without them, the
            /// tree may still write the call's effects, and the call stays in question until it does.
            void write(const std::string &phase, const EffectPhase &effects, bool settles = false)
            {
                if (effects.update.empty())
                    return;
                Timed timed(*this, phase + "-effects");
                std::string update = state::bindQuery(effects.update, phaseBindings(effects));
                if (settles && result_.answered)
                    update += " ;\n" + host_.journal->settle(spec_.unit);
                host_.store.update(update);
                step(phase + " effects");
            }

            void await(const std::string &phase, const EffectPhase &effects)
            {
                if (effects.awaits.empty())
                    return;
                Timed timed(*this, "await");
                const auto deadline = timing::Steady::now() + spec_.await_timeout;
                const auto bindings = phaseBindings(effects);
                for (const auto &query : effects.awaits)
                {
                    // one episode per awaited effect: its polls, and how it ended
                    trace::CheckRecord record;
                    record.kind = "Await";
                    record.query = state::bindQuery(query, bindings);
                    record.start = trace::Clock::now();
                    record.polls = 0;
                    while (true)
                    {
                        ++record.polls;
                        try
                        {
                            record.result = host_.store.ask(record.query);
                        }
                        catch (const std::exception &e)
                        {
                            record.end = trace::Clock::now();
                            record.error = e.what();
                            checks_.push_back(std::move(record));
                            throw;
                        }
                        if (record.result)
                            break;
                        if (timing::Steady::now() >= deadline)
                        {
                            record.end = trace::Clock::now();
                            record.evidence = evidence();
                            checks_.push_back(std::move(record));
                            stop(CallStatus::TimedOut, "an effect of " + phase + " did not show in the store within " +
                                                           std::to_string(spec_.await_timeout.count()) + " ms");
                        }
                        timing::sleepFor(spec_.poll_interval);
                    }
                    record.end = trace::Clock::now();
                    checks_.push_back(std::move(record));
                }
                if (!effects.awaits.empty())
                    step(phase + " observed");
            }

            void apply(const std::string &phase, const EffectPhase &effects)
            {
                write(phase, effects);
                await(phase, effects);
            }

            nlohmann::json readSubjects()
            {
                nlohmann::json subjects = nlohmann::json::array();
                for (const auto &spec : spec_.subjects)
                {
                    nlohmann::json subject = {{"id", spec.id.value}, {"state", nlohmann::json::object()}};
                    if (!spec.value.is_null())
                        subject["value"] = spec.value;
                    if (!spec.state_query.empty())
                    {
                        auto &state = subject["state"];
                        for (const auto &row : host_.store.select(state::bindQuery(spec.state_query, bindings_)))
                        {
                            const auto property = row.find("property");
                            const auto value = row.find("value");
                            if (property == row.end() || value == row.end())
                                continue;
                            auto &slot = state[property->second.value];
                            const auto v = value->second.json();
                            if (slot.is_null())
                                slot = v;
                            else
                            {
                                if (!slot.is_array())
                                    slot = nlohmann::json::array({slot}); // set-valued: every member
                                slot.push_back(v);
                            }
                        }
                    }
                    subjects.push_back(std::move(subject));
                }
                step("subjects");
                return subjects;
            }

            nlohmann::json subjects_;

            void inputs()
            {
                try
                {
                    result_.inputs = callInputs(*spec_.call, subjects_, spec_.parameters);
                }
                catch (const std::exception &e)
                {
                    stop(CallStatus::Failed, std::string("the SkillInvocation cannot be made: ") + e.what());
                }
                step("call");
            }

            void call()
            {
                if (isCancelled())
                    stop(CallStatus::Cancelled, "halted before the call was sent");
                result_.invocation = bindings_.at("invocation").value;
                if (host_.journal)
                {
                    // write-ahead: a call the journal cannot record is not made
                    JournalSent sent{result_.invocation, spec_.unit, host_.writer, spec_.capability,
                                     spec_.operation.submodel_id + "#" + idShortPath(spec_.operation.id_short_path), {}, result_.inputs};
                    for (const auto &subject : spec_.subjects)
                        sent.subjects.push_back(subject.id.value);
                    try
                    {
                        host_.journal->callSent(sent);
                    }
                    catch (const std::exception &e)
                    {
                        stop(CallStatus::Failed, std::string("the journal cannot record the call, so it is not made: ") + e.what());
                    }
                    step("journal sent");
                }
                result_.invoked = true;
                step("invoke");
                try
                {
                    result_.outputs = host_.invoker.invoke(spec_.operation, result_.inputs);
                }
                catch (const NoAnswerError &e)
                {
                    stop(CallStatus::Unanswered, std::string("the call got no answer, so what the resource did is not known; "
                                                             "to be confirmed once somebody has looked at it: ") + e.what());
                }
                catch (const InvokeError &e)
                {
                    stop(CallStatus::Failed, std::string("the call failed: ") + e.what());
                }
                step("answer");
            }
        };
    } // namespace

    const char *toString(CallStatus status)
    {
        switch (status)
        {
        case CallStatus::Succeeded:
            return "Succeeded";
        case CallStatus::PreconditionFailed:
            return "PreconditionFailed";
        case CallStatus::SkillFailed:
            return "SkillFailed";
        case CallStatus::TimedOut:
            return "TimedOut";
        case CallStatus::PostconditionFailed:
            return "PostconditionFailed";
        case CallStatus::Cancelled:
            return "Cancelled";
        case CallStatus::Unanswered:
            return "Unanswered";
        case CallStatus::Failed:
            return "Failed";
        }
        return "?";
    }

    CallResult runCall(const CallSpec &spec, CallHost host, const std::atomic<bool> *cancelled)
    {
        if (!spec.call)
        {
            CallResult result;
            result.message = spec.node + ": no SkillInvocation";
            return result;
        }
        auto result = Cycle(spec, host, cancelled).run();
        if (host.journal && result.invoked && !result.answered)
        {
            JournalAnswer answer{toString(result.status), result.outcome.value_or(""), result.error.value_or(""),
                                 result.status == CallStatus::Succeeded ? "" : result.message, result.outputs};
            try
            {
                if (result.status == CallStatus::Unanswered)
                {
                    host.journal->callUnanswered(result.invocation, result.message);
                    result.steps.push_back("journal unanswered");
                }
                else
                {
                    host.journal->callAnswered(result.invocation, answer);
                    result.steps.push_back("journal answered");
                }
            }
            catch (const std::exception &e)
            {
                // the call was made; only the record of its answer is missing, so it stays in question
                result.message += (result.message.empty() ? "" : "; ") + std::string("the journal did not record the answer: ") + e.what();
            }
        }
        return result;
    }

    AsyncCall::AsyncCall(CallSpec spec, CallHost host) : shared_(std::make_shared<Shared>())
    {
        if (host.open)
            host.open->begin(spec);
        const auto task = spec.task, unit = spec.unit;
        try
        {
            thread_ = std::thread([shared = shared_, spec = std::move(spec), host, working = timing::Working()]() mutable
                              {
            auto result = runCall(spec, host, &shared->cancelled);
            if (host.open)
                host.open->end(spec, result); // before the tree can read the result: a unit it fails is asked about at once
            std::function<void(const CallResult &)> after;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->result = result;
                after = std::move(shared->after);
            }
            if (after)
                after(result);
            working.done(); }); // the result is there before time goes on
        }
        catch (...)
        {
            if (host.open)
                host.open->drop(task, unit); // no thread, so nothing is sent
            throw;
        }
    }

    AsyncCall::~AsyncCall()
    {
        halt();
    }

    std::optional<CallResult> AsyncCall::poll()
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        if (!shared_->result)
            return std::nullopt;
        if (thread_.joinable())
            thread_.join();
        return shared_->result;
    }

    void AsyncCall::halt(std::function<void(const CallResult &)> after)
    {
        std::optional<CallResult> ended;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->cancelled.exchange(true))
                return;
            if (shared_->result)
                ended = shared_->result; // it ended between two ticks, unread
            else
                shared_->after = std::move(after);
        }
        if (thread_.joinable())
            thread_.detach(); // it finishes on its own; the shared state outlives this object
        if (ended && after)
            after(*ended);
    }
}