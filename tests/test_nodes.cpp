// The tree's nodes on the execution model, in trees built by BehaviorTree.CPP from XML: a unit minted and admitted,
// a condition and a lookup as compiled queries, a call whose outcome the tree branches on.

#include <gtest/gtest.h>

#include <behaviortree_cpp/xml_parsing.h>
#include <cstdlib>
#include <fstream>

#include <atomic>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

#include "bt/nodes.h"
#include "exec/compile.h"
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
        { return std::vector<Row>{{{"module", Term::iri(MODULE)}, {"volume", Term::literal(2.0)}}}; };
        bool ask(const std::string &q) override { keep("ask " + q); return answer(q); }
        std::vector<Row> select(const std::string &q) override { keep("select " + q); return rows(q); }
        void update(const std::string &u) override { keep("update " + u); }

    private:
        std::mutex both_; // the tree's thread and a call's both ask it, as they do the real one
        void keep(std::string line)
        {
            const std::lock_guard lock(both_);
            log.push_back(std::move(line));
        }
    };

    struct FakeInvoker : exec::Invoker
    {
        std::atomic<bool> hold{false};
        std::function<json(const json &)> answer = [](const json &) { return json{{"ErrorID", 0}, {"Weight", 2.0}}; };
        json invoke(const exec::OperationRef &, const json &inputs) override
        {
            while (hold)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return answer(inputs);
        }
    };

    /// The SkillInvocation of the capability as the module's AAS holds it: the unit's IRI, the volume the third subject is bound to, a
    /// state variable of the module; the weight answered classifies the fill (assigned to the unit, decided by its Conditions).
    std::shared_ptr<const exec::CallModel> fillCall()
    {
        namespace ch = call_helpers;
        const std::string weight = "urn:p#Weight";
        auto call = ch::call({ch::input("Unit", ch::valueReference(ch::subject(1))),
                              ch::input("Volume", ch::valueReference(ch::subject(2))),
                              ch::input("Free", ch::fluent(0, "urn:p#free", "Fluent"))},
                             {ch::errorCode("ErrorID")});
        auto end = ch::end({ch::assign(1, weight, ch::valueReference(ch::variable("Weight"))),
                            ch::oneOf({ch::outcome("InTolerance", {ch::relation(ch::OM + "relation1#leq", ch::fluent(1, weight), ch::value("2.1"))}),
                                       ch::outcome("OutOfTolerance", {ch::relation(ch::OM + "relation1#gt", ch::fluent(1, weight), ch::value("2.1"))})})});
        return ch::model(call, end, nlohmann::json::object(), {{3, "PumpFault"}, {7, "NotPermitted"}});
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
            c->operation = {"urn:skills", "Filling/Start/Start"};
            c->outcomes = {"InTolerance", "OutOfTolerance"};
            c->errors = {{3, "PumpFault"}, {7, "NotPermitted"}};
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
                return std::vector<Row>{{{"module", Term::iri(MODULE)}, {"volume", Term::literal(2.0)}}};
            };
            invoker.answer = [this](const json &inputs)
            {
                calls.push_back(inputs);
                return json{{"ErrorID", 0}, {"Weight", 2.0}};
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
        <Bind query="SELECT ?module ?volume WHERE { ?module &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Predicate query="ASK { $module &lt;urn:p#free&gt; true }" bindings="module={module}"/>
        <Skill )" + skill_attributes + R"( outcome="{outcome}" error="{error}"/>
        <Switch2 variable="{outcome}" case_1="InTolerance" case_2="OutOfTolerance">
            <Update update="INSERT DATA { $unit &lt;urn:p#result&gt; 'in' }" bindings="unit={unit}"/>
            <Update update="INSERT DATA { $unit &lt;urn:p#result&gt; 'out' }" bindings="unit={unit}"/>
            <AlwaysFailure/>
        </Switch2>
        <AwaitQuery query="ASK { $module &lt;urn:p#idle&gt; true }" bindings="module={module}" timeout_ms="300" poll_ms="5"/>
        <Script code="branch := outcome == 'InTolerance' ? 'stopper' : 'reject'"/>
    </Sequence></BehaviorTree></root>)";
    }

    const std::string SKILL = "capability='" + CAPABILITY + "' subjects='[{\"key\":\"module\"},{\"key\":\"unit\"},"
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
        <Bind query="SELECT ?module WHERE { ?module &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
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

