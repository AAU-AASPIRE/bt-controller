#pragma once

#include "bt/batch.h"

#include <behaviortree_cpp/loggers/bt_observer.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

/// A run's metrics: each unit with how its tree ended and how long it took, and each node's transitions summed over
/// the units by its path in the tree (every instance runs the same tree), and by category.
namespace bt_run
{
    class RunMetrics
    {
    public:
        void begin(const std::string &run_id, const std::string &process_aas_id, const std::string &controller_id,
                   const BatchOptions &options);
        /// Observe a unit's tree from its admission.
        void unitAdmitted(const UnitRecord &unit, BT::Tree &tree);
        /// Fold a unit's tree's statistics into the run's, before the tree is destroyed.
        void unitEnded(const UnitRecord &unit, BT::Tree &tree);

        nlohmann::json report(BT::NodeStatus final_status) const;
        const std::string &runId() const { return run_id_; }

    private:
        mutable std::mutex mutex_;
        std::string run_id_, process_aas_id_, controller_id_;
        BatchOptions options_;
        std::chrono::steady_clock::time_point started_;
        std::map<std::size_t, std::unique_ptr<BT::TreeObserver>> observers_; // by ordinal
        nlohmann::json units_ = nlohmann::json::array();
        std::map<std::string, nlohmann::json> by_node_; // by path: category and counts
    };
}
