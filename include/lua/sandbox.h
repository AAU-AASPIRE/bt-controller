#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>

/// The lab's Lua profile in the behaviour tree (plan D38): PUC Lua 5.2.4, the DMP's whitelist, and its budgets.
namespace lua_host
{
    /// A script that does not load, fails, exceeds its budget, or returns what cannot be converted.
    class LuaError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    struct Limits
    {
        /// Wall time per invocation, checked every 10000 instructions: the DMP's default (`dmp.camel-lua`).
        std::chrono::milliseconds time{2000};
        /// The most memory the state may hold.
        std::size_t memory_bytes = 32u * 1024u * 1024u;
    };

    /// A Lua state whose scripts each run in a fresh environment holding only the profile: the base functions
    /// assert, error, ipairs, next, pairs, pcall, select, tonumber, tostring, type and print (to the debug log),
    /// copies of math, string and table, and os.clock. No load, require, I/O, metatables, coroutines or debug.
    /// Scripts are source text; precompiled chunks are refused. Arguments and results cross as JSON, converted by the
    /// host: objects and arrays are tables (arrays from 1), null is nil; back, a table whose keys are exactly 1..n
    /// is an array, any other an object (an empty one an object), and an integral number an integer.
    class Sandbox
    {
    public:
        explicit Sandbox(Limits limits = {});
        ~Sandbox();
        Sandbox(const Sandbox &) = delete;
        Sandbox &operator=(const Sandbox &) = delete;

        /// Load `code` under `script` in an environment of its own and run its main chunk (its definitions).
        void load(const std::string &script, const std::string &code);

        /// Call the global `function` of a loaded script; its first result.
        nlohmann::json call(const std::string &script, const std::string &function,
                            std::initializer_list<nlohmann::json> args);

        /// The memory the state holds now.
        std::size_t memoryInUse() const;

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
