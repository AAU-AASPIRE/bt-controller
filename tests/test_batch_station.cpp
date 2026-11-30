// Instances of a batch share a station through its process queue (plan D35, D37; phase 7: "two instances queue for
// the module through Occupy"): real Skill nodes, aas-model's Translations for Occupying, Dispensing and Releasing,
// and a station of the test's that serves the unit at the head of its queue, as the simulated stations do.

#include <gtest/gtest.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "bt/batch.h"
#include "bt/nodes.h"

using nlohmann::json;

namespace
{
    const std::string STATION = "https://smartproductionlab.aau.dk/aas/DispensingStation";

    // aas-model's Translations (resource_template/translations.py, stations/dispensing_station.py)
    const std::string UNIT_UUID = R"(local function unit_uuid(subject)
  local uuid = string.match(subject.id, "^urn:uuid:(.+)$")
  if uuid == nil then error("not a unit IRI: " .. tostring(subject.id)) end
  return uuid
end
)";
    const std::string COMMAND_FOR_UNIT = UNIT_UUID + "function call(subjects, properties)\n  return { Uuid = unit_uuid(subjects[2]) }\nend\n";
    const std::string COMMAND_STATE_REPLY = "function reply(outputs, subjects, properties)\n  return { ok = outputs.State == \"SUCCESS\" }\nend\n";

    struct NoState : state::StateStore
    {
        bool ask(const std::string &) override { return true; }
        std::vector<state::Row> select(const std::string &) override { return {}; }
        void update(const std::string &) override {}
    };

    /// A station with a process queue: Occupy queues the unit's Uuid and answers once it is at the head; a command
    /// for another unit than the head's is refused; Release takes the head out.
    struct Station : exec::Invoker
    {
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<std::string> queue;
        std::vector<std::string> served; // Uuids in the order they were dispensed
        std::size_t longest_queue = 0;
        int dispensing = 0, most_dispensing = 0;

        json invoke(const exec::OperationRef &operation, const json &inputs) override
        {
            const std::string uuid = inputs.at("Uuid");
            const std::string command = operation.id_short_path.substr(0, operation.id_short_path.find('/'));
            std::unique_lock<std::mutex> lock(mutex);
            if (command == "Occupy")
            {
                queue.push_back(uuid);
                longest_queue = std::max(longest_queue, queue.size());
                changed.wait(lock, [&] { return queue.front() == uuid; });
                return {{"State", "SUCCESS"}, {"Uuid", uuid}};
            }
            if (queue.empty() || queue.front() != uuid)
                return {{"State", "FAILURE"}, {"Uuid", uuid}};
            if (command == "Dispense")
            {
                most_dispensing = std::max(most_dispensing, ++dispensing);
                lock.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                lock.lock();
                --dispensing;
                served.push_back(uuid);
            }
            else if (command == "Release")
            {
                queue.pop_front();
                changed.notify_all();
            }
            return {{"State", "SUCCESS"}, {"Uuid", uuid}};
        }
    };

    struct StationCapabilities : exec::CapabilityResolver
    {
        std::shared_ptr<const exec::ResolvedCapability> capability(const json &keys) override
        {
            auto c = std::make_shared<exec::ResolvedCapability>();
            const std::string name = keys.at(1).at("value");
            c->container = name;
            c->call_script = COMMAND_FOR_UNIT;
            c->reply_script = COMMAND_STATE_REPLY;
            c->translation_hash = exec::translationHash(c->call_script, c->reply_script);
            c->translation = std::make_shared<lua_host::Translation>(c->call_script, c->reply_script);
            const std::string command = name == "Occupying" ? "Occupy" : name == "Releasing" ? "Release" : "Dispense";
            c->operation = {STATION + "/submodels/Skills", command + "/Start/Start"};
            c->subjects = {json::object(), json::object()};
            return c;
        }
        json elementValue(const json &) override { return nullptr; }
    };

    std::string skill(const std::string &capability)
    {
        return R"(<Skill capability='[{"type":"Submodel","value":")" + STATION +
               R"(/submodels/CapabilityDescription"},{"type":"SubmodelElementCollection","value":")" + capability +
               R"("}]' subjects='[{"id":")" + STATION + R"("},{"key":"unit"}]'/>)";
    }
}

TEST(BatchAtAStation, InstancesQueueForTheStationThroughOccupy)
{
    NoState store;
    Station station;
    StationCapabilities capabilities;
    bt_nodes::NodeContext context;
    context.store = &store;
    context.invoker = &station;
    context.capabilities = &capabilities;
    context.writer = "bt:test";
    BT::BehaviorTreeFactory factory;
    bt_nodes::registerNodes(factory, context);
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>)" + skill("Occupying") +
                            skill("Dispensing") + skill("Releasing") + R"(</Sequence></BehaviorTree></root>)";

    bt_run::Batch batch([&](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); },
                        {.quantity = 4, .instances = 3}, "urn:process");
    BT::NodeStatus status = BT::NodeStatus::RUNNING;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (status == BT::NodeStatus::RUNNING && std::chrono::steady_clock::now() < deadline)
    {
        status = batch.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    ASSERT_EQ(status, BT::NodeStatus::SUCCESS);
    EXPECT_EQ(batch.succeeded(), 4u);
    EXPECT_GE(station.longest_queue, 2u) << "instances waited in the station's queue";
    EXPECT_EQ(station.most_dispensing, 1) << "the station served one unit at a time";
    ASSERT_EQ(station.served.size(), 4u);
    std::set<std::string> units;
    for (const auto &unit : batch.units())
        units.insert(unit.unit.substr(9));
    EXPECT_EQ(std::set<std::string>(station.served.begin(), station.served.end()), units) << "every unit served once";
    EXPECT_TRUE(station.queue.empty()) << "every unit released the station";
}
