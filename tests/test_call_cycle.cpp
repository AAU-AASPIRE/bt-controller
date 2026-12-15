// One call node's cycle (plan D34, D36): Pre, Start effects, the subjects' state, Call, invoke, Reply, the End
// effects of the outcome the Call selects, awaiting what the store must show, Post; against a store and an Operation of the test's.

#include <gtest/gtest.h>

#include <cstdlib>
#include <functional>

#include "call_helpers.h"
#include "exec/call_cycle.h"

using namespace exec;
using nlohmann::json;
using state::Row;
using state::Term;
namespace ch = call_helpers;

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string UNIT = "urn:uuid:7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";
    const std::string MODULE = "https://smartproductionlab.aau.dk/aas/FillingModule";

    struct FakeStore : state::StateStore
    {
        std::vector<std::string> log;
        std::function<bool(const std::string &)> answer = [](const std::string &) { return true; };
        /// The unit's state: its vial's rim (what Filling's needle depth follows from); no other subject has any.
        std::function<std::vector<Row>(const std::string &)> rows = [](const std::string &q)
        {
            if (q.find(UNIT) == std::string::npos)
                return std::vector<Row>{};
            return std::vector<Row>{{{"property", Term::iri(LAB + "RimHeight")}, {"value", Term::literal(35.0)}}};
        };

        bool ask(const std::string &q) override
        {
            log.push_back("ask " + q);
            return answer(q);
        }
        std::vector<Row> select(const std::string &q) override
        {
            log.push_back("select " + q);
            return rows(q);
        }
        void update(const std::string &u) override { log.push_back("update " + u); }

        std::vector<std::string> updates() const
        {
            std::vector<std::string> out;
            for (const auto &entry : log)
                if (entry.rfind("update ", 0) == 0)
                    out.push_back(entry.substr(7));
            return out;
        }
    };

    struct FakeInvoker : Invoker
    {
        std::vector<json> calls;
        std::function<json(const json &)> answer = [](const json &) { return json{{"ErrorID", 0}, {"Weight", 1.95}}; };
        json invoke(const OperationRef &, const json &inputs) override
        {
            calls.push_back(inputs);
            return answer(inputs);
        }
    };

    /// Filling as aas-model has it (tests/fixtures/filling_module.json): its Call and End effects, read from the AAS.
    std::shared_ptr<const CallModel> fillingCall()
    {
        return resolveCapability(ch::fixture("filling_module.json"),
                                 json::array({{{"type", "Submodel"}, {"value", "https://smartproductionlab.aau.dk/aas/FillingModuleAAS/submodels/CapabilityDescription"}},
                                              {{"type", "SubmodelElementCollection"}, {"value", "OfferedCapabilities"}},
                                              {{"type", "SubmodelElementCollection"}, {"value", "Filling"}}}))
            .call;
    }

    /// Filling as the planner would compile it: the module, the unit, the product's FillVolume and FillWeight, a shuttle.
    CallSpec filling(std::shared_ptr<const CallModel> call = fillingCall())
    {
        CallSpec spec;
        spec.node = "Fill";
        spec.subjects = {{"module", Term::iri(MODULE), nullptr, ""},
                         {"unit", Term::iri(UNIT), nullptr, "SELECT ?property ?value WHERE { $unit ?property ?value }"},
                         {"volume", Term::iri(LAB + "FillVolume"), 2.0, ""},
                         {"weight", Term::iri(LAB + "FillWeight"), json{{"min", 1.9}, {"max", 2.1}}, ""},
                         {"shuttle", Term::iri(MODULE + "/Shuttle"), nullptr, ""}};
        spec.pre = "ASK { $unit <" + LAB + "Empty> true }";
        spec.start = {"INSERT DATA { $module <" + LAB + "Filling> $unit }", {}};
        spec.call = std::move(call);
        spec.parameters = {{"NestPosition", 70.0}}; // resolved by the planner: the axis's zero less the shuttle's Mount
        spec.operation = {MODULE + "/submodels/Skills", "Dispensing/Start/Start"};
        spec.outcomes["InTolerance"] = {"INSERT DATA { $unit <" + LAB + "FillResult> \"InTolerance\" . $unit <urn:p#source> $invocation }",
                                        {"ASK { $module <" + LAB + "Idle> true }"}};
        spec.outcomes["OutOfTolerance"] = {"INSERT DATA { $unit <" + LAB + "FillResult> \"OutOfTolerance\" }", {}};
        spec.post = "ASK { $unit <" + LAB + "Filled> true }";
        spec.await_timeout = std::chrono::milliseconds(200);
        spec.poll_interval = std::chrono::milliseconds(10);
        return spec;
    }

    bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
}

