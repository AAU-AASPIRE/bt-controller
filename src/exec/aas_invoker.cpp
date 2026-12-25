#include "exec/operation.h"

#include "http.h"
#include "utils.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>

namespace exec
{
    namespace
    {
        const std::set<std::string> INTEGER_TYPES = {"xs:int", "xs:integer", "xs:long", "xs:short", "xs:byte",
                                                     "xs:unsignedInt", "xs:unsignedLong", "xs:unsignedShort",
                                                     "xs:unsignedByte", "xs:nonNegativeInteger", "xs:positiveInteger",
                                                     "xs:negativeInteger", "xs:nonPositiveInteger"};
        const std::set<std::string> DECIMAL_TYPES = {"xs:double", "xs:float", "xs:decimal"};

        bool acceptsReference(const nlohmann::json &variable)
        {
            for (const auto &qualifier : variable.value("qualifiers", nlohmann::json::array()))
                if (qualifier.value("type", "") == "AcceptsReference" && qualifier.value("value", "") == "true")
                    return true;
            return false;
        }

        /// A value as the lexical form of an xs: type, as AAS Property values are written.
        std::string lexical(const nlohmann::json &value, const std::string &value_type, const std::string &id_short)
        {
            if (value.is_boolean())
            {
                if (value_type != "xs:boolean")
                    throw InvokeError(id_short + ": a boolean for a " + value_type);
                return value.get<bool>() ? "true" : "false";
            }
            if (value.is_number())
            {
                if (INTEGER_TYPES.count(value_type))
                {
                    const double number = value.get<double>();
                    if (number != std::floor(number))
                        throw InvokeError(id_short + ": " + value.dump() + " for a " + value_type);
                    return std::to_string(static_cast<long long>(number));
                }
                if (!DECIMAL_TYPES.count(value_type) && value_type != "xs:string")
                    throw InvokeError(id_short + ": a number for a " + value_type);
                return value.dump();
            }
            if (value.is_string())
                return value.get<std::string>();
            throw InvokeError(id_short + ": " + value.dump() + " is no value of a Property");
        }

        nlohmann::json typed(const nlohmann::json &element)
        {
            if (!element.contains("value") || element["value"].is_null())
                return nullptr;
            const auto &value = element["value"];
            if (!value.is_string())
                return value; // a ReferenceElement's reference, a collection: as it came
            const std::string type = element.value("valueType", "xs:string");
            const std::string text = value.get<std::string>();
            try
            {
                if (type == "xs:boolean")
                    return text == "true" || text == "1";
                if (INTEGER_TYPES.count(type))
                    return std::stoll(text);
                if (DECIMAL_TYPES.count(type))
                    return std::stod(text);
            }
            catch (const std::exception &)
            {
                throw InvokeError(element.value("idShort", "?") + ": '" + text + "' is no " + type);
            }
            return text;
        }
    } // namespace

    nlohmann::json buildInvocation(const nlohmann::json &operation, const nlohmann::json &inputs,
                                   std::chrono::seconds client_timeout)
    {
        if (!inputs.is_object())
            throw InvokeError("the inputs are not an object: " + inputs.dump());
        nlohmann::json request = {{"inputArguments", nlohmann::json::array()},
                                  {"inoutputArguments", nlohmann::json::array()},
                                  {"clientTimeoutDuration", "PT" + std::to_string(client_timeout.count()) + "S"}};
        std::set<std::string> placed;
        for (const char *kind : {"inputVariables", "inoutputVariables"})
        {
            const std::string arguments = std::string(kind) == "inputVariables" ? "inputArguments" : "inoutputArguments";
            for (const auto &variable : operation.value(kind, nlohmann::json::array()))
            {
                const auto &declared = variable.at("value");
                const std::string id_short = declared.value("idShort", "");
                if (!inputs.contains(id_short))
                    continue;
                const auto &given = inputs[id_short];
                nlohmann::json element;
                if (given.is_object() && given.contains("reference"))
                {
                    if (!acceptsReference(declared))
                        throw InvokeError(id_short + " takes no reference (it has no AcceptsReference)");
                    if (!given["reference"].is_object())
                        throw InvokeError(id_short + ": a reference must be an AAS Reference");
                    element = {{"modelType", "ReferenceElement"}, {"idShort", id_short}, {"value", given["reference"]}};
                }
                else
                {
                    if (declared.value("modelType", "") != "Property")
                        throw InvokeError(id_short + " is a " + declared.value("modelType", "?") +
                                          ", which the host cannot fill yet");
                    const std::string type = declared.value("valueType", "xs:string");
                    // computed first: an exception inside a braced list leaks its elements under GCC 11 (PR 66139)
                    const std::string text = lexical(given, type, id_short);
                    element = {{"modelType", "Property"}, {"idShort", id_short}, {"valueType", type}, {"value", text}};
                }
                request[arguments].push_back({{"value", element}});
                placed.insert(id_short);
            }
        }
        for (const auto &[key, value] : inputs.items())
            if (!placed.count(key))
                throw InvokeError(key + " is not an input of the Operation");
        return request;
    }

