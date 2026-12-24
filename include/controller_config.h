#pragma once

#include <cstddef>
#include <string>

/// The controller's parameters: from the YAML file (`config/controller_config.yaml`, ${VAR:-default} expanded),
/// then from the environment.
struct BtControllerParameters
{
    std::string configFile = "../config/controller_config.yaml";
    bool generate_xml_models = false;
    std::string controller_id = "bt-controller";
    std::string aasServerUrl;
    std::string aasRegistryUrl;
    int groot2_port = 1667;
    std::string bt_description_path;
    std::string bt_nodes_path;

    std::string metrics_dir = "/data/run_metrics"; // BT_METRICS_DIR
    std::size_t instances = 1;                     // BT_INSTANCES: the WIP limit when Start names none (and no schedule)
    double schedule_time_limit = 2.0;              // BT_SCHEDULE_TIME_LIMIT: seconds the scheduler may take (step 8)
    double reschedule_time_limit = 3.0;            // BT_RESCHEDULE_TIME_LIMIT: the same while the batch runs (D67); 0: never again
    std::size_t schedule_window = 12;              // BT_SCHEDULE_WINDOW: units to come one schedule plans, moved on as they start; 0: all
    double late_margin = 3.0;                      // BT_LATE_MARGIN: seconds past its planned end a step is not late yet
    int rest_api_port = 8090;                      // BT_REST_API_PORT; 0 disables it

    std::string state_store_url = "http://state-store:7878"; // STATE_STORE_URL: the state store (Oxigraph)

    std::string simulated_line; // SIMULATED_LINE, host:port: calls go to a simulated line, in its time (D80); empty: the real one

    // The execution trace (plan D48, 4.15): written to InfluxDB when TRACE_INFLUX_URL is set
    std::string trace_influx_url;               // TRACE_INFLUX_URL, e.g. http://influxdb:8086; empty: no trace
    std::string trace_influx_org = "ap2030";    // TRACE_INFLUX_ORG
    std::string trace_influx_bucket = "execution"; // TRACE_INFLUX_BUCKET
    std::string trace_influx_token;             // TRACE_INFLUX_TOKEN
    std::string task_kind = "production";       // BT_TASK_KIND: ISA-95's operation type when Start names none
};

/// Replace ${VAR} and ${VAR:-default} with the environment's values.
std::string expandEnvVars(const std::string &input);

/// Read the YAML file named by `params.configFile` into `params`; false if it is missing or invalid.
bool loadConfigFromYaml(BtControllerParameters &params);

/// The YAML file, then the environment, then the command line (`-g`: write the node models and exit).
BtControllerParameters loadControllerParameters(int argc, char *argv[]);
