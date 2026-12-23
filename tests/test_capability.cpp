// A capability resolved from its resource's AAS as the tree's Skill node needs it (plan D34, D40): aas-model's Filling
// module (tests/fixtures/filling_module.json): the Call, the Operation it is realized by, outcomes, errors.

#include <gtest/gtest.h>

#include "call_helpers.h"
#include "exec/reading.h"

using namespace call_helpers;
using nlohmann::json;

namespace
{
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/FillingModule";

    exec::SubmodelSource fixture() { return call_helpers::fixture("filling_module.json"); }

    json filling()
    {
        return json::array({{{"type", "Submodel"}, {"value", AAS + "/submodels/CapabilityDescription"}},
                            {{"type", "SubmodelElementCollection"}, {"value", "OfferedCapabilities"}},
                            {{"type", "SubmodelElementCollection"}, {"value", "Filling"}}});
    }

    /// The Filling capability's CapabilityRelations in a copy of the fixture, for a test to change.
    json &relations(json &all)
    {
        for (auto &submodel : all["submodels"])
            if (submodel["idShort"] == "CapabilityDescription")
                for (auto &set : submodel["submodelElements"])
                    if (set["idShort"] == "OfferedCapabilities")
                        for (auto &capability : set["value"])
                            if (capability["idShort"] == "Filling")
                                for (auto &r : capability["value"])
                                    if (r["idShort"] == "CapabilityRelations")
                                        return r;
        throw std::runtime_error("no Filling");
    }

    json &callOf(json &all)
    {
        for (auto &c : relations(all)["value"])
            if (c["idShort"] == "Call")
                return c;
        throw std::runtime_error("no Call");
    }
}

TEST(Capability, ResolvesFillingFromTheModulesAas)
{
    const auto resolved = exec::resolveCapability(fixture(), filling());
    EXPECT_EQ(resolved.operation.submodel_id, AAS + "/submodels/Skills");
    EXPECT_EQ(resolved.operation.id_short_path, "Filling/Start/Start");
    EXPECT_EQ(resolved.outcomes, (std::set<std::string>{"InTolerance", "OutOfTolerance"}));
    EXPECT_EQ(resolved.errors, (std::map<long long, std::string>{{1, "NoContainer"}, {2, "AxisFault"}, {3, "PumpFault"}, {4, "ScaleUnstable"}}));
    ASSERT_EQ(resolved.subjects.size(), 6u);
    EXPECT_EQ(resolved.subjects[0]["keys"][0]["value"], AAS);

    ASSERT_TRUE(resolved.call);
    EXPECT_EQ(resolved.call->call["idShort"], "Call");
    EXPECT_EQ(resolved.call->end["idShort"], "End");
    EXPECT_EQ(resolved.call->errors, resolved.errors);
    EXPECT_EQ(resolved.call_hash, exec::callHash(resolved.call->call));
    EXPECT_EQ(resolved.call_hash.size(), 64u);
    // what the planner pins in the tree (pddl-planner's execution.skill.call_hash, the same dump of the Call)
    EXPECT_EQ(resolved.call_hash, "96918cbfcc2a41045a2d135be1121ed6a7beb693b57b4e495ad7b73afb7e62a9");

    // the Call evaluates as aas-model's test expects
    const json rim = {{"https://smartproductionlab.aau.dk/semantics/RimHeight", 35.0}};
    const json subjects = json::array({{{"id", AAS}}, {{"id", "urn:uuid:1"}, {"state", rim}}, {{"id", "x"}, {"value", 2.0}},
                                       {{"id", "y"}, {"value", {{"min", 1.9}, {"max", 2.1}}}}, {{"id", "shuttle"}}});
    EXPECT_EQ(exec::callInputs(*resolved.call, subjects, {{"InsertPosition", 40.0}}),
              (json{{"Volume", 2.0}, {"InsertPosition", 40.0}}));
    EXPECT_EQ(exec::callOutcome(*resolved.call, {{"ErrorID", 0}, {"Weight", 2.3}}, subjects), "OutOfTolerance");
}

TEST(Capability, ThePropertiesLinkedToTheInputsSayWhatTheCallsInputsSay)
{
    // Filling's FillVolume and InsertPosition name the input they are sent to (PropertyRealizedBy, D74): without the Call's
    // Inputs the same is sent, and the same inputs are read for the compilation.
    auto all = loadFixture("filling_module.json");
    all["assetAdministrationShells"] = json::array({{{"id", AAS}, {"submodels", json::array()}}});
    for (const auto &submodel : all["submodels"])
        all["assetAdministrationShells"][0]["submodels"].push_back(
            {{"type", "ModelReference"}, {"keys", json::array({key("Submodel", submodel["id"])})}});
    auto bare = all;
    auto &call = callOf(bare)["value"];
    const auto inputs = std::find_if(call.begin(), call.end(), [](const json &e) { return e["idShort"] == "Inputs"; });
    ASSERT_NE(inputs, call.end());
    call.erase(inputs);

    const auto stated = exec::resolveCapability(source(all), filling()), linked = exec::resolveCapability(source(bare), filling());
    EXPECT_EQ(callOf(all), stated.call->call) << "an input the Call states is not sent twice";
    const json rim = {{"https://smartproductionlab.aau.dk/semantics/RimHeight", 35.0}};
    const json subjects = json::array({{{"id", AAS}}, {{"id", "urn:uuid:1"}, {"state", rim}}, {{"id", "x"}, {"value", 2.0}},
                                       {{"id", "y"}, {"value", {{"min", 1.9}, {"max", 2.1}}}}, {{"id", "shuttle"}}});
    const json sent = {{"Volume", 2.0}, {"InsertPosition", 40.0}};
    EXPECT_EQ(exec::callInputs(*stated.call, subjects, {{"InsertPosition", 40.0}}), sent);
    EXPECT_EQ(exec::callInputs(*linked.call, subjects, {{"InsertPosition", 40.0}}), sent);
    EXPECT_ANY_THROW(exec::callInputs(*linked.call, subjects)) << "the insert position is still the plan's to give";

    const auto read = [](const json &environment)
    {
        std::map<std::string, std::pair<int, int>> found;
        for (const auto &c : exec::reading::read(exec::reading::Environment::fromEnvironments(json::array({environment})), {}).capabilities)
            for (const auto &input : c.inputs)
                found[input.target] = {static_cast<int>(input.operand.kind), input.operand.index};
        return found;
    };
    EXPECT_EQ(read(all).size(), 2u);
    EXPECT_EQ(read(all), read(bare));
}