    nlohmann::json readResult(const nlohmann::json &result)
    {
        if (!result.is_object())
            throw NoAnswerError("the result is not an object: " + result.dump().substr(0, 200));
        if (const auto state = result.find("executionState"); state != result.end() && *state == "Timeout")
            throw NoAnswerError("the AAS server waited for the Operation no longer");
        if (result.contains("success") && !result.value("success", false))
        {
            std::string why;
            for (const auto &message : result.value("messages", nlohmann::json::array()))
                why += (why.empty() ? "" : "; ") + message.value("text", message.dump());
            throw InvokeError("the Operation failed" + (why.empty() ? std::string() : ": " + why));
        }
        nlohmann::json outputs = nlohmann::json::object();
        for (const char *kind : {"outputArguments", "inoutputArguments"})
            for (const auto &argument : result.value(kind, nlohmann::json::array()))
            {
                const auto &element = argument.at("value");
                outputs[element.at("idShort").get<std::string>()] = typed(element);
            }
        return outputs;
    }

    std::string clipped(const std::string &text, std::size_t size)
    {
        if (text.size() <= size)
            return text;
        while (size > 0 && (static_cast<unsigned char>(text[size]) & 0xC0) == 0x80)
            --size;
        return text.substr(0, size);
    }

    bool leavesOpen(long status, const std::string &body)
    {
        static const std::string DELEGATED = "the response code is ";
        if (status == 424)
        {
            const auto at = body.find(DELEGATED);
            if (at == std::string::npos)
                return true;
            status = std::strtol(body.c_str() + at + DELEGATED.size(), nullptr, 10);
            if (status == 500 || status == 502)
                return false; // the DMP's: no command could be made of the call; the resource answered with an error
        }
        return status == 408 || !((status >= 400 && status < 500) || status == 503);
    }

    std::string idShortPath(const std::string &path)
    {
        std::string out, part;
        const auto flush = [&]
        {
            if (part.empty())
                return;
            const bool index = part.find_first_not_of("0123456789") == std::string::npos;
            out += index ? "[" + part + "]" : (out.empty() ? part : "." + part);
            part.clear();
        };
        for (const char c : path)
        {
            if (c == '/' || c == '.')
                flush();
            else if (c == '[' || c == ']')
                flush(); // an index already bracketed: its digits are a part of their own
            else
                part += c;
        }
        flush();
        return out;
    }

    AasInvoker::AasInvoker(std::string aas_server_url, std::chrono::seconds call_timeout, Post post)
        : base_url_(std::move(aas_server_url)), call_timeout_(call_timeout), post_(std::move(post))
    {
        if (!post_)
            post_ = [](const std::string &url, const std::string &body, std::chrono::milliseconds timeout)
            { return http::post(url, body, timeout); };
        while (!base_url_.empty() && base_url_.back() == '/')
            base_url_.pop_back();
    }

    std::string AasInvoker::elementUrl(const OperationRef &operation) const
    {
        return base_url_ + "/submodels/" + bt_utils::base64urlEncode(operation.submodel_id) + "/submodel-elements/" +
               idShortPath(operation.id_short_path);
    }

    void AasInvoker::forget()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        declarations_.clear();
    }

    nlohmann::json AasInvoker::declaration(const OperationRef &operation)
    {
        const std::string url = elementUrl(operation);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auto found = declarations_.find(url); found != declarations_.end())
                return found->second;
        }
        const auto response = http::get(url, std::chrono::seconds(10));
        if (!response.ok())
            throw InvokeError("GET " + url + ": " +
                              (response.error.empty() ? "HTTP " + std::to_string(response.status) : response.error));
        auto parsed = nlohmann::json::parse(response.body, nullptr, false);
        if (parsed.is_discarded() || parsed.value("modelType", "") != "Operation")
            throw InvokeError(url + " is not an Operation");
        std::lock_guard<std::mutex> lock(mutex_);
        return declarations_.emplace(url, std::move(parsed)).first->second;
    }

    nlohmann::json AasInvoker::invoke(const OperationRef &operation, const nlohmann::json &inputs)
    {
        const auto request = buildInvocation(declaration(operation), inputs, call_timeout_);
        const std::string url = elementUrl(operation) + "/invoke";
        const auto response = post_(url, request.dump(), call_timeout_ + std::chrono::seconds(30));
        if (!response.error.empty())
        {
            const std::string why = "POST " + url + ": " + response.error;
            if (response.sent)
                throw NoAnswerError(why);
            throw InvokeError(why);
        }
        auto parsed = nlohmann::json::parse(response.body, nullptr, false);
        if (!response.ok())
        {
            const std::string why = "POST " + url + ": HTTP " + std::to_string(response.status) + ": " +
                                    clipped(response.body, 600); // BaSyx names the DMP's status after its URI
            if (leavesOpen(response.status, response.body))
                throw NoAnswerError(why);
            throw InvokeError(why);
        }
        if (parsed.is_discarded())
            throw NoAnswerError("POST " + url + " answered what is not JSON");
        return readResult(parsed);
    }
}