namespace
{
    // The End effects by outcome, given to the call: the weight answered, the unit from the blackboard, the call as source
    const std::string ENDINGS =
        R"(outcomes='{"InTolerance":{"update":"INSERT DATA { $unit &lt;urn:p#weight&gt; $weight . &lt;urn:r&gt; &lt;urn:p#source&gt; $invocation ; &lt;urn:p#writer&gt; $writer }",)"
        R"("bindings":"unit={unit};weight={fill_Weight};invocation={fill_invocation}"},)"
        R"("OutOfTolerance":{"update":"INSERT DATA { $unit &lt;urn:p#result&gt; &apos;out&apos; }","bindings":"unit={unit}"}}')";

    std::string endingTree(const std::string &skill_attributes)
    {
        return R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Bind query="SELECT ?module WHERE { ?module &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Skill )" + skill_attributes + R"( outcome="{outcome}" error="{error}" results="fill_"/>
    </Sequence></BehaviorTree></root>)";
    }

    bool logged(FakeStore &store, const std::string &text)
    {
        for (const auto &line : store.log)
            if (line.find(text) != std::string::npos)
                return true;
        return false;
    }
}

TEST_F(Fixture, TheCallWritesTheEndEffectsOfItsOutcomeWithTheAnswersOutputs)
{
    auto t = factory.createTreeFromText(endingTree(SKILL + " " + ENDINGS));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto invocation = t.rootBlackboard()->get<std::string>("fill_invocation");
    const auto unit = t.rootBlackboard()->get<std::string>("unit");
    const std::string weight = "<" + unit + "> <urn:p#weight> \"2\"^^<http://www.w3.org/2001/XMLSchema#double>";
    EXPECT_TRUE(logged(store, weight)) << "the outcome's End effects, with the output bound";
    EXPECT_TRUE(logged(store, "<urn:p#source> <" + invocation + ">")) << "the call's own invocation as the source";
    EXPECT_TRUE(logged(store, "<urn:p#writer> \"bt:test\"^^"));
    EXPECT_FALSE(logged(store, "'out'")) << "only the selected outcome's effects";
}

TEST_F(Fixture, AHaltAfterTheCallIsSentStillWritesWhatTheDeviceDid)
{
    invoker.hold = true;
    auto t = factory.createTreeFromText(endingTree(SKILL + " " + ENDINGS));
    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // the call is sent and the device is acting
    t.haltTree();
    invoker.hold = false;                                        // the device finishes
    bool written = false;
    for (int i = 0; i < 200 && !written; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        written = logged(store, "<urn:p#weight> \"2\"^^");
    }
    EXPECT_TRUE(written) << "the halted call wrote its outcome's End effects on its own thread";
}

TEST_F(Fixture, EndEffectsForAnOutcomeTheCapabilityDoesNotDeclareStopTheTreeWhenItIsBuilt)
{
    auto t = factory.createTreeFromText(endingTree(SKILL + R"( outcomes='{"Spilled":{"update":"INSERT DATA {}"}}')"));
    EXPECT_THROW(prepare(t), BT::RuntimeError);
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

// ── The leaf templates (plan 4.14 step 7 (c)) ───────────────────────

namespace
{
    std::string leafTree(const std::string &leaf)
    {
        return R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Script code="task:='urn:task:1'"/>
        <Bind query="SELECT ?module WHERE { ?module &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        )" + leaf + R"(
    </Sequence></BehaviorTree></root>)";
    }

    const std::string FILL_ENDINGS =
        R"(outcomes='[{"outcome":"InTolerance","update":"INSERT DATA { $unit &lt;urn:p#weight&gt; $w }","bindings":"unit={unit};w={fill_Weight}"},)"
        R"({"outcome":"OutOfTolerance","update":"INSERT DATA { $unit &lt;urn:p#result&gt; &apos;out&apos; }","bindings":"unit={unit}"}]')";

    std::string fillLeaf(const std::string &planned, const std::string &tag = "Leaf", const std::string &more = "")
    {
        return R"(<SubTree ID=")" + tag + R"(" _autoremap="true" node="Fill_1" bindings="unit={unit};module={module}"
            pre="ASK { $unit &lt;urn:p#empty&gt; true }" start="INSERT DATA { $module &lt;urn:p#filling&gt; $unit }"
            invariant="ASK { $module &lt;urn:p#powered&gt; true }" post="ASK { $unit &lt;urn:p#filled&gt; true }"
            )" + SKILL + " " + FILL_ENDINGS + R"( parameters='[{"name":"Volume","value":3.0}]' results="fill_"
            call="" resource="" role="" planned=")" + planned + "\" " + more +
               (more.find("pre_awaited=") == std::string::npos ? " pre_awaited=\"\" started_with=\"\"" : "") +
               (more.find("ends_after=") == std::string::npos ? " ends_after=\"\"" : "") +
               (more.find("ahead_of=") == std::string::npos ? " ahead_of=\"\"" : "") +
               (more.find("arrives_at=") == std::string::npos ? " arrives_at=\"\"" : "") +
               (tag == "FreeLeaf" && more.find("gone=") == std::string::npos ? " gone=\"\" gone_bindings=\"\"" : "") +
               (tag == "OccupyLeaf" && more.find("coming=") == std::string::npos ? " coming=\"\"" : "") +
               (tag == "OccupyLeaf" && more.find("approach=") == std::string::npos ? " approach=\"\"" : "") + "/>";
    }

    std::vector<std::string> asked(const FakeStore &store, const std::string &prefix)
    {
        std::vector<std::string> out;
        for (const auto &line : store.log)
            if (line.rfind(prefix, 0) == 0)
                out.push_back(line);
        return out;
    }
}

TEST_F(Fixture, ALeafChecksPreWritesStartCallsWhileTheInvariantHoldsAndChecksPost)
{
    auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance")));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto unit = t.rootBlackboard()->get<std::string>("unit");
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("outcome"), "InTolerance") << "the call's outcome, on the task's blackboard";
    EXPECT_EQ(t.rootBlackboard()->get<double>("fill_Weight"), 2.0);
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_EQ(calls[0]["Volume"], 3.0) << "the plan's input, given as a list through the template";
    std::vector<std::string> order;
    for (const auto &line : store.log)
        for (const char *mark : {"urn:p#empty", "urn:p#filling", "urn:p#powered", "urn:p#weight", "urn:p#filled"})
            if (line.find(mark) != std::string::npos && std::find(order.begin(), order.end(), mark) == order.end())
                order.push_back(mark); // first occurrences: the Invariant is checked again at every tick of the call
    EXPECT_EQ(order, (std::vector<std::string>{"urn:p#empty", "urn:p#filling", "urn:p#powered", "urn:p#weight", "urn:p#filled"}));
    EXPECT_TRUE(logged(store, "<" + unit + "> <urn:p#weight> \"2\"^^")) << "the End effects, with the output";
}

TEST_F(Fixture, ALeafLeavesOutWhatItDoesNotNeed)
{
    auto t = factory.createTreeFromText(leafTree(R"(<SubTree ID="Leaf" _autoremap="true" )" + SKILL + R"( node="Fill_1"
        resource="" role="" bindings="" pre="" start="" pre_awaited="" started_with="" invariant="" post="" call="" parameters=""
        results="" outcomes="" ends_after="" ahead_of="" arrives_at="" planned="InTolerance"/>)"));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(asked(store, "ask ").size(), 0u) << "no condition to check";
    EXPECT_EQ(asked(store, "update ").size(), 0u) << "no effect to write";
    EXPECT_EQ(calls.size(), 1u);
}

TEST_F(Fixture, ALeafWaitsForItsPreWhileWhatItStartedWithRuns)
{
    // execution model 17.2: what the move changes as it starts (the shuttle leaves the module) shows only once it runs
    const auto awaiting = [&](int misses)
    {
        auto polls = std::make_shared<int>(0);
        store.answer = [polls, misses](const std::string &q)
        { return q.find("urn:p#empty") == std::string::npos || ++*polls > misses; };
        auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance", "Leaf",
            R"(pre_awaited="ASK { $unit &lt;urn:p#empty&gt; true }" started_with="done_03;done_04")")));
        t.rootBlackboard()->set("done_04", std::string("skipped"));
        return t;
    };
    calls.clear();
    auto left = awaiting(3);
    ASSERT_EQ(run(left), BT::NodeStatus::SUCCESS) << "the store shows it while the move runs";
    EXPECT_EQ(calls.size(), 1u);
    calls.clear();
    auto stays = awaiting(1000000);
    for (int i = 0; i < 20; ++i)
        ASSERT_EQ(stays.tickOnce(), BT::NodeStatus::RUNNING) << "not a failure: the move still runs";
    stays.rootBlackboard()->set("done_03", std::string("ran"));
    EXPECT_EQ(run(stays), BT::NodeStatus::FAILURE) << "the move has ended and nothing else brings it about";
    EXPECT_TRUE(calls.empty());
    calls.clear();
    auto arrived = awaiting(1); // the last poll comes after the flag was read: what the end brought about counts
    arrived.rootBlackboard()->set("done_03", std::string("ran"));
    EXPECT_EQ(run(arrived), BT::NodeStatus::FAILURE);
    auto shown = awaiting(0);
    shown.rootBlackboard()->set("done_03", std::string("ran"));
    EXPECT_EQ(run(shown), BT::NodeStatus::SUCCESS);
}

TEST_F(Fixture, ALeafPortThatIsNotGivenIsAnErrorNotAnEmptyCondition)
{
    auto t = factory.createTreeFromText(leafTree(R"(<SubTree ID="Leaf" _autoremap="true" )" + SKILL + "/>"));
    EXPECT_THROW(run(t), BT::RuntimeError);
    EXPECT_TRUE(calls.empty());
}

TEST_F(Fixture, AnOutcomeThePlanDidNotAssumeFailsTheLeafAfterItsEffectsAreWritten)
{
    invoker.answer = [this](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 0}, {"Weight", 2.5}};
    };
    auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance")));
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);
    EXPECT_TRUE(logged(store, "<urn:p#result> 'out'")) << "what the device did is written all the same";
    EXPECT_FALSE(logged(store, "urn:p#filled")) << "Post is not checked";
}

TEST_F(Fixture, AnOccupyLeafWaitsForTheResourceAndCallsAgainWhileItIsRefused)
{
    int answered = 0;
    invoker.answer = [this, &answered](const json &inputs)
    {
        calls.push_back(inputs);
        return ++answered < 3 ? json{{"ErrorID", 7}} : json{{"ErrorID", 0}, {"Weight", 2.0}};
    };
    auto t = factory.createTreeFromText(
        leafTree(fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1" wait_ms="500")")));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 3u) << "refused twice (NotPermitted), then served";
    const auto free = asked(store, "ask ASK { FILTER NOT EXISTS");
    ASSERT_EQ(free.size(), 3u) << "before each call: free of other tasks";
    EXPECT_NE(free[0].find("<" + MODULE + "> <https://smartproductionlab.aau.dk/semantics/OccupiedBy> ?other"), std::string::npos) << free[0];
    EXPECT_NE(free[0].find("FILTER(?other != <urn:task:1>)"), std::string::npos) << free[0];
}

