// A batch as the controller runs it (plan D31, D35): one tree per unit, at most `instances` at once, units admitted
// until the quantity is reached, a finished unit's slot given to the next.

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>

#include "bt/batch.h"
#include "bt/nodes.h"
#include "bt/run_metrics.h"

using bt_run::Batch;
using bt_run::BatchOptions;

namespace
{
    /// Shared by the instances' nodes: who is working, and the most at once.
    struct Line
    {
        int working = 0;
        int most = 0;
        std::vector<std::string> log; // "start <unit>", "end <unit>"
    };

    /// RUNNING for `ticks` ticks, as a skill would be while its call runs; fails the unit whose ordinal is `fail`.
    class Work : public BT::StatefulActionNode
    {
    public:
        Work(const std::string &name, const BT::NodeConfig &config, Line &line)
            : BT::StatefulActionNode(name, config), line_(line) {}
        static BT::PortsList providedPorts()
        {
            return {BT::InputPort<int>("ticks"), BT::InputPort<int>("fail", 0, ""), BT::InputPort<std::string>("unit"),
                    BT::InputPort<int>("ordinal")};
        }
        BT::NodeStatus onStart() override
        {
            left_ = getInput<int>("ticks").value();
            line_.working++;
            line_.most = std::max(line_.most, line_.working);
            line_.log.push_back("start " + getInput<std::string>("unit").value());
            return BT::NodeStatus::RUNNING;
        }
        BT::NodeStatus onRunning() override
        {
            if (--left_ > 0)
                return BT::NodeStatus::RUNNING;
            line_.working--;
            line_.log.push_back("end " + getInput<std::string>("unit").value());
            return getInput<int>("ordinal").value() == getInput<int>("fail").value() ? BT::NodeStatus::FAILURE
                                                                                     : BT::NodeStatus::SUCCESS;
        }
        void onHalted() override { line_.working--; halted++; }
        static inline int halted = 0;

    private:
        Line &line_;
        int left_ = 0;
    };

    /// Throws for the unit whose ordinal is `ordinal`, as a node whose port or capability is wrong would.
    class Throws : public BT::SyncActionNode
    {
    public:
        Throws(const std::string &name, const BT::NodeConfig &config) : BT::SyncActionNode(name, config) {}
        static BT::PortsList providedPorts() { return {BT::InputPort<int>("ordinal"), BT::InputPort<int>("at")}; }
        BT::NodeStatus tick() override
        {
            if (getInput<int>("ordinal").value() == getInput<int>("at").value())
                throw BT::RuntimeError("no capability Fill");
            return BT::NodeStatus::SUCCESS;
        }
    };

    struct Fixture : ::testing::Test
    {
        Line line;
        BT::BehaviorTreeFactory factory;
        Fixture()
        {
            factory.registerNodeType<Work>("Work", std::ref(line));
            factory.registerNodeType<Throws>("Throws");
            factory.registerNodeType<bt_nodes::WaitTurn>("WaitTurn");
            Work::halted = 0;
        }

        Batch::MakeTree tree(int ticks, int fail = 0)
        {
            const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
                <Work ticks=")" + std::to_string(ticks) + R"(" fail=")" + std::to_string(fail) +
                                    R"(" unit="{unit}" ordinal="{ordinal}"/></BehaviorTree></root>)";
            return [this, xml](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); };
        }

        static BT::NodeStatus runToEnd(Batch &batch, int max_ticks = 1000)
        {
            for (int i = 0; i < max_ticks; ++i)
                if (auto status = batch.tick(); status != BT::NodeStatus::RUNNING)
                    return status;
            return BT::NodeStatus::RUNNING;
        }
    };
}

TEST_F(Fixture, MakesTheQuantityWithAtMostTheInstancesAtOnce)
{
    Batch batch(tree(3), {.quantity = 5, .instances = 2}, "urn:process");
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(batch.admitted(), 5u);
    EXPECT_EQ(batch.succeeded(), 5u);
    EXPECT_EQ(line.most, 2) << "the WIP limit holds, and is reached";

    std::set<std::string> units;
    for (const auto &unit : batch.units())
    {
        EXPECT_EQ(unit.unit.rfind("urn:uuid:", 0), 0u);
        units.insert(unit.unit);
    }
    EXPECT_EQ(units.size(), 5u) << "every unit its own IRI";
    EXPECT_EQ(line.log[0].substr(0, 6), "start ");
    EXPECT_EQ(line.log[1].substr(0, 6), "start ") << "the second unit starts before the first ends";
}

