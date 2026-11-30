#pragma once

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
    std::string bt_description_base_url = "https://aausmartproductionlab.github.io/AP2030-UNS/BTDescriptions/";
    std::string bt_local_descriptions_dir; // BT_LOCAL_DESCRIPTIONS_DIR
    std::string bt_nodes_path;

    std::string metrics_dir = "/data/run_metrics"; // BT_METRICS_DIR
    int rest_api_port = 8090;                      // BT_REST_API_PORT; 0 disables it

    std::string kg_query_url;  // FUSEKI_QUERY_URL
    std::string kg_update_url; // FUSEKI_UPDATE_URL
    std::string kg_graph;      // KG_ABOX_GRAPH
};

/// Replace ${VAR} and ${VAR:-default} with the environment's values.
std::string expandEnvVars(const std::string &input);

/// Read the YAML file named by `params.configFile` into `params`; false if it is missing or invalid.
bool loadConfigFromYaml(BtControllerParameters &params);

/// The YAML file, then the environment, then the command line (`-g`: write the node models and exit).
BtControllerParameters loadControllerParameters(int argc, char *argv[]);
