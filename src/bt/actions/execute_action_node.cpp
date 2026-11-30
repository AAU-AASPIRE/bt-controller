#include "bt/actions/execute_action_node.h"

#include "backends/action_backend.h"
#include "backends/backend_registry.h"
#include "bt/bt_log.h"
#include "bt/execution_refs.h"

namespace
{
    std::string lastSegment(const std::string &path)
    {
        if (path.empty())
            return path;
        std::string t = path;
        while (!t.empty() && (t.back() == '/' || t.back() == '.'))
            t.pop_back();
        auto p = t.find_last_of("/.");
        return (p == std::string::npos) ? t : t.substr(p + 1);
    }
}

Skill::Skill(const std::string &name,
               const BT::NodeConfig &config)
    : BT::StatefulActionNode(name, config) {}

Skill::~Skill() = default;

BT::PortsList Skill::providedPorts()
{
    return {BT::InputPort<std::string>("action_ref"),
            BT::InputPort<std::string>("action_args")};
}

void Skill::initialize()
{
    if (initialized_)
        return;

    auto ref_str = getInput<std::string>("action_ref");
    if (!ref_str.has_value())
        return;
    action_ref_ = bt_exec_refs::parseActionRef(ref_str.value());
    if (!action_ref_.has_value())
        return;

    // Parse argument AAS IDs (JSON array) or legacy semicolon-separated.
    auto args_str = getInput<std::string>("action_args");
    auto args_tokens = args_str.has_value()
                           ? bt_exec_refs::parseJsonStringArray(args_str.value())
                           : std::vector<std::string>{};
    // Fallback: if JSON parse yielded nothing, try legacy format
    if (args_tokens.empty() && args_str.has_value())
        args_tokens = bt_exec_refs::parseArgsList(args_str.value());

    // Resolve the shared backend by skill name and asset.
    std::string action_name = action_ref_->skill_name;
    backend_ = BackendRegistry::instance().getActionBackend(
        action_name, action_ref_->source_aas_id);
    if (!backend_)
    {
        BT_LOG_ERROR("Skill '" << name() << "': no backend for '"
                     << action_name << "'");
        return;
    }

    // Build the context.
    ctx_ = std::make_unique<ActionContext>();
    ctx_->source_aas_id = action_ref_->source_aas_id;
    ctx_->action_aas_path = "Skills/" + action_ref_->skill_name;
    ctx_->args_tokens = std::move(args_tokens);

    initialized_ = true;
}

// ── BT lifecycle ────────────────────────────────────────────────────

BT::NodeStatus Skill::onStart()
{
    if (!initialized_ || !backend_)
        return BT::NodeStatus::FAILURE;
    return backend_->onStart(*ctx_);
}

BT::NodeStatus Skill::onRunning()
{
    if (!backend_)
        return BT::NodeStatus::FAILURE;
    return backend_->onRunning();
}

void Skill::onHalted()
{
    if (backend_)
        backend_->onHalted();
}