TEST_F(Fixture, AFinishedUnitsSlotGoesToTheNext)
{
    Batch batch(tree(2), {.quantity = 3, .instances = 2}, "urn:process");
    std::vector<std::pair<std::size_t, std::size_t>> admitted; // (ordinal, slot)
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &) { admitted.emplace_back(unit.ordinal, unit.slot); };
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(admitted, (std::vector<std::pair<std::size_t, std::size_t>>{{1, 0}, {2, 1}, {3, 0}}));
}

TEST_F(Fixture, AFailedUnitFailsTheBatchButNotTheOthers)
{
    Batch batch(tree(2, /*fail ordinal*/ 2), {.quantity = 4, .instances = 2}, "urn:process");
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(batch.admitted(), 4u);
    EXPECT_EQ(batch.succeeded(), 3u);
    EXPECT_EQ(batch.failed(), 1u);
    EXPECT_EQ(batch.units()[1].status, BT::NodeStatus::FAILURE);
}

TEST_F(Fixture, ANodeThatThrowsFailsItsUnitOnlyAndSaysWhichNodeAndWhy)
{
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <Work ticks="2" unit="{unit}" ordinal="{ordinal}"/>
        <Throws name="Resolve" ordinal="{ordinal}" at="2"/>
    </Sequence></BehaviorTree></root>)";
    Batch batch([this, xml](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); },
                {.quantity = 3, .instances = 2}, "urn:process");
    std::vector<std::string> ended;
    batch.on_ended = [&](const bt_run::UnitRecord &unit, BT::Tree &) { ended.push_back(unit.error); };
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE) << "no exception out of the batch";
    EXPECT_EQ(batch.succeeded(), 2u);
    const auto &failed = batch.units()[1];
    EXPECT_EQ(failed.status, BT::NodeStatus::FAILURE);
    EXPECT_EQ(failed.error, "no capability Fill");
    EXPECT_NE(failed.error_node.find("Resolve"), std::string::npos) << failed.error_node;
    EXPECT_EQ(std::count(ended.begin(), ended.end(), "no capability Fill"), 1) << "reported when the unit ends";
}

TEST_F(Fixture, TheTreesTakeTheirTurnsFromTheBatchsLedgerAndAnEndedTaskLeavesIt)
{
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
        <WaitTurn resource="urn:shuttle"><Work ticks="2" unit="{unit}" ordinal="{ordinal}"/></WaitTurn>
    </BehaviorTree></root>)";
    Batch batch([this, xml](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); },
                {.quantity = 2, .instances = 2}, "urn:process");
    std::vector<std::string> tasks;
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &)
    {
        tasks.push_back(unit.task);
        if (unit.ordinal == 1) // the schedule puts another task before the first on the shuttle
        {
            batch.turns().set({{"urn:shuttle", {"urn:task:earlier", unit.task}}});
            batch.turns().admit("urn:task:earlier"); // spawned elsewhere (a task's turn counts once it is)
        }
    };
    for (int i = 0; i < 5; ++i)
        batch.tick();
    EXPECT_EQ(batch.succeeded(), 1u) << "the second unit, which the schedule did not place on the shuttle, went on";
    EXPECT_EQ(line.log.size(), 2u) << "the first has not started";
    batch.turns().drop("urn:task:earlier");
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_TRUE(batch.turns().order().at("urn:shuttle").empty()) << "its turn taken";
}

TEST_F(Fixture, AFailedUnitIsReplacedOnlyWhenAsked)
{
    Batch batch(tree(1, 1), {.quantity = 3, .instances = 1, .replace_failed = true}, "urn:process");
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(batch.admitted(), 4u);
    EXPECT_EQ(batch.succeeded(), 3u) << "the quantity is made";
}

TEST_F(Fixture, NoMoreInstancesThanUnits)
{
    Batch batch(tree(2), {.quantity = 2, .instances = 5}, "urn:process");
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(batch.admitted(), 2u);
    EXPECT_EQ(line.most, 2);
}