TEST_F(Fixture, AnOccupyLeafGivesUpOnAnyOtherError)
{
    invoker.answer = [this](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 3}};
    };
    auto t = factory.createTreeFromText(
        leafTree(fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1")")));
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);
    EXPECT_EQ(calls.size(), 1u);
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("error"), "PumpFault");
}

// ── Turns (plan 4.14 step 7 (b)) ───────────────────────────────────

TEST(TurnLedger, ATaskMayOccupyInItsTurnOrWhenTheScheduleDidNotPlaceItThere)
{
    TurnLedger ledger;
    ledger.set({{"urn:shuttle", {"urn:task:B", "urn:task:A"}}});
    ledger.admit("urn:task:A");
    ledger.admit("urn:task:B");
    EXPECT_TRUE(ledger.mayOccupy("urn:shuttle", "urn:task:B"));
    EXPECT_FALSE(ledger.mayOccupy("urn:shuttle", "urn:task:A"));
    EXPECT_TRUE(ledger.mayOccupy("urn:shuttle", "urn:task:C")) << "not in the order: an unplanned branch, the resource's queue";
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:A")) << "a resource the schedule does not order";
    ledger.taken("urn:shuttle", "urn:task:B");
    EXPECT_TRUE(ledger.mayOccupy("urn:shuttle", "urn:task:A"));
    ledger.set({{"urn:shuttle", {"urn:task:B", "urn:task:A"}}});
    ledger.drop("urn:task:B");
    EXPECT_EQ(ledger.next("urn:shuttle"), "urn:task:A") << "an ended task's turns pass on";
}

TEST(TurnLedger, ATaskNotYetAdmittedHoldsNoTurn)
{
    TurnLedger ledger;
    ledger.set({{"urn:loading", {"urn:task:6", "urn:task:1", "urn:task:3"}}});
    ledger.admit("urn:task:1");
    ledger.admit("urn:task:3");
    EXPECT_TRUE(ledger.mayOccupy("urn:loading", "urn:task:1")) << "task 6 is not spawned: waiting for it would never end";
    EXPECT_FALSE(ledger.mayOccupy("urn:loading", "urn:task:3"));
    ledger.admit("urn:task:6");
    EXPECT_FALSE(ledger.mayOccupy("urn:loading", "urn:task:1")) << "spawned, it has its turn back";
    EXPECT_EQ(ledger.next("urn:loading"), "urn:task:6");
}

TEST(TurnLedger, OneTaskAtATimeIsAResourcesNext)
{
    TurnLedger ledger;
    ledger.set({{"urn:module", {"urn:task:A", "urn:task:B"}}});
    ledger.admit("urn:task:A");
    ledger.admit("urn:task:B");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:C")) << "not in the order: the resource's own queue decides";
    ledger.passes("urn:module", "urn:task:A");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:A"));
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:C")) << "A may be on its way there";
    EXPECT_EQ(ledger.next("urn:module"), "urn:task:A");
    EXPECT_TRUE(ledger.mayOccupy("urn:other", "urn:task:C"));
    ledger.taken("urn:module", "urn:task:A");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:C"));
    ledger.passes("urn:module", "urn:task:C");
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:B")) << "nor does one the order names pass C";
    ledger.drop("urn:task:C");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:B")) << "a task that ended goes nowhere";
}

TEST_F(Fixture, EachTasksTreeOccupiesInTheOrderOfTheSharedLedger)
{
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    ledger->set({{"urn:shuttle", {"urn:task:B", "urn:task:A"}}});
    ledger->admit("urn:task:A");
    ledger->admit("urn:task:B");
    auto tree = [&](const std::string &task)
    {
        auto blackboard = BT::Blackboard::create(shared);
        blackboard->set("task", "urn:task:" + task);
        return factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
            <WaitTurn resource="urn:shuttle"><Update update="INSERT DATA { &lt;urn:)" + task +
                                              R"(&gt; &lt;urn:p#occupies&gt; 1 }"/></WaitTurn>
        </BehaviorTree></root>)", blackboard);
    };
    auto a = tree("A"), b = tree("B");
    EXPECT_EQ(a.tickOnce(), BT::NodeStatus::RUNNING) << "B's turn first";
    EXPECT_EQ(a.tickOnce(), BT::NodeStatus::RUNNING);
    EXPECT_TRUE(asked(store, "update ").empty());
    EXPECT_EQ(b.tickOnce(), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(ledger->next("urn:shuttle"), "urn:task:A") << "B occupied it: its turn is over";
    EXPECT_EQ(a.tickOnce(), BT::NodeStatus::SUCCESS);
    const auto updates = asked(store, "update ");
    ASSERT_EQ(updates.size(), 2u);
    EXPECT_NE(updates[0].find("<urn:B>"), std::string::npos);
    EXPECT_NE(updates[1].find("<urn:A>"), std::string::npos);
}

TEST_F(Fixture, AnOccupyLeafWaitingForItsTurnAsksAndWritesNothing)
{
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    ledger->set({{MODULE, {"urn:task:other", "urn:task:1"}}});
    ledger->admit("urn:task:other");
    ledger->admit("urn:task:1");
    auto t = factory.createTreeFromText(
        leafTree(fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1")")), BT::Blackboard::create(shared));
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    EXPECT_TRUE(asked(store, "ask ").empty()) << "no Pre, no Invariant, no wait for the resource: only the turn";
    EXPECT_TRUE(asked(store, "update ").empty()) << "no Start effects before its turn";
    EXPECT_TRUE(calls.empty());
    ledger->drop("urn:task:other");
    EXPECT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 1u);
}

TEST_F(Fixture, AnOpenStepSaysWhatItWaitsForWhileItWaits)
{
    using Waiting = trace::TaskTrace::Waiting;
    trace::Tracer tracer(std::make_shared<trace::MemorySink>());
    context.tracer = &tracer;
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:task:1");
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    auto own = BT::Blackboard::create(shared);
    own->set(TRACE_KEY, task);
    ledger->set({{MODULE, {"urn:task:other", "urn:task:1"}}});
    ledger->admit("urn:task:other");
    ledger->admit("urn:task:1");
    bool free = false;
    store.answer = [&free](const std::string &q) { return free || q.find("OccupiedBy") == std::string::npos; };
    auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1")")), own);

    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    ASSERT_EQ(task->runs().size(), 1u);
    auto waiting = task->runs()[0].waiting;
    ASSERT_TRUE(waiting) << "the turn is another's";
    EXPECT_EQ(waiting->what, Waiting::For::Turn);
    EXPECT_EQ(waiting->resource, MODULE);
    EXPECT_EQ(waiting->task, "urn:task:other");
    const auto since = waiting->since;
    t.tickOnce();
    EXPECT_EQ(task->runs()[0].waiting->since, since) << "since the first time";

    ledger->drop("urn:task:other"); // its turn: the other is on the resource still
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    waiting = task->runs()[0].waiting;
    ASSERT_TRUE(waiting) << "the resource is not free";
    EXPECT_EQ(waiting->what, Waiting::For::Condition);
    EXPECT_EQ(waiting->check, "Pre");
    EXPECT_NE(waiting->query.find("<" + MODULE + ">"), std::string::npos) << waiting->query;
    EXPECT_NE(std::find(waiting->subjects.begin(), waiting->subjects.end(), MODULE), waiting->subjects.end());

    free = true;
    EXPECT_EQ(run(t), BT::NodeStatus::SUCCESS);
    ASSERT_EQ(task->runs().size(), 1u);
    EXPECT_TRUE(task->runs()[0].end);
    EXPECT_FALSE(task->runs()[0].waiting);
}

