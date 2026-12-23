// A capability's SkillInvocation (plan D40) as the evaluator reads it: aas-model's own SkillInvocations (tests/fixtures: the Filling module
// and the planar shuttle) with the cases of aas-model's tests/test_call.py, and the operands and terms the SkillInvocation
// allows, built here.

#include <gtest/gtest.h>

#include "call_helpers.h"

using namespace call_helpers;
using exec::CallModel;
using nlohmann::json;

namespace
{
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/FillingModule";
    const std::string UNIT = "urn:uuid:7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";
    const std::string UNIT_UUID = "7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";

    json container(const std::string &set, const std::string &name)
    {
        return json::array({key("Submodel", AAS + "/submodels/CapabilityDescription"),
                            key("SubmodelElementCollection", set), key("SubmodelElementCollection", name)});
    }

    std::shared_ptr<const CallModel> fillingModule(const std::string &set, const std::string &name)
    {
        return exec::resolveCapability(fixture("filling_module.json"), container(set, name)).call;
    }

    /// Filling's subjects as the tree binds them: the module, the unit, the vial's FillVolume and FillWeight, a shuttle.
    json fillingSubjects()
    {
        return json::array({subjectState(AAS), subjectState(UNIT, {{SEMANTICS + "RimHeight", 35.0}}),
                            subjectState(SEMANTICS + "FillVolume", {}, 2.0),
                            subjectState(SEMANTICS + "FillWeight", {}, json{{"min", 1.9}, {"max", 2.1}}),
                            subjectState("https://smartproductionlab.aau.dk/aas/types/Shuttle")});
    }

    exec::CallReply reply(const CallModel &m, const json &outputs) { return exec::callReply(m, outputs); }
}

// ── aas-model's SkillInvocations ────────────────────────────────────────────────

TEST(Call, FillingSendsTheVolumeTheProductRequires)
{
    // The vial's FillVolume and where the needle goes, which the plan gives (D40: the axis's zero less the shuttle's
    // Mount, an absolute Z the tree does not compute, less the vial's rim, plus the insert depth: 100 - 30 - 35 + 5).
    const auto filling = fillingModule("OfferedCapabilities", "Filling");
    EXPECT_EQ(exec::callInputs(*filling, fillingSubjects(), {{"InsertPosition", 40.0}}),
              (json{{"Volume", 2.0}, {"InsertPosition", 40.0}}));
    EXPECT_ANY_THROW(exec::callInputs(*filling, fillingSubjects())) << "without the plan's value it cannot be sent";
}

TEST(CallInputs, AnInputThePlanGivesIsSentAsGiven)
{
    const auto filling = fillingModule("OfferedCapabilities", "Filling");
    const auto sent = exec::callInputs(*filling, fillingSubjects(), {{"InsertPosition", 38.5}, {"Volume", 1.5}, {"Other", 1.0}});
    EXPECT_EQ(sent["Volume"], 1.5) << "the plan's value wins over the operand";
    EXPECT_EQ(sent["InsertPosition"], 38.5);
    EXPECT_FALSE(sent.contains("Other")) << "only the SkillInvocation's inputs are sent";
}

TEST(Call, FillingClassifiesTheWeightAgainstWhatTheProductRequires)
{
    const auto filling = fillingModule("OfferedCapabilities", "Filling");
    const auto subjects = fillingSubjects();
    const auto outcome = [&](double weight, int error = 0)
    {
        const json outputs = {{"ErrorID", error}, {"Weight", weight}};
        EXPECT_TRUE(reply(*filling, outputs).ok);
        return exec::callOutcome(*filling, outputs, subjects);
    };
    EXPECT_EQ(outcome(1.95), "InTolerance");
    EXPECT_EQ(outcome(1.9), "InTolerance") << "the Range is inclusive";
    EXPECT_EQ(outcome(2.1), "InTolerance");
    EXPECT_EQ(outcome(2.3), "OutOfTolerance");
    EXPECT_EQ(outcome(1.0), "OutOfTolerance");
}

