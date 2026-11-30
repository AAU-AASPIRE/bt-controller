#include "bt/nodes.h"

#include "bt/bt_log.h"
#include "utils.h"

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

        state::Bindings bindingsOf(const BT::TreeNode &node)
        {
            auto text = node.getInput<std::string>("bindings");
            return resolveBindings(text ? text.value() : "", *node.config().blackboard);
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

    void CallRegistry::put(const std::string &id, exec::CallSpec spec)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        calls_[id] = std::move(spec);
    }

    std::optional<exec::CallSpec> CallRegistry::get(const std::string &id) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto found = calls_.find(id); found != calls_.end())
            return found->second;
        return std::nullopt;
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
            std::string iri = value;
            if (value.size() > 2 && value.front() == '{' && value.back() == '}')
            {
                const std::string key = value.substr(1, value.size() - 2);
                auto entry = blackboard.getAnyLocked(key);
                if (!entry || entry->empty())
                    throw BT::RuntimeError("the blackboard has no " + key + " for $" + name);
                iri = entry->cast<std::string>();
            }
            if (!bindings.emplace(name, state::Term::iri(iri)).second)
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
        return {BT::InputPort<std::string>("query"), BT::InputPort<std::string>("bindings")};
    }

    BT::NodeStatus Predicate::tick()
    {
        try
        {
            const bool holds = context_.store->ask(state::bindQuery(required(*this, "query"), bindingsOf(*this)));
            return holds ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE;
        }
        catch (const BT::RuntimeError &)
        {
            throw; // the tree is wrong: stop
        }
        catch (const std::exception &e)
        {
            BT_LOG_WARN(name() << ": " << e.what());
            return BT::NodeStatus::FAILURE;
        }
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
        try
        {
            context_.store->update(state::bindQuery(required(*this, "update"), bindingsOf(*this)));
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

    // ── Skill ────────────────────────────────────────────────────────

    Skill::Skill(const std::string &name, const BT::NodeConfig &config, NodeContext &context)
        : BT::StatefulActionNode(name, config), context_(context) {}

    BT::PortsList Skill::providedPorts()
    {
        return {BT::InputPort<std::string>("call"), BT::InputPort<std::string>("bindings"),
                BT::OutputPort<std::string>("outcome"), BT::OutputPort<std::string>("error")};
    }

    BT::NodeStatus Skill::onStart()
    {
        const std::string id = required(*this, "call");
        auto spec = context_.calls.get(id);
        if (!spec)
            throw BT::RuntimeError(name() + ": no compiled call " + id);
        const auto bindings = bindingsOf(*this);
        for (auto &subject : spec->subjects)
        {
            if (auto bound = bindings.find(subject.name); bound != bindings.end())
                subject.id = bound->second;
            else if (subject.id.value.empty())
                throw BT::RuntimeError(name() + ": the subject " + subject.name + " of " + id + " is not bound");
        }
        if (spec->node.empty())
            spec->node = name();
        setOutput("outcome", std::string());
        setOutput("error", std::string());
        last_.reset();
        call_ = std::make_unique<exec::AsyncCall>(std::move(*spec),
                                                  exec::CallHost{*context_.store, *context_.invoker, context_.writer});
        return BT::NodeStatus::RUNNING;
    }

    BT::NodeStatus Skill::onRunning()
    {
        auto result = call_->poll();
        if (!result)
            return BT::NodeStatus::RUNNING;
        call_.reset();
        last_ = std::move(result);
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
        if (call_)
            call_->halt();
        call_.reset();
    }

    void registerNodes(BT::BehaviorTreeFactory &factory, NodeContext &context)
    {
        factory.registerNodeType<MintUnit>("MintUnit");
        factory.registerNodeType<Predicate>("Predicate", std::ref(context));
        factory.registerNodeType<Bind>("Bind", std::ref(context));
        factory.registerNodeType<Update>("Update", std::ref(context));
        factory.registerNodeType<Skill>("Skill", std::ref(context));
    }
}