TEST(TurnLedger, TheNextTurnComesOnceTheOneBeforeIsThere)
{
    TurnLedger ledger;
    ledger.set({{"urn:filling", {"1", "3", "1"}}});
    for (const auto *task : {"1", "3"})
        ledger.admit(task);
    ledger.passes("urn:filling", "1");
    ledger.hold("urn:filling", "1");
    ledger.taken("urn:filling", "1", true);
    EXPECT_FALSE(ledger.mayOccupy("urn:filling", "3")) << "it has it, and is on its way there: 3 might be there first, and 1 never";
    EXPECT_EQ(ledger.next("urn:filling"), "1");
    EXPECT_FALSE(ledger.idle("urn:filling"));
    ledger.mark();
    EXPECT_TRUE(ledger.replace({{"urn:filling", {"3", "1"}}})) << "its turn is over: an order made since names only its next one";
    EXPECT_FALSE(ledger.mayOccupy("urn:filling", "3"));
    ledger.arrived("urn:filling", "3");
    EXPECT_FALSE(ledger.mayOccupy("urn:filling", "3")) << "that was another";
    ledger.arrived("urn:filling", "1");
    EXPECT_TRUE(ledger.mayOccupy("urn:filling", "3")) << "it may set off while 1 is served";

    ledger.taken("urn:filling", "3", true);
    ledger.drop("3");
    EXPECT_TRUE(ledger.mayOccupy("urn:filling", "1")) << "one that ended on the way comes no more";
    ledger.free("urn:filling", "1");
    ledger.hold("urn:filling", "1");
    ledger.taken("urn:filling", "1", true);
    ledger.free("urn:filling", "1");
    EXPECT_TRUE(ledger.idle("urn:filling")) << "nor one that let it go before it was there";
}

TEST(TurnLedger, OneTaskHasAResourceUntilItLetsItGo)
{
    TurnLedger ledger;
    EXPECT_TRUE(ledger.hold("urn:module", "urn:task:A"));
    EXPECT_TRUE(ledger.hold("urn:module", "urn:task:A")) << "it has it already";
    EXPECT_FALSE(ledger.hold("urn:module", "urn:task:B"));
    ledger.free("urn:module", "urn:task:B");
    EXPECT_EQ(ledger.holder("urn:module"), "urn:task:A") << "only who has it lets it go";
    ledger.drop("urn:task:A");
    EXPECT_EQ(ledger.heldBy("urn:task:A"), (std::set<std::string>{"urn:module"})) << "a task that failed is still there";
    ledger.free("urn:module", "urn:task:A");
    EXPECT_TRUE(ledger.hold("urn:module", "urn:task:B"));
}

TEST(TurnLedger, NoTurnComesWhereAFailedTaskStillIsOrWhatAPersonIsToHave)
{
    TurnLedger ledger;
    ledger.admit("urn:task:A");
    ledger.admit("urn:task:B");
    ledger.set({{"urn:module", {"urn:task:A", "urn:task:B"}}});
    ledger.passes("urn:module", "urn:task:A");
    ledger.setAside("urn:module", "somebody");
    EXPECT_FALSE(ledger.idle("urn:module")) << "A is on its way there";
    ASSERT_TRUE(ledger.hold("urn:module", "urn:task:A")) << "and goes on";
    ledger.taken("urn:module", "urn:task:A");
    EXPECT_FALSE(ledger.idle("urn:module"));
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:B"));
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:C")) << "nor one the order does not name";
    EXPECT_EQ(ledger.next("urn:module"), "somebody");
    ledger.free("urn:module", "urn:task:A");
    EXPECT_TRUE(ledger.idle("urn:module"));
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:B"));
    ledger.giveBack("urn:module");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:B"));

    ASSERT_TRUE(ledger.hold("urn:module", "urn:task:A"));
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:B")) << "A leaves it by itself: B may set off, and waits for it there";
    ledger.drop("urn:task:A");
    EXPECT_FALSE(ledger.mayOccupy("urn:module", "urn:task:B")) << "A has failed there";
    EXPECT_EQ(ledger.next("urn:module"), "urn:task:A");
    ledger.free("urn:module", "urn:task:A");
    EXPECT_TRUE(ledger.mayOccupy("urn:module", "urn:task:B"));
}

// Where the graph does not say when a resource is occupied (D93): two units of one run at the same module.
TEST_F(Fixture, AUnitTakesAResourceOnceTheUnitBeforeItInTheRunHasLetItGo)
{
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    ledger->set({{MODULE, {"urn:task:A", "urn:task:B"}}});
    std::string serves; // whom the store shows the module occupied for
    store.rows = [&, before = store.rows](const std::string &q)
    {
        if (q.find("?serves") != std::string::npos)
            return serves == "urn:run" ? std::vector<Row>{{{"serves", Term::iri(serves)}}} : std::vector<Row>{};
        if (q.find("?held") != std::string::npos)
            return std::vector<Row>{{{"held", Term::literal(false)}}};
        return before(q);
    };
    invoker.answer = [&](const json &inputs)
    {
        calls.push_back(inputs);
        serves = "urn:run";
        return json{{"ErrorID", 0}, {"Weight", 2.0}};
    };
    const auto tree = [&](const std::string &task, const std::string &tag)
    {
        auto blackboard = BT::Blackboard::create(shared);
        blackboard->set("task", "urn:task:" + task);
        blackboard->set("session", std::string("urn:run"));
        blackboard->set("unit", "urn:unit:" + task);
        blackboard->set("module", MODULE);
        ledger->admit("urn:task:" + task);
        return factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">)" +
            fillLeaf("", tag, tag == "TakeLeaf" ? R"(occupies="{module}" occupant="{session}" retry_ms="1" begun="{begun_00}" held="{held_00}"
                approach="SELECT ?held WHERE { $occupied &lt;urn:p#free&gt; $occupant }")" : R"(occupies="{module}")") +
            "</BehaviorTree></root>", blackboard);
    };
    auto a = tree("A", "TakeLeaf"), b = tree("B", "TakeLeaf");
    ASSERT_EQ(run(a), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 1u) << "the module is occupied for the run";
    EXPECT_EQ(ledger->holder(MODULE), "urn:task:A");
    for (int i = 0; i < 5; ++i)
        ASSERT_EQ(b.tickOnce(), BT::NodeStatus::RUNNING) << "the store shows the run on it either way; A has it";
    EXPECT_EQ(b.rootBlackboard()->get<std::string>("begun_00"), "ran") << "its way there may begin";
    EXPECT_TRUE(b.rootBlackboard()->get<bool>("held_00")) << "ahead of the module";
    ledger->free(MODULE, "urn:task:A");
    ASSERT_EQ(run(b), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 1u) << "it serves the run already";
    EXPECT_EQ(ledger->holder(MODULE), "urn:task:B");
    auto given = tree("B", "GiveLeaf");
    ASSERT_EQ(run(given), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 1u) << "the run keeps the module: only that B is done there is written down";
    EXPECT_EQ(ledger->holder(MODULE), "");
    ASSERT_TRUE(ledger->hold(MODULE, "urn:task:B"));
    auto freed = tree("B", "FreeLeaf");
    ASSERT_EQ(run(freed), BT::NodeStatus::SUCCESS);
    EXPECT_EQ(calls.size(), 2u);
    EXPECT_EQ(ledger->holder(MODULE), "");
}

