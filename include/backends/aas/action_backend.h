#pragma once

#include "backends/action_backend.h"

#include <string>

class AASClient;

/// Synchronous AAS action backend: invokes the skill's Operation through the AAS API
/// (`Skills/<skill>/<skill>`) and answers SUCCESS once the call returns, FAILURE if it fails.
class AasActionBackend : public IActionBackend
{
public:
    explicit AasActionBackend(AASClient &aas_client);

    BT::NodeStatus onStart(const ActionContext &ctx) override;
    BT::NodeStatus onRunning() override;
    void onHalted() override;
    nlohmann::json responseData() const override;
    bool isConfigured() const override;
    std::string backendName() const override { return "AAS"; }

private:
    AASClient &aas_client_;
    nlohmann::json last_response_;
};
