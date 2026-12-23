// (json::array throughout: nlohmann reads a one-element {{{...}}} as an object.)
// The Process AAS's behaviour tree, read from its Policy submodel (plan D28) in a repository of the test's.

#include <gtest/gtest.h>

#include <thread>

#include "backends/aas/aas_client.h"
#include "httplib.h"
#include "utils.h"

using nlohmann::json;

namespace
{
    const std::string PROCESS = "https://smartproductionlab.aau.dk/aas/Vial2mLProcess";
    const std::string TREE_XML = R"(<root BTCPP_format="4"><BehaviorTree ID="Unit"><AlwaysSuccess/></BehaviorTree></root>)";

    struct Repository
    {
        httplib::Server server;
        std::thread thread;
        int port = 0;
        std::map<std::string, json> submodels;

        Repository()
        {
            server.Get(R"(/shells/([^/]+))", [this](const httplib::Request &req, httplib::Response &res)
                       {
                if (req.matches[1] != bt_utils::base64urlEncode(PROCESS)) { res.status = 404; return; }
                json shell = {{"id", PROCESS}, {"submodels", json::array()}};
                for (const auto &[id, sm] : submodels)
                    shell["submodels"].push_back({{"type", "ModelReference"}, {"keys", json::array({{{"type", "Submodel"}, {"value", id}}})}});
                res.set_content(shell.dump(), "application/json"); });
            server.Get(R"(/submodels/([^/]+))", [this](const httplib::Request &req, httplib::Response &res)
                       {
                for (const auto &[id, sm] : submodels)
                    if (bt_utils::base64urlEncode(id) == req.matches[1]) { res.set_content(sm.dump(), "application/json"); return; }
                res.status = 404; });
            server.Get(R"(/submodels/([^/]+)/submodel-elements/([^/]+)/attachment)",
                       [](const httplib::Request &req, httplib::Response &res)
                       { res.set_content(std::string(req.matches[2]) == "Policy.BehaviourTree" ? TREE_XML : "", "application/xml"); });
            port = server.bind_to_any_port("127.0.0.1");
            thread = std::thread([this] { server.listen_after_bind(); });
            server.wait_until_ready();
        }
        ~Repository()
        {
            server.stop();
            thread.join();
        }
        std::string url() const { return "http://127.0.0.1:" + std::to_string(port); }
    };

    json policy(json tree_element)
    {
        tree_element["idShort"] = "BehaviourTree";
        tree_element["semanticId"] = {{"type", "ExternalReference"},
                                      {"keys", json::array({{{"type", "GlobalReference"}, {"value", "https://www.behaviortree.dev/BehaviourTree"}}})}};
        return {{"id", PROCESS + "/submodels/Policy"}, {"idShort", "Policy"}, {"modelType", "Submodel"},
                {"submodelElements", json::array({{{"idShort", "Policy"}, {"modelType", "SubmodelElementCollection"},
                                                   {"value", json::array({tree_element})}}})}};
    }
}

TEST(BehaviourTree, ReadFromTheBlobOfThePolicy)
{
    Repository repository;
    repository.submodels[PROCESS + "/submodels/ProcessInformation"] = {{"id", "x"}, {"idShort", "ProcessInformation"}};
    repository.submodels[PROCESS + "/submodels/Policy"] =
        policy({{"modelType", "Blob"}, {"contentType", "application/xml"}, {"value", bt_utils::base64urlEncode(TREE_XML)}});
    AASClient client(repository.url());
    EXPECT_EQ(client.fetchBehaviourTree(PROCESS), TREE_XML);
}

TEST(BehaviourTree, ReadFromAFileAttachment)
{
    Repository repository;
    repository.submodels[PROCESS + "/submodels/Policy"] =
        policy({{"modelType", "File"}, {"contentType", "application/xml"}, {"value", "/aasx/tree.xml"}});
    AASClient client(repository.url());
    EXPECT_EQ(client.fetchBehaviourTree(PROCESS), TREE_XML);
}

TEST(BehaviourTree, NoneIsAnError)
{
    Repository repository;
    repository.submodels[PROCESS + "/submodels/Policy"] = {{"id", "p"}, {"idShort", "Policy"}, {"submodelElements", json::array()}};
    AASClient client(repository.url());
    EXPECT_THROW(client.fetchBehaviourTree(PROCESS), std::runtime_error);
    EXPECT_THROW(client.fetchBehaviourTree("urn:no-such-process"), std::runtime_error);
}