TEST(CallCycle, RunsThePhasesInOrderAndAppliesTheOutcomeNamed)
{
    FakeStore store;
    FakeInvoker invoker;
    const auto result = runCall(filling(), {store, invoker, "bt:instance-1"});

    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_EQ(result.outcome, "InTolerance");
    EXPECT_EQ(result.steps, (std::vector<std::string>{"pre", "start effects", "subjects", "call", "invoke", "answer",
                                                      "reply", "end effects", "end observed", "post"}));
    ASSERT_EQ(invoker.calls.size(), 1u);
    EXPECT_EQ(invoker.calls[0], (json{{"Volume", 2.0}, {"NestPosition", 70.0}, {"RimHeight", 35.0}, {"InsertDepth", 5.0}}));

    ASSERT_EQ(store.log.size(), 6u);
    EXPECT_EQ(store.log[0], "ask ASK { <" + UNIT + "> <" + LAB + "Empty> true }");
    EXPECT_EQ(store.log[1], "update INSERT DATA { <" + MODULE + "> <" + LAB + "Filling> <" + UNIT + "> }");
    EXPECT_TRUE(contains(store.log[2], "select SELECT") && contains(store.log[2], UNIT)) << "the unit's state: " << store.log[2];
    EXPECT_TRUE(contains(store.log[3], "FillResult> \"InTolerance\"")) << store.log[3];
    EXPECT_TRUE(contains(store.log[3], "<urn:p#source> <urn:uuid:")) << "the invocation is bound: " << store.log[3];
    EXPECT_EQ(store.log[4], "ask ASK { <" + MODULE + "> <" + LAB + "Idle> true }");
    EXPECT_EQ(store.log[5], "ask ASK { <" + UNIT + "> <" + LAB + "Filled> true }");
}

TEST(CallCycle, AnotherOutcomeWritesOnlyItsOwnEffects)
{
    FakeStore store;
    FakeInvoker invoker;
    invoker.answer = [](const json &) { return json{{"ErrorID", 0}, {"Weight", 2.4}}; };
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Succeeded);
    EXPECT_EQ(result.outcome, "OutOfTolerance");
    ASSERT_EQ(store.updates().size(), 2u);
    EXPECT_TRUE(contains(store.updates()[1], "\"OutOfTolerance\""));
}

TEST(CallCycle, NothingIsWrittenOrCalledWhenPreDoesNotHold)
{
    FakeStore store;
    store.answer = [](const std::string &) { return false; };
    FakeInvoker invoker;
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::PreconditionFailed);
    EXPECT_TRUE(store.updates().empty());
    EXPECT_TRUE(invoker.calls.empty());
    EXPECT_FALSE(result.invoked);
}

TEST(CallCycle, ASkillErrorFailsTheNodeWithoutEndEffects)
{
    FakeStore store;
    FakeInvoker invoker;
    invoker.answer = [](const json &) { return json{{"ErrorID", 3}, {"Weight", 0.0}}; };
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::SkillFailed);
    EXPECT_EQ(result.error, "PumpFault");
    EXPECT_FALSE(result.outcome);
    EXPECT_EQ(store.updates().size(), 1u) << "only the Start effects";
}

TEST(CallCycle, AnAnswerTheCallCannotDecideOnOrAnOutcomeTheCapabilityDoesNotDeclareIsTheHostsFailure)
{
    FakeStore store;
    FakeInvoker invoker;
    invoker.answer = [](const json &) { return json{{"ErrorID", 0}}; }; // no Weight: no Outcome's Condition can be decided
    const auto undecided = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(undecided.status, CallStatus::Failed);
    EXPECT_TRUE(undecided.invoked);
    EXPECT_TRUE(contains(undecided.message, "Weight")) << undecided.message;
    EXPECT_EQ(store.updates().size(), 1u) << "only the Start effects";

    // the capability's End effects hold outcomes the node was not given effects for
    auto spec = filling();
    spec.outcomes.erase("OutOfTolerance");
    invoker.answer = [](const json &) { return json{{"ErrorID", 0}, {"Weight", 2.5}}; };
    const auto undeclared = runCall(spec, {store, invoker, "bt:1"});
    EXPECT_EQ(undeclared.status, CallStatus::Failed);
    EXPECT_TRUE(contains(undeclared.message, "OutOfTolerance")) << undeclared.message;
}

