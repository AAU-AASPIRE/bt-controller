#include "bt/batch.h"

#include "bt/bt_log.h"
#include "timing.h"
#include "utils.h"

#include <stdexcept>

namespace bt_run
{
    namespace
    {
        const std::string RUNS = "runs/";

        std::string iriOf(const std::string &process_aas_id, const std::string &what, const std::string &uuid)
        {
            if (process_aas_id.empty())
                return "urn:uuid:" + uuid;
            return process_aas_id + (process_aas_id.back() == '/' ? "" : "/") + what + uuid;
        }
    }

    std::string taskIri(const std::string &process_aas_id, const std::string &uuid) { return iriOf(process_aas_id, "tasks/", uuid); }

    std::string runIri(const std::string &process_aas_id, const std::string &uuid) { return iriOf(process_aas_id, RUNS, uuid); }

    bool isRun(const std::string &occupant)
    {
        const auto last = occupant.rfind('/');
        return last != std::string::npos && last + 1 >= RUNS.size() && occupant.compare(last + 1 - RUNS.size(), RUNS.size(), RUNS) == 0;
    }

    Batch::Batch(MakeTree make_tree, BatchOptions options, std::string process_aas_id)
        : make_tree_(std::move(make_tree)), options_(options), process_aas_id_(std::move(process_aas_id))
    {
        if (options_.quantity == 0)
            throw std::invalid_argument("a batch makes at least one unit");
        // 0: every unit's tree at once; a failed unit's replacement takes a slot a finished one left
        slots_.resize(options_.instances == 0 ? options_.quantity : options_.instances);
        shared_ = BT::Blackboard::create();
        turns_ = std::make_shared<bt_nodes::TurnLedger>();
        shared_->set(bt_nodes::TURNS_KEY, turns_);
    }

    Batch::~Batch()
    {
        halt();
    }

    void Batch::replan(const std::vector<std::string> &tasks)
    {
        options_.tasks.resize(std::min(options_.tasks.size(), units_.size()));
        while (options_.tasks.size() < units_.size())
            options_.tasks.push_back(units_[options_.tasks.size()].task);
        options_.tasks.insert(options_.tasks.end(), tasks.begin(), tasks.end());
    }

    void Batch::complete()
    {
        for (const auto &task : pending())
            turns_->drop(task);
        close();
    }

    std::vector<std::string> Batch::pending() const
    {
        if (closed_ || options_.tasks.size() <= units_.size())
            return {};
        return {options_.tasks.begin() + static_cast<std::ptrdiff_t>(units_.size()), options_.tasks.end()};
    }

    std::vector<std::string> Batch::working() const
    {
        std::vector<std::string> found;
        for (const auto &instance : slots_)
            if (instance && !instance->failed)
                found.push_back(units_[instance->unit].task);
        return found;
    }

    const BT::Tree *Batch::tree(const std::string &task) const
    {
        for (const auto &instance : slots_)
            if (instance && units_[instance->unit].task == task)
                return &instance->tree;
        return nullptr;
    }

    std::size_t Batch::target() const
    {
        if (closed_)
            return units_.size();
        return options_.quantity + (options_.replace_failed ? failed() : 0);
    }

    void Batch::admit(std::size_t slot)
    {
        UnitRecord record;
        record.ordinal = units_.size() + 1;
        record.task = record.ordinal <= options_.tasks.size() ? options_.tasks[record.ordinal - 1]
                                                              : taskIri(process_aas_id_, bt_utils::generateUuid());
        const auto existing = options_.units.find(record.task);
        record.given = existing != options_.units.end();
        record.unit = record.given ? existing->second : "urn:uuid:" + bt_utils::generateUuid();
        record.slot = slot;
        turns_->admit(record.task);
        record.started = timing::Steady::now();

        auto blackboard = BT::Blackboard::create(shared_); // its parent holds the turns (`@turns`)
        blackboard->set("unit", record.unit);
        blackboard->set("task", record.task);
        blackboard->set("session", options_.session.empty() ? record.task : options_.session);
        blackboard->set("ordinal", static_cast<int>(record.ordinal));
        blackboard->set("ProcessAASId", process_aas_id_);
        auto instance = std::make_unique<Instance>(Instance{units_.size(), make_tree_(blackboard), blackboard, std::nullopt});
        units_.push_back(record);
        BT_LOG_INFO("unit " << record.ordinal << "/" << options_.quantity << " admitted in slot " << slot << ": "
                            << record.unit << " (task " << record.task << ")");
        if (on_admitted)
            on_admitted(units_.back(), instance->tree);
        slots_[slot] = std::move(instance);
    }

