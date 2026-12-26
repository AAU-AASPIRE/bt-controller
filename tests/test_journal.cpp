// The controller's journal in the state store (plan 4.9, open question 4): a unit's calls sent, answered and
// settled, and what is in question after a crash. Needs STATE_STORE_URL (tests/with_state_store.sh).

#include <gtest/gtest.h>

#include <cstdlib>

#include "exec/journal.h"
#include "utils.h"

using exec::OpenCall;
using exec::StoreJournal;

namespace
{
    std::unique_ptr<state::SparqlStore> store()
    {
        const char *url = std::getenv("STATE_STORE_URL");
        return url ? std::make_unique<state::SparqlStore>(state::SparqlStore::oxigraph(url)) : nullptr;
    }

    std::string uuid() { return "urn:uuid:" + bt_utils::generateUuid(); }

    exec::JournalSent sent(const std::string &call, const std::string &unit)
    {
        return {call, unit, "bt:test", "OfferedCapabilities/Filling", "urn:skills#Filling/Start/Start",
                {"https://example.org/aas/Module", unit}, {{"Volume", 2.0}}};
    }

    std::vector<std::string> calls(const std::vector<OpenCall> &open)
    {
        std::vector<std::string> out;
        for (const auto &call : open)
            out.push_back(call.invocation + (call.answered ? " answered" : " sent"));
        return out;
    }
}

TEST(Oxigraph, ACallWithoutAnAnswerStaysInQuestionUntilAPersonConfirmsIt)
{
    auto s = store();
    if (!s)
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    StoreJournal journal(*s, "urn:test:journal:" + bt_utils::generateUuid());
    const std::string process = "https://example.org/aas/Process-" + bt_utils::generateUuid();
    const std::string unit = uuid(), c1 = uuid(), c2 = uuid();
    journal.unitAdmitted(unit, process, "run-1", "bt:test");
    EXPECT_FALSE(journal.unansweredCall(c1)) << "not known";
    journal.callSent(sent(c1, unit));
    auto open = journal.unansweredCall(c1);
    ASSERT_TRUE(open);
    EXPECT_EQ(open->unit, unit);
    EXPECT_EQ(open->writer, "bt:test");
    EXPECT_FALSE(open->given_up) << "its answer may still come";
    ASSERT_EQ(journal.unansweredCalls(unit).size(), 1u);
    EXPECT_EQ(journal.unansweredCalls(unit)[0].invocation, c1);
    EXPECT_EQ(journal.unansweredCalls(unit)[0].capability, sent(c1, unit).capability);

    journal.callUnanswered(c1, "Timeout was reached");
    open = journal.unansweredCall(c1);
    ASSERT_TRUE(open);
    EXPECT_TRUE(open->given_up);
    s->update(journal.settle(unit));   // the unit writes state
    journal.callSent(sent(c2, unit));  // and calls again (its release)
    journal.callAnswered(c2, {"Succeeded", "", "", "", {}});
    s->update(journal.settle(unit));
    EXPECT_EQ(calls(journal.openCalls(process)), (std::vector<std::string>{c1 + " sent"})) << "nobody knows what the resource did";
    journal.unitEnded(unit, "FAILURE");
    EXPECT_EQ(calls(journal.openCalls(process)), (std::vector<std::string>{c1 + " sent"})) << "nor does the unit's end tell";

    ASSERT_EQ(journal.unansweredCalls(unit).size(), 1u) << "not the answered one";
    EXPECT_EQ(journal.unansweredCalls(unit)[0].invocation, c1);
    EXPECT_TRUE(journal.unansweredCalls(uuid()).empty());

    journal.callConfirmed(c1);
    EXPECT_TRUE(journal.openCalls(process).empty());
    EXPECT_TRUE(journal.unansweredCalls(unit).empty());
    EXPECT_FALSE(journal.unansweredCall(c1));
    EXPECT_FALSE(journal.unansweredCall(c2)) << "answered";
}