TEST(CallCycle, AnErrorCodeTheSkillDoesNotDeclareFailsTheNodeWithoutAnError)
{
    FakeStore store;
    FakeInvoker invoker;
    invoker.answer = [](const json &) { return json{{"ErrorID", 42}, {"Weight", 0.0}}; };
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::SkillFailed);
    EXPECT_FALSE(result.error);
    EXPECT_FALSE(result.outcome);
}

TEST(CallCycle, ACapabilityWithoutOneOfTakesItsOnlyEndEffects)
{
    FakeStore store;
    FakeInvoker invoker;
    auto bare = std::make_shared<CallModel>(*fillingCall());
    bare->end = nullptr;
    auto spec = filling(bare);
    spec.outcomes = {{"", {"INSERT DATA { $unit <urn:p#done> true }", {}}}};
    const auto result = runCall(spec, {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_FALSE(result.outcome);
    EXPECT_TRUE(contains(store.updates().back(), "<urn:p#done>"));
}

TEST(CallCycle, WaitsForAnObservedEffectUntilTheStoreShowsIt)
{
    FakeStore store;
    int polls = 0;
    store.answer = [&](const std::string &q) { return !contains(q, "Idle") || ++polls >= 3; };
    FakeInvoker invoker;
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_EQ(polls, 3);
}

TEST(CallCycle, AnObservedEffectThatNeverShowsTimesOut)
{
    FakeStore store;
    store.answer = [](const std::string &q) { return !contains(q, "Idle"); };
    FakeInvoker invoker;
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::TimedOut);
    EXPECT_EQ(result.outcome, "InTolerance") << "the outcome happened; what the store shows did not follow";
    EXPECT_EQ(store.updates().size(), 2u) << "its asserted End effects are written";
}

TEST(CallCycle, PostThatDoesNotHoldFailsTheNodeAfterTheEffects)
{
    FakeStore store;
    store.answer = [](const std::string &q) { return !contains(q, "Filled"); };
    FakeInvoker invoker;
    const auto result = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::PostconditionFailed);
    EXPECT_EQ(store.updates().size(), 2u);
}

