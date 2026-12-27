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
    const std::string process = "https://smartproductionlab.aau.dk/aas/Vial2mLProcess";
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

TEST_F(Fixture, AFailedUnitsReleaseRunsInItsSlotBeforeItEndsAndItsTurnsPassAtOnce)
{
    // Release on failure (spec 17.4, D62): the tree is built when the unit fails, on its blackboard.
    Batch batch(tree(2, /*fail ordinal*/ 1), {.quantity = 2, .instances = 1}, "urn:process");
    std::vector<std::string> events;
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &)
    {
        if (unit.ordinal == 1)
            batch.turns().set({{"urn:module", {unit.task}}});
    };
    batch.make_release = [&](const bt_run::UnitRecord &unit, BT::Blackboard::Ptr blackboard) -> std::optional<BT::Tree>
    {
        events.push_back("release " + std::to_string(unit.ordinal));
        EXPECT_TRUE(batch.turns().order().at("urn:module").empty()) << "its turns passed on when it failed";
        EXPECT_EQ(blackboard->get<std::string>("unit"), unit.unit) << "on the unit's own blackboard";
        return factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="Release">
            <Work ticks="3" unit="{unit}" ordinal="{ordinal}"/></BehaviorTree></root>)", blackboard);
    };
    batch.on_released = [&](const bt_run::UnitRecord &unit, BT::NodeStatus status)
    { events.push_back("released " + std::to_string(unit.ordinal) + " " + BT::toStr(status)); };
    batch.on_ended = [&](const bt_run::UnitRecord &unit, BT::Tree &)
    { events.push_back("ended " + std::to_string(unit.ordinal) + " " + BT::toStr(unit.status)); };
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(events, (std::vector<std::string>{"release 1", "released 1 SUCCESS", "ended 1 FAILURE", "ended 2 SUCCESS"}));
    EXPECT_EQ(line.log.size(), 6u) << "the unit's work, its release's, then the next unit's: the slot was its until released";
}

TEST_F(Fixture, AFailedUnitsReleaseWaitsUntilItMayBeginAndTheUnitKeepsItsSlot)
{
    // Its calls are still on their way, or one got no answer (plan 4.19 (i)): the others go on, nothing is admitted.
    bt_run::BatchOptions options{.quantity = 3, .instances = 2};
    options.tasks = {"urn:task:a", "urn:task:b", "urn:task:c"}; // named, as a schedule does: only these are asked about
    Batch batch(tree(2, /*fail ordinal*/ 1), options, "urn:process");
    bool may = false;
    std::vector<std::string> events;
    batch.on_admitted = [&](const bt_run::UnitRecord &unit, BT::Tree &)
    {
        if (unit.ordinal == 1)
            batch.turns().set({{"urn:module", {unit.task}}});
    };
    batch.on_failed = [&](const bt_run::UnitRecord &unit)
    {
        events.push_back("failed " + std::to_string(unit.ordinal));
        EXPECT_TRUE(batch.turns().order().at("urn:module").empty()) << "its turns pass on when it fails, not when it is released";
    };
    batch.may_release = [&](const bt_run::UnitRecord &unit) { EXPECT_EQ(unit.ordinal, 1u); return may; };
    batch.may_admit = [&](const std::string &) { return batch.working().size() == batch.running(); };
    batch.make_release = [&](const bt_run::UnitRecord &unit, BT::Blackboard::Ptr) -> std::optional<BT::Tree>
    { events.push_back("release " + std::to_string(unit.ordinal)); return std::nullopt; };
    batch.on_ended = [&](const bt_run::UnitRecord &unit, BT::Tree &) { events.push_back("ended " + std::to_string(unit.ordinal)); };
    for (int i = 0; i < 20; ++i)
        ASSERT_EQ(batch.tick(), BT::NodeStatus::RUNNING);
    EXPECT_EQ(events, (std::vector<std::string>{"failed 1", "ended 2"})) << "said once, and not released";
    EXPECT_EQ(batch.running(), 1u);
    EXPECT_TRUE(batch.working().empty()) << "its tree has failed";
    EXPECT_EQ(batch.admitted(), 2u);
    may = true;
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(events, (std::vector<std::string>{"failed 1", "ended 2", "release 1", "ended 1", "ended 3"}));
}

