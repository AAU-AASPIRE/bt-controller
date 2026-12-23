#include "backends/aas/aas_client.h"
#include "http.h"

#include <functional>
#include <stdexcept>
#include <iostream>
#include <sstream>
#include <algorithm>
#include <regex>
#include "utils.h"

AASClient::AASClient(const std::string &aas_server_url, const std::string &registry_url)
    : aas_server_url_(aas_server_url),
      registry_url_(registry_url.empty() ? aas_server_url : registry_url)
{
}

AASClient::~AASClient() = default;

nlohmann::json AASClient::makeGetRequest(const std::string &endpoint, bool use_registry)
{
    const std::string url = (use_registry ? registry_url_ : aas_server_url_) + endpoint;
    const auto response = http::get(url, std::chrono::seconds(10));
    if (!response.error.empty())
        throw std::runtime_error("GET " + url + ": " + response.error);
    if (!response.ok())
        throw std::runtime_error("GET " + url + ": HTTP " + std::to_string(response.status) + ": " +
                                 response.body.substr(0, 300));
    return nlohmann::json::parse(response.body);
}

std::optional<nlohmann::json> AASClient::fetchSubmodelData(
    const std::string &asset_id,
    const std::string &submodel_id_short)
{
    try
    {
        // Step 1: Get the shell descriptor from registry
        std::string registry_url = "/shell-descriptors";
        nlohmann::json registry_response = makeGetRequest(registry_url, true);

        if (!registry_response.contains("result") || !registry_response["result"].is_array())
        {
            std::cerr << "Invalid registry response structure" << std::endl;
            return std::nullopt;
        }

        // Find the AAS with matching id (asset_id is the full AAS ID like https://smartproductionlab.aau.dk/aas/MIM8AAS)
        std::string shell_endpoint;
        for (const auto &shell : registry_response["result"])
        {
            // Match by full id first, then try idShort for backwards compatibility
            bool matches = false;
            if (shell.contains("id") && shell["id"].get<std::string>() == asset_id)
            {
                matches = true;
            }
            else if (shell.contains("idShort"))
            {
                // Try matching idShort for legacy support (e.g., "MIM8AAS" or adding "AAS" suffix)
                std::string id_short = shell["idShort"].get<std::string>();
                if (id_short == asset_id || asset_id.find(id_short) != std::string::npos)
                {
                    matches = true;
                }
            }

            if (matches)
            {
                if (shell.contains("endpoints") && shell["endpoints"].is_array() && !shell["endpoints"].empty())
                {
                    shell_endpoint = shell["endpoints"][0]["protocolInformation"]["href"];
                    break;
                }
            }
        }

        if (shell_endpoint.empty())
        {
            std::cerr << "Could not find shell endpoint for asset: " << asset_id << std::endl;
            return std::nullopt;
        }

        // Extract the relative path from the full URL
        size_t pos = shell_endpoint.find("/shells/");
        if (pos == std::string::npos)
        {
            std::cerr << "Invalid shell endpoint format: " << shell_endpoint << std::endl;
            return std::nullopt;
        }
        std::string shell_path = shell_endpoint.substr(pos);

        // Step 2: Get the shell to find submodel references
        nlohmann::json shell_data = makeGetRequest(shell_path);

        if (!shell_data.contains("submodels") || !shell_data["submodels"].is_array())
        {
            std::cerr << "Shell missing submodels array" << std::endl;
            return std::nullopt;
        }

        // Find the submodel reference matching the submodel_id_short
        std::string submodel_id;
        for (const auto &submodel_ref : shell_data["submodels"])
        {
            if (submodel_ref.contains("keys") && submodel_ref["keys"].is_array())
            {
                std::string ref_value = submodel_ref["keys"][0]["value"];
                if (ref_value.find(submodel_id_short) != std::string::npos)
                {
                    submodel_id = ref_value;
                    break;
                }
            }
        }

        if (submodel_id.empty())
        {
            std::cerr << "Could not find submodel with idShort: " << submodel_id_short << std::endl;
            return std::nullopt;
        }

        // Step 3: Fetch the submodel using base64url-encoded ID
        std::string submodel_id_b64 = bt_utils::base64urlEncode(submodel_id);
        std::string submodel_url = "/submodels/" + submodel_id_b64;

        return makeGetRequest(submodel_url);
    }
    catch (const std::exception &e)
    {
        std::cerr << "Exception fetching submodel data: " << e.what() << std::endl;
        return std::nullopt;
    }
}

