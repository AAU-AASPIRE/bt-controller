// The tree's nodes on the execution model, in trees built by BehaviorTree.CPP from XML: a unit minted and admitted,
// a condition and a lookup as compiled queries, a call whose outcome the tree branches on.

#include <gtest/gtest.h>

#include <atomic>
#include <functional>
#include <thread>

#include "bt/nodes.h"
#include "call_helpers.h"
#include "exec/journal.h"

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

    /// The Call of the capability as the module's AAS holds it: the unit's IRI, the volume the third subject is bound to, a
    /// state variable of the station; the weight answered classifies the fill (assigned to the unit, decided by its Conditions).
    std::shared_ptr<const exec::CallModel> fillCall()
    {
        namespace ch = call_helpers;
        const std::string weight = "urn:p#Weight";
        auto call = ch::call({ch::input("Unit", ch::valueReference(ch::subject(1))),
                              ch::input("Volume", ch::valueReference(ch::subject(2))),
                              ch::input("Free", ch::fluent(0, "urn:p#free", "Fluent"))});
        auto end = ch::end({ch::assign(1, weight, ch::valueReference(ch::variable("Weight"))),
                            ch::oneOf({ch::outcome("InTolerance", {ch::relation(ch::OM + "relation1#leq", ch::fluent(1, weight), ch::value("2.1"))}),
                                       ch::outcome("OutOfTolerance", {ch::relation(ch::OM + "relation1#gt", ch::fluent(1, weight), ch::value("2.1"))})})});
        return ch::model(call, end, nlohmann::json::object(), {{3, "PumpFault"}});
    }

    /// The capability the tree runs, as the resolver would read it from the module's AAS.
    struct FakeResolver : exec::CapabilityResolver
    {
        int reads = 0;
        std::shared_ptr<const exec::ResolvedCapability> capability(const json &keys) override
        {
            ++reads;
            if (keys.at(1).at("value") != "Fill")
                throw std::runtime_error("no capability " + keys.dump());
            auto c = std::make_shared<exec::ResolvedCapability>();
            c->container = "urn:cd/Fill";
            c->call = fillCall();
            c->call_hash = exec::callHash(c->call->call);
            c->operation = {"urn:skills", "Dispensing/Start/Start"};
            c->outcomes = {"InTolerance", "OutOfTolerance"};
            c->errors = {{3, "PumpFault"}};
            c->subjects = {json::object(), json::object(), json::object()};
            return c;
        }
        json elementValue(const json &) override { return 2.0; }
    };

    struct Fixture : ::testing::Test
    {
        FakeStore store;
        FakeInvoker invoker;
        FakeResolver resolver;
        NodeContext context;
        BT::BehaviorTreeFactory factory;
        std::vector<json> calls;

        Fixture()
        {
            context.store = &store;
            context.invoker = &invoker;
            context.capabilities = &resolver;
            context.writer = "bt:test";
            registerNodes(factory, context);
            store.rows = [](const std::string &q)
            {
                if (q.find("?property ?value") != std::string::npos)
                    return q.find(MODULE) != std::string::npos
                               ? std::vector<Row>{{{"property", Term::iri("urn:p#free")}, {"value", Term::literal(true)}}}
                               : std::vector<Row>{};
                return std::vector<Row>{{{"station", Term::iri(MODULE)}, {"volume", Term::literal(2.0)}}};
            };
            invoker.answer = [this](const json &inputs)
            {
                calls.push_back(inputs);
                return json{{"Weight", 2.0}};
            };
        }

        BT::NodeStatus run(BT::Tree &tree) { return tree.tickWhileRunning(std::chrono::milliseconds(1)); }

        static void prepare(BT::Tree &tree)
        {
            tree.applyVisitor([](BT::TreeNode *node)
                              { if (auto *skill = dynamic_cast<Skill *>(node)) skill->prepare(); });
        }
    };

    const std::string CAPABILITY = R"([{"type":"Submodel","value":"urn:cd"},{"type":"SubmodelElementCollection","value":"Fill"}])";

    std::string tree(const std::string &skill_attributes)
    {
        return R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Update update="INSERT DATA { $unit &lt;urn:p#admitted&gt; true }" bindings="unit={unit}"/>
        <Bind query="SELECT ?station ?volume WHERE { ?station &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Predicate query="ASK { $station &lt;urn:p#free&gt; true }" bindings="station={station}"/>
        <Skill )" + skill_attributes + R"( outcome="{outcome}" error="{error}"/>
        <Switch2 variable="{outcome}" case_1="InTolerance" case_2="OutOfTolerance">
            <Update update="INSERT DATA { $unit &lt;urn:p#result&gt; 'in' }" bindings="unit={unit}"/>
            <Update update="INSERT DATA { $unit &lt;urn:p#result&gt; 'out' }" bindings="unit={unit}"/>
            <AlwaysFailure/>
        </Switch2>
        <AwaitQuery query="ASK { $station &lt;urn:p#idle&gt; true }" bindings="station={station}" timeout_ms="300" poll_ms="5"/>
        <Script code="branch := outcome == 'InTolerance' ? 'stopper' : 'reject'"/>
    </Sequence></BehaviorTree></root>)";
    }

    const std::string SKILL = "capability='" + CAPABILITY + "' subjects='[{\"key\":\"station\"},{\"key\":\"unit\"},"
                              "{\"id\":\"" + LAB + "FillVolume\",\"element\":[{\"type\":\"Submodel\",\"value\":\"urn:batch\"}]}]'";
    const std::string TREE = tree(SKILL);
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

