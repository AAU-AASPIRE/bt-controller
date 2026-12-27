#pragma once

#include "exec/graph.h"
#include "trace/trace.h"

#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

/// What fails again and again in a batch (plan D87). A resource whose last calls failed for two units in a row, with none in between
/// that it did well, gets no unit more: the next would fail there too, whatever the resource says of itself. And three units in a
/// row that failed, whatever on, end the batch: what is wrong is not known, and each further unit would be lost to it. Nothing here
/// knows what a resource is or does.
namespace exec
{
    class Strikes
    {
    public:
        using Time = std::chrono::system_clock::time_point;
        static constexpr std::size_t RESOURCE = 2, BATCH = 3;

        /// A unit failed on `resource` at `when`.
        void failed(const std::string &resource, Time when)
        {
            if (resource.empty())
                return;
            auto &row = rows_[resource];
            ++row.count;
            row.last = when;
        }

        /// `resource` did what a unit asked of it, done at `when`: what failed before is over. Said when the unit ends, so
        /// maybe after a later failure, which stands.
        void worked(const std::string &resource, Time when)
        {
            if (const auto row = rows_.find(resource); row != rows_.end() && row->second.last < when)
                rows_.erase(row);
        }

        bool out(const std::string &resource) const
        {
            const auto row = rows_.find(resource);
            return row != rows_.end() && row->second.count >= RESOURCE;
        }

        /// A unit of the batch ended, well or not; whether that is one failure in a row too many.
        bool ended(bool well)
        {
            in_a_row_ = well ? 0 : in_a_row_ + 1;
            return in_a_row_ >= BATCH;
        }

    private:
        struct Row
        {
            std::size_t count = 0;
            Time last;
        };
        std::map<std::string, Row> rows_;
        std::size_t in_a_row_ = 0;
    };

    /// What a unit's processes did well, by its trace: resource -> when the last ended. A resource counts once the unit has let it go
    /// or has `ended`: before, it can still fail there. Never the one it `failed_on`: a carrier that came and then would not
    /// go on did not do well. That a resource could be claimed, let go or commanded says nothing of its work.
    std::map<std::string, Strikes::Time> didWell(const graph::Graph &graph, const std::vector<trace::TaskTrace::NodeRun> &runs,
                                                 const std::string &failed_on, bool ended);
}
