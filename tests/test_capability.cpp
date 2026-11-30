// A capability resolved from its resource's AAS as the tree's Skill node needs it (plan D34): aas-model's Filling
// module (tests/fixtures/filling_module.json): the Translation, the Operation it is realized by, outcomes, errors.

#include <gtest/gtest.h>

#include <fstream>

#include "exec/capability.h"

using nlohmann::json;

namespace
{
    const std::string AAS = "https://smartproductionlab.aau.dk/aas/FillingModuleAAS";

    exec::SubmodelSource fixture()
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/filling_module.json");
        const json all = json::parse(in);
        return [all](const std::string &id) -> json
        {
            for (const auto &submodel : all["submodels"])
                if (submodel["id"] == id)
                    return submodel;
            throw std::runtime_error("no submodel " + id);
        };
    }

    json filling()
    {
        return json::array({{{"type", "Submodel"}, {"value", AAS + "/submodels/CapabilityDescription"}},
                            {{"type", "SubmodelElementCollection"}, {"value", "OfferedCapabilities"}},
                            {{"type", "SubmodelElementCollection"}, {"value", "Filling"}}});
    }
}

TEST(Capability, ResolvesFillingFromTheModulesAas)
{
    const auto resolved = exec::resolveCapability(fixture(), filling());
    EXPECT_EQ(resolved.operation.submodel_id, AAS + "/submodels/Skills");
    EXPECT_EQ(resolved.operation.id_short_path, "Dispensing/Start/Start");
    EXPECT_EQ(resolved.outcomes, (std::set<std::string>{"InTolerance", "OutOfTolerance"}));
    EXPECT_EQ(resolved.errors, (std::set<std::string>{"NoContainer", "AxisFault", "PumpFault", "ScaleUnstable"}));
    ASSERT_EQ(resolved.subjects.size(), 4u);
    EXPECT_EQ(resolved.subjects[0]["keys"][0]["value"], AAS);
    EXPECT_NE(resolved.call_script.find("Volume = subjects[3].value"), std::string::npos) << resolved.call_script;
    EXPECT_EQ(resolved.translation_hash, exec::translationHash(resolved.call_script, resolved.reply_script));
    EXPECT_EQ(resolved.translation_hash.size(), 64u);

    // the Translation runs as aas-model's test expects
    const json subjects = json::array({{{"id", AAS}}, {{"id", "urn:uuid:1"}}, {{"id", "x"}, {"value", 2.0}},
                                       {{"id", "y"}, {"value", {{"min", 1.9}, {"max", 2.1}}}}});
    EXPECT_EQ(resolved.translation->call(subjects, json::object()), (json{{"Volume", 2.0}}));
    EXPECT_EQ(resolved.translation->reply({{"ErrorID", 0}, {"Weight", 2.3}}, subjects, json::object()).outcome,
              "OutOfTolerance");
}

TEST(Capability, TheCapabilityElementNamesItsContainer)
{
    auto keys = filling();
    keys.push_back({{"type", "Capability"}, {"value", "Capability"}});
    EXPECT_EQ(exec::resolveCapability(fixture(), keys).operation.id_short_path, "Dispensing/Start/Start");
    EXPECT_EQ(exec::resolveCapability(fixture(), json{{"type", "ModelReference"}, {"keys", keys}}).outcomes.size(), 2u);
}

TEST(Capability, RefusesWhatIsNotACapabilityTheTreeCanRun)
{
    auto missing = filling();
    missing[2]["value"] = "Capping";
    EXPECT_THROW(exec::resolveCapability(fixture(), missing), std::runtime_error);
    auto skill = json::array({{{"type", "Submodel"}, {"value", AAS + "/submodels/Skills"}},
                              {{"type", "SubmodelElementCollection"}, {"value", "Dispensing"}}});
    EXPECT_THROW(exec::resolveCapability(fixture(), skill), std::runtime_error);
    EXPECT_THROW(exec::resolveCapability(fixture(), json::array({{{"type", "AssetAdministrationShell"}, {"value", AAS}}})),
                 std::runtime_error);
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
