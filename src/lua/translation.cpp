#include "lua/translation.h"

namespace lua_host
{
    Translation::Translation(const std::string &call_script, const std::string &reply_script, Limits limits)
        : sandbox_(limits)
    {
        sandbox_.load("Call", call_script);
        sandbox_.load("Reply", reply_script);
    }

    nlohmann::json Translation::call(const nlohmann::json &subjects, const nlohmann::json &properties)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json inputs = sandbox_.call("Call", "call", {subjects, properties});
        if (!inputs.is_object())
            throw LuaError("Call.call must return a table of the Operation's inputs, not " + inputs.dump());
        return inputs;
    }

    Reply Translation::reply(const nlohmann::json &outputs, const nlohmann::json &subjects,
                             const nlohmann::json &properties)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const nlohmann::json answer = sandbox_.call("Reply", "reply", {outputs, subjects, properties});
        if (!answer.is_object() || !answer.contains("ok") || !answer["ok"].is_boolean())
            throw LuaError("Reply.reply must return {ok = true|false, ...}, not " + answer.dump());

        Reply reply;
        reply.ok = answer["ok"].get<bool>();
        for (const auto &[key, value] : answer.items())
        {
            if (key == "ok")
                continue;
            if ((key != "outcome" && key != "error") || !value.is_string())
                throw LuaError("Reply.reply returned " + answer.dump() + ": only a string outcome or error may stand beside ok");
            (key == "outcome" ? reply.outcome : reply.error) = value.get<std::string>();
        }
        if (reply.ok && reply.error)
            throw LuaError("Reply.reply returned " + answer.dump() + ": a successful reply names no error");
        if (!reply.ok && reply.outcome)
            throw LuaError("Reply.reply returned " + answer.dump() + ": a failed reply names no outcome");
        return reply;
    }
}