TEST_F(Fixture, EachInstanceHasItsOwnBlackboard)
{
    Batch batch(tree(1), {.quantity = 2, .instances = 2}, "urn:process-1");
    std::map<std::size_t, std::string> seen;
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &t)
    {
        seen[unit.ordinal] = t.rootBlackboard()->get<std::string>("unit");
        EXPECT_EQ(t.rootBlackboard()->get<std::string>("ProcessAASId"), "urn:process-1");
        EXPECT_EQ(t.rootBlackboard()->get<int>("ordinal"), static_cast<int>(unit.ordinal));
    };
    runToEnd(batch);
    ASSERT_EQ(seen.size(), 2u);
    EXPECT_NE(seen[1], seen[2]);
    EXPECT_EQ(seen[1], batch.units()[0].unit);
}

TEST_F(Fixture, EachUnitIsMadeByATaskOfTheProcess)
{
    // D50: the task occupies the resources, and its IRI is the Session of every call it makes
    const std::string process = "https://smartproductionlab.aau.dk/aas/Vial2mLProcessAAS";
    Batch batch(tree(1), {.quantity = 2, .instances = 2}, process);
    std::map<std::size_t, std::string> tasks;
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &t)
    {
        tasks[unit.ordinal] = t.rootBlackboard()->get<std::string>("task");
        EXPECT_EQ(tasks[unit.ordinal], unit.task);
    };
    runToEnd(batch);
    ASSERT_EQ(tasks.size(), 2u);
    EXPECT_NE(tasks[1], tasks[2]);
    for (const auto &[ordinal, task] : tasks)
    {
        EXPECT_EQ(task.rfind(process + "/tasks/", 0), 0u) << task;
        EXPECT_EQ(task.size(), process.size() + 7 + 36) << task;
    }
    EXPECT_EQ(bt_run::taskIri(process + "/", "x"), process + "/tasks/x");
    EXPECT_EQ(bt_run::taskIri("", "x"), "urn:uuid:x");
}

TEST_F(Fixture, HaltingStopsEveryRunningInstance)
{
    Batch batch(tree(100), {.quantity = 5, .instances = 3}, "urn:process");
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(batch.tick(), BT::NodeStatus::RUNNING);
    EXPECT_EQ(batch.running(), 3u);
    batch.halt();
    EXPECT_EQ(Work::halted, 3);
    EXPECT_EQ(line.working, 0);
}

TEST_F(Fixture, NoInstancesGivenSpawnsEveryUnitsTreeAtOnce)
{
    Batch batch(tree(3), {.quantity = 4, .instances = 0}, "urn:process");
    batch.tick();
    EXPECT_EQ(batch.running(), 4u) << "every task spawned, the schedule's turns to order them";
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_THROW(Batch(tree(1), {.quantity = 0, .instances = 0}, "urn:process"), std::invalid_argument);
}

TEST_F(Fixture, MetricsReportEachUnitAndTheNodesSummedOverUnits)
{
    Batch batch(tree(2, 3), {.quantity = 3, .instances = 2}, "urn:process");
    bt_run::RunMetrics metrics;
    metrics.begin("run-1", "urn:process", "bt-test", batch.options());
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &t) { metrics.unitAdmitted(unit, t); };
    batch.on_ended = [&](const bt_run::UnitRecord &unit, BT::Tree &t) { metrics.unitEnded(unit, t); };
    const auto status = runToEnd(batch);
    const auto report = metrics.report(status);

    EXPECT_EQ(report["final_status"], "FAILURE");
    EXPECT_EQ(report["quantity"], 3);
    EXPECT_EQ(report["instances"], 2);
    EXPECT_EQ(report["units_ended"], 3);
    EXPECT_EQ(report["units_succeeded"], 2);
    ASSERT_EQ(report["units"].size(), 3u);
    EXPECT_EQ(report["units"][0]["unit"], batch.units()[0].unit);
    ASSERT_EQ(report["by_node"].size(), 1u) << "one node, summed over the units";
    EXPECT_EQ(report["by_node"][0]["success"], 2);
    EXPECT_EQ(report["by_node"][0]["failure"], 1);
    EXPECT_EQ(report["by_category"]["action"]["success"], 2);
}
