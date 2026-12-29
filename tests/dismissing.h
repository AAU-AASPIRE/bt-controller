#pragma once

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>
#include <stdexcept>
#include <string>

/// A line's shuttles as they are since vocabulary 0.48 (plan D94): each offers Dismissing, its moves say that it keeps its place, and its
/// Knowledge has that. The elements are aas-model's own (tests/fixtures/dismissing.json).
namespace dismissing
{
    inline void replaceAll(std::string &text, const std::string &from, const std::string &to)
    {
        for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
            text.replace(at, from.size(), to);
    }

    /// `envs` with that in every shuttle, or those of `only` (idShorts).
    inline nlohmann::json offered(nlohmann::json envs, const std::set<std::string> &only = {})
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/dismissing.json");
        const auto found = nlohmann::json::parse(in);
        const auto put = [](nlohmann::json &list, const nlohmann::json &element)
        {
            for (auto &child : list)
                if (child.value("idShort", "") == element.value("idShort", ""))
                {
                    child = element;
                    return;
                }
            list.push_back(element);
        };
        const auto child = [](nlohmann::json &list, const std::string &name) -> nlohmann::json &
        {
            for (auto &c : list)
                if (c.value("idShort", "") == name)
                    return c;
            throw std::runtime_error("no " + name);
        };
        for (auto &env : envs)
        {
            const std::string id = env["assetAdministrationShells"][0]["id"], name = env["assetAdministrationShells"][0].value("idShort", "");
            if (name.rfind("PlanarShuttle", 0) != 0 || env["assetAdministrationShells"][0]["assetInformation"].value("assetKind", "") != "Instance" ||
                (!only.empty() && !only.count(name)))
                continue;
            auto text = found.dump();
            replaceAll(text, found["shuttle"], id);
            const auto own = nlohmann::json::parse(text);
            for (auto &submodel : env["submodels"])
                if (submodel.value("idShort", "") == "CapabilityDescription")
                {
                    auto &set = child(submodel["submodelElements"], "AuxiliaryCapabilities")["value"];
                    put(set, own["capability"]);
                    put(set, own["move"]);
                }
                else if (submodel.value("idShort", "") == "Variables")
                    put(child(submodel["submodelElements"], "Knowledge")["value"], own["knowledge"]);
        }
        return envs;
    }
}