TEST_F(Fixture, AResourceThatIsNotToldOrRefusesIsLetGoAllTheSameOnceTheUnitIsGone)
{
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    const auto free = [&](const std::string &gone)
    {
        EXPECT_TRUE(ledger->hold(MODULE, "urn:task:1"));
        auto t = factory.createTreeFromText(leafTree(fillLeaf("", "FreeLeaf", R"(occupies="{module}" gone_bindings="unit={unit}" gone=")" + gone + "\"")), BT::Blackboard::create(shared));
        return run(t);
    };
    const std::string GONE = "ASK { $unit &lt;urn:p#gone&gt; true }";
    invoker.answer = [&](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 3}};
    };
    EXPECT_EQ(free(GONE), BT::NodeStatus::SUCCESS) << "it refused";
    EXPECT_EQ(calls.size(), 1u);
    EXPECT_EQ(ledger->holder(MODULE), "");
    store.answer = [](const std::string &q) { return q.find("urn:p#empty") == std::string::npos; };
    EXPECT_EQ(free(GONE), BT::NodeStatus::SUCCESS) << "it may not be told now";
    EXPECT_EQ(calls.size(), 1u);
    EXPECT_EQ(ledger->holder(MODULE), "");
    store.answer = [](const std::string &q) { return q.find("urn:p#gone") == std::string::npos; };
    EXPECT_EQ(free(GONE), BT::NodeStatus::FAILURE) << "the unit is there still";
    EXPECT_EQ(calls.size(), 1u);
    EXPECT_EQ(ledger->holder(MODULE), "urn:task:1");
}

TEST_F(Fixture, WhatCannotBeTakenIsLetGoAgain)
{
    auto shared = BT::Blackboard::create();
    auto ledger = std::make_shared<TurnLedger>();
    shared->set(TURNS_KEY, ledger);
    store.rows = [before = store.rows](const std::string &q) { return q.find("?serves") != std::string::npos ? std::vector<Row>{} : before(q); };
    invoker.answer = [](const json &) { return json{{"ErrorID", 3}}; };
    auto t = factory.createTreeFromText(leafTree(R"(<Script code="session:='urn:run'"/>)" +
        fillLeaf("", "TakeLeaf", R"(occupies="{module}" occupant="{session}" retry_ms="1" approach="" begun="{begun_00}" held="{held_00}")")), BT::Blackboard::create(shared));
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);
    EXPECT_EQ(ledger->holder(MODULE), "");
}

TEST_F(Fixture, WithoutALedgerWaitTurnIsItsChild)
{
    auto blackboard = BT::Blackboard::create();
    blackboard->set("task", std::string("urn:task:A"));
    auto t = factory.createTreeFromText(R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
        <WaitTurn resource="urn:shuttle"><AlwaysSuccess/></WaitTurn></BehaviorTree></root>)", blackboard);
    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::SUCCESS);
}

// ── Edges with a Relation (execution model 17.1, D82) ──────────────

TEST_F(Fixture, AChainStartsWithTheLeafItsEdgeSaysAndIsSkippedWithIt)
{
    auto t = factory.createTreeFromText(leafTree(R"(<Parallel success_count="-1" failure_count="1">
        <After name="first" after="" done="done_00" begun="begun_00"><Pause msec="50"/></After>
        <After name="with it" after="begun_00" done="done_01"><AlwaysSuccess/></After>
        <After name="never" after="" when="outcome=NoSuch" done="done_02" begun="begun_02"><AlwaysFailure/></After>
        <After name="nor this" after="begun_02" done="done_03"><AlwaysFailure/></After>
        </Parallel>)"));
    const auto bb = t.rootBlackboard();
    bb->set("outcome", std::string("Another"));
    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    EXPECT_EQ(bb->get<std::string>("begun_00"), "ran") << "at its child's start";
    EXPECT_FALSE(bb->getAnyLocked("done_00") && !bb->getAnyLocked("done_00")->empty());
    EXPECT_EQ(bb->get<std::string>("done_01"), "ran") << "while the first runs";
    EXPECT_EQ(bb->get<std::string>("begun_02"), "skipped");
    EXPECT_EQ(bb->get<std::string>("done_03"), "skipped");
    EXPECT_EQ(run(t), BT::NodeStatus::SUCCESS);
}

TEST_F(Fixture, ALeafEndsNoEarlierThanThoseItsEdgesSayAndTheTraceSaysHowLongItWasAhead)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    auto blackboard = BT::Blackboard::create();
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:task:1");
    blackboard->set(TRACE_KEY, task);
    task->begin();
    auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance", "Leaf", R"(ends_after="done_07;done_08" ahead_of="held_07;held_08")")), blackboard);
    const auto bb = t.rootBlackboard();
    bb->set("done_07", std::string("ran"));
    bb->set("held_08", true);
    for (int i = 0; i < 50; ++i)
    {
        EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(calls.size(), 1u) << "the call is made once, and not again while the leaf waits";
    EXPECT_FALSE(logged(store, "urn:p#filled")) << "Post holds only once the other leaf has ended";
    bb->set("done_08", std::string("skipped"));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    EXPECT_TRUE(logged(store, "urn:p#filled"));
    long long ahead = -1;
    for (const auto &point : sink->points())
        if (point.measurement == "exec_node")
            if (const auto it = point.fields.find("ahead_ms"); it != point.fields.end())
                ahead = std::get<long long>(it->second);
    EXPECT_GE(ahead, 50);
}

TEST_F(Fixture, ALeafThatSetOffForAFreePlaceWasNotAhead)
{
    for (const bool ended : {true, false}) // the leaf it ends after: before it, or a moment later, on a resource nobody was on
    {
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    auto blackboard = BT::Blackboard::create();
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:task:1");
    blackboard->set(TRACE_KEY, task);
    task->begin();
    auto t = factory.createTreeFromText(leafTree(fillLeaf("InTolerance", "Leaf", R"(ends_after="done_07" ahead_of="held_07")")), blackboard);
    t.rootBlackboard()->set("held_07", false);
    if (!ended)
        for (int i = 0; i < 5; ++i)
            EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    t.rootBlackboard()->set("done_07", std::string("ran"));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    for (const auto &point : sink->points())
        EXPECT_FALSE(point.fields.count("ahead_ms")) << point.measurement;
    }
}

TEST_F(Fixture, AMoveBegunWhileItsModuleServesAnotherIsMarkedAheadInTheTrace)
{
    for (const bool held : {true, false}) // what the store answers when the turn comes: another is on the module still, or it is free
    {
        auto sink = std::make_shared<trace::MemorySink>();
        trace::Tracer tracer(sink);
        context.tracer = &tracer;
        bool left = false;
        const auto usual = store.rows;
        const auto answers = store.answer;
        store.answer = [&](const std::string &q) { return left || q.find("?other") == std::string::npos; };
        store.rows = [&](const std::string &q)
        { return q.find("urn:approach") == std::string::npos ? usual(q) : std::vector<Row>{{{"held", Term::literal(held)}}}; };
        auto blackboard = BT::Blackboard::create();
        auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:task:1");
        blackboard->set(TRACE_KEY, task);
        auto ledger = std::make_shared<TurnLedger>();
        blackboard->set(TURNS_KEY, ledger);
        ledger->set({{MODULE, {"urn:task:1"}}});
        ledger->admit("urn:task:1");
        task->begin();
        auto t = factory.createTreeFromText(
            leafTree(R"(<Parallel success_count="-1" failure_count="1"><After name="claim" after="" done="done_00" begun="begun_00" turn="true">)" +
                     fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1" begun="{begun_00}" held="{held_00}"
                         approach="SELECT ?held WHERE { $occupied &lt;urn:approach&gt; $task }")") +
                     R"(</After><After name="way" after="begun_00" done="done_01">)" +
                     fillLeaf("InTolerance", "Leaf", R"(ends_after="done_00" ahead_of="held_00")") + R"(</After></Parallel>)"),
            blackboard);
        for (int i = 0; i < 5; ++i)
            EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
        left = true;
        ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
        const auto points = sink->points();
        EXPECT_EQ(std::count_if(points.begin(), points.end(), [](const auto &point) { return point.fields.count("ahead_ms") > 0; }), held ? 1 : 0);
        store.rows = usual;
        store.answer = answers;
    }
}

