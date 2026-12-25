// Calling an Operation through the AAS API: the request shaped as the Operation declares its variables, the answer
// read by its outputs' types, and a repository of the test's (cpp-httplib) to call.

#include <gtest/gtest.h>

#include <atomic>
#include <map>
#include <mutex>
#include <thread>

#include "exec/operation.h"
#include "http.h"
#include "httplib.h"
#include "utils.h"

using exec::InvokeError;
using nlohmann::json;

namespace
{
    // Filling's Operation as aas-model publishes it (examples/aas/FillingModule.json), with an in-out Uuid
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
    EXPECT_EQ(exec::idShortPath("Filling/Start/Start"), "Filling.Start.Start");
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
    const std::string submodel = "https://smartproductionlab.aau.dk/aas/FillingModule/submodels/Skills";
    const std::string path = "/submodels/" + bt_utils::base64urlEncode(submodel) + "/submodel-elements/Filling.Start.Start";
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
    const exec::OperationRef operation{submodel, "Filling/Start/Start"};
    EXPECT_EQ(invoker.invoke(operation, {{"Volume", 2.0}}), (json{{"ErrorID", 0}, {"Weight", 2.01}}));
    EXPECT_EQ(received["inputArguments"][0]["value"]["value"], "2.0");
    invoker.invoke(operation, {{"Volume", 1.0}});
    EXPECT_EQ(declarations.load(), 1);

    EXPECT_THROW(invoker.invoke({submodel, "Missing/Start/Start"}, {}), InvokeError);
    server.stop();
    serving.join();
}

TEST(AasInvoker, AnOperationDeclaredAnewIsCalledAsItIsNowOnceTheOldIsForgotten)
{
    const std::string submodel = "https://smartproductionlab.aau.dk/aas/StopperingModule/submodels/Skills";
    const std::string path = "/submodels/" + bt_utils::base64urlEncode(submodel) + "/submodel-elements/Occupy.Start";
    const auto takes = [](const std::string &input)
    {
        return json{{"idShort", "Start"}, {"modelType", "Operation"},
                    {"inputVariables", {{{"value", {{"idShort", input}, {"modelType", "Property"}, {"valueType", "xs:string"}}}}}}};
    };
    httplib::Server server;
    std::mutex mutex;
    json declared = takes("Uuid");
    server.Get(path, [&](const httplib::Request &, httplib::Response &res)
               {
        std::lock_guard<std::mutex> lock(mutex);
        res.set_content(declared.dump(), "application/json"); });
    server.Post(path + "/invoke", [](const httplib::Request &, httplib::Response &res)
                { res.set_content(R"({"success":true,"outputArguments":[]})", "application/json"); });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();

    exec::AasInvoker invoker("http://127.0.0.1:" + std::to_string(port), std::chrono::seconds(5));
    const exec::OperationRef operation{submodel, "Occupy/Start"};
    EXPECT_NO_THROW(invoker.invoke(operation, {{"Uuid", "urn:task:1"}}));
    {
        std::lock_guard<std::mutex> lock(mutex);
        declared = takes("Session"); // the module's AAS replaced while the controller runs
    }
    EXPECT_THROW(invoker.invoke(operation, {{"Session", "urn:task:2"}}), InvokeError);
    invoker.forget();
    EXPECT_NO_THROW(invoker.invoke(operation, {{"Session", "urn:task:2"}}));
    server.stop();
    serving.join();
}

namespace
{
    /// BaSyx's answer to a delegated call the DMP answered with `status`.
    std::string undelegated(const std::string &status)
    {
        return R"([{"code":424,"messageType":"Error","correlationId":"OperationDelegationException-424","text":"Unable to delegate )"
               R"(the invocation operation on the URI: 'http://dmp:8080/submodels/YQ/invoke' the response code is )" + status + R"("}])";
    }

    /// What invoking an Operation throws: "no answer", "refused", or "" where it answers.
    std::string thrown(exec::AasInvoker &invoker, const exec::OperationRef &operation)
    {
        try
        {
            invoker.invoke(operation, {{"Volume", 1.0}});
            return "";
        }
        catch (const exec::NoAnswerError &)
        {
            return "no answer";
        }
        catch (const InvokeError &)
        {
            return "refused";
        }
    }
}

TEST(AasInvoker, AnErrorLeavesOpenWhatTheResourceDidUnlessTheCallWasRefused)
{
    // what the DMP answered BaSyx says what is known of the resource: 500, 503: nothing was sent; 502: it answered
    for (const auto &[status, open] : std::map<std::string, bool>{{"400 BAD_REQUEST", false}, {"404 NOT_FOUND", false},
             {"500 INTERNAL_SERVER_ERROR", false}, {"502 BAD_GATEWAY", false}, {"503 SERVICE_UNAVAILABLE", false},
             {"408 REQUEST_TIMEOUT", true}, {"504 GATEWAY_TIMEOUT", true}, {"302 FOUND", true}})
        EXPECT_EQ(exec::leavesOpen(424, undelegated(status)), open) << "the DMP's " << status;
    EXPECT_TRUE(exec::leavesOpen(424, "[]")) << "a delegated call that failed, and nothing says how";
    // BaSyx's own, or a proxy's before it
    for (const auto &[status, open] : std::map<long, bool>{{400, false}, {404, false}, {405, false}, {503, false},
                                                           {408, true}, {500, true}, {502, true}, {504, true}})
        EXPECT_EQ(exec::leavesOpen(status, ""), open) << status;
}

