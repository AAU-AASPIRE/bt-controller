#include "backends/aas/action_backend.h"
#include "backends/aas/aas_client.h"
#include "utils.h"

#include <iostream>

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

AasActionBackend::AasActionBackend(AASClient &aas_client)
    : aas_client_(aas_client) {}

bool AasActionBackend::isConfigured() const { return true; }

BT::NodeStatus AasActionBackend::onStart(const ActionContext &ctx)
{
    // The asset named by the first argument, as the planner's trees have it (plan, section 2).
    std::string asset_id = ctx.source_aas_id;
    if (!ctx.args_tokens.empty() && !ctx.args_tokens.front().empty())
        asset_id = ctx.args_tokens.front();

    std::string skill_name = lastSegment(ctx.action_aas_path);

    // The command's only input until the Translations (D34) build it: a fresh Uuid.
    const nlohmann::json payload = {{"Uuid", bt_utils::generateUuid()}};

    // Invoke the skill: operation path is "<skill_name>/<skill_name>".
    std::string op_path = skill_name + "/" + skill_name;
    auto response = aas_client_.invokeOperation(asset_id, "Skills", op_path, payload);
    if (!response.has_value())
    {
        last_response_ = {};
        return BT::NodeStatus::FAILURE;
    }
    last_response_ = *response;
    return BT::NodeStatus::SUCCESS;
}

BT::NodeStatus AasActionBackend::onRunning() { return BT::NodeStatus::SUCCESS; }
void AasActionBackend::onHalted() {}
nlohmann::json AasActionBackend::responseData() const { return last_response_; }