TEST_F(Fixture, WhatWaitsForATurnBeginsOnceItHasComeWithAUnitStillOnTheResource)
{
    // task 1 is next on the module; another is on it still
    struct Case
    {
        bool leaves; // whether that one leaves by its own graph
        bool passed; // whether another has passed there already and is not on it
    };
    for (const auto &c : {Case{true, false}, Case{false, false}, Case{true, true}})
    {
        bool left = false;
        store.log.clear();
        store.answer = [&](const std::string &q)
        {
            return left || q.find("?other") == std::string::npos;
        };
        const auto usual = store.rows;
        store.rows = [&](const std::string &q)
        {
            if (q.find("urn:approach") == std::string::npos)
                return usual(q);
            return c.leaves ? std::vector<Row>{{{"held", Term::literal(true)}}} : std::vector<Row>{};
        };
        auto shared = BT::Blackboard::create();
        auto ledger = std::make_shared<TurnLedger>();
        shared->set(TURNS_KEY, ledger);
        ledger->set({{MODULE, {"urn:task:1"}}});
        ledger->admit("urn:task:1");
        if (c.passed)
            ledger->passes(MODULE, "urn:task:unplanned");
        auto t = factory.createTreeFromText(
            leafTree(R"(<Parallel success_count="-1" failure_count="1"><After name="claim" after="" done="done_00" begun="begun_00" turn="true">)" +
                     fillLeaf("InTolerance", "OccupyLeaf", R"(occupies="{module}" retry_ms="1" begun="{begun_00}" held="{held_00}"
                         approach="SELECT ?held WHERE { $occupied &lt;urn:approach&gt; $task }")") +
                     R"(</After><After name="way" after="begun_00" done="done_01"><Script code="on_its_way:=true"/></After></Parallel>)"),
            BT::Blackboard::create(shared));
        const auto bb = t.rootBlackboard();
        const auto flag = [&](const std::string &key)
        {
            auto entry = bb->getAnyLocked(key);
            return entry && !entry->empty();
        };
        for (int i = 0; i < 5; ++i)
            EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
        EXPECT_EQ(flag("done_01"), c.leaves && !c.passed) << c.leaves << c.passed;
        EXPECT_EQ(flag("held_00"), c.leaves && !c.passed);
        EXPECT_FALSE(flag("done_00"));
        EXPECT_TRUE(calls.empty()) << "the module is not asked before the other has left";
        left = true;
        if (c.passed)
        {
            for (int i = 0; i < 5; ++i)
                EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING) << "free, but the turn of the one that passed first";
            EXPECT_TRUE(calls.empty());
            ledger->taken(MODULE, "urn:task:unplanned");
        }
        ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
        EXPECT_TRUE(flag("done_01")) << "at the latest once the task is on it";
        EXPECT_EQ(calls.size(), 1u);
        calls.clear();
        store.rows = usual;
    }
}

// ── The schema of the trees (what the compilers write against) ──────

namespace
{
    std::string readFile(const std::string &path)
    {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }
}

// ── A graph compiled into a tree (exec/compile.h, plan 4.14 step 7) ─

TEST_F(Fixture, AGraphsLeafTakesAnyOutcomeAndKeepsItAsItsOwn)
{
    invoker.answer = [this](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 0}, {"Weight", 2.5}};
    };
    auto t = factory.createTreeFromText(leafTree(fillLeaf("", "Leaf", R"(outcome="{outcome_03}")")));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS) << "the graph has every outcome's branch: none was planned";
    EXPECT_EQ(t.rootBlackboard()->get<std::string>("outcome_03"), "OutOfTolerance") << "for the guards after it";
}

TEST_F(Fixture, AChainStartsOnceThoseBeforeItEndedAndIsSkippedWhereItsGuardDoesNotHold)
{
    invoker.answer = [this](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 0}, {"Weight", 2.5}};
    };
    auto t = factory.createTreeFromText(leafTree(R"(<Parallel success_count="-1" failure_count="1">
        <After name="good" after="done_00" when="outcome_00=InTolerance" done="done_01"><Script code="good:=true"/></After>
        <After name="reject" after="done_00" when="outcome_00=OutOfTolerance" done="done_02"><Script code="reject:=true"/></After>
        <After name="after good" after="done_01;done_02" done="done_03"><Script code="later:=true"/></After>
        <After name="fill" after="" when="" done="done_00">)" + fillLeaf("", "Leaf", R"(outcome="{outcome_00}")") + R"(</After>
        </Parallel>)"));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto bb = t.rootBlackboard();
    EXPECT_EQ(bb->get<std::string>("done_00"), "ran");
    EXPECT_EQ(bb->get<std::string>("done_01"), "skipped") << "its guard did not hold";
    EXPECT_EQ(bb->get<std::string>("done_02"), "ran");
    EXPECT_EQ(bb->get<std::string>("done_03"), "skipped") << "a chain after a skipped one is skipped";
    EXPECT_TRUE(bb->get<bool>("reject"));
    EXPECT_FALSE(bb->getAnyLocked("good") && !bb->getAnyLocked("good")->empty());
    EXPECT_FALSE(bb->getAnyLocked("later") && !bb->getAnyLocked("later")->empty());
}

