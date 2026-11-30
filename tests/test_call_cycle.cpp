// One call node's cycle (plan D34, D36): Pre, Start effects, the subjects' state, Call, invoke, Reply, the End
// effects of the outcome named, awaiting what the store must show, Post; against a store and an Operation of the test's.

#include <gtest/gtest.h>

#include <cstdlib>
#include <functional>

#include "exec/call_cycle.h"

using namespace exec;
using nlohmann::json;
using state::Row;
using state::Term;

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string UNIT = "urn:uuid:7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";
    const std::string MODULE = "https://smartproductionlab.aau.dk/aas/FillingModule";

    struct FakeStore : state::StateStore
    {
        std::vector<std::string> log;
        std::function<bool(const std::string &)> answer = [](const std::string &) { return true; };
        std::function<std::vector<Row>(const std::string &)> rows = [](const std::string &) { return std::vector<Row>{}; };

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

    const std::string FILLING_CALL = "function call(subjects, properties)\n  return { Volume = subjects[3].value }\nend\n";
    const std::string FILLING_REPLY = R"(local ERRORS = { [1] = "NoContainer", [2] = "AxisFault", [3] = "PumpFault", [4] = "ScaleUnstable" }
function reply(outputs, subjects, properties)
  if outputs.ErrorID ~= 0 then return { ok = false, error = ERRORS[outputs.ErrorID] } end
  local required = subjects[4].value
  if outputs.Weight >= required.min and outputs.Weight <= required.max then
    return { ok = true, outcome = "InTolerance" }
  end
  return { ok = true, outcome = "OutOfTolerance" }
end
)";

    /// Filling as the planner would compile it: the module, the unit, the product's FillVolume and FillWeight.
    CallSpec filling(std::string call = FILLING_CALL, std::string reply = FILLING_REPLY)
    {
        CallSpec spec;
        spec.node = "Fill";
        spec.subjects = {{"module", Term::iri(MODULE), nullptr, ""},
                         {"unit", Term::iri(UNIT), nullptr, ""},
                         {"volume", Term::iri(LAB + "FillVolume"), 2.0, ""},
                         {"weight", Term::iri(LAB + "FillWeight"), json{{"min", 1.9}, {"max", 2.1}}, ""}};
        spec.pre = "ASK { $unit <" + LAB + "Empty> true }";
        spec.start = {"INSERT DATA { $module <" + LAB + "Filling> $unit }", {}};
        spec.translation = std::make_shared<lua_host::Translation>(call, reply);
        spec.operation = {MODULE + "/submodels/Skills", "Dispensing/Start/Start"};
        spec.outcomes["InTolerance"] = {"INSERT DATA { $unit <" + LAB + "FillResult> \"InTolerance\" . $unit <urn:p#source> $invocation }",
                                        {"ASK { $module <" + LAB + "Idle> true }"}};
        spec.outcomes["OutOfTolerance"] = {"INSERT DATA { $unit <" + LAB + "FillResult> \"OutOfTolerance\" }", {}};
        spec.errors = {"NoContainer", "AxisFault", "PumpFault", "ScaleUnstable"};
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
    EXPECT_EQ(invoker.calls[0], (json{{"Volume", 2.0}}));

    ASSERT_EQ(store.log.size(), 5u);
    EXPECT_EQ(store.log[0], "ask ASK { <" + UNIT + "> <" + LAB + "Empty> true }");
    EXPECT_EQ(store.log[1], "update INSERT DATA { <" + MODULE + "> <" + LAB + "Filling> <" + UNIT + "> }");
    EXPECT_TRUE(contains(store.log[2], "FillResult> \"InTolerance\"")) << store.log[2];
    EXPECT_TRUE(contains(store.log[2], "<urn:p#source> <urn:uuid:")) << "the invocation is bound: " << store.log[2];
    EXPECT_EQ(store.log[3], "ask ASK { <" + MODULE + "> <" + LAB + "Idle> true }");
    EXPECT_EQ(store.log[4], "ask ASK { <" + UNIT + "> <" + LAB + "Filled> true }");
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

TEST(CallCycle, ARepliedNameTheModelDoesNotDeclareIsTheHostsFailure)
{
    FakeStore store;
    FakeInvoker invoker;
    auto outcome = runCall(filling(FILLING_CALL, "function reply() return { ok = true, outcome = 'Spilled' } end"),
                           {store, invoker, "bt:1"});
    EXPECT_EQ(outcome.status, CallStatus::Failed);
    EXPECT_TRUE(contains(outcome.message, "Spilled")) << outcome.message;

    auto error = runCall(filling(FILLING_CALL, "function reply() return { ok = false, error = 'Gremlins' } end"),
                         {store, invoker, "bt:1"});
    EXPECT_EQ(error.status, CallStatus::Failed);

    auto none = runCall(filling(FILLING_CALL, "function reply() return { ok = true } end"), {store, invoker, "bt:1"});
    EXPECT_EQ(none.status, CallStatus::Failed) << "the End effects hold a OneOf";
}

TEST(CallCycle, ACapabilityWithoutOneOfTakesItsOnlyEndEffects)
{
    FakeStore store;
    FakeInvoker invoker;
    auto spec = filling(FILLING_CALL, "function reply() return { ok = true } end");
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

TEST(CallCycle, TheScriptsSeeTheSubjectsStateFromTheStore)
{
    FakeStore store;
    store.rows = [](const std::string &q)
    {
        EXPECT_TRUE(contains(q, "<" + MODULE + ">")) << q;
        return std::vector<Row>{{{"property", Term::iri(LAB + "OccupiedBy")}, {"value", Term::iri(UNIT)}},
                                {{"property", Term::iri(LAB + "Holding")}, {"value", Term::iri("urn:a")}},
                                {{"property", Term::iri(LAB + "Holding")}, {"value", Term::iri("urn:b")}},
                                {{"property", Term::iri(LAB + "AbsoluteX")}, {"value", Term::literal(240.0)}}};
    };
    FakeInvoker invoker;
    auto spec = filling("local LAB = '" + LAB + "'\nfunction call(subjects, properties)\n"
                        "  local s = subjects[1].state\n"
                        "  return { Who = s[LAB .. 'OccupiedBy'], Held = #s[LAB .. 'Holding'], X = s[LAB .. 'AbsoluteX'],"
                        " Unit = subjects[2].id }\nend\n");
    spec.subjects[0].state_query = "SELECT ?property ?value WHERE { $module ?property ?value }";
    const auto result = runCall(spec, {store, invoker, "bt:1"});
    EXPECT_EQ(result.status, CallStatus::Succeeded) << result.message;
    EXPECT_EQ(result.inputs, (json{{"Who", UNIT}, {"Held", 2}, {"X", 240}, {"Unit", UNIT}}));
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
        std::string settle(const std::string &) const override { return ""; }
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
    EXPECT_EQ(journal.last_sent.inputs, (json{{"Volume", 2.0}}));
    EXPECT_EQ(journal.last_sent.subjects.size(), 4u);
    EXPECT_EQ(journal.last_answer.status, "Succeeded");
    EXPECT_EQ(journal.last_answer.outcome, "InTolerance");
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
