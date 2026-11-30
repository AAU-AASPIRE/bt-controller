#include "lua/sandbox.h"

#include "bt/bt_log.h"

#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <set>
#include <vector>

namespace lua_host
{
    namespace
    {
        /// Checks of the deadline: every this many VM instructions, as the DMP does.
        constexpr int kHookInstructions = 10000;
        /// Tables nested deeper than this are taken for a cycle.
        constexpr int kMaxDepth = 64;
        /// Integral doubles up to 2^53 are written as integers.
        constexpr double kMaxExactInteger = 9007199254740992.0;

        /// Shared by the allocator and the hook: the memory held and the running invocation's deadline.
        struct Guard
        {
            std::size_t used = 0;
            std::size_t limit = 0;
            bool armed = false;
            bool exceeded = false;
            std::chrono::steady_clock::time_point deadline;
        };

        void *allocate(void *ud, void *ptr, std::size_t osize, std::size_t nsize)
        {
            auto *guard = static_cast<Guard *>(ud);
            const std::size_t old = ptr ? osize : 0; // without a block, Lua 5.2 passes the object's type as osize
            if (nsize == 0)
            {
                guard->used -= old;
                std::free(ptr);
                return nullptr;
            }
            if (nsize > old && guard->used + (nsize - old) > guard->limit)
                return nullptr; // Lua raises "not enough memory"
            void *block = std::realloc(ptr, nsize);
            if (block != nullptr)
                guard->used = guard->used - old + nsize;
            return block;
        }

        Guard &guardOf(lua_State *L)
        {
            void *ud = nullptr;
            lua_getallocf(L, &ud);
            return *static_cast<Guard *>(ud);
        }

        void budgetHook(lua_State *L, lua_Debug *)
        {
            Guard &guard = guardOf(L);
            if (!guard.armed)
                return;
            if (!guard.exceeded && std::chrono::steady_clock::now() < guard.deadline)
                return;
            // From here on every instruction fails again, so a pcall in the script cannot swallow the budget.
            guard.exceeded = true;
            lua_sethook(L, budgetHook, LUA_MASKCOUNT, 1);
            luaL_error(L, "the script exceeded its time budget");
        }

        int luaPrint(lua_State *L)
        {
            std::string line;
            const int n = lua_gettop(L);
            for (int i = 1; i <= n; ++i)
            {
                std::size_t length = 0;
                const char *text = luaL_tolstring(L, i, &length);
                if (i > 1)
                    line += '\t';
                line.append(text, length);
                lua_pop(L, 1);
            }
            BT_LOG_DEBUG("lua: " << line);
            return 0;
        }

        int luaClock(lua_State *L)
        {
            lua_pushnumber(L, static_cast<lua_Number>(std::clock()) / CLOCKS_PER_SEC);
            return 1;
        }

        /// A number key or value as Lua 5.2 prints it ("%.14g": 2 for 2.0).
        std::string numberText(double value)
        {
            char buffer[32];
            std::snprintf(buffer, sizeof buffer, LUA_NUMBER_FMT, value);
            return buffer;
        }

        sol::object toLua(sol::state_view lua, const nlohmann::json &value)
        {
            switch (value.type())
            {
            case nlohmann::json::value_t::null:
            case nlohmann::json::value_t::discarded:
                return sol::make_object(lua, sol::lua_nil);
            case nlohmann::json::value_t::boolean:
                return sol::make_object(lua, value.get<bool>());
            case nlohmann::json::value_t::number_integer:
            case nlohmann::json::value_t::number_unsigned:
            case nlohmann::json::value_t::number_float:
                return sol::make_object(lua, value.get<double>());
            case nlohmann::json::value_t::string:
                return sol::make_object(lua, value.get_ref<const std::string &>());
            case nlohmann::json::value_t::array:
            {
                sol::table table = lua.create_table(static_cast<int>(value.size()), 0);
                for (std::size_t i = 0; i < value.size(); ++i)
                    table[i + 1] = toLua(lua, value[i]);
                return table;
            }
            case nlohmann::json::value_t::object:
            {
                sol::table table = lua.create_table(0, static_cast<int>(value.size()));
                for (const auto &[key, member] : value.items())
                    table[key] = toLua(lua, member);
                return table;
            }
            case nlohmann::json::value_t::binary:
                break;
            }
            throw LuaError("binary JSON values cannot reach a script");
        }

        nlohmann::json numberToJson(double value)
        {
            if (!std::isfinite(value))
                throw LuaError("a script returned " + numberText(value) + ", which JSON cannot hold");
            if (value == std::floor(value) && std::fabs(value) <= kMaxExactInteger)
                return static_cast<std::int64_t>(value);
            return value;
        }

