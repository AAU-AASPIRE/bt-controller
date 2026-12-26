// Which instances may be used now (exec/claim.h, execution model 17.5): read from the Pre of the capability a role does first,
// so nothing here is a shuttle or a mode the code knows of.
#include "exec/claim.h"

#include <gtest/gtest.h>

namespace
{
    using exec::reading::Capability;
    using exec::reading::Operand;
    using exec::reading::Subject;
    using exec::reading::Term;

    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string TRUCK1 = "https://x/aas/Truck1", TRUCK2 = "https://x/aas/Truck2", DOCK = "https://x/aas/Dock";

    Term condition(const std::string &property, const std::string &op, const nlohmann::json &value, int subject = 0)
    {
        Term t;
        t.kind = Term::Kind::Condition;
        t.property = "urn:" + property;
        t.subject = subject;
        t.op = op;
        t.operand.kind = Operand::Kind::Literal;
        t.operand.type = value.is_number() ? "number" : value.is_boolean() ? "boolean" : "iri";
        t.operand.value = value;
        return t;
    }

    Term any(std::vector<Term> terms)
    {
        Term t;
        t.kind = Term::Kind::Or;
        t.terms = std::move(terms);
        return t;
    }

    Capability capability(const std::string &aas, const std::string &meaning, std::vector<Term> pre)
    {
        Capability c;
        c.aas = aas;
        c.path = "Capabilities/" + meaning;
        c.meaning = "urn:" + meaning;
        c.subjects = {{Subject::Kind::Fixed, "This one", aas}, {Subject::Kind::Runtime, "The other", "urn:Other"}};
        c.pre = std::move(pre);
        return c;
    }

    /// A truck is taken, loaded by the dock and sent off: taking it asks for a charged battery, an empty bed and one of two
    /// states, and something of the task.
    struct Yard
    {
        exec::graph::Graph graph;
        exec::reading::Reading reading;
        std::map<std::string, std::vector<std::string>> eligible = {{"Truck", {TRUCK1, TRUCK2}}, {"Dock", {DOCK}}};
        exec::claim::State state;

        Yard()
        {
            const auto process = [&](const std::string &name, const std::string &role, const std::string &meaning)
            {
                exec::graph::Process p;
                p.path = p.name = name;
                p.capability = "urn:" + meaning;
                p.binding = exec::graph::Binding{role, {}, {}};
                graph.processes[name] = p;
            };
            process("Take", "Truck", "Taking");
            process("Load", "Dock", "Loading");
            process("Send", "Truck", "Sending");
            graph.processes["Load"].binding->subjects[1] = {"Truck", std::nullopt};
            graph.edges = {{"a", "Take", "Load", std::nullopt, std::nullopt}, {"b", "Load", "Send", std::nullopt, std::nullopt}};
            for (const auto &truck : {TRUCK1, TRUCK2})
            {
                reading.capabilities.push_back(capability(truck, "Taking",
                    {any({condition("State", "eq", "urn:Parked"), condition("State", "eq", "urn:Driving")}),
                     condition("Battery", "geq", 20.0), condition("Load", "eq", 0.0), condition("Paid", "eq", true, 1)}));
                reading.capabilities.push_back(capability(truck, "Sending", {condition("Sealed", "eq", true)}));
            }
            auto loading = capability(DOCK, "Loading", {});
            auto loaded = condition("Load", "assign", 1.0, 1);
            loaded.kind = Term::Kind::Effect;
            loading.end = {loaded};
            reading.capabilities.push_back(loading);
        }

        std::vector<std::string> trucks(const std::set<std::string> &running = {}, std::vector<exec::claim::LeftOut> *left = nullptr) const
        {
            return exec::claim::usable(graph, reading, eligible, state, running, left).at("Truck");
        }
    };

    const std::vector<std::string> BOTH = {TRUCK1, TRUCK2}, SECOND = {TRUCK2};
}

TEST(Claim, AsksWhatTheFirstCapabilityOfEachRoleAsksOfItsOwnResource)
{
    const Yard y;
    // not Sealed, which is asked of the truck later, nor Paid, which is the task's
    EXPECT_EQ(exec::claim::asked(y.graph, y.reading, y.eligible),
              (std::set<std::string>{"urn:State", "urn:Battery", "urn:Load", LAB + "OccupiedBy"}));
    EXPECT_EQ(exec::claim::changes(y.graph, y.reading, "Truck"), (std::set<std::string>{"urn:Load"}));
    EXPECT_TRUE(exec::claim::changes(y.graph, y.reading, "Dock").empty());
}