TEST(Call, AnErrorCodeFailsTheCallWithTheSkillErrorOfThatCode)
{
    const auto filling = fillingModule("OfferedCapabilities", "Filling");
    const auto failed = reply(*filling, {{"ErrorID", 3}, {"Weight", 0.0}});
    EXPECT_FALSE(failed.ok);
    EXPECT_EQ(failed.error, "PumpFault");
    EXPECT_EQ(reply(*filling, {{"ErrorID", 1}}).error, "NoContainer");
    EXPECT_EQ(reply(*filling, {{"ErrorID", 4}}).error, "ScaleUnstable");

    const auto unknown = reply(*filling, {{"ErrorID", 99}});
    EXPECT_FALSE(unknown.ok);
    EXPECT_FALSE(unknown.error) << "no SkillError has the code 99";
}

TEST(Call, FillingWithoutAWeightDecidesNoOutcome)
{
    const auto filling = fillingModule("OfferedCapabilities", "Filling");
    EXPECT_THROW(exec::callOutcome(*filling, {{"ErrorID", 0}}, fillingSubjects()), std::runtime_error)
        << "the FillWeight the Outcomes test is not known";
}

namespace
{
    /// A SkillInvocation of the planar shuttle's CapabilityDescription, read directly: MoveToPosition has no realizing skill in
    /// the type AAS yet, so resolveCapability cannot be used for it.
    CallModel shuttleCall(const std::string &set, const std::string &capability_name)
    {
        const auto description = fixture("planar_shuttle.json")("https://smartproductionlab.aau.dk/aas/types/PlanarShuttle/submodels/CapabilityDescription");
        for (const auto &c : description["submodelElements"])
            if (c["idShort"] == set)
                for (const auto &capability : c["value"])
                    if (capability["idShort"] == capability_name)
                        for (const auto &r : capability["value"])
                            if (r["idShort"] == "CapabilityRelations")
                                for (const auto &e : r["value"])
                                    if (e["idShort"] == "SkillInvocation")
                                    {
                                        CallModel model;
                                        model.call = e;
                                        return model;
                                    }
        throw std::runtime_error("no SkillInvocation of " + capability_name);
    }
}

TEST(Call, TheModulesOccupyingSendsNothingAndSucceedsWhenTheOperationCompleted)
{
    const auto occupy = fillingModule("ModuleControl", "Occupying");
    EXPECT_EQ(exec::callInputs(*occupy, fillingSubjects()), json::object());
    EXPECT_TRUE(reply(*occupy, json::object()).ok);
    EXPECT_FALSE(exec::callOutcome(*occupy, json::object(), fillingSubjects())) << "no OneOf, no outcome";
}

TEST(Call, APackMlCommandCarriesTheUnitsUuidAndSucceedsWhereStateIsSuccess)
{
    const auto occupy = shuttleCall("ModuleControl", "Occupying");
    const json subjects = json::array({subjectState("shuttle"), subjectState("place"), subjectState("type"), subjectState(UNIT)});
    EXPECT_EQ(exec::callInputs(occupy, subjects), (json{{"Uuid", UNIT_UUID}}));
    EXPECT_TRUE(reply(occupy, {{"State", "SUCCESS"}, {"Uuid", UNIT_UUID}}).ok);
    const auto aborted = reply(occupy, {{"State", "ABORTED"}});
    EXPECT_FALSE(aborted.ok);
    EXPECT_FALSE(aborted.error);
    EXPECT_FALSE(reply(occupy, json::object()).ok) << "an answer without State is no success";
    EXPECT_FALSE(exec::callOutcome(occupy, {{"State", "SUCCESS"}}, subjects)) << "no OneOf, no outcome";

    const json other = json::array({subjectState("shuttle"), subjectState("place"), subjectState("type"), subjectState("urn:x:1")});
    EXPECT_THROW(exec::callInputs(occupy, other), std::runtime_error) << "not a unit IRI";
}

