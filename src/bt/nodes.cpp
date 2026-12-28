#include "bt/nodes.h"

#include "bt/bt_log.h"
#include "timing.h"
#include "utils.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <set>
#include <sstream>

namespace bt_nodes
{
    namespace
    {
        std::string trim(const std::string &text)
        {
            const auto first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
                return "";
            const auto last = text.find_last_not_of(" \t\r\n");
            return text.substr(first, last - first + 1);
        }

        template <typename T>
        std::string required(const T &node, const char *port)
        {
            auto value = node.template getInput<std::string>(port);
            if (!value)
                throw BT::RuntimeError(node.name() + ": no " + port + ": " + value.error());
            return value.value();
        }

        /// A port that may be empty: "" when the tree gives it so (a template's port with nothing to check).
        template <typename T>
        bool givenEmpty(const T &node, const char *port)
        {
            auto value = node.template getInput<std::string>(port);
            return value && value.value().empty();
        }

        bool isKey(const std::string &text)
        {
            if (text.size() < 3 || text.front() != '{' || text.back() != '}')
                return false;
            for (size_t i = 1; i + 1 < text.size(); ++i)
                if (!(std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' || text[i] == '@' || text[i] == '.'))
                    return false;
            return true;
        }

        /// A JSON port: as written on the node (getInput would read an object's braces as the name of a blackboard
        /// entry), or, written as `{key}`, what the blackboard holds under the key (a template's port). Null: none.
        nlohmann::json jsonPort(const BT::TreeNode &node, const std::string &port)
        {
            const auto &ports = node.config().input_ports;
            const auto given = ports.find(port);
            if (given == ports.end() || given->second.empty())
                return nullptr;
            std::string text = given->second;
            if (isKey(text))
            {
                auto value = node.getInput<std::string>(port);
                if (!value)
                    throw BT::RuntimeError(node.name() + ": no " + port + ": " + value.error());
                text = value.value();
            }
            if (text.empty())
                return nullptr;
            auto json = nlohmann::json::parse(text, nullptr, false);
            if (json.is_discarded())
                throw BT::RuntimeError(node.name() + ": " + port + " is not JSON");
            return json;
        }

        state::Bindings bindingsOf(const BT::TreeNode &node)
        {
            auto text = node.getInput<std::string>("bindings");
            return resolveBindings(text ? text.value() : "", *node.config().blackboard);
        }

        std::string utcNow()
        {
            const std::time_t t = std::chrono::system_clock::to_time_t(timing::Clock::now());
            std::tm tm{};
            gmtime_r(&t, &tm);
            std::ostringstream out;
            out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
            return out.str();
        }

        void putJson(BT::Blackboard &blackboard, const std::string &key, const nlohmann::json &value)
        {
            if (value.is_boolean())
                blackboard.set(key, value.get<bool>());
            else if (value.is_number())
                blackboard.set(key, value.get<double>());
            else if (value.is_string())
                blackboard.set(key, value.get<std::string>());
            else
                blackboard.set(key, value.dump());
        }

        void putOnBlackboard(BT::Blackboard &blackboard, const std::string &key, const state::Term &term)
        {
            const auto value = term.json();
            if (value.is_boolean())
                blackboard.set(key, value.get<bool>());
            else if (value.is_number())
                blackboard.set(key, value.get<double>());
            else
                blackboard.set(key, value.get<std::string>());
        }
    } // namespace

    std::shared_ptr<trace::TaskTrace> taskTrace(const BT::TreeNode &node)
    {
        auto entry = node.config().blackboard->getAnyLocked(TRACE_KEY);
        if (!entry || entry->empty())
            return nullptr;
        try
        {
            return entry->cast<std::shared_ptr<trace::TaskTrace>>();
        }
        catch (const std::exception &)
        {
            return nullptr;
        }
    }

    std::string traceSpan(const BT::TreeNode &node)
    {
        auto entry = node.config().blackboard->getAnyLocked(TRACE_SPAN_KEY);
        if (!entry || entry->empty())
            return {};
        try
        {
            return entry->cast<std::string>();
        }
        catch (const std::exception &)
        {
            return {};
        }
    }

    namespace
    {
        nlohmann::json evidenceOf(NodeContext &context, const state::Bindings &bindings)
        {
            if (!context.store || !context.tracer || !context.tracer->enabled())
                return nullptr; // nowhere to record it: not worth asking the store
            return trace::collectEvidence(*context.store, context.state_graph, bindings);
        }

        std::string checkKind(const BT::TreeNode &node, const char *fallback)
        {
            if (auto given = node.getInput<std::string>("check"); given && !given.value().empty())
                return given.value();
            static const std::set<std::string> kinds{"Pre", "Invariant", "Post", "Guard", "Until"};
            return kinds.count(node.name()) ? node.name() : fallback;
        }
    }

    state::Bindings resolveBindings(const std::string &text, const BT::Blackboard &blackboard)
    {
        state::Bindings bindings;
        size_t start = 0;
        while (start <= text.size())
        {
            const size_t end = std::min(text.find(';', start), text.size());
            const std::string pair = trim(text.substr(start, end - start));
            start = end + 1;
            if (pair.empty())
                continue;
            const auto eq = pair.find('=');
            if (eq == std::string::npos)
                throw BT::RuntimeError("a binding without '=': " + pair);
            const std::string name = trim(pair.substr(0, eq));
            const std::string value = trim(pair.substr(eq + 1));
            state::Term term = state::Term::iri(value);
            if (value.size() > 2 && value.front() == '{' && value.back() == '}')
            {
                const std::string key = value.substr(1, value.size() - 2);
                auto entry = blackboard.getAnyLocked(key);
                if (!entry || entry->empty())
                    throw BT::RuntimeError("the blackboard has no " + key + " for $" + name);
                // a number or a boolean (a call's output) binds as a literal; text as an IRI (a unit, a subject)
                if (entry->isType<bool>())
                    term = state::Term::literal(entry->cast<bool>());
                else if (entry->isNumber())
                    term = state::Term::literal(entry->cast<double>());
                else
                    term = state::Term::iri(entry->cast<std::string>());
            }
            if (!bindings.emplace(name, term).second)
                throw BT::RuntimeError("$" + name + " is bound twice");
        }
        return bindings;
    }

    // ── MintUnit ─────────────────────────────────────────────────────

    MintUnit::MintUnit(const std::string &name, const BT::NodeConfig &config) : BT::SyncActionNode(name, config) {}

    BT::PortsList MintUnit::providedPorts() { return {BT::OutputPort<std::string>("unit")}; }

    BT::NodeStatus MintUnit::tick()
    {
        const std::string unit = "urn:uuid:" + bt_utils::generateUuid();
        setOutput("unit", unit);
        BT_LOG_INFO(name() << ": minted " << unit);
        return BT::NodeStatus::SUCCESS;
    }

    // ── Predicate ────────────────────────────────────────────────────

    Predicate::Predicate(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::ConditionNode(name, config), context_(context) {}

    BT::PortsList Predicate::providedPorts()
    {
        return {BT::InputPort<std::string>("query"), BT::InputPort<std::string>("bindings"),
                BT::InputPort<std::string>("check", "", "the check's kind in the trace")};
    }

    BT::NodeStatus Predicate::tick()
    {
        // a re-evaluation within a second of the last one belongs to the same episode (a monitor ticked by a
        // ReactiveSequence); a later one starts a new episode, recorded whatever its result
        const auto now = trace::Clock::now();
        if (last_ && now - last_time_ > EPISODE_GAP)
        {
            last_.reset();
            polls_ = 0;
        }
        last_time_ = now;
        if (givenEmpty(*this, "query"))
            return BT::NodeStatus::SUCCESS; // nothing to check (a template's leaf without this condition)
        auto trace = context_.tracer ? taskTrace(*this) : nullptr;
        trace::CheckRecord record;
        record.start = trace::Clock::now();
        bool holds = false;
        state::Bindings bindings;
        try
        {
            bindings = bindingsOf(*this);
            record.query = state::bindQuery(required(*this, "query"), bindings);
            holds = context_.store->ask(record.query);
        }
        catch (const BT::RuntimeError &)
        {
            throw; // the tree is wrong: stop
        }
        catch (const std::exception &e)
        {
            BT_LOG_WARN(name() << ": " << e.what());
            record.error = e.what();
        }
        ++polls_;
        if (trace && (!last_ || *last_ != holds || !record.error.empty()))
        {
            record.end = trace::Clock::now();
            record.kind = checkKind(*this, "Condition");
            record.result = holds;
            record.polls = polls_;
            if (!holds && record.error.empty())
                record.evidence = evidenceOf(context_, bindings);
            trace->check(traceSpan(*this), record);
            polls_ = 0;
        }
        last_ = holds;
        return holds ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE;
    }

    // ── Bind ─────────────────────────────────────────────────────────

    Bind::Bind(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::SyncActionNode(name, config), context_(context) {}

    BT::PortsList Bind::providedPorts()
    {
        return {BT::InputPort<std::string>("query"), BT::InputPort<std::string>("bindings")};
    }

    BT::NodeStatus Bind::tick()
    {
        try
        {
            const auto rows = context_.store->select(state::bindQuery(required(*this, "query"), bindingsOf(*this)));
            if (rows.empty())
                return BT::NodeStatus::FAILURE;
            for (const auto &[column, term] : rows.front())
                putOnBlackboard(*config().blackboard, column, term);
            return BT::NodeStatus::SUCCESS;
        }
        catch (const BT::RuntimeError &)
        {
            throw;
        }
        catch (const std::exception &e)
        {
            BT_LOG_WARN(name() << ": " << e.what());
            return BT::NodeStatus::FAILURE;
        }
    }

    // ── Update ───────────────────────────────────────────────────────

    Update::Update(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::SyncActionNode(name, config), context_(context) {}

    BT::PortsList Update::providedPorts()
    {
        return {BT::InputPort<std::string>("update"), BT::InputPort<std::string>("bindings")};
    }

    BT::NodeStatus Update::tick()
    {
        if (givenEmpty(*this, "update"))
            return BT::NodeStatus::SUCCESS; // nothing to write (a template's leaf without these effects); settles nothing
        try
        {
            auto bindings = bindingsOf(*this);
            // the provenance an effect set writes with its values (spec 13): who wrote it, and when
            bindings.emplace("writer", state::Term::literal(context_.writer));
            bindings.emplace("time", state::Term{state::Term::Kind::Literal, utcNow(),
                                                 "http://www.w3.org/2001/XMLSchema#dateTime", ""});
            std::string update = state::bindQuery(required(*this, "update"), bindings);
            // the unit's answered calls are settled by its next write, in the same request (one transaction)
            if (context_.journal)
                if (auto unit = config().blackboard->getAnyLocked("unit"); unit && !unit->empty())
                    update += " ;\n" + context_.journal->settle(unit->cast<std::string>());
            context_.store->update(update);
            return BT::NodeStatus::SUCCESS;
        }
        catch (const BT::RuntimeError &)
        {
            throw;
        }
        catch (const std::exception &e)
        {
            BT_LOG_WARN(name() << ": " << e.what());
            return BT::NodeStatus::FAILURE;
        }
    }

    namespace
    {
        /// A flag of the task's blackboard, none where it is not set yet.
        std::optional<std::string> flagOf(const BT::TreeNode &node, const std::string &key)
        {
            auto entry = node.config().blackboard->getAnyLocked(key);
            if (!entry || entry->empty())
                return std::nullopt;
            return entry->cast<std::string>();
        }

        /// The parts of a ';'-separated list.
        std::vector<std::string> partsOf(const std::string &list)
        {
            std::vector<std::string> found;
            std::string part;
            std::istringstream in(list);
            while (std::getline(in, part, ';'))
                if (!part.empty())
                    found.push_back(part);
            return found;
        }
    }

    // ── AwaitQuery ───────────────────────────────────────────────────

    AwaitQuery::AwaitQuery(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::StatefulActionNode(name, config), context_(context) {}

    BT::PortsList AwaitQuery::providedPorts()
    {
        return {BT::InputPort<std::string>("query", "", "an ASK; empty: nothing to await"),
                BT::InputPort<std::string>("queries", "", "ASKs, a JSON array, awaited in turn after query"),
                BT::InputPort<std::string>("bindings"),
                BT::InputPort<unsigned>("timeout_ms", 30000, "how long to wait, for all of them"),
                BT::InputPort<unsigned>("poll_ms", 50, "how often to ask"),
                BT::InputPort<std::string>("until", "", "done flags, ';'-separated: once all are set, what does not hold fails"),
                BT::InputPort<std::string>("phase", "await", "the phase in the trace: await, or cond-wait"),
                BT::InputPort<std::string>("check", "", "the check's kind in the trace (Await)")};
    }

    void AwaitQuery::traced(bool result, bool halted)
    {
        if (!context_.tracer)
            return;
        auto trace = taskTrace(*this);
        if (!trace)
            return;
        trace->waitsNoMore(traceSpan(*this));
        record_.end = trace::Clock::now();
        record_.result = result;
        record_.kind = checkKind(*this, "Await");
        if (!result && !halted)
            record_.evidence = evidenceOf(context_, bindings_);
        std::string phase = "await";
        if (auto given = getInput<std::string>("phase"); given && !given.value().empty())
            phase = given.value();
        std::map<std::string, trace::Field> fields;
        if (halted)
            fields["halted"] = true;
        const auto span = traceSpan(*this);
        trace->phase(span, {phase, record_.start, record_.end}, std::move(fields));
        trace->check(span, record_);
    }

    void AwaitQuery::waiting()
    {
        auto trace = context_.tracer ? taskTrace(*this) : nullptr;
        if (!trace)
            return;
        trace::TaskTrace::Waiting now;
        now.since = record_.start;
        now.check = checkKind(*this, "Await");
        now.query = query_;
        for (const auto &[_, term] : bindings_)
            if (term.kind == state::Term::Kind::Iri)
                now.subjects.push_back(term.value);
        trace->waits(traceSpan(*this), std::move(now));
    }

    void AwaitQuery::onHalted() { traced(false, true); }

    BT::NodeStatus AwaitQuery::onStart()
    {
        queries_.clear();
        index_ = 0;
        std::vector<std::string> given;
        if (auto query = getInput<std::string>("query"); query && !query.value().empty())
            given.push_back(query.value());
        if (const auto list = jsonPort(*this, "queries"); !list.is_null())
        {
            if (!list.is_array())
                throw BT::RuntimeError(name() + ": queries is not a JSON array");
            for (const auto &query : list)
                given.push_back(query.get<std::string>());
        }
        if (given.empty())
            return BT::NodeStatus::SUCCESS; // nothing to await
        bindings_ = bindingsOf(*this);
        for (const auto &query : given)
            queries_.push_back(state::bindQuery(query, bindings_));
        query_ = queries_.front();
        record_ = {};
        record_.query = query_;
        record_.polls = 0;
        record_.start = trace::Clock::now();
        const auto now = timing::Steady::now();
        deadline_ = now + std::chrono::milliseconds(getInput<unsigned>("timeout_ms").value_or(30000));
        poll_ = std::chrono::milliseconds(getInput<unsigned>("poll_ms").value_or(50));
        next_poll_ = now;
        return poll();
    }

    BT::NodeStatus AwaitQuery::onRunning() { return poll(); }

    BT::NodeStatus AwaitQuery::poll()
    {
        const auto now = timing::Steady::now();
        const auto flags = partsOf(getInput<std::string>("until").value_or(""));
        // read before the store is asked: what the last of them brought about is in it then
        const bool over = !flags.empty() && std::all_of(flags.begin(), flags.end(), [this](const auto &key)
                                                        { return flagOf(*this, key).has_value(); });
        if (over || now >= next_poll_)
        {
            next_poll_ = now + poll_;
            ++record_.polls;
            try
            {
                if (context_.store->ask(query_))
                {
                    record_.error.clear();
                    traced(true);
                    if (++index_ == queries_.size())
                        return BT::NodeStatus::SUCCESS;
                    // the next one, at once: its own episode
                    query_ = queries_[index_];
                    record_ = {};
                    record_.query = query_;
                    record_.polls = 0;
                    record_.start = trace::Clock::now();
                    next_poll_ = now;
                    return BT::NodeStatus::RUNNING;
                }
                record_.error.clear();
            }
            catch (const std::exception &e)
            {
                BT_LOG_WARN(name() << ": " << e.what()); // the store may come back before the deadline
                record_.error = e.what();
            }
            if (record_.polls == 1)
                waiting();
        }
        if (now >= deadline_ || (over && record_.error.empty()))
        {
            BT_LOG_WARN(name() << ": the store did not show it in time");
            traced(false);
            return BT::NodeStatus::FAILURE;
        }
        return BT::NodeStatus::RUNNING;
    }

    // ── Pause ────────────────────────────────────────────────────────

    Pause::Pause(const std::string &name, const BT::NodeConfig &config) : BT::StatefulActionNode(name, config) {}

    BT::PortsList Pause::providedPorts() { return {BT::InputPort<unsigned>("msec", "how long")}; }

    BT::NodeStatus Pause::onStart()
    {
        const auto msec = getInput<unsigned>("msec");
        if (!msec)
            throw BT::RuntimeError(name() + ": no msec: " + msec.error());
        until_ = timing::Steady::now() + std::chrono::milliseconds(msec.value());
        return onRunning();
    }

    BT::NodeStatus Pause::onRunning()
    {
        return timing::Steady::now() >= until_ ? BT::NodeStatus::SUCCESS : BT::NodeStatus::RUNNING;
    }

    // ── Skill ────────────────────────────────────────────────────────

    Skill::Skill(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::StatefulActionNode(name, config), context_(context) {}

    BT::PortsList Skill::providedPorts()
    {
        return {BT::InputPort<std::string>("capability"), BT::InputPort<std::string>("subjects"),
                BT::InputPort<std::string>("call"),
                BT::InputPort<std::string>("parameters", "", "the inputs the plan gives, a JSON object by idShort"),
                BT::InputPort<std::string>("results", "", "a prefix: the answer's outputs and the invocation onto the blackboard"),
                BT::InputPort<std::string>("outcomes", "", "the End effects by outcome, JSON: {outcome: {update, awaits, bindings}}; "
                                                           "\"\" without a OneOf. Written by the call, so a halt after it is sent cannot lose them"),
                BT::OutputPort<std::string>("outcome"), BT::OutputPort<std::string>("error")};
    }

    void Skill::prepare()
    {
        if (capability_)
            return;
        const auto keys = nlohmann::json::parse(required(*this, "capability"), nullptr, false);
        if (keys.is_discarded())
            throw BT::RuntimeError(name() + ": capability is not a JSON reference");
        std::shared_ptr<const exec::ResolvedCapability> resolved;
        try
        {
            resolved = context_.capabilities->capability(keys);
        }
        catch (const std::exception &e)
        {
            throw BT::RuntimeError(name() + ": " + e.what());
        }
        if (auto hash = getInput<std::string>("call"); hash && !hash.value().empty() && hash.value() != resolved->call_hash)
            throw BT::RuntimeError(name() + ": the SkillInvocation of " + resolved->container +
                                   " is not the one the plan was made with (" + resolved->call_hash + ")");

        const auto list = nlohmann::json::parse(required(*this, "subjects"), nullptr, false);
        if (!list.is_array())
            throw BT::RuntimeError(name() + ": subjects is not a JSON array");
        if (list.size() != resolved->subjects.size())
            throw BT::RuntimeError(name() + ": " + resolved->container + " has " +
                                   std::to_string(resolved->subjects.size()) + " subjects, the node binds " +
                                   std::to_string(list.size()));
        std::vector<SubjectBinding> subjects;
        for (const auto &item : list)
        {
            SubjectBinding binding;
            binding.iri = item.value("id", "");
            binding.key = item.value("key", "");
            if (binding.iri.empty() == binding.key.empty())
                throw BT::RuntimeError(name() + ": each subject needs exactly one of id and key: " + item.dump());
            if (item.contains("value"))
                binding.value = item["value"];
            else if (item.contains("element"))
            {
                try
                {
                    binding.value = context_.capabilities->elementValue(item["element"]);
                }
                catch (const std::exception &e)
                {
                    throw BT::RuntimeError(name() + ": " + e.what());
                }
            }
            subjects.push_back(std::move(binding));
        }
        // The End effects by outcome: {outcome: effects}, or [{outcome, ...effects}] (a template's port takes no
        // JSON object: BT.CPP reads a value in braces as a blackboard entry)
        std::map<std::string, Ending> endings;
        if (auto json = jsonPort(*this, "outcomes"); !json.is_null())
        {
            if (json.is_array())
            {
                nlohmann::json by = nlohmann::json::object();
                for (const auto &item : json)
                {
                    if (!item.is_object())
                        throw BT::RuntimeError(name() + ": an item of outcomes is not a JSON object");
                    const std::string outcome = item.value("outcome", "");
                    if (by.contains(outcome))
                        throw BT::RuntimeError(name() + ": the outcome '" + outcome + "' is given twice");
                    by[outcome] = item;
                }
                json = std::move(by);
            }
            if (!json.is_object())
                throw BT::RuntimeError(name() + ": outcomes is not JSON object or array");
            for (const auto &[outcome, effects] : json.items())
            {
                const bool declared = resolved->outcomes.empty()
                                          ? outcome.empty()
                                          : std::find(resolved->outcomes.begin(), resolved->outcomes.end(), outcome) !=
                                                resolved->outcomes.end();
                if (!declared)
                    throw BT::RuntimeError(name() + ": " + resolved->container + " has no outcome '" + outcome + "'");
                if (!effects.is_object())
                    throw BT::RuntimeError(name() + ": the End effects of '" + outcome + "' are not a JSON object");
                Ending ending;
                ending.update = effects.value("update", "");
                ending.awaits = effects.value("awaits", std::vector<std::string>{});
                ending.bindings = effects.value("bindings", "");
                endings.emplace(outcome, std::move(ending));
            }
        }
        subjects_ = std::move(subjects);
        endings_ = std::move(endings);
        capability_ = std::move(resolved);
    }

    exec::EffectPhase Skill::ending(const Ending &given) const
    {
        // A binding to the node's results (`{<results>Weight}`) is an output of the answer; `{<results>invocation}`
        // is the call's own $invocation; any other is resolved now, as every node resolves its bindings.
        exec::EffectPhase phase;
        phase.update = given.update;
        phase.awaits = given.awaits;
        const std::string prefix = getInput<std::string>("results").value_or("");
        std::string before;
        size_t start = 0;
        while (start <= given.bindings.size())
        {
            const size_t end = std::min(given.bindings.find(';', start), given.bindings.size());
            const std::string pair = given.bindings.substr(start, end - start);
            start = end + 1;
            const auto eq = pair.find('=');
            if (eq == std::string::npos)
            {
                before += pair + ";";
                continue;
            }
            const std::string variable = trim(pair.substr(0, eq));
            const std::string value = trim(pair.substr(eq + 1));
            if (!prefix.empty() && value.size() > prefix.size() + 2 && value.front() == '{' && value.back() == '}' &&
                value.compare(1, prefix.size(), prefix) == 0)
            {
                const std::string output = value.substr(1 + prefix.size(), value.size() - 2 - prefix.size());
                if (output == "invocation")
                {
                    if (variable != "invocation")
                        throw BT::RuntimeError(name() + ": the call's invocation can only be bound as $invocation");
                    continue;
                }
                phase.outputs[variable] = output;
                continue;
            }
            before += pair + ";";
        }
        phase.bindings = resolveBindings(before, *config().blackboard);
        return phase;
    }

    BT::NodeStatus Skill::onStart()
    {
        prepare();
        exec::CallSpec spec;
        spec.node = name();
        spec.capability = capability_->container;
        if (auto unit = config().blackboard->getAnyLocked("unit"); unit && !unit->empty())
            spec.unit = unit->cast<std::string>();
        if (auto task = config().blackboard->getAnyLocked("task"); task && !task->empty())
            spec.task = task->cast<std::string>();
        for (size_t i = 0; i < subjects_.size(); ++i)
        {
            const auto &binding = subjects_[i];
            std::string iri = binding.iri;
            if (!binding.key.empty())
            {
                auto entry = config().blackboard->getAnyLocked(binding.key);
                if (!entry || entry->empty())
                    throw BT::RuntimeError(name() + ": the blackboard has no " + binding.key);
                iri = entry->cast<std::string>();
            }
            const std::string var = "s" + std::to_string(i + 1);
            spec.subjects.push_back({var, state::Term::iri(iri), binding.value,
                                     "SELECT ?property ?value WHERE { GRAPH <" + context_.state_graph + "> { $" + var +
                                         " ?property ?value } }"});
        }
        spec.call = capability_->call;
        // The plan's inputs: {name: value}, or [{name, value}] (through a template's port)
        if (auto given = jsonPort(*this, "parameters"); !given.is_null())
        {
            if (given.is_array())
            {
                nlohmann::json by = nlohmann::json::object();
                for (const auto &item : given)
                {
                    if (!item.is_object() || !item.contains("name") || !item.contains("value"))
                        throw BT::RuntimeError(name() + ": an item of parameters is not {name, value}");
                    by[item.at("name").get<std::string>()] = item.at("value");
                }
                given = std::move(by);
            }
            if (!given.is_object())
                throw BT::RuntimeError(name() + ": parameters is not a JSON object or array");
            spec.parameters = std::move(given);
        }
        spec.operation = capability_->operation;
        if (capability_->outcomes.empty())
            spec.outcomes[""] = {};
        for (const auto &outcome : capability_->outcomes)
            spec.outcomes[outcome] = {};
        for (const auto &[outcome, given] : endings_)
            spec.outcomes[outcome] = ending(given);

        setOutput("outcome", std::string());
        setOutput("error", std::string());
        last_.reset();
        exec::CallHost host{*context_.store, *context_.invoker, context_.writer, context_.journal, {}, context_.open_calls};
        if (context_.tracer && context_.tracer->enabled())
            host.evidence = [store = context_.store, graph = context_.state_graph](const state::Bindings &bindings)
            { return trace::collectEvidence(*store, graph, bindings); };
        span_.reset();
        if (auto trace = context_.tracer ? taskTrace(*this) : nullptr)
            span_ = trace->nodeSpan(traceSpan(*this));
        call_ = std::make_unique<exec::AsyncCall>(std::move(spec), std::move(host));
        return BT::NodeStatus::RUNNING;
    }

    void Skill::traced(const exec::CallResult &result)
    {
        if (!context_.tracer)
            return;
        auto trace = taskTrace(*this);
        if (!trace)
            return;
        const std::string container = capability_ ? capability_->container : "";
        const auto span = traceSpan(*this);
        trace->nodeCapability(span, trace::shortName(container));
        for (auto &[key, value] : callFields(result, container))
            trace->nodeField(span, key, std::move(value));
        for (const auto &phase : result.phases)
        {
            std::map<std::string, trace::Field> fields;
            if (phase.phase == "invoke" && !result.invocation.empty())
                fields["invocation"] = result.invocation;
            trace->phase(span, phase, std::move(fields));
        }
        for (const auto &check : result.checks)
            trace->check(span, check);
    }

    std::map<std::string, trace::Field> Skill::callFields(const exec::CallResult &result, const std::string &container)
    {
        std::map<std::string, trace::Field> fields;
        if (!container.empty())
            fields["capability_path"] = container;
        fields["call_status"] = std::string(exec::toString(result.status));
        if (result.outcome)
            fields["outcome"] = *result.outcome;
        if (result.error)
            fields["error"] = *result.error;
        if (!result.invocation.empty())
            fields["invocation"] = result.invocation;
        // what was asked of the resource and what it answered, as sent (traceability, learned durations): JSON strings,
        // since one field's type is fixed per measurement and inputs differ per capability
        if (result.invoked && !result.inputs.is_null())
            fields["inputs"] = result.inputs.dump();
        if (!result.outputs.is_null())
            fields["outputs"] = result.outputs.dump();
        if (result.invoked && !result.subjects.is_null() && !result.subjects.empty())
            fields["subjects"] = result.subjects.dump();
        if (result.status != exec::CallStatus::Succeeded && !result.message.empty())
            fields["message"] = result.message;
        return fields;
    }

    BT::NodeStatus Skill::onRunning()
    {
        auto result = call_->poll();
        if (!result)
            return BT::NodeStatus::RUNNING;
        call_.reset();
        last_ = std::move(result);
        traced(*last_);
        if (auto prefix = getInput<std::string>("results"); prefix && !prefix.value().empty() && last_->invoked)
        {
            auto &blackboard = *config().blackboard;
            if (last_->outputs.is_object())
                for (const auto &[variable, value] : last_->outputs.items())
                    putJson(blackboard, prefix.value() + variable, value);
            blackboard.set(prefix.value() + "invocation", last_->invocation);
        }
        setOutput("outcome", last_->outcome.value_or(""));
        setOutput("error", last_->error.value_or(""));
        if (last_->status == exec::CallStatus::Succeeded)
        {
            BT_LOG_INFO(name() << ": " << (last_->outcome ? *last_->outcome : std::string("done")));
            return BT::NodeStatus::SUCCESS;
        }
        BT_LOG_WARN(name() << ": " << exec::toString(last_->status) << ": " << last_->message);
        return BT::NodeStatus::FAILURE;
    }

    void Skill::onHalted()
    {
        if (!call_)
            return;
        std::function<void(const exec::CallResult &)> after;
        if (context_.tracer && span_)
            // the node's span has ended (halted): what the call did after, on the call's thread, under it
            after = [tracer = context_.tracer, span = *span_, container = capability_ ? capability_->container : ""](
                        const exec::CallResult &result)
            {
                if (!result.invoked)
                    return; // not sent: nothing happened after the halt
                trace::TaskTrace::late(*tracer, span, callFields(result, container), result.phases, result.checks);
            };
        call_->halt(std::move(after));
        call_.reset();
        span_.reset();
    }

    // ── WaitTurn ─────────────────────────────────────────────────────

    WaitTurn::WaitTurn(const std::string &name, const BT::NodeConfig &config) : BT::DecoratorNode(name, config) {}

    BT::PortsList WaitTurn::providedPorts()
    {
        return {BT::InputPort<std::string>("resource", "the instance occupied: its IRI, or {key}"),
                BT::InputPort<std::string>("task", "{task}", "the task whose turn it waits for"),
                BT::InputPort<std::string>("coming", "", "true: the task is on its way there still, the next one's turn comes once it is there")};
    }

    BT::NodeStatus WaitTurn::tick()
    {
        if (!passed_)
        {
            std::shared_ptr<TurnLedger> ledger;
            if (auto entry = config().blackboard->getAnyLocked(std::string("@") + TURNS_KEY); entry && !entry->empty())
                ledger = entry->cast<std::shared_ptr<TurnLedger>>();
            const std::string resource = required(*this, "resource");
            const std::string task = required(*this, "task");
            if (ledger && !ledger->mayOccupy(resource, task))
            {
                if (!waited_)
                {
                    waited_ = true;
                    since_ = trace::Clock::now();
                }
                waited_for_ = ledger->next(resource);
                if (auto trace = taskTrace(*this))
                {
                    trace::TaskTrace::Waiting now;
                    now.what = trace::TaskTrace::Waiting::For::Turn;
                    now.since = since_;
                    now.resource = resource;
                    now.task = waited_for_;
                    trace->waits(traceSpan(*this), std::move(now));
                }
                return BT::NodeStatus::RUNNING;
            }
            passed_ = true;
            if (ledger)
                ledger->passes(resource, task);
            if (waited_)
                if (auto trace = taskTrace(*this))
                {
                    trace->waitsNoMore(traceSpan(*this));
                    trace->phase(traceSpan(*this), {"ready-wait", since_, trace::Clock::now()}, {{"waited_for", waited_for_}});
                }
        }
        const auto status = child()->executeTick();
        if (BT::isStatusCompleted(status))
        {
            if (status == BT::NodeStatus::SUCCESS)
                if (auto entry = config().blackboard->getAnyLocked(std::string("@") + TURNS_KEY); entry && !entry->empty())
                    entry->cast<std::shared_ptr<TurnLedger>>()->taken(required(*this, "resource"), required(*this, "task"),
                                                                              getInput<std::string>("coming").value_or("") == "true");
            passed_ = waited_ = false;
            resetChild();
        }
        return status;
    }

    void WaitTurn::halt()
    {
        passed_ = waited_ = false;
        BT::DecoratorNode::halt();
    }

    // ── Hold, LetGo ──────────────────────────────────────────────────

    namespace
    {
        std::shared_ptr<TurnLedger> ledgerOf(const BT::TreeNode &node)
        {
            if (auto entry = node.config().blackboard->getAnyLocked(std::string("@") + TURNS_KEY); entry && !entry->empty())
                return entry->cast<std::shared_ptr<TurnLedger>>();
            return nullptr;
        }
    }

    Hold::Hold(const std::string &name, const BT::NodeConfig &config) : BT::StatefulActionNode(name, config) {}

    BT::PortsList Hold::providedPorts()
    {
        return {BT::InputPort<std::string>("resource", "the instance it is to have: its IRI, or {key}"),
                BT::InputPort<std::string>("task", "{task}", "the task"),
                BT::InputPort<unsigned>("timeout_ms", 900000, "how long another may still have it"),
                BT::BidirectionalPort("held", "true where another task had it")};
    }

    BT::NodeStatus Hold::onStart()
    {
        for_.clear();
        since_ = trace::Clock::now();
        deadline_ = timing::Steady::now() + std::chrono::milliseconds(getInput<unsigned>("timeout_ms").value_or(900000));
        return onRunning();
    }

    BT::NodeStatus Hold::onRunning()
    {
        const auto ledger = ledgerOf(*this);
        const std::string resource = required(*this, "resource"), task = required(*this, "task");
        if (!ledger || ledger->hold(resource, task))
        {
            waited(false);
            return BT::NodeStatus::SUCCESS;
        }
        if (const auto holder = ledger->holder(resource); holder != for_)
        {
            if (for_.empty())
                setOutput("held", true); // as the store's answer of `approach` is kept
            for_ = holder;
            if (auto trace = taskTrace(*this))
            {
                trace::TaskTrace::Waiting now;
                now.what = trace::TaskTrace::Waiting::For::Turn;
                now.since = since_;
                now.resource = resource;
                now.task = for_;
                trace->waits(traceSpan(*this), std::move(now));
            }
        }
        if (timing::Steady::now() < deadline_)
            return BT::NodeStatus::RUNNING;
        BT_LOG_WARN(name() << ": " << for_ << " has " << resource << " still");
        waited(false);
        return BT::NodeStatus::FAILURE;
    }

    void Hold::onHalted() { waited(true); }

    void Hold::waited(bool halted)
    {
        if (for_.empty())
            return;
        if (auto trace = taskTrace(*this))
        {
            std::map<std::string, trace::Field> fields{{"waited_for", for_}};
            if (halted)
                fields["halted"] = true;
            trace->waitsNoMore(traceSpan(*this));
            trace->phase(traceSpan(*this), {"cond-wait", since_, trace::Clock::now()}, std::move(fields));
        }
    }

    LetGo::LetGo(const std::string &name, const BT::NodeConfig &config) : BT::SyncActionNode(name, config) {}

    BT::PortsList LetGo::providedPorts()
    {
        return {BT::InputPort<std::string>("resource", "the instance it has: its IRI, or {key}"),
                BT::InputPort<std::string>("task", "{task}", "the task")};
    }

    BT::NodeStatus LetGo::tick()
    {
        if (const auto ledger = ledgerOf(*this))
            ledger->free(required(*this, "resource"), required(*this, "task"));
        return BT::NodeStatus::SUCCESS;
    }

    // ── After ────────────────────────────────────────────────────────

    After::After(const std::string &name, const BT::NodeConfig &config) : BT::DecoratorNode(name, config) {}

    BT::PortsList After::providedPorts()
    {
        return {BT::InputPort<std::string>("after", "", "the done flags of the leaves before it, ';'-separated"),
                BT::InputPort<std::string>("when", "", "the guards: key=value, ';'-separated"),
                BT::InputPort<std::string>("join", "All", "All: it runs if no leaf before it was skipped and every guard holds; Any: if one guard holds"),
                BT::InputPort<std::string>("done", "its own done flag"),
                BT::InputPort<std::string>("begun", "", "its own begun flag, where another chain starts with it"),
                BT::InputPort<std::string>("turn", "false", "true: its leaf sets the begun flag, once its turn has come")};
    }

    BT::NodeStatus After::tick()
    {
        const auto &bb = config().blackboard;
        const std::string done = required(*this, "done");
        const auto begun = getInput<std::string>("begun").value_or("");
        if (!started_)
        {
            const auto join = getInput<std::string>("join").value_or("All");
            if (join != "All" && join != "Any")
                throw BT::RuntimeError(name() + ": its join is All or Any, not " + join);
            bool skip = false, one = false;
            for (const auto &key : partsOf(getInput<std::string>("after").value_or("")))
            {
                const auto flag = flagOf(*this, key);
                if (!flag)
                    return BT::NodeStatus::RUNNING;
                skip = skip || *flag == "skipped";
            }
            for (const auto &guard : partsOf(getInput<std::string>("when").value_or("")))
            {
                const auto eq = guard.find('=');
                const auto value = flagOf(*this, guard.substr(0, eq));
                const bool holds = value && *value == guard.substr(eq + 1);
                one = one || holds;
                skip = skip || !holds;
            }
            if (join == "Any" ? !one : skip)
            {
                bb->set(done, std::string("skipped"));
                if (!begun.empty())
                    bb->set(begun, std::string("skipped"));
                return BT::NodeStatus::SUCCESS;
            }
            started_ = true;
            if (!begun.empty() && getInput<std::string>("turn").value_or("false") != "true")
                bb->set(begun, std::string("ran"));
        }
        const auto status = child()->executeTick();
        if (BT::isStatusCompleted(status))
        {
            started_ = false;
            resetChild();
            if (status == BT::NodeStatus::SUCCESS)
            {
                bb->set(done, std::string("ran"));
                if (!begun.empty())
                    bb->set(begun, std::string("ran"));
            }
        }
        return status;
    }

    void After::halt()
    {
        started_ = false;
        BT::DecoratorNode::halt();
    }

    // ── EndsAfter ────────────────────────────────────────────────────

    EndsAfter::EndsAfter(const std::string &name, const BT::NodeConfig &config) : BT::DecoratorNode(name, config) {}

    BT::PortsList EndsAfter::providedPorts()
    {
        return {BT::InputPort<std::string>("firsts", "", "the done flags of the leaves it ends no earlier than, ';'-separated"),
                BT::InputPort<std::string>("held", "", "the flags of those saying \"true\" where their resource still served another task, ';'-separated"),
                BT::InputPort<std::string>("arrives_at", "", "the resources the task is at once this has ended, ';'-separated"),
                BT::InputPort<std::string>("task", "{task}", "the task")};
    }

    BT::NodeStatus EndsAfter::tick()
    {
        const auto met = [this]
        {
            const auto firsts = partsOf(getInput<std::string>("firsts").value_or(""));
            return std::all_of(firsts.begin(), firsts.end(), [this](const auto &key) { return flagOf(*this, key).has_value(); });
        };
        if (!started_)
        {
            started_ = true;
            ran_ = false;
            met_ = met();
            const auto held = partsOf(getInput<std::string>("held").value_or(""));
            ahead_ = std::any_of(held.begin(), held.end(), [this](const auto &key)
                                 {
                                     const auto flag = flagOf(*this, key).value_or("");
                                     return flag == "true" || flag == "1"; // a boolean of the store's is kept as a number
                                 });
            since_ = trace::Clock::now();
        }
        else if (!met_ && met())
        {
            met_ = true;
            if (auto trace = ahead_ ? taskTrace(*this) : nullptr)
                trace->nodeField(traceSpan(*this), "ahead_ms",
                                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                            trace::Clock::now() - since_)
                                                            .count()));
        }
        if (!ran_)
        {
            const auto status = child()->executeTick();
            if (!BT::isStatusCompleted(status))
                return status;
            resetChild();
            if (status != BT::NodeStatus::SUCCESS)
            {
                started_ = false;
                return status;
            }
            ran_ = true;
        }
        if (!met_)
            return BT::NodeStatus::RUNNING;
        started_ = false;
        if (const auto places = partsOf(getInput<std::string>("arrives_at").value_or("")); !places.empty())
            if (const auto ledger = ledgerOf(*this))
                for (const auto &place : places)
                    ledger->arrived(place, required(*this, "task"));
        return BT::NodeStatus::SUCCESS;
    }

    void EndsAfter::halt()
    {
        started_ = false;
        BT::DecoratorNode::halt();
    }

    // ── Step ─────────────────────────────────────────────────────────

    Step::Step(const std::string &name, const BT::NodeConfig &config) : BT::DecoratorNode(name, config) {}

    BT::PortsList Step::providedPorts()
    {
        return {BT::InputPort<std::string>("node", "", "the graph node's id (default: the Step's name)"),
                BT::InputPort<std::string>("capability", "", "the capability's short name"),
                BT::InputPort<std::string>("resource", "", "the resource it runs on"),
                BT::InputPort<std::string>("role", "", "the role the resource fills")};
    }

    BT::NodeStatus Step::tick()
    {
        if (status() == BT::NodeStatus::IDLE)
        {
            trace_ = taskTrace(*this);
            if (trace_)
            {
                const auto text = [this](const char *port)
                {
                    auto value = getInput<std::string>(port);
                    return value ? value.value() : std::string();
                };
                std::string node = text("node");
                span_ = trace_->beginNode({node.empty() ? name() : node, text("capability"), text("resource"), text("role")});
                config().blackboard->set(TRACE_SPAN_KEY, span_);
            }
        }
        const auto status = child_node_->executeTick();
        if (BT::isStatusCompleted(status))
        {
            ended(status == BT::NodeStatus::SUCCESS ? "succeeded" : "failed");
            resetChild();
        }
        return status;
    }

    void Step::ended(const std::string &status)
    {
        if (trace_)
        {
            trace_->endNode(span_, status);
            config().blackboard->set(TRACE_SPAN_KEY, std::string());
        }
        trace_.reset();
        span_.clear();
    }

    void Step::halt()
    {
        ended("halted");
        BT::DecoratorNode::halt();
    }

    void registerNodes(BT::BehaviorTreeFactory &factory, NodeContext &context)
    {
        factory.registerNodeType<Step>("Step");
        factory.registerNodeType<WaitTurn>("WaitTurn");
        factory.registerNodeType<Hold>("Hold");
        factory.registerNodeType<LetGo>("LetGo");
        factory.registerNodeType<EndsAfter>("EndsAfter");
        factory.registerNodeType<After>("After");
        factory.registerNodeType<MintUnit>("MintUnit");
        factory.registerNodeType<Pause>("Pause");
        factory.registerNodeType<Predicate>("Predicate", std::ref(context));
        factory.registerNodeType<Bind>("Bind", std::ref(context));
        factory.registerNodeType<Update>("Update", std::ref(context));
        factory.registerNodeType<AwaitQuery>("AwaitQuery", std::ref(context));
        factory.registerNodeType<Skill>("Skill", std::ref(context));
        factory.registerBehaviorTreeFromText(leafTemplates(context.state_graph));
    }
}