    void Batch::end(std::size_t slot, BT::NodeStatus status)
    {
        turns_->drop(units_[slots_[slot]->unit].task); // its remaining turns pass to the next tasks
        auto &instance = *slots_[slot];
        auto &record = units_[instance.unit];
        record.status = status;
        record.ended = timing::Steady::now();
        BT_LOG_INFO("unit " << record.ordinal << " " << BT::toStr(status) << ": " << record.unit);
        if (on_ended)
            on_ended(record, instance.tree);
        slots_[slot].reset();
    }

    BT::NodeStatus Batch::tickTree(BT::Tree &tree, UnitRecord &record)
    {
        try
        {
            return tree.tickOnce();
        }
        catch (const std::exception &e)
        {
            if (const auto *node = dynamic_cast<const BT::NodeExecutionError *>(&e))
            {
                record.error = node->originalMessage();
                record.error_node = node->failedNode().node_path;
            }
            else
                record.error = e.what();
            BT_LOG_ERROR("unit " << record.ordinal << ": " << (record.error_node.empty() ? "" : record.error_node + ": ")
                                 << record.error);
            try
            {
                tree.haltTree(); // what still runs: a call already sent finishes on its own thread
            }
            catch (const std::exception &halting)
            {
                BT_LOG_ERROR("unit " << record.ordinal << ": halting its tree: " << halting.what());
            }
            return BT::NodeStatus::FAILURE;
        }
    }

    bool Batch::startRelease(std::size_t slot)
    {
        auto &instance = *slots_[slot];
        auto &record = units_[instance.unit];
        if (!make_release)
            return false;
        try
        {
            instance.release = make_release(record, instance.blackboard);
        }
        catch (const std::exception &e)
        {
            BT_LOG_ERROR("unit " << record.ordinal << ": no release tree: " << e.what());
            instance.release.reset();
        }
        return instance.release.has_value();
    }

    void Batch::release(std::size_t slot)
    {
        if (may_release && !may_release(units_[slots_[slot]->unit]))
            return; // asked again on the next tick
        if (!startRelease(slot))
            end(slot, BT::NodeStatus::FAILURE);
        // else its release runs from the next tick, in its slot
    }

    BT::NodeStatus Batch::tick()
    {
        for (std::size_t slot = 0; slot < slots_.size(); ++slot)
        {
            if (!slots_[slot] && units_.size() < target() &&
                (!may_admit || units_.size() >= options_.tasks.size() || may_admit(options_.tasks[units_.size()])))
                admit(slot);
            if (!slots_[slot])
                continue;
            auto &instance = *slots_[slot];
            auto &record = units_[instance.unit];
            if (instance.release)
            {
                // the failed unit's release (D62): the unit ends once it has
                UnitRecord releasing = record; // a release that throws keeps the unit's own error
                const auto released = tickTree(*instance.release, releasing);
                if (BT::isStatusCompleted(released))
                {
                    BT_LOG_INFO("unit " << record.ordinal << ": release " << BT::toStr(released));
                    if (on_released)
                        on_released(record, released);
                    end(slot, BT::NodeStatus::FAILURE);
                }
                continue;
            }
            if (instance.failed)
            {
                release(slot);
                continue;
            }
            const auto status = tickTree(instance.tree, record);
            if (status == BT::NodeStatus::FAILURE)
            {
                instance.failed = true;
                turns_->drop(record.task); // the units behind it need not wait for its release
                if (on_failed)
                    on_failed(record);
                release(slot);
            }
            else if (status == BT::NodeStatus::SUCCESS)
                end(slot, status);
            // a slot that is free: the next unit starts on the next tick, after the tree it replaces is gone
        }
        if (!done())
            return BT::NodeStatus::RUNNING;
        return failed() == 0 && units_.size() >= options_.quantity ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE;
    }

    void Batch::halt()
    {
        for (auto &instance : slots_)
        {
            if (instance && instance->release && instance->release->rootNode())
                instance->release->haltTree();
            if (instance && instance->tree.rootNode())
                instance->tree.haltTree();
        }
    }

    std::size_t Batch::running() const
    {
        std::size_t n = 0;
        for (const auto &instance : slots_)
            n += instance ? 1 : 0;
        return n;
    }

    std::size_t Batch::succeeded() const
    {
        std::size_t n = 0;
        for (const auto &unit : units_)
            n += unit.status == BT::NodeStatus::SUCCESS ? 1 : 0;
        return n;
    }

    std::size_t Batch::failed() const
    {
        std::size_t n = 0;
        for (const auto &unit : units_)
            n += unit.status == BT::NodeStatus::FAILURE ? 1 : 0;
        return n;
    }

    bool Batch::done() const
    {
        return running() == 0 && units_.size() >= target();
    }
}