TEST(Bindings, ANumberOrABooleanOnTheBlackboardIsALiteral)
{
    auto blackboard = BT::Blackboard::create();
    blackboard->set("weight", 2.02);
    blackboard->set("ok", true);
    const auto bindings = resolveBindings("w={weight};ok={ok}", *blackboard);
    EXPECT_EQ(bindings.at("w"), Term::literal(2.02));
    EXPECT_EQ(bindings.at("ok"), Term::literal(true));
}

TEST_F(Fixture, TheAnswerIsOnTheBlackboardForTheEffectsAndTheirProvenance)
{
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Bind query="SELECT ?station WHERE { ?station &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Skill )" + SKILL + R"( outcome="{outcome}" error="{error}" results="fill_"/>
        <Update update="INSERT DATA { $unit &lt;urn:p#weight&gt; $weight . &lt;urn:r&gt; &lt;urn:p#source&gt; $invocation ; &lt;urn:p#writer&gt; $writer ; &lt;urn:p#time&gt; $time }"
                bindings="unit={unit};weight={fill_Weight};invocation={fill_invocation}"/>
    </Sequence></BehaviorTree></root>)";
    auto t = factory.createTreeFromText(xml);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(t.rootBlackboard()->get<double>("fill_Weight"), 2.0);
    const auto invocation = t.rootBlackboard()->get<std::string>("fill_invocation");
    EXPECT_EQ(invocation.rfind("urn:uuid:", 0), 0u);
    const auto &update = store.log.back();
    EXPECT_NE(update.find("<urn:p#weight> \"2\"^^<http://www.w3.org/2001/XMLSchema#double>"), std::string::npos) << update;
    EXPECT_NE(update.find("<urn:p#source> <" + invocation + ">"), std::string::npos) << update;
    EXPECT_NE(update.find("<urn:p#writer> \"bt:test\"^^"), std::string::npos) << update;
    EXPECT_NE(update.find("^^<http://www.w3.org/2001/XMLSchema#dateTime>"), std::string::npos) << update;
}

TEST_F(Fixture, AUnitIsMintedAdmittedAndCarriedThroughACall)
{
    auto t = factory.createTreeFromText(TREE);
    prepare(t);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto unit = t.rootBlackboard()->get<std::string>("unit");
    EXPECT_EQ(unit.rfind("urn:uuid:", 0), 0u);
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("outcome"), "InTolerance");
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("branch"), "stopper");
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_EQ(calls[0], (json{{"Unit", unit}, {"Volume", 2.0}, {"Free", true}})) << "subjects bound, state read, element read";

    ASSERT_EQ(store.log.size(), 8u);
    EXPECT_EQ(store.log[0], "update INSERT DATA { <" + unit + "> <urn:p#admitted> true }");
    EXPECT_EQ(store.log[2], "ask ASK { <" + MODULE + "> <urn:p#free> true }");
    EXPECT_EQ(store.log[3], "select SELECT ?property ?value WHERE { GRAPH <https://smartproductionlab.aau.dk/state> { <" +
                                MODULE + "> ?property ?value } }");
    EXPECT_EQ(store.log[6], "update INSERT DATA { <" + unit + "> <urn:p#result> 'in' }");
    EXPECT_EQ(store.log[7], "ask ASK { <" + MODULE + "> <urn:p#idle> true }");
    EXPECT_EQ(resolver.reads, 1);
}