TEST_F(Fixture, AFailedUnitWithNothingToReleaseEndsAtOnce)
{
    Batch batch(tree(1, 1), {.quantity = 1, .instances = 1}, "urn:process");
    int asked = 0;
    batch.make_release = [&](const bt_run::UnitRecord &, BT::Blackboard::Ptr) -> std::optional<BT::Tree> { ++asked; return std::nullopt; };
    EXPECT_EQ(batch.tick(), BT::NodeStatus::RUNNING);
    EXPECT_EQ(batch.tick(), BT::NodeStatus::FAILURE) << "ended on the tick it failed";
    EXPECT_EQ(asked, 1);
}

TEST_F(Fixture, AReleaseThatFailsStillEndsTheUnitAndKeepsItsOwnError)
{
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
        <Throws name="Resolve" ordinal="{ordinal}" at="1"/></BehaviorTree></root>)";
    Batch batch([this, xml](BT::Blackboard::Ptr blackboard) { return factory.createTreeFromText(xml, blackboard); },
                {.quantity = 1, .instances = 1}, "urn:process");
    batch.make_release = [&](const bt_run::UnitRecord &, BT::Blackboard::Ptr blackboard) -> std::optional<BT::Tree>
    {
        return factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="Release">
            <Throws name="Release" ordinal="1" at="1"/></BehaviorTree></root>)", blackboard);
    };
    BT::NodeStatus released = BT::NodeStatus::IDLE;
    batch.on_released = [&](const bt_run::UnitRecord &, BT::NodeStatus status) { released = status; };
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(released, BT::NodeStatus::FAILURE);
    EXPECT_NE(batch.units()[0].error_node.find("Resolve"), std::string::npos) << "the unit's own error, not its release's";
}

// ── Rescheduling (D67) ──

TEST_F(Fixture, AUnitIsAdmittedOnceItMayAndTheOnesToComeCanBeReplanned)
{
    Batch batch(tree(2), {.quantity = 3, .instances = 3, .tasks = {"a", "b", "c"}}, "urn:process");
    std::set<std::string> open{"a"};
    batch.may_admit = [&](const std::string &task) { return open.count(task) > 0; };
    batch.tick();
    EXPECT_EQ(batch.admitted(), 1u);
    EXPECT_EQ(batch.pending(), (std::vector<std::string>{"b", "c"}));
    EXPECT_EQ(batch.working(), (std::vector<std::string>{"a"}));
    batch.replan({"c", "b"});
    open = {"c"};
    batch.tick();
    ASSERT_EQ(batch.admitted(), 2u);
    EXPECT_EQ(batch.units()[1].task, "c");
    open = {"b"};
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(batch.succeeded(), 3u);
}

TEST_F(Fixture, AUnitThatExistsStaysWithItsTaskWhateverTheOrder)
{
    // D66 (5): the vial a recovery takes off; a reschedule must not give it to another task
    Batch batch(tree(2), {.quantity = 3, .instances = 1, .tasks = {"a", "b", "c"}, .units = {{"a", "urn:vial:a"}, {"b", "urn:vial:b"}}},
                "urn:process");
    batch.may_admit = [](const std::string &) { return false; };
    batch.tick();
    batch.replan({"c", "b", "a"});
    batch.may_admit = nullptr;
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    ASSERT_EQ(batch.units().size(), 3u);
    EXPECT_EQ(batch.units()[0].task, "c");
    EXPECT_FALSE(batch.units()[0].given);
    EXPECT_EQ(batch.units()[0].unit.rfind("urn:uuid:", 0), 0u);
    EXPECT_EQ(batch.units()[1].unit, "urn:vial:b");
    EXPECT_EQ(batch.units()[2].unit, "urn:vial:a");
    EXPECT_TRUE(batch.units()[1].given && batch.units()[2].given);
}

