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
        return {call, unit, "bt:test", "OfferedCapabilities/Filling", "urn:skills#Dispensing/Start/Start",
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

TEST(Oxigraph, AUnitsCallsAreInQuestionUntilSettled)
{
    auto s = store();
    if (!s)
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    StoreJournal journal(*s, "urn:test:journal:" + bt_utils::generateUuid());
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
    EXPECT_TRUE(journal.unfinishedUnits("https://example.org/aas/AnotherProcess").empty());
}