TEST(Call, AMoveGoesToThePlacesPoseForTheUnitTheShuttleServes)
{
    const auto move = shuttleCall("AuxiliaryCapabilities", "MoveToPosition");
    json subjects = json::array({subjectState("shuttle", {{SEMANTICS + "OccupiedBy", UNIT}}),
                                 subjectState("place", {{SEMANTICS + "AbsoluteX", 240.0}, {SEMANTICS + "AbsoluteY", 660.0}})});
    EXPECT_EQ(exec::callInputs(move, subjects),
              (json{{"Uuid", UNIT_UUID}, {"ProductID", UNIT}, {"X", 240.0}, {"Y", 660.0}, {"Theta", 0.0}}));
    EXPECT_TRUE(reply(move, {{"State", "SUCCESS"}}).ok);
    EXPECT_FALSE(reply(move, {{"State", "FAILURE"}}).ok);

    subjects[0]["state"].erase(SEMANTICS + "OccupiedBy");
    try
    {
        exec::callInputs(move, subjects);
        FAIL() << "a shuttle that serves no unit is sent nowhere";
    }
    catch (const exec::UnknownOperand &e)
    {
        EXPECT_NE(std::string(e.what()).find("OccupiedBy"), std::string::npos) << e.what();
    }
}

// ── Formulas ─────────────────────────────────────────────────────────

TEST(Formula, FollowsTheArithmeticOfSection55)
{
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("2 * $0 / $1 + $2 / $3 + $4", {3, 4, 10, 5, 1}), 2 * 3.0 / 4 + 10.0 / 5 + 1);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("1 + 2 * 3", {}), 7);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("(1 + 2) * 3", {}), 9);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("10 - 4 - 3", {}), 3) << "left associative";
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("8 / 4 / 2", {}), 1);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("-$0 + +2", {5}), -3);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("2 * pi", {}), 2 * M_PI);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("min($0, 3, $1) + max(1, 2)", {5, 4}), 5);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("1.5e1 + .5", {}), 15.5);
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("$0 * -1", {2}), -2);
}

TEST(Formula, TakesTheSquareRootOfOne)
{
    EXPECT_DOUBLE_EQ(exec::evaluateFormula("sqrt(($2 - $0) * ($2 - $0) + ($3 - $1) * ($3 - $1)) / 500", {0, 0, 300, 400}), 1.0);
}