TEST_F(Fixture, AClosedBatchEndsWithTheUnitsItHasAndDidNotMakeItsQuantity)
{
    Batch batch(tree(2), {.quantity = 3, .instances = 3, .tasks = {"a", "b", "c"}}, "urn:process");
    batch.may_admit = [](const std::string &task) { return task == "a"; };
    batch.tick();
    EXPECT_EQ(batch.toCome(), 2u);
    batch.close();
    EXPECT_EQ(batch.toCome(), 0u);
    EXPECT_TRUE(batch.pending().empty());
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE);
    EXPECT_EQ(batch.succeeded(), 1u);
}

TEST_F(Fixture, UnitsWithoutANamedTaskAreToComeToo)
{
    Batch batch(tree(2), {.quantity = 3, .instances = 1}, "urn:process"); // without a schedule: nothing is `pending`
    batch.tick();
    EXPECT_TRUE(batch.pending().empty());
    EXPECT_EQ(batch.toCome(), 2u);
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(batch.toCome(), 0u);
}

TEST_F(Fixture, ACompletedBatchEndsItsUnitsAndNobodyWaitsForThoseNotAdmitted)
{
    Batch batch(tree(2), {.quantity = 3, .instances = 3, .tasks = {"a", "b", "c"}}, "urn:process");
    batch.may_admit = [](const std::string &task) { return task == "a"; };
    batch.tick();
    batch.turns().set({{"press", {"b", "a", "c"}}});
    EXPECT_FALSE(batch.closed());
    batch.complete();
    EXPECT_TRUE(batch.closed());
    EXPECT_EQ(batch.turns().order().at("press"), (std::deque<std::string>{"a"}));
    batch.may_admit = nullptr;
    EXPECT_EQ(runToEnd(batch), BT::NodeStatus::FAILURE) << "it did not make its quantity";
    EXPECT_EQ(batch.admitted(), 1u);
    EXPECT_EQ(batch.succeeded(), 1u);
}

TEST(Turns, ANewOrderHoldsOnlyWhereTheLineDidNotContradictItMeanwhile)
{
    bt_nodes::TurnLedger turns;
    for (const auto *task : {"a", "b", "c"})
        turns.admit(task);
    turns.set({{"press", {"a", "b", "c"}}});
    turns.mark();
    turns.passes("press", "a");
    EXPECT_EQ(turns.passing("a"), (std::set<std::string>{"press"}));
    EXPECT_FALSE(turns.replace({{"press", {"b", "a", "c"}}})) << "a is next on it already";
    turns.taken("press", "a");
    EXPECT_FALSE(turns.replace({{"press", {"c", "a", "b"}}})) << "a had its turn before c";
    EXPECT_TRUE(turns.mayOccupy("press", "b")) << "the order that stood stands";
    EXPECT_TRUE(turns.replace({{"press", {"a", "c", "b"}}}));
    EXPECT_TRUE(turns.mayOccupy("press", "c")) << "a's turn is over in the new order too";
    EXPECT_FALSE(turns.mayOccupy("press", "b"));
}

TEST(Turns, TwoPastTheirTurnsMayReachItInEitherOrderAndAnOvertakingIsNoticed)
{
    bt_nodes::TurnLedger turns;
    turns.set({{"press", {"late", "early", "other"}}});
    turns.admit("early");
    EXPECT_TRUE(turns.mayOccupy("press", "early")) << "the one before it is not admitted";
    turns.passes("press", "early");
    EXPECT_TRUE(turns.overtaken());
    turns.admit("late");
    turns.passes("press", "late");
    turns.mark();
    EXPECT_FALSE(turns.replace({{"press", {"other", "early", "late"}}}));
    EXPECT_TRUE(turns.replace({{"press", {"early", "late", "other"}}}));
    EXPECT_FALSE(turns.overtaken());
}
