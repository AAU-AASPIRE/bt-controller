// The tree's nodes on the execution model, in trees built by BehaviorTree.CPP from XML: a unit minted and admitted,
// a condition and a lookup as compiled queries, a call whose outcome the tree branches on.

#include <gtest/gtest.h>

#include <atomic>
#include <functional>
#include <thread>

#include "bt/nodes.h"

using namespace bt_nodes;
using nlohmann::json;
using state::Row;
using state::Term;

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string MODULE = "https://smartproductionlab.aau.dk/aas/FillingModule";

    struct FakeStore : state::StateStore
    {
        std::vector<std::string> log;
        std::function<bool(const std::string &)> answer = [](const std::string &) { return true; };
        std::function<std::vector<Row>(const std::string &)> rows = [](const std::string &)
        { return std::vector<Row>{{{"station", Term::iri(MODULE)}, {"volume", Term::literal(2.0)}}}; };
        bool ask(const std::string &q) override { log.push_back("ask " + q); return answer(q); }
        std::vector<Row> select(const std::string &q) override { log.push_back("select " + q); return rows(q); }
        void update(const std::string &u) override { log.push_back("update " + u); }
    };

    struct FakeInvoker : exec::Invoker
    {
        std::atomic<bool> hold{false};
        std::function<json(const json &)> answer = [](const json &) { return json{{"Weight", 2.0}}; };
        json invoke(const exec::OperationRef &, const json &inputs) override
        {
            while (hold)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return answer(inputs);
        }
    };

    struct Fixture : ::testing::Test
    {
        FakeStore store;
        FakeInvoker invoker;
        NodeContext context;
        BT::BehaviorTreeFactory factory;

        Fixture()
        {
            context.store = &store;
            context.invoker = &invoker;
            context.writer = "bt:test";
            registerNodes(factory, context);
            exec::CallSpec fill;
            fill.subjects = {{"module", Term::iri(""), nullptr, ""}, {"unit", Term::iri(""), nullptr, ""}};
            fill.pre = "ASK { $unit ?p ?o }";
            fill.translation = std::make_shared<lua_host::Translation>(
                "function call(s) return { Unit = s[2].id } end",
                "function reply(o) if o.Weight > 2.1 then return { ok = true, outcome = 'OutOfTolerance' } end "
                "return { ok = true, outcome = 'InTolerance' } end");
            fill.outcomes["InTolerance"] = {"INSERT DATA { $unit <urn:p#result> 'in' }", {}};
            fill.outcomes["OutOfTolerance"] = {"INSERT DATA { $unit <urn:p#result> 'out' }", {}};
            context.calls.put("fill", fill);
        }

        BT::NodeStatus run(BT::Tree &tree)
        {
            return tree.tickWhileRunning(std::chrono::milliseconds(1));
        }
    };

    const std::string TREE = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Update update="INSERT DATA { $unit &lt;urn:p#admitted&gt; true }" bindings="unit={unit}"/>
        <Bind query="SELECT ?station ?volume WHERE { ?station &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Predicate query="ASK { $station &lt;urn:p#free&gt; true }" bindings="station={station}"/>
        <Skill call="fill" bindings="unit={unit}; module={station}" outcome="{outcome}" error="{error}"/>
        <Script code="branch := outcome == 'InTolerance' ? 'stopper' : 'reject'"/>
    </Sequence></BehaviorTree></root>)";
}

TEST(Bindings, ResolveFromTheBlackboardOrAsWritten)
{
    auto blackboard = BT::Blackboard::create();
    blackboard->set("unit", std::string("urn:uuid:1"));
    const auto bindings = resolveBindings(" unit = {unit} ; module=" + MODULE + ";", *blackboard);
    EXPECT_EQ(bindings.at("unit"), Term::iri("urn:uuid:1"));
    EXPECT_EQ(bindings.at("module"), Term::iri(MODULE));
    EXPECT_THROW(resolveBindings("unit={missing}", *blackboard), BT::RuntimeError);
    EXPECT_THROW(resolveBindings("unit", *blackboard), BT::RuntimeError);
    EXPECT_THROW(resolveBindings("a=urn:x;a=urn:y", *blackboard), BT::RuntimeError);
}

