#include "backends/controller_rest_api.h"
#include "BehaviorTreeController.h"

#include "httplib.h"

#include <nlohmann/json.hpp>

#include <iostream>
#include <optional>
#include <stdexcept>

using namespace httplib;

namespace
{
    /// The JSON as text, also where a message of another server in it is not UTF-8.
    std::string text(const nlohmann::json &json)
    {
        return json.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
}

ControllerRestApi::ControllerRestApi(int port, BehaviorTreeController *controller)
    : port_(port), controller_(controller)
{
    start();
}

ControllerRestApi::~ControllerRestApi()
{
    stop();
}

void ControllerRestApi::start()
{
    if (running_)
        return;
    running_ = true;
    server_ = std::make_unique<Server>();

    thread_ = std::thread([this]()
                          {
        Server &svr = *server_;

        svr.Post("/operations/Start", [this](const Request &req, Response &res)
        {
            // Process (the process AAS id), Quantity (units to make, 1) and Instances (at most at once, the
            // configured BT_INSTANCES), as query parameters or a JSON body; TaskKind (ISA-95's operation type,
            // the configured BT_TASK_KIND) and Batch (the Batch AAS id) for the trace (D48); Unit (its IRI) where
            // the task is about a unit that exists (a recovery, D66 (5)); Frees (task IRIs) where tasks that failed on it
            // before still hold resources: let go first, and with Quantity 0 nothing else is done.
            const auto body = nlohmann::json::parse(req.body, nullptr, false);
            const auto text = [&](const char *name) -> std::optional<std::string>
            {
                if (req.has_param(name))
                    return req.get_param_value(name);
                if (body.is_object() && body.contains(name))
                    return body[name].is_string() ? body[name].get<std::string>() : body[name].dump();
                return std::nullopt;
            };
            std::vector<std::string> frees;
            if (body.is_object() && body.contains("Frees"))
            {
                const auto given = body["Frees"].is_array() ? body["Frees"] : nlohmann::json::array({body["Frees"]});
                for (const auto &task : given)
                {
                    if (!task.is_string() || task.get<std::string>().empty())
                    {
                        res.status = 400;
                        res.set_content(R"({"error":"Frees must be the IRIs of tasks"})", "application/json");
                        return;
                    }
                    frees.push_back(task.get<std::string>());
                }
            }
            const auto count = [&](const char *name) -> std::optional<std::size_t>
            {
                const auto value = text(name);
                if (!value)
                    return std::nullopt;
                try
                {
                    const long n = std::stol(*value);
                    if (n > 0 || (n == 0 && !frees.empty() && std::string(name) == "Quantity"))
                        return static_cast<std::size_t>(n);
                }
                catch (const std::exception &)
                {
                }
                throw std::invalid_argument(std::string(name) + " must be a positive whole number");
            };
            const std::string process_id = text("Process").value_or("");
            std::optional<std::size_t> quantity, instances;
            try
            {
                quantity = count("Quantity");
                instances = count("Instances");
            }
            catch (const std::invalid_argument &e)
            {
                res.status = 400;
                res.set_content(nlohmann::json{{"error", e.what()}}.dump(), "application/json");
                return;
            }

            if (process_id.empty())
            {
                res.status = 400;
                res.set_content(R"({"error":"Missing Process field"})", "application/json");
                return;
            }

            std::cout << "REST API: Start received, Process=" << process_id << std::endl;
            controller_->Start(process_id, quantity, instances, text("TaskKind"), text("Batch"), text("Unit"), std::move(frees));
            res.set_content(R"({"status":"started"})", "application/json");
        });

        svr.Post("/operations/Stop", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Stop received" << std::endl;
            controller_->Stop();
            res.set_content(R"({"status":"stopping"})", "application/json");
        });

        svr.Post("/operations/Reset", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Reset received" << std::endl;
            controller_->Reset();
            res.set_content(R"({"status":"resetting"})", "application/json");
        });

        svr.Post("/operations/Abort", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Abort received" << std::endl;
            controller_->Abort();
            res.set_content(R"({"status":"aborting"})", "application/json");
        });

