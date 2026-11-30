#pragma once

#include "backends/action_backend.h"
#include "backends/condition_backend.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class AASClient;
class BindingResolver;
class KgClient;
struct BtControllerParameters;

/// Process-wide registry of shared backends — both actions and conditions.
///
/// Owns shared infrastructure (AASClient, KG client)
/// and exposes it to backends that need it.  The controller only passes
/// its config struct — everything else is created internally.
///
/// Backends are created lazily on first lookup and cached for the lifetime
/// of the process.
class BackendRegistry
{
public:
    static BackendRegistry &instance();

    /// Configure all backend infrastructure from the controller's config.
    /// Call once at startup.
    void configure(const BtControllerParameters &params);

    // ── Infrastructure accessors ──────────────────────────────────
    AASClient *getAasClient() { return aas_client_.get(); }
    KgClient *getKgClient() { return kg_client_.get(); }

    // ── Action backends ────────────────────────────────────────────
    /// @param action_name  The skill/action name (last segment of action_aas_path).
    /// @param asset_id     The AAS ID of the asset that owns the action.
    IActionBackend *getActionBackend(const std::string &action_name,
                                     const std::string &asset_id = "");

    // ── Condition backends (keyed by protocol) ─────────────────────
    IConditionBackend *getConditionBackend(const std::string &key);

    /// Call initialize() on every registered action and condition backend.
    void initializeAll();

    /// Call shutdown() on every backend.
    void shutdownAll();

    /// Reset between runs: drop the cached backends; they are created again on next use.
    void deinitializeAll();

    /// Clear all backends (on reset).
    void clear();

private:
    BackendRegistry() = default;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::unique_ptr<IActionBackend>> actions_;
    std::unordered_map<std::string, std::unique_ptr<IConditionBackend>> conditions_;

    // ── Backend-owned infrastructure ───────────────────────────────
    std::unique_ptr<AASClient> aas_client_;
    std::unique_ptr<BindingResolver> binding_resolver_;
    std::unique_ptr<KgClient> kg_client_;
};
