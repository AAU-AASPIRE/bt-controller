#include "bt/run_metrics.h"

#include "utils.h"

namespace bt_run
{
    namespace
    {
        std::string category(const BT::TreeNode &node)
        {
            const std::string name = node.registrationName();
            switch (node.type())
            {
            case BT::NodeType::CONTROL:
                if (name.find("Fallback") != std::string::npos || name.find("Selector") != std::string::npos)
                    return "selector";
                return name.find("Sequence") != std::string::npos ? "sequence" : "control_other";
            case BT::NodeType::ACTION:
                return "action";
            case BT::NodeType::CONDITION:
                return "condition";
            case BT::NodeType::DECORATOR:
                return "decorator";
            case BT::NodeType::SUBTREE:
                return "subtree";
            default:
                return "leaf_other";
            }
        }

        double seconds(std::chrono::steady_clock::duration d)
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(d).count() / 1000.0;
        }
    }

    void RunMetrics::begin(const std::string &run_id, const std::string &process_aas_id,
                           const std::string &controller_id, const BatchOptions &options)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        run_id_ = run_id.empty() ? bt_utils::generateUuid() : run_id;
        process_aas_id_ = process_aas_id;
        controller_id_ = controller_id;
        options_ = options;
        started_ = std::chrono::steady_clock::now();
        observers_.clear();
        units_ = nlohmann::json::array();
        by_node_.clear();
    }

    void RunMetrics::unitAdmitted(const UnitRecord &unit, BT::Tree &tree)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        observers_[unit.ordinal] = std::make_unique<BT::TreeObserver>(tree);
    }

    void RunMetrics::unitEnded(const UnitRecord &unit, BT::Tree &tree)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        units_.push_back({{"unit", unit.unit},
                          {"ordinal", unit.ordinal},
                          {"status", BT::toStr(unit.status)},
                          {"time_s", seconds(unit.ended - unit.started)},
                          {"started_after_s", seconds(unit.started - started_)}});
        const auto found = observers_.find(unit.ordinal);
        if (found == observers_.end())
            return;
        std::map<uint16_t, std::string> categories;
        tree.applyVisitor([&](const BT::TreeNode *node) { categories[node->UID()] = category(*node); });
        const auto &paths = found->second->uidToPath();
        for (const auto &[uid, stats] : found->second->statistics())
        {
            const auto path = paths.find(uid);
            auto &node = by_node_[path != paths.end() ? path->second : std::to_string(uid)];
            if (node.is_null())
                node = {{"category", categories[uid]}, {"transitions", 0u}, {"success", 0u}, {"failure", 0u},
                        {"skipped", 0u}};
            node["transitions"] = node["transitions"].get<unsigned>() + stats.transitions_count;
            node["success"] = node["success"].get<unsigned>() + stats.success_count;
            node["failure"] = node["failure"].get<unsigned>() + stats.failure_count;
            node["skipped"] = node["skipped"].get<unsigned>() + stats.skip_count;
        }
        observers_.erase(found);
    }

    nlohmann::json RunMetrics::report(BT::NodeStatus final_status) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json by_category = nlohmann::json::object();
        nlohmann::json by_node = nlohmann::json::array();
        nlohmann::json totals = {{"transitions", 0u}, {"success", 0u}, {"failure", 0u}, {"skipped", 0u}};
        for (const auto &[path, node] : by_node_)
        {
            by_node.push_back({{"path", path}, {"category", node["category"]}, {"transitions", node["transitions"]},
                               {"success", node["success"]}, {"failure", node["failure"]}, {"skipped", node["skipped"]}});
            auto &bucket = by_category[node["category"].get<std::string>()];
            if (bucket.is_null())
                bucket = nlohmann::json::object();
            for (const char *key : {"transitions", "success", "failure", "skipped"})
            {
                bucket[key] = bucket.value(key, 0u) + node[key].get<unsigned>();
                totals[key] = totals[key].get<unsigned>() + node[key].get<unsigned>();
            }
        }
        std::size_t succeeded = 0;
        for (const auto &unit : units_)
            succeeded += unit["status"] == "SUCCESS" ? 1 : 0;
        return {{"run_id", run_id_},
                {"controller_id", controller_id_},
                {"process_aas_id", process_aas_id_},
                {"completed_at", bt_utils::getCurrentTimestampISO()},
                {"final_status", BT::toStr(final_status)},
                {"time_to_completion_s", seconds(std::chrono::steady_clock::now() - started_)},
                {"quantity", options_.quantity},
                {"instances", options_.instances},
                {"units_ended", units_.size()},
                {"units_succeeded", succeeded},
                {"units", units_},
                {"totals", totals},
                {"by_category", by_category},
                {"by_node", by_node}};
    }
}