TEST(Capability, TheHashIsThatOfTheCallsJsonAndChangesWithIt)
{
    auto all = loadFixture("filling_module.json");
    const auto before = exec::resolveCapability(source(all), filling()).call_hash;
    EXPECT_EQ(before, exec::resolveCapability(source(all), filling()).call_hash);
    callOf(all)["value"][1]["value"]["keys"][4]["value"] = "Other";
    EXPECT_NE(before, exec::resolveCapability(source(all), filling()).call_hash);
}

TEST(Capability, TheElementsOfAnAasThatAnOperandReferencesAreReadOnce)
{
    auto all = loadFixture("filling_module.json");
    const json weighing = modelReference({key("Submodel", AAS + "/submodels/CapabilityDescription"),
                                          key("SubmodelElementCollection", "AuxiliaryCapabilities"),
                                          key("SubmodelElementCollection", "Positioning"),
                                          key("SubmodelElementCollection", "PropertySet"),
                                          key("SubmodelElementCollection", "BottomClearance"), key("Property", "Value")});
    callOf(all)["value"][0]["value"].push_back(input("Seconds", valueReference(weighing)));
    const auto resolved = exec::resolveCapability(source(all), filling());
    ASSERT_TRUE(resolved.call->elements.contains(weighing["keys"].dump())) << resolved.call->elements.dump();
    const json rim = {{"https://smartproductionlab.aau.dk/semantics/RimHeight", 35.0}};
    const json subjects = json::array({{{"id", AAS}}, {{"id", "u"}, {"state", rim}}, {{"id", "x"}, {"value", 2.0}}, {{"id", "y"}}, {{"id", "s"}}});
    const auto inputs = exec::callInputs(*resolved.call, subjects, {{"InsertPosition", 40.0}});
    EXPECT_EQ(inputs.at("Volume"), 2.0);
    EXPECT_EQ(inputs.at("Seconds"), 1.0) << "Positioning's BottomClearance";
    // Dosing's InsertDepth, the axis's origin (a coordinate, which the plan resolves) and BottomClearance
    EXPECT_EQ(resolved.call->elements.size(), 3u) << "Subjects items and the Operation's variables are not read from the AAS";

    auto broken = loadFixture("filling_module.json");
    callOf(broken)["value"][0]["value"].push_back(
        input("Seconds", valueReference(modelReference({key("Submodel", AAS + "/submodels/CapabilityDescription"),
                                                        key("SubmodelElementCollection", "Nowhere")}))));
    EXPECT_THROW(exec::resolveCapability(source(broken), filling()), std::runtime_error);
}

TEST(Capability, TheCapabilityElementNamesItsContainer)
{
    auto keys = filling();
    keys.push_back({{"type", "Capability"}, {"value", "Capability"}});
    EXPECT_EQ(exec::resolveCapability(fixture(), keys).operation.id_short_path, "Filling/Start/Start");
    EXPECT_EQ(exec::resolveCapability(fixture(), json{{"type", "ModelReference"}, {"keys", keys}}).outcomes.size(), 2u);
}

TEST(Capability, RefusesWhatIsNotACapabilityTheTreeCanRun)
{
    auto missing = filling();
    missing[2]["value"] = "Capping";
    EXPECT_THROW(exec::resolveCapability(fixture(), missing), std::runtime_error);
    auto skill = json::array({{{"type", "Submodel"}, {"value", AAS + "/submodels/Skills"}},
                              {{"type", "SubmodelElementCollection"}, {"value", "Filling"}}});
    EXPECT_THROW(exec::resolveCapability(fixture(), skill), std::runtime_error);
    EXPECT_THROW(exec::resolveCapability(fixture(), json::array({{{"type", "AssetAdministrationShell"}, {"value", AAS}}})),
                 std::runtime_error);

    auto all = loadFixture("filling_module.json");
    auto &c = relations(all)["value"];
    c.erase(std::remove_if(c.begin(), c.end(), [](const json &e) { return e["idShort"] == "Call"; }), c.end());
    EXPECT_THROW(exec::resolveCapability(source(all), filling()), std::runtime_error) << "no Call";
}

TEST(Capability, ElementsReadAsTheirValues)
{
    EXPECT_EQ(exec::valueOnly(json::parse(R"({"modelType":"Property","valueType":"xs:double","value":"2.0"})")), 2.0);
    EXPECT_EQ(exec::valueOnly(json::parse(R"({"modelType":"Range","valueType":"xs:double","min":"1.9","max":"2.1"})")),
              (json{{"min", 1.9}, {"max", 2.1}}));
    EXPECT_EQ(exec::valueOnly(json::parse(R"({"modelType":"SubmodelElementCollection","value":[
        {"idShort":"On","modelType":"Property","valueType":"xs:boolean","value":"true"},
        {"idShort":"N","modelType":"Property","valueType":"xs:int","value":"3"}]})")), (json{{"On", true}, {"N", 3}}));
}