TEST(Oxigraph, AUnitsCallsAreInQuestionUntilSettled)
{
    auto s = store();
    if (!s)
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    const std::string graph = "urn:test:journal:" + bt_utils::generateUuid();
    StoreJournal journal(*s, graph);
    const std::string process = "https://example.org/aas/Process-" + bt_utils::generateUuid();
    const std::string unit = uuid(), other = uuid();
    const std::string c1 = uuid(), c2 = uuid(), c3 = uuid();

    journal.unitAdmitted(unit, process, "run-1", "bt:test");
    journal.unitAdmitted(other, process, "run-1", "bt:test");
    EXPECT_EQ(journal.unfinishedUnits(process), (std::vector<std::string>{unit, other}));
    EXPECT_TRUE(journal.openCalls(process).empty());

    journal.callSent(sent(c1, unit));
    EXPECT_EQ(calls(journal.openCalls(process)), (std::vector<std::string>{c1 + " sent"})) << "did the device act?";
    journal.callAnswered(c1, {"Succeeded", "InTolerance", "", "", {{"Weight", 2.0}}});
    auto open = journal.openCalls(process);
    ASSERT_EQ(open.size(), 1u);
    EXPECT_TRUE(open[0].answered) << "are its effects in the store?";
    EXPECT_EQ(open[0].outcome, "InTolerance");
    EXPECT_EQ(open[0].capability, "OfferedCapabilities/Filling");

    // The unit's tree writes its End effects: the same request settles the call.
    s->update("INSERT DATA { GRAPH <https://smartproductionlab.aau.dk/state> { <" + unit + "> <urn:test#filled> true } } ;\n" +
              journal.settle(unit));
    EXPECT_TRUE(journal.openCalls(process).empty());

    // A call without effects of its own is settled by the unit's next call.
    journal.callSent(sent(c2, unit));
    journal.callAnswered(c2, {"Succeeded", "", "", "", nullptr});
    journal.callSent(sent(c3, unit));
    EXPECT_EQ(calls(journal.openCalls(process)), (std::vector<std::string>{c3 + " sent"}));

    // A write that fails settles nothing: one request, one transaction.
    journal.callAnswered(c3, {"SkillFailed", "", "PumpFault", "the skill failed", nullptr});
    EXPECT_THROW(s->update("INSERT DATA { GRAPH <urn:g> { <urn:a> <urn:b> <urn:c> } } ;\n" + journal.settle(unit) + " ;\nNONSENSE"),
                 state::StoreError);
    open = journal.openCalls(process);
    ASSERT_EQ(open.size(), 1u);
    EXPECT_EQ(open[0].error, "PumpFault");

    journal.unitEnded(unit, "FAILURE");
    EXPECT_TRUE(journal.openCalls(process).empty()) << "an ended unit's calls are settled";
    EXPECT_EQ(journal.unfinishedUnits(process), (std::vector<std::string>{other}));

    // A recovery works on the unit once more: its calls are settled, how it ended stays (D66 (5)).
    const auto c4 = uuid();
    journal.callSent(sent(c4, unit));
    journal.callAnswered(c4, {"Succeeded", "", "", "", nullptr});
    const std::string settled = "SELECT ?at WHERE { GRAPH <" + graph + "> { <" + c4 + "> <" + std::string(StoreJournal::NS) +
                                "settledAt> ?at } }";
    EXPECT_TRUE(s->select(settled).empty());
    journal.unitLeft(unit);
    EXPECT_EQ(s->select(settled).size(), 1u);
    EXPECT_EQ(s->select("SELECT ?r WHERE { GRAPH <" + graph + "> { <" + unit + "> <" + std::string(StoreJournal::NS) +
                        "result> ?r } }").size(), 1u);
    EXPECT_TRUE(journal.unfinishedUnits("https://example.org/aas/AnotherProcess").empty());
}

