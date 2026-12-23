#pragma once

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

/// A client of the AAS API (BaSyx: AAS repository and registry). Identifiers in paths are base64url-encoded.
/// Safe to call from several threads: every request has an HTTP handle of its own.
class AASClient
{
public:
    AASClient(const std::string &aas_server_url,
              const std::string &registry_url = "");
    ~AASClient();

    /// The behaviour tree of a Process AAS (plan D28): the Policy submodel's element with semanticId
    /// https://www.behaviortree.dev/BehaviourTree (else its first Blob or File); a Blob's content, a File's
    /// attachment, or what a File's URL serves. Throws std::runtime_error when there is none.
    std::string fetchBehaviourTree(const std::string &process_aas_id);

    /// A shell and a submodel by their ids (GET /shells/{id}, /submodels/{id}); std::runtime_error when there is none.
    nlohmann::json fetchShell(const std::string &aas_id);
    nlohmann::json fetchSubmodel(const std::string &submodel_id);
    /// The same, none where the repository has no such submodel (HTTP 404).
    std::optional<nlohmann::json> findSubmodel(const std::string &submodel_id);

    /// Every shell or submodel of the repository (`kind`: "shells" or "submodels"), page by page.
    std::vector<nlohmann::json> listAll(const std::string &kind);

    /// A submodel element by its slash-delimited idShort path within a submodel of an asset
    /// (e.g. "Skills/Dispense/Dispense"); std::nullopt on failure.
    std::optional<nlohmann::json> fetchSubmodelElementByPath(
        const std::string &asset_id,
        const std::string &submodel_id_short,
        const std::string &slash_path);

    /// Invoke an Operation by its dot-delimited path:
    ///   POST /submodels/<base64url(submodel_id)>/submodel-elements/<dot.path>/invoke
    /// with `input_json` as the body; the parsed response, or std::nullopt on failure.
    std::optional<nlohmann::json> invokeOperation(
        const std::string &asset_id,
        const std::string &submodel_id_short,
        const std::string &operation_aas_path,
        const nlohmann::json &input_json);

private:
    std::string aas_server_url_;
    std::string registry_url_;

    nlohmann::json makeGetRequest(const std::string &endpoint, bool use_registry = false);
    nlohmann::json makePostRequest(const std::string &endpoint,
                                   const nlohmann::json &body,
                                   bool use_registry = false);

    /// A submodel of the asset found by its idShort.
    std::optional<nlohmann::json> fetchSubmodelData(
        const std::string &asset_id,
        const std::string &submodel_id_short);
};
