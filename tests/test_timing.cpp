// The line's time (plan D80): the real clocks by default, and simulated time, in which the controller's own code runs
// faster than real time: a batch at a station, a claim's pauses, an effect that never shows.

#include <gtest/gtest.h>

#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include "bt/batch.h"
#include "bt/nodes.h"
#include "call_helpers.h"
#include "timing.h"

using nlohmann::json;
using namespace std::chrono_literals;

namespace
{
    const auto START = std::chrono::system_clock::time_point(1800000000s);

    constexpr double READINGS = 1e-3; // s: what reading the clock may add to it, a nanosecond each

    struct Simulated : ::testing::Test
    {
        std::chrono::steady_clock::time_point real = std::chrono::steady_clock::now();
        void SetUp() override { timing::install(std::make_shared<timing::SimulatedTime>(START)); }
        void TearDown() override { timing::install(nullptr); }

        static double passed() { return std::chrono::duration<double>(timing::Clock::now() - START).count(); }
        double reallyPassed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - real).count(); }
    };

    struct Store : state::StateStore
    {
        bool holds = true;
        bool ask(const std::string &) override { return holds; }
        std::vector<state::Row> select(const std::string &) override { return {}; }
        void update(const std::string &) override {}
    };

    /// A station that serves one unit at a time and takes 10 s of the line's time to do it.
    struct Station : exec::Invoker
    {
        std::mutex mutex;
        std::string serves;
        std::set<std::string> served;

        json invoke(const exec::OperationRef &operation, const json &inputs) override
        {
            const std::string uuid = inputs.at("Uuid");
            const std::string command = operation.id_short_path.substr(0, operation.id_short_path.find('/'));
            const auto answer = [&](bool ok) { return json{{"State", ok ? "SUCCESS" : "FAILURE"}, {"Uuid", uuid}}; };
            if (command == "Occupy")
                while (true)
                {
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (serves.empty())
                        {
                            serves = uuid;
                            return answer(true);
                        }
                    }
                    timing::sleepFor(10ms);
                }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (serves != uuid)
                    return answer(false);
            }
            if (command == "Dispense")
                timing::sleepFor(10s);
            std::lock_guard<std::mutex> lock(mutex);
            if (command == "Dispense")
                served.insert(uuid);
            else
                serves.clear();
            return answer(true);
        }
    };

    struct Capabilities : exec::CapabilityResolver
    {
        std::shared_ptr<const exec::ResolvedCapability> capability(const json &keys) override
        {
            namespace ch = call_helpers;
            auto c = std::make_shared<exec::ResolvedCapability>();
            const std::string name = keys.at(1).at("value");
            c->container = name;
            c->call = ch::model(ch::call({ch::input("Uuid", ch::valueReference(ch::subject(1)), true)}, {ch::success("State", "SUCCESS")}));
            c->call_hash = exec::callHash(c->call->call);
            c->operation = {"urn:skills", (name == "Occupying" ? "Occupy" : name == "Releasing" ? "Release" : "Dispense") + std::string("/Start/Start")};
            c->subjects = {json::object(), json::object()};
            return c;
        }
        json elementValue(const json &) override { return nullptr; }
    };

    std::string skill(const std::string &capability)
    {
        return R"(<Skill capability='[{"type":"Submodel","value":"urn:cd"},{"type":"SubmodelElementCollection","value":")" + capability +
               R"("}]' subjects='[{"id":"urn:station"},{"key":"unit"}]'/>)";
    }

    std::string treeOf(const std::string &nodes)
    {
        return R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>)" + nodes + "</Sequence></BehaviorTree></root>";
    }

    /// Ticked as the controller's loop ticks it: every 100 ms of the line's time.
    BT::NodeStatus run(BT::Tree &tree)
    {
        while (true)
        {
            const auto status = tree.tickOnce();
            if (status != BT::NodeStatus::RUNNING)
                return status;
            timing::sleepFor(100ms);
        }
    }
}

TEST(RealTime, IsTheComputersClocksUnlessAnotherIsInstalled)
{
    const auto before = std::chrono::system_clock::now();
    const auto now = timing::Clock::now();
    EXPECT_GE(now, before);
    EXPECT_LE(now, std::chrono::system_clock::now());
    const auto started = std::chrono::steady_clock::now();
    timing::sleepFor(20ms);
    EXPECT_GE(std::chrono::steady_clock::now() - started, 20ms);
}

TEST_F(Simulated, AnHourPassesAtOnce)
{
    timing::Working working;
    const auto steady = timing::Steady::now();
    timing::sleepFor(1h);
    EXPECT_NEAR(passed(), 3600.0, READINGS);
    EXPECT_NEAR(std::chrono::duration<double>(timing::Steady::now() - steady).count(), 3600.0, READINGS);
    EXPECT_LT(reallyPassed(), 5.0);
}