TEST(Oxigraph, AFailedTasksDeviationIsAnOpenFactAndARecordRaisedOnce)
{
    auto s = store();
    if (!s)
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    const std::string id = bt_utils::generateUuid(), graph = "urn:test:journal:" + id, state = "urn:test:state:" + id;
    StoreJournal journal(*s, graph, state);
    const std::string lab = "https://smartproductionlab.aau.dk/semantics/", j = StoreJournal::NS;
    const std::string task = "https://example.org/aas/P/tasks/" + id, unit = uuid(), shuttle = "https://example.org/aas/Shuttle1",
                      filling = "https://example.org/aas/Filling", order = "https://example.org/aas/Order0001";
    s->update("INSERT DATA { GRAPH <" + state + "> { <" + task + "> <" + lab + "Serves> <" + unit + "> } }");

    exec::JournalDeviation deviation{task, "https://example.org/aas/P", order, "run-1", "bt:test", {shuttle, filling},
                                     {{"node", "07 Filling"}, {"message", "the skill \"failed\"\nat once"}}, filling, uuid()};
    const auto raised = journal.deviationRaised(deviation);
    EXPECT_EQ(raised, task + "/deviation");
    const auto concerns = [&]
    {
        std::vector<std::string> out;
        for (const auto &row : s->select("SELECT ?o WHERE { GRAPH <" + state + "> { <" + raised + "> a <" + lab +
                                         "Deviation> ; <" + lab + "DeviationState> <" + lab + "DeviationOpen> ; <" + lab +
                                         "Concerns> ?o } } ORDER BY ?o"))
            out.push_back(row.at("o").value);
        return out;
    };
    EXPECT_EQ(concerns(), (std::vector<std::string>{filling, shuttle, unit})) << "open, with the unit the task serves";
    const auto record = s->select("SELECT ?unit ?batch ?message ?at WHERE { GRAPH <" + graph + "> { <" + raised + "> <" + j +
                                  "unit> ?unit ; <" + j + "batch> ?batch ; <" + j + "message> ?message ; <" + j + "raisedAt> ?at } }");
    ASSERT_EQ(record.size(), 1u);
    EXPECT_EQ(record[0].at("unit").value, unit);
    EXPECT_EQ(record[0].at("batch").value, order);
    EXPECT_EQ(record[0].at("message").value, "the skill \"failed\"\nat once");

    // its state variables have their provenance, one record each, under the key every writer uses (spec 13)
    const auto provenance = [&]
    {
        return s->select("SELECT ?record ?p WHERE { GRAPH <" + state + "/provenance> { ?record "
                         "<https://smartproductionlab.aau.dk/dmp/state#subject> <" + raised + "> ; "
                         "<https://smartproductionlab.aau.dk/dmp/state#property> ?p ; "
                         "<https://smartproductionlab.aau.dk/dmp/state#writer> \"bt:test\" } "
                         "FILTER(STR(?record) = CONCAT(\"urn:dmp:state:\", SHA256(CONCAT(\"" + raised + "\", \"\\n\", STR(?p))))) }").size();
    };
    EXPECT_EQ(provenance(), 2u);

    // What the release left held; raised again, it stays one record, and one already closed is not opened again.
    journal.deviationConcerns(raised, "bt:test", {"https://example.org/aas/Capping"});
    EXPECT_EQ(concerns().size(), 4u);
    EXPECT_EQ(provenance(), 2u);
    s->update("DELETE { GRAPH <" + state + "> { <" + raised + "> <" + lab + "DeviationState> ?o } } INSERT { GRAPH <" + state +
              "> { <" + raised + "> <" + lab + "DeviationState> <" + lab + "DeviationClosed> } } WHERE { GRAPH <" + state +
              "> { <" + raised + "> <" + lab + "DeviationState> ?o } }");
    journal.deviationRaised(deviation);
    EXPECT_TRUE(concerns().empty()) << "still closed";
    EXPECT_EQ(s->select("SELECT ?at WHERE { GRAPH <" + graph + "> { <" + raised + "> <" + j + "raisedAt> ?at } }").size(), 1u);

    // A task that makes no unit (the readiness task): a deviation without one.
    deviation.task += "-readiness";
    const auto other = journal.deviationRaised(deviation);
    EXPECT_TRUE(s->select("SELECT ?u WHERE { GRAPH <" + graph + "> { <" + other + "> <" + j + "unit> ?u } }").empty());
    EXPECT_FALSE(s->select("SELECT ?o WHERE { GRAPH <" + state + "> { <" + other + "> <" + lab + "Concerns> ?o } }").empty());

    // A recovery's: the unit it was about, which it serves nowhere in the store.
    deviation.task += "-recovery";
    deviation.unit = unit;
    const auto third = journal.deviationRaised(deviation);
    EXPECT_EQ(s->select("SELECT ?u WHERE { GRAPH <" + graph + "> { <" + third + "> <" + j + "unit> ?u } }").at(0).at("u").value, unit);
}