nlohmann::json AASClient::fetchShell(const std::string &aas_id)
{
    return makeGetRequest("/shells/" + bt_utils::base64urlEncode(aas_id));
}

nlohmann::json AASClient::fetchSubmodel(const std::string &submodel_id)
{
    return makeGetRequest("/submodels/" + bt_utils::base64urlEncode(submodel_id));
}

std::optional<nlohmann::json> AASClient::findSubmodel(const std::string &submodel_id)
{
    const std::string url = aas_server_url_ + "/submodels/" + bt_utils::base64urlEncode(submodel_id);
    const auto response = http::get(url, std::chrono::seconds(10));
    if (response.error.empty() && response.status == 404)
        return std::nullopt;
    if (!response.ok())
        throw std::runtime_error("GET " + url + ": " +
                                 (response.error.empty() ? "HTTP " + std::to_string(response.status) : response.error));
    return nlohmann::json::parse(response.body);
}

std::vector<nlohmann::json> AASClient::listAll(const std::string &kind)
{
    std::vector<nlohmann::json> found;
    std::string cursor;
    do
    {
        const auto page = makeGetRequest("/" + kind + "?limit=200" + (cursor.empty() ? "" : "&cursor=" + cursor));
        for (const auto &item : page.value("result", nlohmann::json::array()))
            found.push_back(item);
        cursor = page.value("paging_metadata", nlohmann::json::object()).value("cursor", "");
    } while (!cursor.empty());
    return found;
}

std::string AASClient::fetchBehaviourTree(const std::string &process_aas_id)
{
    static const std::string POLICY = "https://smartproductionlab.aau.dk/submodels/Policy/1/0";
    static const std::string TREE = "https://www.behaviortree.dev/BehaviourTree";
    const auto semanticId = [](const nlohmann::json &element) -> std::string
    {
        const auto &keys = element.value("semanticId", nlohmann::json::object()).value("keys", nlohmann::json::array());
        return keys.empty() ? "" : keys[0].value("value", "");
    };

    const auto shell = makeGetRequest("/shells/" + bt_utils::base64urlEncode(process_aas_id));
    std::optional<nlohmann::json> policy;
    for (const auto &reference : shell.value("submodels", nlohmann::json::array()))
    {
        const auto &keys = reference.value("keys", nlohmann::json::array());
        if (keys.empty())
            continue;
        auto submodel = makeGetRequest("/submodels/" + bt_utils::base64urlEncode(keys[0].value("value", "")));
        if (semanticId(submodel) == POLICY || submodel.value("idShort", "") == "Policy")
        {
            policy = std::move(submodel);
            break;
        }
    }
    if (!policy)
        throw std::runtime_error(process_aas_id + " has no Policy submodel");

    // The element whose semanticId says it is a behaviour tree; else the first Blob or File.
    struct Found
    {
        const nlohmann::json *element = nullptr;
        std::string path;
    } tree, first;
    std::function<void(const nlohmann::json &, const std::string &)> search =
        [&](const nlohmann::json &elements, const std::string &prefix)
    {
        for (const auto &element : elements)
        {
            const std::string path = prefix.empty() ? element.value("idShort", "") : prefix + "." + element.value("idShort", "");
            const std::string type = element.value("modelType", "");
            if ((type == "Blob" || type == "File") && !tree.element)
            {
                if (semanticId(element) == TREE)
                    tree = {&element, path};
                else if (!first.element)
                    first = {&element, path};
            }
            if (element.contains("value") && element["value"].is_array())
                search(element["value"], path);
        }
    };
    const auto elements = policy->value("submodelElements", nlohmann::json::array()); // Found points into it
    search(elements, "");
    const Found &found = tree.element ? tree : first;
    if (!found.element)
        throw std::runtime_error(process_aas_id + "'s Policy holds no behaviour tree (a Blob or File)");

    const auto &element = *found.element;
    const std::string value = element.value("value", "");
    if (element.value("modelType", "") == "Blob")
    {
        if (value.empty())
            throw std::runtime_error(process_aas_id + "'s behaviour tree Blob is empty");
        return bt_utils::base64Decode(value);
    }
    // A File: an attachment in the repository, or (as the lab's trees were) a URL.
    std::string url = value;
    if (value.rfind("http://", 0) != 0 && value.rfind("https://", 0) != 0)
        url = aas_server_url_ + "/submodels/" + bt_utils::base64urlEncode(policy->value("id", "")) +
              "/submodel-elements/" + found.path + "/attachment";
    const auto response = http::get(url, std::chrono::seconds(30), {});
    if (!response.ok())
        throw std::runtime_error("GET " + url + ": " +
                                 (response.error.empty() ? "HTTP " + std::to_string(response.status) : response.error));
    return response.body;
}