        svr.Post("/operations/Clear", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Clear received" << std::endl;
            controller_->Clear();
            res.set_content(R"({"status":"clearing"})", "application/json");
        });

        svr.Post("/operations/Hold", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Hold received" << std::endl;
            controller_->Hold();
            res.set_content(R"({"status":"holding"})", "application/json");
        });

        svr.Post("/operations/Unhold", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Unhold received" << std::endl;
            controller_->Unhold();
            res.set_content(R"({"status":"unholding"})", "application/json");
        });

        svr.Post("/operations/Complete", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Complete received" << std::endl;
            const auto state = controller_->status().value("state", "");
            if (!controller_->Complete())
            {
                res.status = 409;
                res.set_content(nlohmann::json{{"error", "no batch runs that could be completed: " + state}}.dump(), "application/json");
                return;
            }
            nlohmann::json answer{{"status", "completing"}};
            if (state == "HELD" || state == "SUSPENDED")
                answer["waits_for"] = state == "HELD" ? "Unhold" : "Unsuspend"; // the units running stand still until then
            res.set_content(answer.dump(), "application/json");
        });

        svr.Post("/operations/Suspend", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Suspend received" << std::endl;
            controller_->Suspend();
            res.set_content(R"({"status":"suspending"})", "application/json");
        });

        svr.Post("/operations/Unsuspend", [this](const Request &, Response &res)
        {
            std::cout << "REST API: Unsuspend received" << std::endl;
            controller_->Unsuspend();
            res.set_content(R"({"status":"unsuspending"})", "application/json");
        });

        svr.Post("/operations/Confirm", [this](const Request &req, Response &res)
        {
            // Call: the IRI of a call that got no answer (/health, in_question), as a query parameter or in a JSON body
            const auto body = nlohmann::json::parse(req.body, nullptr, false);
            std::string call = req.has_param("Call") ? req.get_param_value("Call") : "";
            if (call.empty() && body.is_object() && body.contains("Call") && body["Call"].is_string())
                call = body["Call"].get<std::string>();
            const std::string uuid = "urn:uuid:";
            if (call.rfind(uuid, 0) != 0 || call.size() == uuid.size() ||
                call.find_first_not_of("0123456789abcdefABCDEF-", uuid.size()) != std::string::npos)
            {
                res.status = 400;
                res.set_content(R"({"error":"Call: the IRI (urn:uuid:...) of a call that got no answer"})", "application/json");
                return;
            }
            const auto [status, answer] = controller_->Confirm(call);
            std::cout << "REST API: Confirm received, Call=" << call << ": " << status << std::endl;
            res.status = status;
            res.set_content(text(answer), "application/json");
        });

        // Resource: the IRI of a module the run keeps; By: who is to have it
        const auto asked = [](const Request &req, const std::string &name) -> std::string
        {
            const auto body = nlohmann::json::parse(req.body, nullptr, false);
            if (req.has_param(name))
                return req.get_param_value(name);
            return body.is_object() && body.contains(name) && body[name].is_string() ? body[name].get<std::string>() : "";
        };
        svr.Post("/operations/HandOver", [this, asked](const Request &req, Response &res)
        {
            const auto resource = asked(req, "Resource"), by = asked(req, "By");
            const auto [status, answer] = controller_->HandOver(resource, by);
            std::cout << "REST API: HandOver received, Resource=" << resource << ": " << status << std::endl;
            res.status = status;
            res.set_content(text(answer), "application/json");
        });
        svr.Post("/operations/TakeBack", [this, asked](const Request &req, Response &res)
        {
            const auto resource = asked(req, "Resource");
            const auto [status, answer] = controller_->TakeBack(resource);
            std::cout << "REST API: TakeBack received, Resource=" << resource << ": " << status << std::endl;
            res.status = status;
            res.set_content(text(answer), "application/json");
        });

        svr.Get("/units", [this](const Request &, Response &res)
        { res.set_content(text(controller_->units()), "application/json"); });

        svr.Get("/health", [this](const Request &, Response &res)
        {
            auto status = controller_->status();
            status["status"] = "ok";
            res.set_content(text(status), "application/json");
        });

        std::cout << "Controller REST API listening on port " << port_ << std::endl;
        svr.listen("0.0.0.0", port_); });
    server_->wait_until_ready();
}

void ControllerRestApi::stop()
{
    if (!running_)
        return;
    running_ = false;

    // listen() returns only once the server is stopped.
    server_->stop();
    if (thread_.joinable())
        thread_.join();
    server_.reset();
}