TEST(Claim, LeavesOutWhatTheStoreContradictsAndNothingItDoesNotKnow)
{
    Yard y;
    EXPECT_EQ(y.trucks(), BOTH) << "the store says nothing of them";
    y.state[TRUCK1] = {{"urn:State", {"urn:Driving"}}, {"urn:Battery", {"20.0"}}, {"urn:Load", {"0"}}};
    EXPECT_EQ(y.trucks(), BOTH);
    std::vector<exec::claim::LeftOut> left;
    y.state[TRUCK1]["urn:Battery"] = {"19.5"};
    EXPECT_EQ(y.trucks({}, &left), SECOND);
    ASSERT_EQ(left.size(), 1u);
    EXPECT_EQ(left[0].role, "Truck");
    EXPECT_EQ(left[0].instance, TRUCK1);
    EXPECT_NE(left[0].why.find("Battery is 19.5"), std::string::npos) << left[0].why;
    y.state[TRUCK1]["urn:Battery"] = {"80"};
    y.state[TRUCK1]["urn:State"] = {"urn:Broken"};
    EXPECT_EQ(y.trucks(), SECOND) << "neither of the two states";
    y.state[TRUCK1]["urn:State"] = {"urn:Parked"};
    y.state[TRUCK1]["urn:Load"] = {"1.0"};
    EXPECT_EQ(y.trucks(), SECOND) << "something is on it, and nobody who takes it off";
    y.state[TRUCK2]["urn:State"] = {"urn:Broken"};
    EXPECT_TRUE(y.trucks().empty());
}

TEST(Claim, WhatARunningTaskHoldsIsAskedOnlyWhatThatTaskDoesNotChange)
{
    Yard y;
    y.state[TRUCK1] = {{LAB + "OccupiedBy", {"urn:task:1"}}, {"urn:Load", {"1"}}, {"urn:Battery", {"50"}}};
    EXPECT_EQ(y.trucks({"urn:task:1"}), BOTH) << "its load goes with the task";
    std::vector<exec::claim::LeftOut> left;
    EXPECT_EQ(y.trucks({"urn:task:2"}, &left), SECOND) << "nobody says when that task leaves it";
    ASSERT_EQ(left.size(), 1u);
    EXPECT_NE(left[0].why.find("OccupiedBy"), std::string::npos) << left[0].why;
    y.state[TRUCK1]["urn:Battery"] = {"5"};
    EXPECT_EQ(y.trucks({"urn:task:1"}), SECOND) << "the graph charges no battery";
}

TEST(Claim, WhatOnlyAFaultKeepsFromBeingClaimedIsToldFromTheRest)
{
    // D87: a truck that a fault stopped may be brought back; not one taken out of use, nor one with something on it.
    const auto occupying = [](const std::string &aas)
    {
        auto c = capability(aas, "Occupying", {condition("Mode", "eq", "urn:InUse"), condition("Load", "eq", 0.0), condition("State", "eq", "urn:Ready")});
        c.meaning = LAB + "Occupying";
        c.pre.back().property = LAB + "PackMLState";
        return c;
    };
    exec::reading::Reading reading;
    reading.capabilities = {occupying(TRUCK1)};
    exec::claim::State state;
    EXPECT_TRUE(exec::claim::butForItsState(reading, TRUCK1, state)) << "the store contradicts nothing";
    EXPECT_FALSE(exec::claim::butForItsState(reading, TRUCK2, state)) << "it cannot be claimed at all";
    state[TRUCK1] = {{"urn:Mode", {"urn:InUse"}}, {"urn:Load", {"0"}}, {LAB + "PackMLState", {"urn:Broken"}}};
    EXPECT_TRUE(exec::claim::butForItsState(reading, TRUCK1, state));
    state[TRUCK1]["urn:Load"] = {"1"};
    EXPECT_FALSE(exec::claim::butForItsState(reading, TRUCK1, state));
    state[TRUCK1]["urn:Load"] = {"0"};
    state[TRUCK1]["urn:Mode"] = {"urn:InTheWorkshop"};
    EXPECT_FALSE(exec::claim::butForItsState(reading, TRUCK1, state));
}

TEST(Claim, CombinesTermsWithWhatIsNotKnown)
{
    const exec::claim::State state = {{"a", {{"urn:X", {"urn:1"}}, {"urn:N", {"3"}}}}};
    const auto holds = [&](const Term &t) { return exec::claim::holds(t, "a", state); };
    const auto yes = condition("X", "eq", "urn:1"), no = condition("X", "eq", "urn:2"), unknown = condition("Y", "eq", "urn:1");
    const auto both = [](std::vector<Term> terms) { auto t = any(std::move(terms)); t.kind = Term::Kind::And; return t; };
    const auto negated = [](Term of) { auto t = any({std::move(of)}); t.kind = Term::Kind::Not; return t; };
    EXPECT_EQ(holds(yes), true);
    EXPECT_EQ(holds(no), false);
    EXPECT_EQ(holds(unknown), std::nullopt);
    EXPECT_EQ(holds(condition("X", "neq", "urn:2")), true);
    EXPECT_EQ(holds(any({no, unknown})), std::nullopt);
    EXPECT_EQ(holds(any({unknown, yes})), true);
    EXPECT_EQ(holds(any({no, no})), false);
    EXPECT_EQ(holds(both({yes, unknown})), std::nullopt);
    EXPECT_EQ(holds(both({unknown, no})), false);
    EXPECT_EQ(holds(negated(no)), true);
    EXPECT_EQ(holds(negated(unknown)), std::nullopt);
    EXPECT_EQ(holds(condition("N", "lt", 3.0)), false);
    EXPECT_EQ(holds(condition("N", "leq", 3.0)), true);
    EXPECT_EQ(holds(condition("X", "geq", 3.0)), std::nullopt) << "no number";
}