TEST_F(Fixture, AChainAfterTwoBranchesRunsAfterEitherWhereItsJoinIsAny)
{
    invoker.answer = [this](const json &inputs)
    {
        calls.push_back(inputs);
        return json{{"ErrorID", 0}, {"Weight", 2.5}};
    };
    // Filling out of tolerance: rejected, not unloaded; the shuttle is released after either (spec 17.7)
    auto t = factory.createTreeFromText(leafTree(R"(<Parallel success_count="-1" failure_count="1">
        <After name="unload" after="done_00" when="outcome_00=InTolerance" done="done_01"><Script code="unloaded:=true"/></After>
        <After name="reject" after="done_00" when="outcome_00=OutOfTolerance" done="done_02"><Script code="rejected:=true"/></After>
        <After name="release" after="done_01;done_02" when="done_01=ran;done_02=ran" join="Any" done="done_03"><Script code="released:=true"/></After>
        <After name="never" after="done_01" when="done_01=ran" join="Any" done="done_04"><Script code="wrong:=true"/></After>
        <After name="fill" after="" when="" done="done_00">)" + fillLeaf("", "Leaf", R"(outcome="{outcome_00}")") + R"(</After>
        </Parallel>)"));
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    const auto bb = t.rootBlackboard();
    EXPECT_EQ(bb->get<std::string>("done_01"), "skipped");
    EXPECT_EQ(bb->get<std::string>("done_02"), "ran");
    EXPECT_EQ(bb->get<std::string>("done_03"), "ran") << "one true edge is enough";
    EXPECT_EQ(bb->get<std::string>("done_04"), "skipped") << "no edge is true";
}

TEST_F(Fixture, AfterTwoInspectionsAUnitIsUnloadedOnlyIfBothPassedAndRejectedIfOneFailed)
{
    for (const auto &[top, side, unloaded] : {std::tuple{"Passed", "Passed", true}, {"Passed", "Failed", false}, {"Failed", "Failed", false}})
    {
        auto t = factory.createTreeFromText(leafTree(R"(<Parallel success_count="-1" failure_count="1">
            <After name="top" after="" done="done_00"><Script code="outcome_00:=')" + std::string(top) + R"('"/></After>
            <After name="side" after="" done="done_01"><Script code="outcome_01:=')" + std::string(side) + R"('"/></After>
            <After name="unload" after="done_00;done_01" when="outcome_00=Passed;outcome_01=Passed" done="done_02"><AlwaysSuccess/></After>
            <After name="reject" after="done_00;done_01" when="outcome_00=Failed;outcome_01=Failed" join="Any" done="done_03"><AlwaysSuccess/></After>
            </Parallel>)"));
        ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
        EXPECT_EQ(t.rootBlackboard()->get<std::string>("done_02"), unloaded ? "ran" : "skipped") << top << " " << side;
        EXPECT_EQ(t.rootBlackboard()->get<std::string>("done_03"), unloaded ? "skipped" : "ran") << top << " " << side;
    }
}

TEST_F(Fixture, TheLabsCompiledGraphIsATreeTheControllerBuilds)
{
    std::ifstream in(std::string(FIXTURES_DIR) + "/line_envs.json");
    const auto envs = json::parse(in);
    auto process = json::array(), line = json::array();
    for (const auto &env : envs)
        (env["assetAdministrationShells"][0]["assetInformation"].value("assetType", "") == "https://smartproductionlab.aau.dk/Process"
             ? process : line).push_back(env);
    const auto p = exec::reading::Environment::fromEnvironments(process), l = exec::reading::Environment::fromEnvironments(line);
    exec::graph::Graph graph;
    for (const auto &sm : p.submodels())
        if (sm.value("idShort", "") == "ProcessStructures")
            graph = exec::graph::readGraph(sm, p.shells()[0]["id"]);
    const std::string lab = "https://smartproductionlab.aau.dk/semantics/";
    const auto compiled = exec::compile::compile(graph, l, exec::reading::read(l, {lab + "Free", lab + "Location"}),
                                                 exec::compile::processInformation(p).product);
    auto t = factory.createTreeFromText(compiled.xml);
    size_t leaves = 0, chains = 0;
    t.applyVisitor([&](BT::TreeNode *node)
                   { leaves += dynamic_cast<Skill *>(node) != nullptr; chains += dynamic_cast<After *>(node) != nullptr; });
    EXPECT_EQ(leaves, graph.processes.size()) << "a call per leaf";
    EXPECT_GT(chains, 0u);
    EXPECT_LT(chains, graph.processes.size()) << "leaves in a row are one chain";
}

/// schema/tree.xsd (BehaviorTree.CPP's XSD of every node registered) and schema/templates.xml (the leaf templates with
/// their ports' model) are what pddl-planner's trees, and later the controller's compiler, are checked against. Kept
/// current with the code: BT_SCHEMA_UPDATE=1 writes them anew.
TEST_F(Fixture, TheSchemaOfTheTreesIsCurrent)
{
    const std::string dir = std::string(FIXTURES_DIR) + "/../../schema/";
    const std::map<std::string, std::string> files{{"tree.xsd", BT::writeTreeXSD(factory)},
                                                   {"templates.xml", leafTemplates(context.state_graph)}};
    for (const auto &[name, text] : files)
    {
        if (std::getenv("BT_SCHEMA_UPDATE"))
            std::ofstream(dir + name) << text;
        EXPECT_EQ(readFile(dir + name), text) << "schema/" << name << " is not current: run test_nodes with BT_SCHEMA_UPDATE=1";
    }
}

// ── The trace (D48) ──────────────────────────────────────────────────

namespace
{
    std::vector<trace::Point> of(const std::vector<trace::Point> &points, const std::string &measurement)
    {
        std::vector<trace::Point> out;
        for (const auto &p : points)
            if (p.measurement == measurement)
                out.push_back(p);
        return out;
    }

    std::string text(const trace::Point &p, const std::string &field)
    {
        const auto found = p.fields.find(field);
        return found == p.fields.end() ? "" : std::get<std::string>(found->second);
    }
}

TEST_F(Fixture, AHaltedCallsLateAnswerIsTracedUnderItsEndedNode)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    invoker.hold = true;
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <MintUnit unit="{unit}"/>
        <Bind query="SELECT ?module WHERE { ?module &lt;urn:p#serves&gt; $unit }" bindings="unit={unit}"/>
        <Step node="Fill_1" resource=")" + MODULE + R"(" role="Filler">
            <Skill )" + SKILL + " " + ENDINGS + R"( outcome="{outcome}" error="{error}" results="fill_"/>
        </Step>
    </Sequence></BehaviorTree></root>)";
    auto blackboard = BT::Blackboard::create();
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:uuid:t1");
    blackboard->set(TRACE_KEY, task);
    auto t = factory.createTreeFromText(xml, blackboard);
    task->begin();
    EXPECT_EQ(t.tickOnce(), BT::NodeStatus::RUNNING);
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // sent; the device is acting
    t.haltTree();
    task->end("halted");
    invoker.hold = false;
    std::vector<trace::Point> late;
    for (int i = 0; i < 200 && late.empty(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        for (const auto &p : of(sink->points(), "exec_node"))
            if (p.fields.count("late"))
                late.push_back(p);
    }
    ASSERT_EQ(late.size(), 1u) << "the node's span completed by what the call did after the halt";
    const auto nodes = of(sink->points(), "exec_node");
    const auto ended = std::find_if(nodes.begin(), nodes.end(), [](const trace::Point &p) { return text(p, "status") == "halted"; });
    ASSERT_NE(ended, nodes.end());
    EXPECT_EQ(text(late[0], "span_id"), text(*ended, "span_id")) << "the same span";
    EXPECT_EQ(late[0].time, ended->time) << "the same point: its fields are added";
    EXPECT_EQ(late[0].tags.at("node"), "Fill_1");
    EXPECT_EQ(text(late[0], "outcome"), "InTolerance");
    EXPECT_EQ(text(late[0], "call_status"), "Cancelled");
    EXPECT_EQ(text(late[0], "invocation").rfind("urn:uuid:", 0), 0u);
    bool end_effects = false;
    for (const auto &p : of(sink->points(), "exec_step"))
        end_effects |= p.tags.at("phase") == "end-effects" && text(p, "parent_id") == text(late[0], "span_id");
    EXPECT_TRUE(end_effects) << "its End effects' write, under the node";
}

TEST_F(Fixture, StepsPhasesAndChecksAreTracedWithTheEvidenceOfAFalseCheck)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    int asks = 0;
    store.answer = [&asks](const std::string &q)
    {
        // the module is taken for the first three polls of the Occupying's wait
        if (q.find("urn:p#free") != std::string::npos)
            return ++asks > 3;
        return true;
    };
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>
        <Step node="Occupying_1" resource=")" + MODULE + R"(" capability="Occupying">
            <AwaitQuery query="ASK { $module &lt;urn:p#free&gt; true }" bindings="module={module}" phase="cond-wait" check="Pre" timeout_ms="1000" poll_ms="2"/>
        </Step>
        <Step node="Fill_1" resource=")" + MODULE + R"(" role="Filler">
            <Sequence>
                <Predicate name="Pre" query="ASK { $unit &lt;urn:p#empty&gt; true }" bindings="unit={unit}"/>
                <Skill )" + SKILL + R"( outcome="{outcome}" error="{error}"/>
            </Sequence>
        </Step>
    </Sequence></BehaviorTree></root>)";
    auto blackboard = BT::Blackboard::create();
    blackboard->set("unit", std::string("urn:uuid:u1"));
    blackboard->set("module", MODULE);
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:uuid:u1");
    blackboard->set(TRACE_KEY, task);
    auto t = factory.createTreeFromText(xml, blackboard);
    prepare(t);
    task->begin();
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    task->end("succeeded");

    const auto points = sink->points();
    const auto nodes = of(points, "exec_node");
    ASSERT_EQ(nodes.size(), 4u); // each node at its start and at its end
    EXPECT_EQ(nodes[0].tags.at("node"), "Occupying_1");
    EXPECT_EQ(text(nodes[1], "status"), "succeeded");
    EXPECT_EQ(nodes[3].tags.at("node"), "Fill_1");
    EXPECT_EQ(nodes[3].tags.at("capability"), "Fill"); // from the Skill's capability
    EXPECT_EQ(nodes[3].tags.at("role"), "Filler");
    EXPECT_EQ(text(nodes[3], "status"), "succeeded");
    EXPECT_EQ(text(nodes[3], "outcome"), "InTolerance");
    EXPECT_EQ(text(nodes[3], "invocation").rfind("urn:uuid:", 0), 0u);

    const auto checks = of(points, "exec_check");
    ASSERT_GE(checks.size(), 2u);
    // the wait: one episode, its polls, ending true
    EXPECT_EQ(checks[0].tags.at("check"), "Pre");
    EXPECT_EQ(checks[0].tags.at("node"), "Occupying_1");
    EXPECT_EQ(std::get<long long>(checks[0].fields.at("polls")), 4);
    EXPECT_TRUE(std::get<bool>(checks[0].fields.at("result")));
    EXPECT_EQ(checks[1].tags.at("node"), "Fill_1");

    std::set<std::string> phases;
    for (const auto &p : of(points, "exec_step"))
        phases.insert(p.tags.at("phase"));
    EXPECT_EQ(phases, (std::set<std::string>{"cond-wait", "call", "invoke", "reply"}));
    for (const auto &p : of(points, "exec_step"))
        if (p.tags.at("phase") == "invoke")
            EXPECT_EQ(text(p, "invocation"), text(nodes[3], "invocation"));
}

