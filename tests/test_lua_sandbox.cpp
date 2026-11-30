// The lab's Lua profile in the behaviour tree (plan D38): what a script can reach, how values cross, and the
// budgets. The whitelist and the limits are the DMP's (aas-camel-dmp, dmp.camel-lua) and the aas-model test harness's.

#include <gtest/gtest.h>

#include "lua/sandbox.h"

using lua_host::LuaError;
using lua_host::Sandbox;
using nlohmann::json;

namespace
{
    json run(const std::string &body, json arg = nullptr, lua_host::Limits limits = {})
    {
        Sandbox sandbox(limits);
        sandbox.load("Test", "function f(x)\n" + body + "\nend");
        return sandbox.call("Test", "f", {arg});
    }
}

TEST(LuaSandbox, OffersOnlyTheProfile)
{
    const json kinds = run(R"(
        return { assert = type(assert), error = type(error), ipairs = type(ipairs), next = type(next),
                 pairs = type(pairs), pcall = type(pcall), select = type(select), tonumber = type(tonumber),
                 tostring = type(tostring), type = type(type), print = type(print), math = type(math),
                 string = type(string), table = type(table), clock = type(os.clock),
                 load = type(load), loadstring = type(loadstring), dofile = type(dofile), require = type(require),
                 io = type(io), execute = type(os.execute), getenv = type(os.getenv), debug = type(debug),
                 coroutine = type(coroutine), setmetatable = type(setmetatable), getmetatable = type(getmetatable),
                 rawset = type(rawset), collectgarbage = type(collectgarbage), G = type(_G), package = type(package) })");
    for (const char *name : {"assert", "error", "ipairs", "next", "pairs", "pcall", "select", "tonumber", "tostring",
                             "type", "print", "clock"})
        EXPECT_EQ(kinds[name], "function") << name;
    for (const char *name : {"math", "string", "table"})
        EXPECT_EQ(kinds[name], "table") << name;
    for (const char *name : {"load", "loadstring", "dofile", "require", "io", "execute", "getenv", "debug", "coroutine",
                             "setmetatable", "getmetatable", "rawset", "collectgarbage", "G", "package"})
        EXPECT_EQ(kinds[name], "nil") << name;
}

TEST(LuaSandbox, ScriptsShareNoGlobalsAndNoLibraries)
{
    Sandbox sandbox;
    sandbox.load("A", "leaked = 1\nstring.upper = nil\nfunction f() return leaked end");
    sandbox.load("B", "function f() return { leaked = leaked, upper = type(string.upper) } end");
    EXPECT_EQ(sandbox.call("A", "f", {}), 1);
    EXPECT_EQ(sandbox.call("B", "f", {}), (json{{"upper", "function"}}));
}

TEST(LuaSandbox, PrintsNumbersAsLua52)
{
    // 5.3 and later would print 2.0; LuaJ, the DMP's host, prints 2 as this does.
    EXPECT_EQ(run("return { tostring(2.0), tostring(0.1), tostring(1e15), tostring(-0.5), 7 / 2 .. '' }"),
              (json{"2", "0.1", "1e+15", "-0.5", "3.5"}));
}

TEST(LuaSandbox, ConvertsJsonBothWays)
{
    const json value = {{"id", "urn:uuid:1"}, {"value", {{"min", 1.9}, {"max", 2.1}}},
                        {"list", {1, 2.5, "x", true}}, {"nested", {{"a", {{"b", json::array({3})}}}}}};
    EXPECT_EQ(run("return x", value), value);
    EXPECT_EQ(run("return x", json::object()), json::object());
    EXPECT_EQ(run("return x", json::array()), json::object()); // an empty table is an object
}

TEST(LuaSandbox, IntegralNumbersComeBackAsIntegers)
{
    const json out = run("return { a = 2.0, b = 2.5, c = 2^53, d = -3 }");
    EXPECT_TRUE(out["a"].is_number_integer());
    EXPECT_TRUE(out["b"].is_number_float());
    EXPECT_EQ(out["c"], 9007199254740992LL);
    EXPECT_EQ(out["d"], -3);
}

TEST(LuaSandbox, NullIsNilAndSparseTablesAreObjects)
{
    EXPECT_EQ(run("return { present = x.a == nil, n = x.n }", {{"a", nullptr}, {"n", 1}}),
              (json{{"present", true}, {"n", 1}}));
    EXPECT_EQ(run("return { [1] = 'a', [3] = 'c' }"), (json{{"1", "a"}, {"3", "c"}}));
    EXPECT_EQ(run("return { [1] = 'a', name = 'b' }"), (json{{"1", "a"}, {"name", "b"}}));
}

TEST(LuaSandbox, RefusesWhatJsonCannotHold)
{
    EXPECT_THROW(run("return { f = function() end }"), LuaError);
    EXPECT_THROW(run("return 1 / 0"), LuaError);
    EXPECT_THROW(run("local t = {} t.self = t return t"), LuaError);
}

TEST(LuaSandbox, AScriptErrorCarriesItsMessage)
{
    try
    {
        run(R"(error("the shuttle serves no unit"))");
        FAIL() << "no error";
    }
    catch (const LuaError &e)
    {
        EXPECT_NE(std::string(e.what()).find("the shuttle serves no unit"), std::string::npos) << e.what();
    }
}

TEST(LuaSandbox, RefusesPrecompiledChunksAndBadSource)
{
    Sandbox sandbox;
    EXPECT_THROW(sandbox.load("Bytecode", std::string("\x1bLua\x52\x00", 6)), LuaError);
    EXPECT_THROW(sandbox.load("Broken", "function call("), LuaError);
    EXPECT_THROW(sandbox.call("Missing", "call", {}), LuaError);
    sandbox.load("NoCall", "x = 1");
    EXPECT_THROW(sandbox.call("NoCall", "call", {}), LuaError);
}

TEST(LuaSandbox, StopsAScriptPastItsTimeBudget)
{
    lua_host::Limits limits;
    limits.time = std::chrono::milliseconds(50);
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(run("while true do end", nullptr, limits), LuaError);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(2));
}

TEST(LuaSandbox, APcallCannotSwallowTheBudget)
{
    lua_host::Limits limits;
    limits.time = std::chrono::milliseconds(50);
    EXPECT_THROW(run("while true do pcall(function() while true do end end) end", nullptr, limits), LuaError);
}

TEST(LuaSandbox, RunsAgainAfterABudgetWasExceeded)
{
    lua_host::Limits limits;
    limits.time = std::chrono::milliseconds(50);
    Sandbox sandbox(limits);
    sandbox.load("Test", "function spin() while true do end end\nfunction one() return 1 end");
    EXPECT_THROW(sandbox.call("Test", "spin", {}), LuaError);
    EXPECT_EQ(sandbox.call("Test", "one", {}), 1);
}

TEST(LuaSandbox, StopsAScriptPastItsMemory)
{
    lua_host::Limits limits;
    limits.memory_bytes = 1024 * 1024;
    EXPECT_THROW(run("local t = {} for i = 1, 1e7 do t[i] = i end return #t", nullptr, limits), LuaError);
    EXPECT_THROW(run("return #string.rep('x', 4 * 1024 * 1024)", nullptr, limits), LuaError);
}
