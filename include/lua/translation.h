#pragma once

#include "lua/sandbox.h"

#include <nlohmann/json.hpp>

#include <mutex>
#include <optional>
#include <string>

namespace lua_host
{
    /// What Reply names: an outcome of the capability's OneOf (ok) or a SkillError (not ok); either may be absent.
    struct Reply
    {
        bool ok = false;
        std::optional<std::string> outcome;
        std::optional<std::string> error;
    };

    /// A capability's Translation (plan D34): two pure Lua functions the host fills.
    ///   call(subjects, properties)           -> the realizing Operation's inputs, by idShort
    ///   reply(outputs, subjects, properties) -> {ok = true, outcome = ...} or {ok = false, error = ...}
    /// Each subject reaches the scripts as {id, value, state}: its bound IRI or reference, the value-only form of the
    /// element it is bound to, its state variables by meaning. Whether the inputs cover the Operation's and the names
    /// are declared is the compiler's check (D34); the host checks the shapes.
    class Translation
    {
    public:
        Translation(const std::string &call_script, const std::string &reply_script, Limits limits = {});

        nlohmann::json call(const nlohmann::json &subjects, const nlohmann::json &properties);
        Reply reply(const nlohmann::json &outputs, const nlohmann::json &subjects, const nlohmann::json &properties);

    private:
        std::mutex mutex_; // one Lua state: a halted call may still be in it when the next starts
        Sandbox sandbox_;
    };
}