TEST(CallCycle, TheCallSeesTheSubjectsStateFromTheStore)
{
    FakeStore store;
    store.rows = [](const std::string &q)
    {
        EXPECT_TRUE(contains(q, "<" + MODULE + ">")) << q;
        return std::vector<Row>{{{"property", Term::iri(LAB + "OccupiedBy")}, {"value", Term::iri(UNIT)}},
                                {{"property", Term::iri(LAB + "AbsoluteX")}, {"value", Term::literal(240.0)}}};
    };
    FakeInvoker invoker;
    const auto model = ch::model(ch::call({ch::input("Who", ch::fluent(0, LAB + "OccupiedBy", "Fluent")),
                                                ch::input("X", ch::fluent(0, LAB + "AbsoluteX", "Fluent")),
                                                ch::input("Unit", ch::valueReference(ch::subject(1)))}));
    auto spec = filling(model);
    spec.subjects[0].state_query = "SELECT ?property ?value WHERE { $module ?property ?value }";
    spec.subjects[1].state_query.clear();
    spec.outcomes = {{"", {}}};
    const auto result = runCall(spec, {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_EQ(result.inputs, (json{{"Who", UNIT}, {"X", 240}, {"Unit", UNIT}}));
}

TEST(CallCycle, AFluentTheStateDoesNotGiveStopsTheCallBeforeItIsMade)
{
    FakeStore store;
    FakeInvoker invoker;
    auto spec = filling(ch::model(ch::call({ch::input("Who", ch::fluent(0, LAB + "OccupiedBy", "Fluent"))})));
    spec.outcomes = {{"", {}}};
    const auto result = runCall(spec, {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Failed);
    EXPECT_FALSE(result.invoked);
    EXPECT_TRUE(invoker.calls.empty());
    EXPECT_TRUE(contains(result.message, LAB + "OccupiedBy")) << "the message names the meaning: " << result.message;
}

TEST(CallCycle, HaltedBeforeTheCallSendsNothing)
{
    FakeStore store;
    FakeInvoker invoker;
    std::atomic<bool> cancelled{true};
    const auto result = runCall(filling(), {store, invoker, "bt:1"}, &cancelled);
    EXPECT_EQ(result.status, CallStatus::Cancelled);
    EXPECT_FALSE(result.invoked);
    EXPECT_TRUE(invoker.calls.empty());
}

TEST(CallCycle, AFailedCallOrStoreIsTheHostsFailure)
{
    FakeStore store;
    FakeInvoker invoker;
    invoker.answer = [](const json &) -> json { throw InvokeError("HTTP 502"); };
    const auto call = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(call.status, CallStatus::Failed);
    EXPECT_TRUE(call.invoked) << "whether the device acted is not known";
    EXPECT_TRUE(contains(call.message, "HTTP 502"));

    store.answer = [](const std::string &) -> bool { throw state::StoreError("connection refused"); };
    const auto down = runCall(filling(), {store, invoker, "bt:1"});
    EXPECT_EQ(down.status, CallStatus::Failed);
    EXPECT_TRUE(contains(down.message, "connection refused"));
}

TEST(CallCycle, SubjectsMayNotTakeTheHostsNames)
{
    FakeStore store;
    FakeInvoker invoker;
    auto spec = filling();
    spec.subjects[0].name = "invocation";
    EXPECT_EQ(runCall(spec, {store, invoker, "bt:1"}).status, CallStatus::Failed);
}

namespace
{
    struct FakeJournal : exec::Journal
    {
        std::vector<std::string> log;
        bool fail = false;
        exec::JournalSent last_sent;
        exec::JournalAnswer last_answer;
        void unitAdmitted(const std::string &, const std::string &, const std::string &, const std::string &) override {}
        void unitEnded(const std::string &, const std::string &) override {}
        void callSent(const exec::JournalSent &sent) override
        {
            if (fail)
                throw state::StoreError("store down");
            last_sent = sent;
            log.push_back("sent");
        }
        void callAnswered(const std::string &invocation, const exec::JournalAnswer &answer) override
        {
            EXPECT_EQ(invocation, last_sent.invocation);
            last_answer = answer;
            log.push_back("answered");
        }
        std::string settle(const std::string &unit) const override { return "SETTLE " + unit; }
        std::vector<exec::OpenCall> openCalls(const std::string &) override { return {}; }
        std::vector<std::string> unfinishedUnits(const std::string &) override { return {}; }
    };
}

TEST(CallCycle, TheJournalRecordsACallBeforeItIsMadeAndItsAnswerAfter)
{
    FakeStore store;
    FakeInvoker invoker;
    FakeJournal journal;
    invoker.answer = [&](const json &)
    {
        EXPECT_EQ(journal.log, (std::vector<std::string>{"sent"})) << "recorded before the call";
        return json{{"ErrorID", 0}, {"Weight", 1.95}};
    };
    auto spec = filling();
    spec.unit = UNIT;
    spec.capability = "OfferedCapabilities/Filling";
    const auto result = runCall(spec, {store, invoker, "bt:1", &journal});
    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_EQ(journal.log, (std::vector<std::string>{"sent", "answered"}));
    EXPECT_EQ(journal.last_sent.unit, UNIT);
    EXPECT_EQ(journal.last_sent.invocation, result.invocation);
    EXPECT_EQ(journal.last_sent.inputs, (json{{"Volume", 2.0}, {"NestPosition", 70.0}, {"RimHeight", 35.0}, {"InsertDepth", 5.0}}));
    EXPECT_EQ(journal.last_sent.subjects.size(), 5u);
    EXPECT_EQ(journal.last_answer.status, "Succeeded");
    EXPECT_EQ(journal.last_answer.outcome, "InTolerance");
    // the End effects' write settles the answered call, in the same request: no crash can fall between them
    const auto end = std::find_if(store.log.begin(), store.log.end(),
                                  [](const std::string &line) { return line.find("FillResult") != std::string::npos; });
    ASSERT_NE(end, store.log.end());
    EXPECT_NE(end->find("SETTLE " + UNIT), std::string::npos) << *end;
    EXPECT_TRUE(result.answered);
}

TEST(CallCycle, ACallTheJournalCannotRecordIsNotMade)
{
    FakeStore store;
    FakeInvoker invoker;
    FakeJournal journal;
    journal.fail = true;
    const auto result = runCall(filling(), {store, invoker, "bt:1", &journal});
    EXPECT_EQ(result.status, CallStatus::Failed);
    EXPECT_FALSE(result.invoked);
    EXPECT_TRUE(invoker.calls.empty());
    EXPECT_TRUE(contains(result.message, "not made")) << result.message;
}

TEST(CallCycle, TheJournalRecordsAFailedCallsError)
{
    FakeStore store;
    FakeInvoker invoker;
    FakeJournal journal;
    invoker.answer = [](const json &) { return json{{"ErrorID", 3}, {"Weight", 0.0}}; };
    runCall(filling(), {store, invoker, "bt:1", &journal});
    EXPECT_EQ(journal.last_answer.status, "SkillFailed");
    EXPECT_EQ(journal.last_answer.error, "PumpFault");

    FakeJournal halted;
    std::atomic<bool> cancelled{true};
    runCall(filling(), {store, invoker, "bt:1", &halted}, &cancelled);
    EXPECT_TRUE(halted.log.empty()) << "nothing sent, nothing to record";
}

TEST(AsyncCall, TheTreeKeepsTickingWhileTheSkillRuns)
{
    FakeStore store;
    FakeInvoker invoker;
    std::atomic<bool> release{false};
    invoker.answer = [&](const json &)
    {
        while (!release)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return json{{"ErrorID", 0}, {"Weight", 2.0}};
    };
    AsyncCall call(filling(), {store, invoker, "bt:1"});
    EXPECT_FALSE(call.poll());
    release = true;
    std::optional<CallResult> result;
    for (int i = 0; i < 500 && !result; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        result = call.poll();
    }
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, CallStatus::Succeeded) << result->message;
}

TEST(Oxigraph, ACallWritesItsEffectsAndProvenanceAsTheStoreHoldsThem)
{
    const char *url = std::getenv("STATE_STORE_URL");
    if (!url)
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    auto store = state::SparqlStore::oxigraph(url);
    const std::string G = "<https://smartproductionlab.aau.dk/state>";
    const std::string PROV = "https://smartproductionlab.aau.dk/dmp/state#";
    store.update("DELETE WHERE { GRAPH " + G + " { <" + UNIT + "> ?p ?o } }; DELETE WHERE { GRAPH " + G +
                 " { <" + MODULE + "> ?p ?o } }; DELETE WHERE { GRAPH <" + "https://smartproductionlab.aau.dk/state/provenance" + "> { ?r ?p ?o } }");
    // The module reports itself idle (observed, the DMP's) a moment after the call; the unit starts empty.
    store.update("INSERT DATA { GRAPH " + G + " { <" + UNIT + "> <" + LAB + "Empty> true } }");

    FakeInvoker invoker;
    invoker.answer = [&](const json &)
    {
        store.update("INSERT DATA { GRAPH " + G + " { <" + MODULE + "> <" + LAB + "Idle> true } }");
        return json{{"ErrorID", 0}, {"Weight", 2.02}};
    };
    auto spec = filling();
    spec.pre = "ASK { GRAPH " + G + " { $unit <" + LAB + "Empty> true } }";
    spec.start = {};
    spec.post = "ASK { GRAPH " + G + " { $unit <" + LAB + "FillResult> \"InTolerance\" } }";
    // One effect set, one update: replace the asserted values and their provenance record (spec 13).
    spec.outcomes["InTolerance"] = {
        "PREFIX lab: <" + LAB + ">\nPREFIX prov: <" + PROV + ">\n"
        "DELETE { GRAPH " + G + " { $unit lab:Empty ?e . $unit lab:FillResult ?r } }\n"
        "INSERT { GRAPH " + G + " { $unit lab:Empty false . $unit lab:FillResult \"InTolerance\" }\n"
        "         GRAPH <https://smartproductionlab.aau.dk/state/provenance> {\n"
        "           <urn:test:record> prov:subject $unit ; prov:property lab:FillResult ; prov:writer $writer ;\n"
        "                             prov:source $invocation ; prov:time $time } }\n"
        "WHERE { OPTIONAL { GRAPH " + G + " { $unit lab:Empty ?e } } OPTIONAL { GRAPH " + G + " { $unit lab:FillResult ?r } } }",
        {"ASK { GRAPH " + G + " { $module <" + LAB + "Idle> true } }"}};

    const auto result = runCall(spec, {store, invoker, "bt:instance-1"});
    ASSERT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_FALSE(store.ask("ASK { GRAPH " + G + " { <" + UNIT + "> <" + LAB + "Empty> true } }"));
    const auto prov = store.select("SELECT ?w ?s WHERE { GRAPH ?g { <urn:test:record> <" + PROV + "writer> ?w ; <" + PROV + "source> ?s } }");
    ASSERT_EQ(prov.size(), 1u);
    EXPECT_EQ(prov[0].at("w").json(), "bt:instance-1");
    EXPECT_EQ(prov[0].at("s").value.rfind("urn:uuid:", 0), 0u);
}
