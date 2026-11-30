#include "backends/backend_registry.h"
#include "backends/aas/action_backend.h"
#include "backends/aas/aas_client.h"
#include "backends/aas/binding_resolver.h"
#include "backends/kg/condition_backend.h"
#include "backends/kg/kg_query_client.h"

#include <iostream>

#include "controller_config.h"

BackendRegistry &BackendRegistry::instance()
{
    static BackendRegistry reg;
    return reg;
}

void BackendRegistry::configure(const BtControllerParameters &params)
{
    std::lock_guard<std::mutex> lock(mutex_);
    aas_client_ = std::make_unique<AASClient>(params.aasServerUrl,
                                              params.aasRegistryUrl);
    binding_resolver_ = std::make_unique<BindingResolver>(*aas_client_);

    // ── KG infrastructure (optional, URL-driven) ───────────────────
    if (!params.kg_query_url.empty())
    {
        std::string kg_update_url = params.kg_update_url;
        if (kg_update_url.empty())
        {
            // Auto-derive update URL from query URL:
            //   http://host:3030/kg/sparql  →  http://host:3030/kg/update
            kg_update_url = params.kg_query_url;
            auto pos = kg_update_url.rfind("/sparql");
            if (pos != std::string::npos)
                kg_update_url.replace(pos, 7, "/update");
        }
        kg_client_ = std::make_unique<FusekiQueryClient>(params.kg_query_url,
                                                         kg_update_url,
                                                         params.kg_graph);
    }
}

// ── Action backends ─────────────────────────────────────────────────

IActionBackend *BackendRegistry::getActionBackend(const std::string &name,
                                                  const std::string &asset_id)
{
    std::string cache_key = name;
    if (!asset_id.empty())
        cache_key = asset_id + ":" + name;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = actions_.find(cache_key);
        if (it != actions_.end())
            return it->second.get();
    }

    auto backend = std::make_unique<AasActionBackend>(*binding_resolver_, *aas_client_);

    std::lock_guard<std::mutex> lock(mutex_);
    auto [it, _] = actions_.emplace(cache_key, std::move(backend));
    return it->second.get();
}

// ── Condition backends ──────────────────────────────────────────────

IConditionBackend *BackendRegistry::getConditionBackend(const std::string &key)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = conditions_.find(key);
        if (it != conditions_.end())
            return it->second.get();
    }

    std::unique_ptr<IConditionBackend> backend;

    if (key == "kg")
    {
        if (kg_client_ && kg_client_->isConfigured())
            backend = std::make_unique<KgConditionBackend>(*kg_client_);
    }

    if (!backend)
        return nullptr;

    std::lock_guard<std::mutex> lock(mutex_);
    auto [it, _] = conditions_.emplace(key, std::move(backend));
    return it->second.get();
}

void BackendRegistry::initializeAll()
{
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto &[name, backend] : actions_)
        backend->initialize();
    for (auto &[key, backend] : conditions_)
        backend->initialize();
}

void BackendRegistry::shutdownAll()
{
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto &[name, backend] : actions_)
        backend->shutdown();
    for (auto &[key, backend] : conditions_)
        backend->shutdown();
}

void BackendRegistry::deinitializeAll()
{
    std::lock_guard<std::mutex> lock(mutex_);

    // Drop cached backends — they will be re-created on next use.
    actions_.clear();
    conditions_.clear();
}

void BackendRegistry::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    actions_.clear();
    conditions_.clear();
}