nlohmann::json AASClient::makePostRequest(const std::string &endpoint,
                                          const nlohmann::json &body,
                                          bool use_registry)
{
    const std::string url = (use_registry ? registry_url_ : aas_server_url_) + endpoint;
    const auto response = http::post(url, body.dump(), std::chrono::seconds(30));
    if (!response.error.empty())
        throw std::runtime_error("POST " + url + ": " + response.error);
    if (!response.ok())
        throw std::runtime_error("POST " + url + ": HTTP " + std::to_string(response.status) + ": " +
                                 response.body.substr(0, 300));
    return response.body.empty() ? nlohmann::json() : nlohmann::json::parse(response.body);
}

namespace
{
    // Convert a slash-delimited idShort path ("Capabilities/Dispense/Transformation")
    // to the dot-delimited form expected by the AAS submodel-elements endpoint.
    std::string slashToDotPath(const std::string &slash_path)
    {
        std::string dot_path = slash_path;
        // Strip leading slashes
        while (!dot_path.empty() && dot_path.front() == '/')
        {
            dot_path.erase(dot_path.begin());
        }
        // Strip trailing slashes
        while (!dot_path.empty() && dot_path.back() == '/')
        {
            dot_path.pop_back();
        }
        std::replace(dot_path.begin(), dot_path.end(), '/', '.');
        return dot_path;
    }
}

std::optional<nlohmann::json> AASClient::fetchSubmodelElementByPath(
    const std::string &asset_id,
    const std::string &submodel_id_short,
    const std::string &slash_path)
{
    try
    {
        auto submodel_data = fetchSubmodelData(asset_id, submodel_id_short);
        if (!submodel_data.has_value())
        {
            std::cerr << "fetchSubmodelElementByPath: could not load submodel '"
                      << submodel_id_short << "' for asset '" << asset_id << "'" << std::endl;
            return std::nullopt;
        }

        // Walk the slash path through the in-memory submodel structure.
        // This avoids an extra round trip and works against any AAS server
        // that returns a fully-expanded submodel from /submodels/<id>.
        std::string normalized = slash_path;
        while (!normalized.empty() && normalized.front() == '/')
        {
            normalized.erase(normalized.begin());
        }
        while (!normalized.empty() && normalized.back() == '/')
        {
            normalized.pop_back();
        }
        if (normalized.empty())
        {
            return submodel_data;
        }

        std::vector<std::string> segments;
        std::string current;
        for (char c : normalized)
        {
            if (c == '/')
            {
                if (!current.empty())
                {
                    segments.push_back(current);
                    current.clear();
                }
            }
            else
            {
                current.push_back(c);
            }
        }
        if (!current.empty())
        {
            segments.push_back(current);
        }

        const nlohmann::json *cursor = &(*submodel_data);
        if (!cursor->contains("submodelElements") || !(*cursor)["submodelElements"].is_array())
        {
            std::cerr << "fetchSubmodelElementByPath: submodel has no submodelElements" << std::endl;
            return std::nullopt;
        }
        const nlohmann::json *elements = &(*cursor)["submodelElements"];
        const nlohmann::json *match = nullptr;

        for (size_t i = 0; i < segments.size(); ++i)
        {
            const std::string &segment = segments[i];
            match = nullptr;
            if (!elements->is_array())
            {
                std::cerr << "fetchSubmodelElementByPath: expected array at segment '"
                          << segment << "'" << std::endl;
                return std::nullopt;
            }
            // First pass: match by idShort (covers SMC children).
            for (const auto &elem : *elements)
            {
                if (elem.contains("idShort") && elem["idShort"] == segment)
                {
                    match = &elem;
                    break;
                }
            }
            // Second pass: SubmodelElementList children carry no idShort,
            // only a displayName[].text (and they live in a list whose
            // ordering can also be indexed positionally). Match either.
            if (match == nullptr)
            {
                for (const auto &elem : *elements)
                {
                    if (elem.contains("displayName") && elem["displayName"].is_array())
                    {
                        for (const auto &dn : elem["displayName"])
                        {
                            if (dn.contains("text") && dn["text"].is_string() &&
                                dn["text"].get<std::string>() == segment)
                            {
                                match = &elem;
                                break;
                            }
                        }
                        if (match != nullptr)
                            break;
                    }
                }
            }
            if (match == nullptr && !segment.empty() &&
                std::all_of(segment.begin(), segment.end(),
                            [](unsigned char c)
                            { return std::isdigit(c); }))
            {
                size_t idx = static_cast<size_t>(std::stoul(segment));
                if (idx < elements->size())
                {
                    match = &(*elements)[idx];
                }
            }
            if (match == nullptr)
            {
                std::cerr << "fetchSubmodelElementByPath: segment '" << segment
                          << "' not found in path '" << slash_path << "'" << std::endl;
                return std::nullopt;
            }
            if (i + 1 < segments.size())
            {
                if (!match->contains("value") || !(*match)["value"].is_array())
                {
                    std::cerr << "fetchSubmodelElementByPath: cannot descend past '"
                              << segment << "'" << std::endl;
                    return std::nullopt;
                }
                elements = &(*match)["value"];
            }
        }

        if (match == nullptr)
        {
            return std::nullopt;
        }
        return *match;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Exception in fetchSubmodelElementByPath: " << e.what() << std::endl;
        return std::nullopt;
    }
}