TEST_F(Fixture, TheInputsThePlanGivesAreSentAsGiven)
{
    // A JSON object as a port's value: BT.CPP would read {...} as a blackboard entry's name, the Skill reads it as written
    auto t = factory.createTreeFromText(tree(SKILL + R"( parameters='{"Volume":3.0}')"));
    prepare(t);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_EQ(calls[0].at("Volume"), 3.0);
}

TEST_F(Fixture, TheTreeBranchesOnTheOutcome)
{
    invoker.answer = [](const json &) { return json{{"Weight", 2.5}}; };
    auto t = factory.createTreeFromText(TREE);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("outcome"), "OutOfTolerance");
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("branch"), "reject");
    EXPECT_NE(store.log[6].find("'out'"), std::string::npos);
}

TEST_F(Fixture, AnObservedEffectThatDoesNotShowFailsTheTree)
{
    store.answer = [](const std::string &q) { return q.find("idle") == std::string::npos; };
    auto t = factory.createTreeFromText(TREE);
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);
    EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(300));
}

TEST_F(Fixture, AConditionThatDoesNotHoldOrCannotBeAnsweredFails)
{
    store.answer = [](const std::string &q) { return q.find("free") == std::string::npos; };
    auto busy = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(busy), BT::NodeStatus::FAILURE);
    EXPECT_TRUE(calls.empty());

    store.answer = [](const std::string &) -> bool { throw state::StoreError("down"); };
    auto down = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(down), BT::NodeStatus::FAILURE);
}

TEST_F(Fixture, ALookupWithoutARowFails)
{
    store.rows = [](const std::string &) { return std::vector<Row>{}; };
    auto t = factory.createTreeFromText(TREE);
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);
}

TEST_F(Fixture, TheSkillRunsWhileTheTreeTicksAndCanBeHalted)
{
    invoker.hold = true;
    auto t = factory.createTreeFromText(TREE);
    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING) << "a running call does not block the tick";
    t.haltTree();
    invoker.hold = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the halted call ends on its own thread
}

TEST_F(Fixture, ASkillThatDoesNotFitItsCapabilityStopsTheTreeWhenItIsBuilt)
{
    const auto fails = [&](const std::string &attributes)
    {
        auto t = factory.createTreeFromText(tree(attributes));
        EXPECT_THROW(prepare(t), BT::RuntimeError) << attributes;
    };
    fails("capability='[{\"type\":\"Submodel\",\"value\":\"urn:cd\"},{\"type\":\"SubmodelElementCollection\",\"value\":\"Cap\"}]' subjects='[]'");
    fails("capability='" + CAPABILITY + "' subjects='[{\"key\":\"unit\"}]'");
    fails("capability='" + CAPABILITY + "' subjects='[{\"key\":\"a\"},{\"key\":\"b\"},{\"key\":\"c\",\"id\":\"urn:x\"}]'");
    fails(SKILL + " call=\"0000\"");

    const auto hash = resolver.capability(json::parse(CAPABILITY))->call_hash;
    auto pinned = factory.createTreeFromText(tree(SKILL + " call=\"" + hash + "\""));
    EXPECT_NO_THROW(prepare(pinned));
}

TEST_F(Fixture, WithAJournalAUnitsWritesSettleItsCallsAndItsCallsAreRecorded)
{
    exec::StoreJournal journal(store);
    context.journal = &journal;
    auto t = factory.createTreeFromText(TREE);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto unit = t.rootBlackboard()->get<std::string>("unit");
    std::vector<std::string> updates;
    for (const auto &entry : store.log)
        if (entry.rfind("update ", 0) == 0)
            updates.push_back(entry.substr(7));
    // admit (settles nothing yet), the call sent, the call answered, the End effects with the settling in one request
    ASSERT_EQ(updates.size(), 4u);
    EXPECT_NE(updates[0].find("settledAt"), std::string::npos);
    EXPECT_NE(updates[1].find("sentAt"), std::string::npos);
    EXPECT_NE(updates[1].find("<" + unit + ">"), std::string::npos);
    EXPECT_NE(updates[2].find("answeredAt"), std::string::npos);
    EXPECT_NE(updates[2].find("\"InTolerance\""), std::string::npos);
    EXPECT_EQ(updates[3].find("INSERT DATA { <" + unit + "> <urn:p#result> 'in' } ;"), 0u) << updates[3];
    EXPECT_NE(updates[3].find("settledAt"), std::string::npos);
}
