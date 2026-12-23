#include "exec/line_reader.h"

#include "exec/compile.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace exec::reading
{
    namespace
    {
        constexpr std::size_t AT_ONCE = 8;
        const std::string RESOURCE = "https://smartproductionlab.aau.dk/Resource";
        const std::string HIERARCHY = "HierarchicalStructures";
        const std::set<std::string> NOT_READ = {"AssetInterfacesDescription", "Nameplate"};
        const nlohmann::json NONE = nlohmann::json::array();

        std::string lastPart(const std::string &id) { return id.substr(id.rfind('/') + 1); }

        std::vector<std::string> submodelIds(const nlohmann::json &shell)
        {
            std::vector<std::string> ids;
            for (const auto &reference : shell.value("submodels", NONE))
                if (const auto &keys = reference.value("keys", NONE); !keys.empty())
                    ids.push_back(keys[0].value("value", ""));
            return ids;
        }

        bool resource(const nlohmann::json &shell)
        {
            return shell.value("assetInformation", nlohmann::json::object()).value("assetType", "").rfind(RESOURCE, 0) == 0;
        }

        /// The submodels `ids` into `read`, several at once; the first failure is thrown.
        void fetch(const Repository &repository, const std::vector<std::string> &ids, std::map<std::string, nlohmann::json> &read)
        {
            std::vector<std::string> open;
            for (const auto &id : ids)
                if (!read.count(id) && std::find(open.begin(), open.end(), id) == open.end())
                    open.push_back(id);
            std::atomic<std::size_t> next{0};
            std::mutex mutex;
            std::exception_ptr failed;
            const auto work = [&]
            {
                for (std::size_t i = next++; i < open.size(); i = next++)
                    try
                    {
                        auto submodel = repository.submodel(open[i]);
                        std::lock_guard<std::mutex> lock(mutex);
                        if (submodel)
                            read.emplace(open[i], std::move(*submodel));
                    }
                    catch (...)
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (!failed)
                            failed = std::current_exception();
                        next = open.size();
                    }
            };
            std::vector<std::thread> threads;
            for (std::size_t i = 0; i < std::min(AT_ONCE, open.size()); ++i)
                threads.emplace_back(work);
            for (auto &thread : threads)
                thread.join();
            if (failed)
                std::rethrow_exception(failed);
        }

        /// Every id `element` names: the first key of its references, and the assets of its Entities.
        void named(const nlohmann::json &element, std::set<std::string> &found)
        {
            if (element.is_object())
            {
                if (auto keys = element.find("keys"); keys != element.end() && keys->is_array() && !keys->empty())
                    found.insert((*keys)[0].value("value", ""));
                if (auto asset = element.find("globalAssetId"); asset != element.end() && asset->is_string())
                    found.insert(asset->get<std::string>());
            }
            if (element.is_structured())
                for (const auto &child : element)
                    named(child, found);
        }
    }

    Environment lineEnvironment(const Repository &repository, const Environment &process, const std::string &line,
                                const std::string &product,
                                const std::optional<std::map<std::string, std::vector<std::string>>> &declared)
    {
        const auto shells = repository.shells();
        std::map<std::string, nlohmann::json> read;

        // Which AASs are the line's: said by the resources' hierarchies alone.
        std::vector<std::string> ids;
        for (const auto &shell : shells)
            if (resource(shell))
                for (const auto &id : submodelIds(shell))
                    if (lastPart(id) == HIERARCHY)
                        ids.push_back(id);
        fetch(repository, ids, read);
        std::vector<nlohmann::json> hierarchies;
        for (const auto &[_, submodel] : read)
            hierarchies.push_back(submodel);
        const auto kept = compile::onLine(Environment(shells, std::move(hierarchies)), line);

        std::map<std::string, std::string> holder; // a shell's, its asset's or a submodel's id -> the shell's
        std::map<std::string, const nlohmann::json *> by_id;
        for (const auto &shell : shells)
        {
            const auto id = shell.value("id", "");
            if (!kept.count(id) || process.shell(id))
                continue;
            by_id[id] = &shell;
            holder.emplace(id, id);
            holder.emplace(shell.value("assetInformation", nlohmann::json::object()).value("globalAssetId", ""), id);
            for (const auto &submodel : submodelIds(shell))
                holder.emplace(submodel, id);
        }
        holder.erase("");

        std::set<std::string> wanted, open;
        std::set<std::string> names = {line, product};
        if (declared)
            for (const auto &[_, instances] : *declared)
                names.insert(instances.begin(), instances.end());
        else
            for (const auto &[id, shell] : by_id)
                if (resource(*shell))
                    open.insert(id);
        for (const auto &submodel : process.submodels())
            named(submodel, names);
        while (true)
        {
            for (const auto &name : names)
                if (auto found = holder.find(name); found != holder.end() && !wanted.count(found->second))
                    open.insert(found->second);
            if (open.empty())
                break;
            ids.clear();
            for (const auto &id : open)
                for (const auto &submodel : submodelIds(*by_id.at(id)))
                    if (!NOT_READ.count(lastPart(submodel)))
                        ids.push_back(submodel);
            fetch(repository, ids, read);
            names.clear();
            for (const auto &id : ids)
                if (auto found = read.find(id); found != read.end() && lastPart(id) != HIERARCHY)
                    named(found->second, names);
            wanted.insert(open.begin(), open.end());
            open.clear();
        }

        std::vector<nlohmann::json> held, submodels;
        for (const auto &shell : shells)
            if (wanted.count(shell.value("id", "")))
            {
                held.push_back(shell);
                for (const auto &id : submodelIds(shell))
                    if (auto found = read.find(id); found != read.end())
                        submodels.push_back(found->second);
            }
        return Environment(std::move(held), std::move(submodels));
    }
}