TEST_F(Simulated, StandsStillWhileAThreadWorks)
{
    timing::Working working;
    std::chrono::system_clock::time_point seen;
    std::thread computes([&seen, busy = timing::Working()]() mutable
                         {
        std::this_thread::sleep_for(50ms); // real: it computes
        seen = timing::Clock::now();
        busy.done(); });
    timing::sleepFor(1s);
    EXPECT_NEAR(std::chrono::duration<double>(seen - START).count(), 0.0, READINGS);
    EXPECT_NEAR(passed(), 1.0, READINGS);
    computes.join();
}

TEST_F(Simulated, WakesThreadsInTheOrderOfTheirTimes)
{
    std::mutex mutex;
    std::vector<std::pair<int, double>> woken;
    std::vector<std::thread> threads;
    {
        timing::Working working; // time stands still until all have begun
        for (const int s : {3, 1, 2})
            threads.emplace_back([&, s, busy = timing::Working()]() mutable
                                 {
                for (int i = 0; i < 2; ++i)
                {
                    timing::sleepFor(std::chrono::seconds(s));
                    std::lock_guard<std::mutex> lock(mutex);
                    woken.emplace_back(s, passed());
                }
                busy.done(); });
    }
    for (auto &thread : threads)
        thread.join();
    ASSERT_EQ(woken.size(), 6u);
    for (std::size_t i = 1; i < woken.size(); ++i)
        EXPECT_LE(woken[i - 1].second, woken[i].second);
    EXPECT_EQ(woken.front().first, 1);
    EXPECT_NEAR(woken.front().second, 1.0, READINGS);
    EXPECT_EQ(woken.back().first, 3);
    EXPECT_NEAR(woken.back().second, 6.0, READINGS);
}

TEST_F(Simulated, GoesOnWithoutAThreadThatIsAway)
{
    timing::Working working;
    std::thread waits([busy = timing::Working()]() mutable
                      {
        timing::sleepFor(5s);
        busy.done(); });
    {
        timing::Away away; // as the loop does while it waits for a command
        waits.join();
    }
    EXPECT_NEAR(passed(), 5.0, READINGS);
}

TEST_F(Simulated, NoTwoReadingsAreTheSame)
{
    const auto first = timing::Clock::now();
    EXPECT_LT(first, timing::Clock::now()); // two records of one moment stay two points in the trace
}

TEST_F(Simulated, IsNotReplacedWhileAThreadUsesIt)
{
    timing::Working working;
    EXPECT_THROW(timing::install(nullptr), std::logic_error);
}

TEST_F(Simulated, RefusesAWaitItCannotKnowOf)
{
    EXPECT_THROW(timing::sleepFor(1s), std::logic_error);
}

TEST_F(Simulated, ABatchTakesTheLinesTimeNotTheComputers)
{
    Store store;
    Station station;
    Capabilities capabilities;
    bt_nodes::NodeContext context;
    context.store = &store;
    context.invoker = &station;
    context.capabilities = &capabilities;
    context.writer = "bt:test";
    BT::BehaviorTreeFactory factory;
    bt_nodes::registerNodes(factory, context);
    const auto xml = treeOf(skill("Occupying") + skill("Filling") + skill("Releasing"));

    timing::Working working;
    bt_run::Batch batch([&](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); },
                        {.quantity = 12, .instances = 3}, "urn:process");
    auto status = batch.tick();
    while (status == BT::NodeStatus::RUNNING && passed() < 1000.0)
    {
        timing::sleepFor(100ms);
        status = batch.tick();
    }
    ASSERT_EQ(status, BT::NodeStatus::SUCCESS);
    EXPECT_EQ(station.served.size(), 12u);
    EXPECT_GE(passed(), 120.0) << "one unit at a time, 10 s each";
    EXPECT_LE(passed(), 130.0) << "and little beside it: a few ticks a unit";
    EXPECT_LT(reallyPassed(), 30.0);
    for (const auto &unit : batch.units())
        EXPECT_GE(unit.ended - unit.started, 10s) << "a unit's record is on the line's time";
    RecordProperty("line_s", std::to_string(passed()));
    RecordProperty("real_s", std::to_string(reallyPassed()));
    std::cout << "the line: " << passed() << " s, computed in " << reallyPassed() << " s" << std::endl;
}

TEST_F(Simulated, PausesAndTimeoutsAreTheLines)
{
    Store store;
    store.holds = false;
    bt_nodes::NodeContext context;
    context.store = &store;
    BT::BehaviorTreeFactory factory;
    bt_nodes::registerNodes(factory, context);
    timing::Working working;

    auto pause = factory.createTreeFromText(treeOf(R"(<Pause msec="5000"/>)"));
    EXPECT_EQ(run(pause), BT::NodeStatus::SUCCESS);
    EXPECT_NEAR(passed(), 5.0, READINGS);

    auto await = factory.createTreeFromText(treeOf(R"(<AwaitQuery query="ASK { ?s ?p ?o }" timeout_ms="30000"/>)"));
    EXPECT_EQ(run(await), BT::NodeStatus::FAILURE);
    EXPECT_NEAR(passed(), 35.0, READINGS);
    EXPECT_LT(reallyPassed(), 5.0);
}