TEST(Formula, RefusesWhatIsNotAFormula)
{
    EXPECT_THROW(exec::evaluateFormula("", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("1 +", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("(1", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("1 2", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("$1", {1}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("$", {1}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("1 / 0", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("sqrt(-4)", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("sqrt(4, 9)", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("cbrt(8)", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("__import__('os')", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("min()", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula("2 ** 3", {}), std::runtime_error);
    EXPECT_THROW(exec::evaluateFormula(std::string(100000, '(') + "1" + std::string(100000, ')'), {}), std::runtime_error)
        << "nested too deep: refused, not a stack overflow";
    EXPECT_DOUBLE_EQ(exec::evaluateFormula(std::string(100, '(') + "1" + std::string(100, ')'), {}), 1);
}

// ── Inputs ───────────────────────────────────────────────────────────

TEST(CallInputs, AValueAReferenceAnIriAndAnElementOfAnAas)
{
    const auto m = model(call({input("Literal", value("2.5")),
                               input("Count", value("3", "xs:integer")),
                               input("On", value("true", "xs:boolean")),
                               input("Bound", valueReference(subject(1))),
                               input("Unbound", valueReference(subject(0))),
                               input("Range", valueReference(subject(2))),
                               input("Individual", valueReference(external(SEMANTICS + "InTolerance"))),
                               input("Speed", valueReference(element("Speed")))}),
                         nullptr, json{{element("Speed")["keys"].dump(), 0.5}});
    const json subjects = json::array({subjectState("urn:module"), subjectState("urn:x", {}, 2.0),
                                       subjectState("urn:y", {}, json{{"min", 1.0}, {"max", 2.0}})});
    EXPECT_EQ(exec::callInputs(*m, subjects), (json{{"Literal", 2.5}, {"Count", 3}, {"On", true}, {"Bound", 2.0},
                                                    {"Unbound", "urn:module"}, {"Range", {{"min", 1.0}, {"max", 2.0}}},
                                                    {"Individual", SEMANTICS + "InTolerance"}, {"Speed", 0.5}}));
}

TEST(CallInputs, AFormulaTakesASubjectsStateByMeaningAndAnElementsValue)
{
    const std::string meaning = SEMANTICS + "Weighed";
    const auto m = model(call({input("Seconds",
                                     formula("2 * $0 / $1 + $2", {argumentOnSubject(0, meaning), argumentOnReference(element("Speed")),
                                                                  argumentOnReference(subject(1))}))}),
                         nullptr, json{{element("Speed")["keys"].dump(), 4.0}});
    const json subjects = json::array({subjectState("urn:a", {{meaning, 10.0}}), subjectState("x", {}, 1.5)});
    EXPECT_EQ(exec::callInputs(*m, subjects), (json{{"Seconds", 6.5}}));

    const json unknown = json::array({subjectState("urn:a"), subjectState("x", {}, 1.5)});
    EXPECT_THROW(exec::callInputs(*m, unknown), exec::UnknownOperand);
    const json text = json::array({subjectState("urn:a", {{meaning, "heavy"}}), subjectState("x", {}, 1.5)});
    EXPECT_THROW(exec::callInputs(*m, text), std::runtime_error) << "an Argument must be a number";
    // A number the store answers as text (xsd:unsignedShort, ...) is read as one, as the reference's float() does.
    const json numeric = json::array({subjectState("urn:a", {{meaning, "10"}}), subjectState("x", {}, 1.5)});
    EXPECT_EQ(exec::callInputs(*m, numeric), (json{{"Seconds", 6.5}}));
}

TEST(CallInputs, AFluentIsTheSubjectsStateAndUnknownMeansTheCallIsNotMade)
{
    const auto m = model(call({input("Who", fluent(0, SEMANTICS + "OccupiedBy", "Fluent"))}));
    EXPECT_EQ(exec::callInputs(*m, json::array({subjectState("s", {{SEMANTICS + "OccupiedBy", UNIT}})})), (json{{"Who", UNIT}}));
    try
    {
        exec::callInputs(*m, json::array({subjectState("s")}));
        FAIL();
    }
    catch (const exec::UnknownOperand &e)
    {
        EXPECT_NE(std::string(e.what()).find(SEMANTICS + "OccupiedBy"), std::string::npos) << "the message names the meaning";
    }
}

TEST(CallInputs, AnInputWithoutOperandOrWithABadUuidIsAnError)
{
    json bare = call({}, {});
    bare["value"][0]["value"].push_back(collection("", {reference("Variable", variable("X"))}));
    EXPECT_THROW(exec::callInputs(*model(bare), json::array()), std::runtime_error);
    const auto uuid = model(call({input("Uuid", valueReference(external("urn:uuid:")), true)}));
    EXPECT_THROW(exec::callInputs(*uuid, json::array()), std::runtime_error);
    const auto iri = model(call({input("Uuid", valueReference(external("http://example.org/x")), true)}));
    EXPECT_THROW(exec::callInputs(*iri, json::array()), std::runtime_error);
    const auto fine = model(call({input("Uuid", valueReference(external(UNIT)), true)}));
    EXPECT_EQ(exec::callInputs(*fine, json::array()), (json{{"Uuid", UNIT_UUID}}));
}

// ── Reading the answer ───────────────────────────────────────────────

TEST(CallReply, WithNeitherSuccessNorErrorCodeItSucceededWhenTheOperationCompleted)
{
    const auto m = model(call({}));
    EXPECT_TRUE(reply(*m, json::object()).ok);
}

TEST(CallReply, TheErrorCodeIsCheckedBeforeSuccess)
{
    const auto m = model(call({}, {errorCode("ErrorID"), success("State", "SUCCESS")}), nullptr, json::object(), {{2, "AxisFault"}});
    EXPECT_TRUE(reply(*m, {{"ErrorID", 0}, {"State", "SUCCESS"}}).ok);
    EXPECT_TRUE(reply(*m, {{"State", "SUCCESS"}}).ok) << "an unanswered code is 0";
    const auto fault = reply(*m, {{"ErrorID", 2}, {"State", "SUCCESS"}});
    EXPECT_FALSE(fault.ok);
    EXPECT_EQ(fault.error, "AxisFault");
    const auto other = reply(*m, {{"ErrorID", 7}, {"State", "SUCCESS"}});
    EXPECT_FALSE(other.ok);
    EXPECT_FALSE(other.error);
    const auto failed = reply(*m, {{"ErrorID", 0}, {"State", "FAILURE"}});
    EXPECT_FALSE(failed.ok);
    EXPECT_FALSE(failed.error);
    EXPECT_EQ(reply(*m, {{"ErrorID", "2"}}).error, "AxisFault") << "a code given as text";
    EXPECT_THROW(reply(*m, {{"ErrorID", "boom"}}), std::runtime_error);
}

// ── Outcomes ─────────────────────────────────────────────────────────

namespace
{
    const std::string MEANING = SEMANTICS + "Level";

    /// A OneOf deciding on the Fluent Level(subject 0) after an assign from the output "Level".
    std::shared_ptr<CallModel> levels(const std::string &low_op, const json &low_operand, const std::string &high_op,
                                      const json &high_operand)
    {
        return model(call({}),
                     end({assign(0, MEANING, valueReference(variable("Level")), "Term_00"),
                          oneOf({outcome("Low", {relation(low_op, fluent(0, MEANING), low_operand)}),
                                 outcome("High", {relation(high_op, fluent(0, MEANING), high_operand)})})}));
    }

    std::optional<std::string> decide(const CallModel &m, const json &outputs, json subjects = json::array({subjectState("s")}))
    {
        return exec::callOutcome(m, outputs, subjects);
    }
}

TEST(CallOutcome, TheOutputsReachTheStateThroughAnAssignEffect)
{
    const auto m = levels(OM + "relation1#lt", value("5"), OM + "relation1#geq", value("5"));
    EXPECT_EQ(decide(*m, {{"Level", 3}}), "Low");
    EXPECT_EQ(decide(*m, {{"Level", 5}}), "High");
    EXPECT_EQ(decide(*m, {{"Level", 7.5}}), "High");
    EXPECT_THROW(decide(*m, json::object()), std::runtime_error) << "the Level is not answered: nothing decides";
}

TEST(CallOutcome, TheRelationsOfTheOpenMathDictionaries)
{
    const auto holds = [](const std::string &op, const json &left, const json &right)
    {
        // both sides are Fluents: the same meaning on subject 0 and subject 1
        const auto call_model = model(call({}), end({oneOf({outcome("Yes", {relation(op, fluent(0, MEANING), fluent(1, MEANING))}),
                                                            outcome("No", {connective("Not", {relation(op, fluent(0, MEANING), fluent(1, MEANING))})})})}));
        const json subjects = json::array({subjectState("a", {{MEANING, left}}), subjectState("b", {{MEANING, right}})});
        return decide(*call_model, json::object(), subjects) == std::optional<std::string>("Yes");
    };
    EXPECT_TRUE(holds(OM + "relation1#eq", 2, 2.0));
    EXPECT_TRUE(holds(OM + "relation1#eq", "a", "a"));
    EXPECT_FALSE(holds(OM + "relation1#eq", "a", "b"));
    EXPECT_TRUE(holds(OM + "relation1#neq", "a", "b"));
    EXPECT_TRUE(holds(OM + "relation1#lt", 1, 2));
    EXPECT_FALSE(holds(OM + "relation1#lt", 2, 2));
    EXPECT_TRUE(holds(OM + "relation1#leq", 2, 2));
    EXPECT_TRUE(holds(OM + "relation1#gt", 3.5, 2));
    EXPECT_FALSE(holds(OM + "relation1#gt", 2, 2));
    EXPECT_TRUE(holds(OM + "relation1#geq", 2, 2));
    EXPECT_TRUE(holds(OM + "relation1#lt", "a", "b")) << "strings order lexically";
    EXPECT_THROW(holds(OM + "relation1#lt", "a", 1), std::runtime_error);
    EXPECT_THROW(holds(OM + "relation1#approx", 1, 1), std::runtime_error);
}

TEST(CallOutcome, InAndNotInTakeARangeOrASet)
{
    const auto in_range = [](const std::string &op, double v)
    {
        const auto m = model(call({}), end({oneOf({outcome("Held", {relation(op, fluent(0, MEANING), valueReference(subject(1)))}),
                                                   outcome("Other", {relation(op == OM + "set1#in" ? OM + "set1#notin" : OM + "set1#in",
                                                                              fluent(0, MEANING), valueReference(subject(1)))})})}));
        const json subjects = json::array({subjectState("a", {{MEANING, v}}), subjectState("r", {}, json{{"min", 1.0}, {"max", 2.0}})});
        return decide(*m, json::object(), subjects);
    };
    EXPECT_EQ(in_range(OM + "set1#in", 1.0), "Held");
    EXPECT_EQ(in_range(OM + "set1#in", 2.0), "Held");
    EXPECT_EQ(in_range(OM + "set1#in", 2.5), "Other");
    EXPECT_EQ(in_range(OM + "set1#notin", 2.5), "Held");
    EXPECT_EQ(in_range(OM + "set1#notin", 1.5), "Other");

    const auto in_set = [](const json &set, const json &member)
    {
        const auto m = model(call({}), end({oneOf({outcome("Member", {relation(OM + "set1#in", fluent(0, MEANING), valueReference(subject(1)))}),
                                                   outcome("Not", {relation(OM + "set1#notin", fluent(0, MEANING), valueReference(subject(1)))})})}));
        return decide(*m, json::object(), json::array({subjectState("a", {{MEANING, set}}), subjectState(member)}));
    };
    EXPECT_EQ(in_set(json::array({"urn:a", "urn:b"}), "urn:b"), "Member");
    EXPECT_EQ(in_set(json::array({"urn:a", "urn:b"}), "urn:c"), "Not");
    EXPECT_EQ(in_set("urn:a", "urn:a"), "Member") << "a single value is a set of one";
}

TEST(CallOutcome, LtAndGtTakeARangeAsBelowItsMinAndAboveItsMax)
{
    const auto classify = [](double v)
    {
        const auto in = [](const std::string &op, const std::string &name)
        { return outcome(name, {relation(OM + op, fluent(0, MEANING), valueReference(subject(1)))}); };
        const auto m = model(call({}), end({oneOf({in("set1#in", "InTolerance"), in("relation1#lt", "Underfilled"),
                                                   in("relation1#gt", "OutOfTolerance")})}));
        const json subjects = json::array({subjectState("a", {{MEANING, v}}), subjectState("r", {}, json{{"min", 1.9}, {"max", 2.1}})});
        return decide(*m, json::object(), subjects);
    };
    EXPECT_EQ(classify(1.8), "Underfilled");
    EXPECT_EQ(classify(1.9), "InTolerance");
    EXPECT_EQ(classify(2.1), "InTolerance");
    EXPECT_EQ(classify(2.2), "OutOfTolerance");
}

TEST(CallOutcome, AssignedValuesAreAFormulaAnIriAnOutputOrAValueAndUnknownOnesAreSkipped)
{
    const std::string other = SEMANTICS + "Other";
    const auto m = model(call({}),
                         end({assign(0, MEANING, formula("$0 * 2", {argumentOnReference(variable("Raw"))}), "Term_00"),
                              assign(0, other, valueReference(variable("Missing")), "Term_01"),
                              assign(1, MEANING, valueReference(external("urn:ind")), "Term_02"),
                              oneOf({outcome("Big", {relation(OM + "relation1#gt", fluent(0, MEANING), value("10"))}),
                                     outcome("Small", {relation(OM + "relation1#leq", fluent(0, MEANING), value("10")),
                                                       relation(OM + "relation1#eq", fluent(1, MEANING), valueReference(external("urn:ind")))})})}));
    EXPECT_EQ(decide(*m, {{"Raw", 6}}, json::array({subjectState("a"), subjectState("b")})), "Big");
    EXPECT_EQ(decide(*m, {{"Raw", 4}}, json::array({subjectState("a"), subjectState("b")})), "Small");
}

TEST(CallOutcome, ExactlyOneConditionMustHold)
{
    const auto neither = levels(OM + "relation1#lt", value("0"), OM + "relation1#gt", value("10"));
    EXPECT_THROW(decide(*neither, {{"Level", 5}}), std::runtime_error);
    const auto both = levels(OM + "relation1#geq", value("0"), OM + "relation1#leq", value("10"));
    EXPECT_THROW(decide(*both, {{"Level", 5}}), std::runtime_error);
    EXPECT_FALSE(exec::callOutcome(*model(call({}), end({assign(0, MEANING, value("1"))})), json::object(), json::array({subjectState("s")})))
        << "no OneOf, no outcome";
    EXPECT_FALSE(exec::callOutcome(*model(call({})), json::object(), json::array())) << "no End effects";
}

TEST(CallOutcome, AConditionStopsAtItsFirstFalseTerm)
{
    // As the reference reads it: A fails on its first term, so its second (a state the subject lacks) is not read.
    const auto m = model(call({}), end({oneOf({outcome("A", {relation(OM + "relation1#lt", fluent(0, MEANING), value("1")),
                                                             relation(OM + "relation1#eq", fluent(0, SEMANTICS + "Missing", "Term_01"), value("1"))}),
                                               outcome("B", {relation(OM + "relation1#geq", fluent(0, MEANING), value("1"))})})}));
    EXPECT_EQ(decide(*m, json::object(), json::array({subjectState("s", {{MEANING, 5}})})), "B");
}

TEST(CallOutcome, ConditionTermsMayBeCombinedWithAndOrNot)
{
    const auto lt = [](const char *n) { return relation(OM + "relation1#lt", fluent(0, MEANING), value(n)); };
    const auto gt = [](const char *n) { return relation(OM + "relation1#gt", fluent(0, MEANING), value(n)); };
    const auto m = model(call({}), end({oneOf({outcome("Middle", {connective("And", {gt("2"), lt("8")})}),
                                               outcome("Outer", {connective("Or", {lt("3"), gt("7")}), connective("Not", {connective("And", {gt("2"), lt("8")})})})})}));
    const auto at = [&](double v) { return decide(*m, json::object(), json::array({subjectState("s", {{MEANING, v}})})); };
    EXPECT_EQ(at(5), "Middle");
    EXPECT_EQ(at(1), "Outer");
    EXPECT_EQ(at(9), "Outer");
    EXPECT_EQ(at(8), "Outer") << "not within (2, 8)";
    EXPECT_EQ(at(7.5), "Middle");
}

TEST(CallOutcome, AnOutcomeWithoutAConditionIsAnError)
{
    json bare = collection("Bare", {}, LAB + "execution/OneOf/Outcome/1/0");
    const auto m = model(call({}), end({oneOf({})}));
    auto with = *m;
    with.end["value"][0]["value"].push_back(bare);
    EXPECT_THROW(exec::callOutcome(with, json::object(), json::array()), std::runtime_error);
}
