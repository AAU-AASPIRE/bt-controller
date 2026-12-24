#include "controller_config.h"

#include "utils.h"

#include <yaml-cpp/yaml.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <regex>

std::string expandEnvVars(const std::string &input)
{
    static const std::regex env_regex(R"(\$\{([^}:]+)(:-([^}]*))?\})");
    std::string result;
    auto begin = input.cbegin();
    std::smatch match;
    while (std::regex_search(begin, input.cend(), match, env_regex))
    {
        result.append(begin, match[0].first);
        const char *value = std::getenv(match[1].str().c_str());
        result += (value != nullptr && std::strlen(value) > 0) ? std::string(value) : match[3].str();
        begin = match[0].second;
    }
    result.append(begin, input.cend());
    return result;
}

bool loadConfigFromYaml(BtControllerParameters &params)
{
    try
    {
        if (!std::filesystem::exists(params.configFile))
        {
            std::cerr << "Config file not found: " << params.configFile << std::endl;
            return false;
        }

        const YAML::Node config = YAML::LoadFile(params.configFile);
        const auto text = [](const YAML::Node &node, std::string &out)
        {
            if (node)
                out = expandEnvVars(node.as<std::string>());
        };

        if (const auto controller = config["controller"])
            text(controller["id"], params.controller_id);
        if (const auto aas = config["aas"])
        {
            text(aas["server_url"], params.aasServerUrl);
            text(aas["registry_url"], params.aasRegistryUrl);
        }
        if (const auto groot2 = config["groot2"]; groot2 && groot2["port"])
            params.groot2_port = groot2["port"].as<int>();
        if (const auto bt = config["behavior_tree"])
        {
            if (bt["generate_xml_models"])
                params.generate_xml_models = bt["generate_xml_models"].as<bool>();
            text(bt["description_path"], params.bt_description_path);
            text(bt["nodes_path"], params.bt_nodes_path);
        }

        std::cout << "Configuration loaded from: " << params.configFile << std::endl
                  << "  Controller: " << params.controller_id << std::endl
                  << "  AAS Server: " << params.aasServerUrl << std::endl
                  << "  AAS Registry: " << params.aasRegistryUrl << std::endl
                  << "  Groot2 Port: " << params.groot2_port << std::endl;
        return true;
    }
    catch (const YAML::Exception &e)
    {
        std::cerr << "Error parsing YAML config: " << e.what() << std::endl;
        return false;
    }
}

BtControllerParameters loadControllerParameters(int argc, char *argv[])
{
    BtControllerParameters params;
    loadConfigFromYaml(params);

    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "-g")
            params.generate_xml_models = true;

    params.metrics_dir = envOrDefault("BT_METRICS_DIR", params.metrics_dir);
    params.rest_api_port = std::stoi(envOrDefault("BT_REST_API_PORT", std::to_string(params.rest_api_port)));
    params.state_store_url = envOrDefault("STATE_STORE_URL", params.state_store_url);
    params.simulated_line = envOrDefault("SIMULATED_LINE", params.simulated_line);
    params.instances = std::stoul(envOrDefault("BT_INSTANCES", std::to_string(params.instances)));
    params.schedule_time_limit = std::stod(envOrDefault("BT_SCHEDULE_TIME_LIMIT", std::to_string(params.schedule_time_limit)));
    params.reschedule_time_limit = std::stod(envOrDefault("BT_RESCHEDULE_TIME_LIMIT", std::to_string(params.reschedule_time_limit)));
    params.schedule_window = std::stoul(envOrDefault("BT_SCHEDULE_WINDOW", std::to_string(params.schedule_window)));
    params.late_margin = std::stod(envOrDefault("BT_LATE_MARGIN", std::to_string(params.late_margin)));
    params.trace_influx_url = envOrDefault("TRACE_INFLUX_URL", params.trace_influx_url);
    params.trace_influx_org = envOrDefault("TRACE_INFLUX_ORG", params.trace_influx_org);
    params.trace_influx_bucket = envOrDefault("TRACE_INFLUX_BUCKET", params.trace_influx_bucket);
    params.trace_influx_token = envOrDefault("TRACE_INFLUX_TOKEN", params.trace_influx_token);
    params.task_kind = envOrDefault("BT_TASK_KIND", params.task_kind);

    std::cout << "  Metrics Dir: " << params.metrics_dir << std::endl
              << "  State Store: " << params.state_store_url << std::endl
              << "  Trace: " << (params.trace_influx_url.empty() ? std::string("off")
                                                                  : params.trace_influx_url + ", bucket " + params.trace_influx_bucket)
              << std::endl;
    return params;
}
