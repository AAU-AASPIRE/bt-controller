/// Core controller: construction, configuration, entry point.
/// PackML state machine → BehaviorTreeController_PackML.cpp
/// Metrics + registration   → BehaviorTreeController_metrics.cpp
/// Node lifecycle           → BehaviorTreeController_nodes.cpp
/// Equipment mapping        → kept in _startup (startup infrastructure)

#include "BehaviorTreeController.h"

#include <behaviortree_cpp/loggers/groot2_publisher.h>
#include <behaviortree_cpp/loggers/bt_observer.h>
#include <behaviortree_cpp/xml_parsing.h>

#include "backends/controller_rest_api.h"
#include "backends/simulated_line.h"
#include "backends/aas/aas_client.h"
#include "bt/nodes.h"
#include "exec/capability.h"
#include "exec/journal.h"
#include "exec/operation.h"
#include "state/state_store.h"
#include "timing.h"
#include "trace/trace.h"
#include "utils.h"

#include <csignal>
#include <iostream>

BehaviorTreeController *g_controller_instance = nullptr;

// ── Construction ──────────────────────────────────────────────────────

BehaviorTreeController::BehaviorTreeController(int argc, char *argv[])
    : start_command_{false},
      reset_command_{false},
      stop_command_{false},
      abort_command_{false},
      clear_command_{false},
      hold_command_{false},
      unhold_command_{false},
      suspend_command_{false},
      unsuspend_command_{false},
      complete_command_{false},
      nodes_registered_{false},
      current_packml_state_{PackML::State::STOPPED},
      current_bt_tick_status_{BT::NodeStatus::IDLE}
{
    g_controller_instance = this;
    loadAppConfiguration(argc, argv);

    aas_client_ = std::make_unique<AASClient>(app_params_.aasServerUrl, app_params_.aasRegistryUrl);
    state_store_ = std::make_unique<state::SparqlStore>(state::SparqlStore::oxigraph(app_params_.state_store_url));
    exec::AasInvoker::Post post;
    if (!app_params_.simulated_line.empty())
    {
        auto line = std::make_shared<SimulatedLine>(SimulatedLine::tcp(app_params_.simulated_line));
        timing::install(line);
        post = [line](const std::string &url, const std::string &body, std::chrono::milliseconds timeout)
        { return line->post(url, body, timeout); };
        std::cout << "Calls go to the simulated line at " << app_params_.simulated_line << ", in its time" << std::endl;
    }
    invoker_ = std::make_unique<exec::AasInvoker>(app_params_.aasServerUrl, std::chrono::seconds(16 * 60), std::move(post));
    capabilities_ = std::make_unique<exec::AasCapabilityResolver>(app_params_.aasServerUrl);
    nodes_ = std::make_unique<bt_nodes::NodeContext>();
    nodes_->capabilities = capabilities_.get();
    nodes_->store = state_store_.get();
    nodes_->invoker = invoker_.get();
    nodes_->writer = "bt:" + app_params_.controller_id;
    journal_ = std::make_unique<exec::StoreJournal>(*state_store_);
    nodes_->journal = journal_.get();
    open_calls_ = std::make_shared<exec::OpenCalls>();
    nodes_->open_calls = open_calls_;
    std::shared_ptr<trace::Sink> sink;
    if (!app_params_.trace_influx_url.empty())
    {
        trace::InfluxOptions options;
        options.url = app_params_.trace_influx_url;
        options.org = app_params_.trace_influx_org;
        options.bucket = app_params_.trace_influx_bucket;
        options.token = app_params_.trace_influx_token;
        sink = std::make_shared<trace::InfluxSink>(std::move(options));
    }
    tracer_ = std::make_unique<trace::Tracer>(std::move(sink));
    nodes_->tracer = tracer_.get();

    // REST API.
    {
        if (app_params_.rest_api_port > 0)
        {
            rest_api_ = std::make_unique<ControllerRestApi>(app_params_.rest_api_port, this);
        }
    }

    bt_factory_ = std::make_unique<BT::BehaviorTreeFactory>();

    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler); // docker stop
}

BehaviorTreeController::~BehaviorTreeController()
{
    bt_publisher_.reset();
    if (batch_)
        batch_->halt();
    endTaskTraces("halted");
    batch_.reset();

    g_controller_instance = nullptr;
}

// ── Configuration ─────────────────────────────────────────────────────

void BehaviorTreeController::loadAppConfiguration(int argc, char *argv[])
{
    app_params_ = loadControllerParameters(argc, argv);
}

bool BehaviorTreeController::handleGenerateXmlModelsOption()
{
    if (!app_params_.generate_xml_models)
        return false;
    std::cout << "Generating XML models requires module configuration..." << std::endl;
    if (!nodes_registered_)
    {
        registerNodesWithAASConfig();
    }
    std::string xml_models = BT::writeTreeNodesModelXML(*bt_factory_);
    bt_utils::saveXmlToFile(xml_models, app_params_.bt_nodes_path);
    std::cout << "XML models saved to: " << app_params_.bt_nodes_path << std::endl;
    return true;
}

// ── Entry point ───────────────────────────────────────────────────────

void signalHandler(int signum)
{
    if (g_controller_instance)
    {
        g_controller_instance->Abort();
    }
}

int main(int argc, char *argv[])
{
    std::cout << "Starting Behavior Tree Controller..." << std::endl;
    BehaviorTreeController controller(argc, argv);
    return controller.run();
}