std::optional<nlohmann::json> AASClient::invokeOperation(
    const std::string &asset_id,
    const std::string &submodel_id_short,
    const std::string &operation_aas_path,
    const nlohmann::json &input_json)
{
    try
    {
        // Resolve the submodel id for this asset by reusing the existing
        // shell-descriptor lookup logic (which already handles the registry).
        // We re-walk the registry just to obtain the full submodel id.
        std::string registry_url = "/shell-descriptors";
        nlohmann::json registry_response = makeGetRequest(registry_url, true);
        if (!registry_response.contains("result") || !registry_response["result"].is_array())
        {
            std::cerr << "invokeOperation: invalid registry response" << std::endl;
            return std::nullopt;
        }

        std::string shell_path;
        for (const auto &shell : registry_response["result"])
        {
            bool matches = false;
            if (shell.contains("id") && shell["id"].get<std::string>() == asset_id)
            {
                matches = true;
            }
            else if (shell.contains("idShort"))
            {
                std::string id_short = shell["idShort"].get<std::string>();
                if (id_short == asset_id || asset_id.find(id_short) != std::string::npos)
                {
                    matches = true;
                }
            }
            if (matches && shell.contains("endpoints") && shell["endpoints"].is_array() &&
                !shell["endpoints"].empty())
            {
                std::string ep = shell["endpoints"][0]["protocolInformation"]["href"];
                size_t pos = ep.find("/shells/");
                if (pos != std::string::npos)
                {
                    shell_path = ep.substr(pos);
                }
                break;
            }
        }
        if (shell_path.empty())
        {
            std::cerr << "invokeOperation: shell endpoint not found for asset '" << asset_id << "'" << std::endl;
            return std::nullopt;
        }

        nlohmann::json shell_data = makeGetRequest(shell_path);
        std::string submodel_id;
        if (shell_data.contains("submodels") && shell_data["submodels"].is_array())
        {
            for (const auto &submodel_ref : shell_data["submodels"])
            {
                if (submodel_ref.contains("keys") && submodel_ref["keys"].is_array())
                {
                    std::string ref_value = submodel_ref["keys"][0]["value"];
                    if (ref_value.find(submodel_id_short) != std::string::npos)
                    {
                        submodel_id = ref_value;
                        break;
                    }
                }
            }
        }
        if (submodel_id.empty())
        {
            std::cerr << "invokeOperation: submodel '" << submodel_id_short
                      << "' not found on asset '" << asset_id << "'" << std::endl;
            return std::nullopt;
        }

        std::string submodel_id_b64 = bt_utils::base64urlEncode(submodel_id);
        std::string dot_path = slashToDotPath(operation_aas_path);
        std::string endpoint =
            "/submodels/" + submodel_id_b64 +
            "/submodel-elements/" + dot_path + "/invoke";

        // BaSyx expects an InvocationRequest envelope. We send a minimal
        // envelope that exposes the caller-supplied JSON as the operation
        // input arguments. Concrete servers may ignore additional fields.
        nlohmann::json envelope = {
            {"requestId", ""},
            {"timeout", 30000},
            {"inoutputArguments", nlohmann::json::array()},
            {"inputArguments", nlohmann::json::array({{{"value", input_json}}})}};

        std::cout << "invokeOperation POST " << endpoint << std::endl;
        return makePostRequest(endpoint, envelope);
    }
    catch (const std::exception &e)
    {
        std::cerr << "Exception in invokeOperation: " << e.what() << std::endl;
        return std::nullopt;
    }
}
