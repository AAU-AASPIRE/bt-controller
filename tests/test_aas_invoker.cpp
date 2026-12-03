// Calling an Operation through the AAS API: the request shaped as the Operation declares its variables, the answer
// read by its outputs' types, and a repository of the test's (cpp-httplib) to call.

#include <gtest/gtest.h>

#include <atomic>
#include <thread>

#include "exec/operation.h"
#include "httplib.h"
#include "utils.h"

using exec::InvokeError;
using nlohmann::json;

namespace
{
    // Dispensing's Operation as aas-model publishes it (examples/aas/FillingModuleAAS.json), with an in-out Uuid
    // as a station's command has it.
    const json DISPENSING = json::parse(R"({"idShort":"Start","modelType":"Operation",
        "inputVariables":[{"value":{"idShort":"Volume","modelType":"Property","valueType":"xs:double","value":"1.0",
            "qualifiers":[{"kind":"ConceptQualifier","type":"AcceptsReference","value":"true","valueType":"xs:boolean"}]}},
            {"value":{"idShort":"Count","modelType":"Property","valueType":"xs:int"}}],
        "inoutputVariables":[{"value":{"idShort":"Uuid","modelType":"Property","valueType":"xs:string"}}],
        "outputVariables":[{"value":{"idShort":"ErrorID","modelType":"Property","valueType":"xs:int"}},
            {"value":{"idShort":"Weight","modelType":"Property","valueType":"xs:double"}}]})");
}

TEST(IdShortPath, AsTheAasApiWritesIt)
{
    EXPECT_EQ(exec::idShortPath("Dispensing/Start/Start"), "Dispensing.Start.Start");
    EXPECT_EQ(exec::idShortPath("Steps/0/Value"), "Steps[0].Value");
    EXPECT_EQ(exec::idShortPath("Steps[0].Value"), "Steps[0].Value");
    EXPECT_EQ(exec::idShortPath("Matrix/1/2"), "Matrix[1][2]");
    EXPECT_EQ(exec::idShortPath("/Nameplate/"), "Nameplate");
}

TEST(Invocation, EachInputIsItsVariableTypedAsDeclared)
{
    const auto request = exec::buildInvocation(DISPENSING, {{"Volume", 2.0}, {"Count", 3}, {"Uuid", "7f3a"}},
                                               std::chrono::seconds(900));
    EXPECT_EQ(request["clientTimeoutDuration"], "PT900S");
    EXPECT_EQ(request["inputArguments"], json::parse(R"([
        {"value":{"modelType":"Property","idShort":"Volume","valueType":"xs:double","value":"2.0"}},
        {"value":{"modelType":"Property","idShort":"Count","valueType":"xs:int","value":"3"}}])"));
    EXPECT_EQ(request["inoutputArguments"], json::parse(R"([
        {"value":{"modelType":"Property","idShort":"Uuid","valueType":"xs:string","value":"7f3a"}}])"));
}

TEST(Invocation, AReferenceOnlyWhereTheSlotAcceptsOne)
{
    const json reference = {{"type", "ModelReference"},
                            {"keys", {{{"type", "Submodel"}, {"value", "urn:batch/submodels/Requirements"}},
                                      {{"type", "Property"}, {"value", "FillVolume"}}}}};
    const auto request = exec::buildInvocation(DISPENSING, {{"Volume", {{"reference", reference}}}}, std::chrono::seconds(1));
    EXPECT_EQ(request["inputArguments"][0]["value"],
              (json{{"modelType", "ReferenceElement"}, {"idShort", "Volume"}, {"value", reference}}));
    EXPECT_THROW(exec::buildInvocation(DISPENSING, {{"Count", {{"reference", reference}}}}, std::chrono::seconds(1)),
                 InvokeError);
}

TEST(Invocation, RefusesWhatTheOperationDoesNotTake)
{
    EXPECT_THROW(exec::buildInvocation(DISPENSING, {{"Speed", 1.0}}, std::chrono::seconds(1)), InvokeError);
    EXPECT_THROW(exec::buildInvocation(DISPENSING, {{"Count", 2.5}}, std::chrono::seconds(1)), InvokeError);
    EXPECT_THROW(exec::buildInvocation(DISPENSING, {{"Volume", true}}, std::chrono::seconds(1)), InvokeError);
    EXPECT_THROW(exec::buildInvocation(DISPENSING, json::array(), std::chrono::seconds(1)), InvokeError);
}

TEST(Invocation, ReadsTheOutputsByTheirTypes)
{
    const auto outputs = exec::readResult(json::parse(R"({"success":true,"executionState":"Completed",
        "outputArguments":[{"value":{"idShort":"ErrorID","valueType":"xs:int","value":"0"}},
                           {"value":{"idShort":"Weight","valueType":"xs:double","value":"1.95"}},
                           {"value":{"idShort":"Note","modelType":"Property","valueType":"xs:string"}}],
        "inoutputArguments":[{"value":{"idShort":"Uuid","valueType":"xs:string","value":"7f3a"}}]})"));
    EXPECT_EQ(outputs, (json{{"ErrorID", 0}, {"Weight", 1.95}, {"Note", nullptr}, {"Uuid", "7f3a"}}));
    EXPECT_THROW(exec::readResult(json::parse(R"({"success":false,"messages":[{"text":"device busy"}]})")), InvokeError);
}

TEST(AasInvoker, CallsTheRepositoryAndReadsTheDeclarationOnce)
{
    const std::string submodel = "https://smartproductionlab.aau.dk/aas/FillingModuleAAS/submodels/Skills";
    const std::string path = "/submodels/" + bt_utils::base64urlEncode(submodel) + "/submodel-elements/Dispensing.Start.Start";
    httplib::Server server;
    std::atomic<int> declarations{0};
    json received;
    server.Get(path, [&](const httplib::Request &, httplib::Response &res)
               { ++declarations; res.set_content(DISPENSING.dump(), "application/json"); });
    server.Post(path + "/invoke", [&](const httplib::Request &req, httplib::Response &res)
                {
        received = json::parse(req.body);
        res.set_content(R"({"success":true,"outputArguments":[{"value":{"idShort":"ErrorID","valueType":"xs:int","value":"0"}},
            {"value":{"idShort":"Weight","valueType":"xs:double","value":"2.01"}}]})", "application/json"); });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();

    exec::AasInvoker invoker("http://127.0.0.1:" + std::to_string(port), std::chrono::seconds(5));
    const exec::OperationRef operation{submodel, "Dispensing/Start/Start"};
    EXPECT_EQ(invoker.invoke(operation, {{"Volume", 2.0}}), (json{{"ErrorID", 0}, {"Weight", 2.01}}));
    EXPECT_EQ(received["inputArguments"][0]["value"]["value"], "2.0");
    invoker.invoke(operation, {{"Volume", 1.0}});
    EXPECT_EQ(declarations.load(), 1);

    EXPECT_THROW(invoker.invoke({submodel, "Missing/Start/Start"}, {}), InvokeError);
    server.stop();
    serving.join();
}