        nlohmann::json toJson(const sol::object &value, int depth)
        {
            switch (value.get_type())
            {
            case sol::type::lua_nil:
            case sol::type::none:
                return nullptr;
            case sol::type::boolean:
                return value.as<bool>();
            case sol::type::number:
                return numberToJson(value.as<double>());
            case sol::type::string:
                return value.as<std::string>();
            case sol::type::table:
                break;
            default:
                throw LuaError(std::string("a script returned a ") + sol::type_name(value.lua_state(), value.get_type()) +
                               ", which JSON cannot hold");
            }
            if (depth > kMaxDepth)
                throw LuaError("a script returned tables nested deeper than " + std::to_string(kMaxDepth) + " (a cycle?)");

            const sol::table table = value.as<sol::table>();
            std::vector<std::pair<sol::object, sol::object>> entries;
            std::set<double> indices;
            bool all_indices = true;
            table.for_each([&](const sol::object &key, const sol::object &member)
                           {
                entries.emplace_back(key, member);
                if (key.get_type() == sol::type::number)
                {
                    const double k = key.as<double>();
                    if (k >= 1 && k == std::floor(k))
                        indices.insert(k);
                    else
                        all_indices = false;
                }
                else
                    all_indices = false; });

            if (!entries.empty() && all_indices && *indices.rbegin() == static_cast<double>(entries.size()))
            {
                nlohmann::json array = nlohmann::json::array();
                for (std::size_t i = 1; i <= entries.size(); ++i)
                    array.push_back(toJson(table.get<sol::object>(i), depth + 1));
                return array;
            }
            nlohmann::json object = nlohmann::json::object();
            for (const auto &[key, member] : entries)
            {
                std::string name;
                if (key.get_type() == sol::type::string)
                    name = key.as<std::string>();
                else if (key.get_type() == sol::type::number)
                    name = numberText(key.as<double>());
                else
                    throw LuaError(std::string("a script returned a table keyed by a ") +
                                   sol::type_name(key.lua_state(), key.get_type()));
                object[name] = toJson(member, depth + 1);
            }
            return object;
        }
    } // namespace

    struct Sandbox::State
    {
        Limits limits;
        Guard guard; // declared before the state: it outlives it
        sol::state lua;
        sol::table math, string, table;
        std::map<std::string, sol::environment> environments;

        explicit State(Limits l)
            : limits(l),
              guard{.used = 0, .limit = l.memory_bytes, .armed = false, .exceeded = false, .deadline = {}},
              lua(sol::default_at_panic, &allocate, &guard)
        {
            lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);
            lua_sethook(lua.lua_state(), budgetHook, LUA_MASKCOUNT, kHookInstructions);
        }

        sol::table copy(const char *library)
        {
            sol::table source = lua[library];
            sol::table out = lua.create_table();
            source.for_each([&](const sol::object &key, const sol::object &value)
                            { out[key] = value; });
            return out;
        }

        sol::environment environment()
        {
            sol::environment env(lua, sol::create);
            for (const char *name : {"assert", "error", "ipairs", "next", "pairs", "pcall", "select", "tonumber",
                                     "tostring", "type"})
                env[name] = lua[name];
            env["print"] = &luaPrint;
            env["math"] = copy("math");
            env["string"] = copy("string");
            env["table"] = copy("table");
            env["os"] = lua.create_table_with("clock", &luaClock);
            return env;
        }

        void arm()
        {
            guard.exceeded = false;
            guard.deadline = std::chrono::steady_clock::now() + limits.time;
            guard.armed = true;
        }

        void disarm()
        {
            guard.armed = false;
            if (guard.exceeded)
                lua_sethook(lua.lua_state(), budgetHook, LUA_MASKCOUNT, kHookInstructions);
        }

        [[noreturn]] void fail(const std::string &what, const sol::error &error)
        {
            const bool exceeded = guard.exceeded;
            disarm();
            if (exceeded)
                throw LuaError(what + ": the script exceeded its time budget of " +
                               std::to_string(limits.time.count()) + " ms");
            throw LuaError(what + ": " + error.what());
        }
    };

    Sandbox::Sandbox(Limits limits) : state_(std::make_unique<State>(limits)) {}

    Sandbox::~Sandbox() = default;

    std::size_t Sandbox::memoryInUse() const { return state_->guard.used; }

    void Sandbox::load(const std::string &script, const std::string &code)
    {
        State &s = *state_;
        sol::load_result chunk = s.lua.load(code, "=" + script, sol::load_mode::text);
        if (!chunk.valid())
        {
            sol::error error = chunk;
            throw LuaError(script + " does not load: " + error.what());
        }
        sol::protected_function main = chunk;
        sol::environment env = s.environment();
        sol::set_environment(env, main);

        s.arm();
        sol::protected_function_result ran = main();
        if (!ran.valid())
        {
            sol::error error = ran;
            s.fail(script, error);
        }
        s.disarm();
        s.environments[script] = env;
    }

    nlohmann::json Sandbox::call(const std::string &script, const std::string &function,
                                 std::initializer_list<nlohmann::json> args)
    {
        State &s = *state_;
        const auto found = s.environments.find(script);
        if (found == s.environments.end())
            throw LuaError(script + " is not loaded");
        sol::object target = found->second[function];
        if (target.get_type() != sol::type::function)
            throw LuaError(script + " defines no function " + function);

        std::vector<sol::object> arguments;
        arguments.reserve(args.size());
        for (const auto &arg : args)
            arguments.push_back(toLua(s.lua, arg));

        sol::protected_function fn = target;
        s.arm();
        sol::protected_function_result result = fn(sol::as_args(arguments));
        if (!result.valid())
        {
            sol::error error = result;
            s.fail(script + "." + function, error);
        }
        s.disarm();
        return result.return_count() > 0 ? toJson(result.get<sol::object>(0), 0) : nlohmann::json(nullptr);
    }
}