TEST(AasInvoker, AnErrorsTextIsCutBetweenCharacters)
{
    const std::string text = "Station f\xC3\xBCllt"; // a u with two dots, two bytes
    EXPECT_EQ(exec::clipped(text, 10), "Station f");
    EXPECT_EQ(exec::clipped(text, 11), "Station f\xC3\xBC");
    EXPECT_EQ(exec::clipped(text, 100), text);
    EXPECT_NO_THROW(json(exec::clipped(text, 10)).dump());
}

TEST(AasInvoker, ACallThatWasSentAndNotAnsweredIsToldFromOneThatWasNot)
{
    const std::string submodel = "urn:skills";
    const std::string path = "/submodels/" + bt_utils::base64urlEncode(submodel) + "/submodel-elements/Filling.Start.Start";
    httplib::Server server;
    std::string status;
    server.Get(path, [&](const httplib::Request &, httplib::Response &res)
               { res.set_content(DISPENSING.dump(), "application/json"); });
    server.Post(path + "/invoke", [&](const httplib::Request &, httplib::Response &res)
                { res.status = 424; res.set_content(undelegated(status), "application/json"); });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    exec::AasInvoker invoker("http://127.0.0.1:" + std::to_string(port), std::chrono::seconds(5));
    const exec::OperationRef operation{submodel, "Filling/Start/Start"};
    status = "504 GATEWAY_TIMEOUT";
    EXPECT_EQ(thrown(invoker, operation), "no answer");
    status = "400 BAD_REQUEST";
    EXPECT_EQ(thrown(invoker, operation), "refused");
    server.stop();
    serving.join();
    // the server is gone: nothing was sent (its declaration is known already)
    EXPECT_EQ(thrown(invoker, operation), "refused");
}

TEST(AasInvoker, SendsAnInvocationTheWayItIsGiven)
{
    const std::string submodel = "urn:skills";
    const std::string path = "/submodels/" + bt_utils::base64urlEncode(submodel) + "/submodel-elements/Filling.Start.Start";
    httplib::Server server;
    server.Get(path, [&](const httplib::Request &, httplib::Response &res)
               { res.set_content(DISPENSING.dump(), "application/json"); });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    const std::string url = "http://127.0.0.1:" + std::to_string(port);
    std::string to;
    json sent;
    http::Response answer;
    answer.status = 200;
    answer.body = R"({"success":true,"outputArguments":[{"value":{"idShort":"Weight","valueType":"xs:double","value":"2.01"}}]})";
    exec::AasInvoker invoker(url, std::chrono::seconds(5),
                             [&](const std::string &url, const std::string &body, std::chrono::milliseconds timeout)
                             {
                                 EXPECT_EQ(timeout, std::chrono::seconds(35));
                                 to = url;
                                 sent = json::parse(body);
                                 return answer;
                             });
    const exec::OperationRef operation{submodel, "Filling/Start/Start"};
    EXPECT_EQ(invoker.invoke(operation, {{"Volume", 2.0}}), (json{{"Weight", 2.01}}));
    EXPECT_EQ(to, url + path + "/invoke");
    EXPECT_EQ(sent["inputArguments"][0]["value"]["value"], "2.0");
    answer.error = "no answer in time";
    EXPECT_EQ(thrown(invoker, operation), "no answer");
    server.stop();
    serving.join();
}

TEST(AasInvoker, ARequestThatTimedOutWasSent)
{
    httplib::Server server;
    server.Post("/invoke", [](const httplib::Request &, httplib::Response &)
                { std::this_thread::sleep_for(std::chrono::milliseconds(400)); });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/invoke";
    auto response = http::post(url, "{}", std::chrono::milliseconds(100));
    EXPECT_FALSE(response.error.empty());
    EXPECT_TRUE(response.sent);
    server.stop();
    serving.join();
    response = http::post(url, "{}", std::chrono::milliseconds(100));
    EXPECT_FALSE(response.error.empty());
    EXPECT_FALSE(response.sent);

    EXPECT_THROW(exec::readResult(json{{"success", false}, {"executionState", "Timeout"}}), exec::NoAnswerError);
    EXPECT_THROW(exec::readResult(json::array()), exec::NoAnswerError);
    EXPECT_NO_THROW(exec::readResult(json{{"success", true}, {"executionState", nullptr}}));
    try
    {
        exec::readResult(json{{"success", false}, {"executionState", "Failed"}});
        ADD_FAILURE() << "the Operation failed";
    }
    catch (const exec::NoAnswerError &)
    {
        ADD_FAILURE() << "the resource said so";
    }
    catch (const InvokeError &)
    {
    }
}