TEST_F(Fixture, AUnitIsMintedAdmittedAndCarriedThroughACall)
{
    auto tree = factory.createTreeFromText(TREE);
    ASSERT_EQ(run(tree), BT::NodeStatus::SUCCESS);
    const auto unit = tree.rootBlackboard()->get<std::string>("unit");
    EXPECT_EQ(unit.rfind("urn:uuid:", 0), 0u);
    EXPECT_EQ(tree.rootBlackboard()->get<std::string>("station"), MODULE);
    EXPECT_EQ(tree.rootBlackboard()->get<double>("volume"), 2.0);
    EXPECT_EQ(tree.rootBlackboard()->get<std::string>("outcome"), "InTolerance");
    EXPECT_EQ(tree.rootBlackboard()->get<std::string>("branch"), "stopper");

    ASSERT_EQ(store.log.size(), 5u); // admit, look up, the condition, the call's Pre, its End effects
    EXPECT_EQ(store.log[0], "update INSERT DATA { <" + unit + "> <urn:p#admitted> true }");
    EXPECT_EQ(store.log[1], "select SELECT ?station ?volume WHERE { ?station <urn:p#serves> <" + unit + "> }");
    EXPECT_EQ(store.log[2], "ask ASK { <" + MODULE + "> <urn:p#free> true }");
    EXPECT_EQ(store.log[3], "ask ASK { <" + unit + "> ?p ?o }");
    EXPECT_EQ(store.log[4], "update INSERT DATA { <" + unit + "> <urn:p#result> 'in' }");
}

TEST_F(Fixture, TheTreeBranchesOnTheOutcome)
{
    invoker.answer = [](const json &) { return json{{"Weight", 2.5}}; };
    auto tree = factory.createTreeFromText(TREE);
    ASSERT_EQ(run(tree), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(tree.rootBlackboard()->get<std::string>("outcome"), "OutOfTolerance");
    EXPECT_EQ(tree.rootBlackboard()->get<std::string>("branch"), "reject");
}

TEST_F(Fixture, AConditionThatDoesNotHoldOrCannotBeAnsweredFails)
{
    store.answer = [](const std::string &q) { return q.find("free") == std::string::npos; };
    auto busy = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(busy), BT::NodeStatus::FAILURE);

    store.answer = [](const std::string &) -> bool { throw state::StoreError("down"); };
    auto down = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(down), BT::NodeStatus::FAILURE);
}

TEST_F(Fixture, ALookupWithoutARowFails)
{
    store.rows = [](const std::string &) { return std::vector<Row>{}; };
    auto tree = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(tree), BT::NodeStatus::FAILURE);
}

TEST_F(Fixture, TheSkillRunsWhileTheTreeTicksAndCanBeHalted)
{
    invoker.hold = true;
    auto tree = factory.createTreeFromText(TREE);
    EXPECT_EQ(tree.tickOnce(), BT::NodeStatus::RUNNING);
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(tree.tickOnce(), BT::NodeStatus::RUNNING) << "a running call does not block the tick";
    tree.haltTree();
    invoker.hold = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the halted call ends on its own thread
}

TEST_F(Fixture, AnUnknownCallOrAnUnboundSubjectStopsTheTree)
{
    auto unknown = factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="T">
        <Skill call="nothing" bindings=""/></BehaviorTree></root>)");
    EXPECT_THROW(run(unknown), BT::RuntimeError);
    auto unbound = factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="T">
        <Skill call="fill" bindings="unit=urn:uuid:1"/></BehaviorTree></root>)");
    EXPECT_THROW(run(unbound), BT::RuntimeError);
}