TEST_F(Fixture, AFalseCheckCarriesWhatTheStoreHeldOfItsSubjects)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    store.answer = [](const std::string &) { return false; };
    store.rows = [](const std::string &q)
    {
        if (q.find("VALUES ?subject") == std::string::npos)
            return std::vector<Row>{};
        return std::vector<Row>{{{"subject", Term::iri(MODULE)}, {"property", Term::iri(LAB + "OccupiedBy")},
                                 {"value", Term::iri("urn:uuid:other")}, {"source", Term::iri("urn:uuid:call-of-other")}}};
    };
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
        <Step node="Fill_1"><Predicate name="Pre" query="ASK { $m &lt;urn:p#free&gt; true }" bindings="m=)" + MODULE + R"("/></Step>
    </BehaviorTree></root>)";
    auto blackboard = BT::Blackboard::create();
    auto task = std::make_shared<trace::TaskTrace>(tracer, "urn:uuid:u1");
    blackboard->set(TRACE_KEY, task);
    auto t = factory.createTreeFromText(xml, blackboard);
    EXPECT_EQ(run(t), BT::NodeStatus::FAILURE);

    const auto checks = of(sink->points(), "exec_check");
    ASSERT_EQ(checks.size(), 1u);
    EXPECT_FALSE(std::get<bool>(checks[0].fields.at("result")));
    const auto evidence = json::parse(text(checks[0], "evidence"));
    ASSERT_EQ(evidence.size(), 1u);
    EXPECT_EQ(evidence[0]["value"], "urn:uuid:other");
    EXPECT_EQ(evidence[0]["source"], "urn:uuid:call-of-other");
    EXPECT_EQ(text(of(sink->points(), "exec_node").back(), "status"), "failed");
}

TEST_F(Fixture, AMonitoredInvariantIsRecordedWhenItsResultChangesNotAtEveryTick)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    context.tracer = &tracer;
    int idle = 0;
    store.answer = [&idle](const std::string &q) { return q.find("urn:p#idle") == std::string::npos || ++idle > 5; };
    const std::string xml = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit">
        <ReactiveSequence>
            <Predicate name="Invariant" query="ASK { $m &lt;urn:p#held&gt; true }" bindings="m=)" + MODULE + R"("/>
            <AwaitQuery query="ASK { $m &lt;urn:p#idle&gt; true }" bindings="m=)" + MODULE + R"(" timeout_ms="1000" poll_ms="1"/>
        </ReactiveSequence>
    </BehaviorTree></root>)";
    auto blackboard = BT::Blackboard::create();
    blackboard->set(TRACE_KEY, std::make_shared<trace::TaskTrace>(tracer, "urn:uuid:u1"));
    auto t = factory.createTreeFromText(xml, blackboard);
    ASSERT_EQ(run(t), BT::NodeStatus::SUCCESS);
    std::size_t invariants = 0;
    for (const auto &c : of(sink->points(), "exec_check"))
        invariants += c.tags.at("check") == "Invariant" ? 1 : 0;
    EXPECT_EQ(invariants, 1u);
}

TEST(SkillTrace, ANodeCarriesWhatTheCallSentAnsweredAndRead)
{
    exec::CallResult result;
    result.status = exec::CallStatus::Succeeded;
    result.invoked = true;
    result.invocation = "urn:uuid:c1";
    result.inputs = {{"Position", {{"x", 120.0}, {"y", 360.0}}}};
    result.outputs = {{"Weight", 2.01}};
    result.subjects = nlohmann::json::array({{{"id", "urn:shuttle1"}, {"state", {{"urn:lab#X", 0.0}}}}});
    auto fields = Skill::callFields(result, "urn:aas/CapabilityDescription/MoveToPosition");
    EXPECT_EQ(nlohmann::json::parse(std::get<std::string>(fields.at("inputs"))), result.inputs);
    EXPECT_EQ(nlohmann::json::parse(std::get<std::string>(fields.at("outputs"))), result.outputs);
    EXPECT_EQ(nlohmann::json::parse(std::get<std::string>(fields.at("subjects"))), result.subjects);

    exec::CallResult refused; // never sent: nothing was asked of the resource
    refused.status = exec::CallStatus::PreconditionFailed;
    refused.inputs = {{"Position", 1}};
    fields = Skill::callFields(refused, "");
    EXPECT_FALSE(fields.count("inputs"));
    EXPECT_FALSE(fields.count("subjects"));
}
