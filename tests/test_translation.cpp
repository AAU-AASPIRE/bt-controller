// The capabilities' Translations (plan D34) as the behaviour tree runs them: the scripts are aas-model's
// (src/aas_model/resource_template, the Filling module's in examples/aas), the expectations its
// tests/test_translation.py's, so both hosts agree on them until the shared vectors (group F) exist.

#include <gtest/gtest.h>

#include "lua/translation.h"

using lua_host::LuaError;
using lua_host::Translation;
using nlohmann::json;

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string UNIT = "urn:uuid:7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";
    const std::string UUID = UNIT.substr(9);

    const std::string UNIT_UUID = R"(local function unit_uuid(subject)
  local uuid = string.match(subject.id, "^urn:uuid:(.+)$")
  if uuid == nil then error("not a unit IRI: " .. tostring(subject.id)) end
  return uuid
end
)";
    const std::string LAB_PREFIX = "local LAB = \"" + LAB + "\"\n";

    const std::string FILLING_CALL = R"(function call(subjects, properties)
  return { Volume = subjects[3].value }
end
)";
    const std::string FILLING_REPLY = R"(local ERRORS = { [1] = "NoContainer", [2] = "AxisFault", [3] = "PumpFault", [4] = "ScaleUnstable" }
function reply(outputs, subjects, properties)
  if outputs.ErrorID ~= 0 then return { ok = false, error = ERRORS[outputs.ErrorID] } end
  local required = subjects[4].value
  if outputs.Weight >= required.min and outputs.Weight <= required.max then
    return { ok = true, outcome = "InTolerance" }
  end
  return { ok = true, outcome = "OutOfTolerance" }
end
)";
    const std::string DISPENSING_CALL = UNIT_UUID + R"(function call(subjects, properties)
  return { Uuid = unit_uuid(subjects[2]), Volume = subjects[3].value }
end
)";
    const std::string COMMAND_FOR_UNIT_1 = UNIT_UUID + R"(function call(subjects, properties)
  return { Uuid = unit_uuid(subjects[2]) }
end
)";
    const std::string COMMAND_STATE_REPLY = R"(function reply(outputs, subjects, properties)
  return { ok = outputs.State == "SUCCESS" }
end
)";
    const std::string MOVE_TO_PLACE_CALL = LAB_PREFIX + UNIT_UUID + R"(function call(subjects, properties)
  local shuttle, place = subjects[1], subjects[2]
  local unit = shuttle.state[LAB .. "OccupiedBy"]
  if unit == nil then error("the shuttle serves no unit") end
  return {
    Uuid = unit_uuid({ id = unit }), ProductID = unit,
    X = place.state[LAB .. "AbsoluteX"], Y = place.state[LAB .. "AbsoluteY"], Theta = 0.0,
  }
end
)";
    const std::string NO_INPUTS_CALL = "function call(subjects, properties)\n  return {}\nend\n";
    const std::string COMPLETED_REPLY = "function reply(outputs, subjects, properties)\n  return { ok = true }\nend\n";

    /// A subject as the tree hands it over: its id, the value of what it is bound to, its state.
    json subject(const std::string &id, json value = nullptr, json state = json::object())
    {
        json s = {{"id", id}, {"state", state}};
        if (!value.is_null())
            s["value"] = value;
        return s;
    }

    /// Filling's subjects: the module, the unit, and the unit's product's FillVolume and FillWeight requirements.
    json fillingSubjects()
    {
        return json::array({subject("https://smartproductionlab.aau.dk/aas/FillingModule"), subject(UNIT),
                            subject(LAB + "FillVolume", 2.0), subject(LAB + "FillWeight", {{"min", 1.9}, {"max", 2.1}})});
    }
}

TEST(Translation, FillingSendsTheRequiredVolume)
{
    Translation filling(FILLING_CALL, FILLING_REPLY);
    EXPECT_EQ(filling.call(fillingSubjects(), json::object()), (json{{"Volume", 2.0}}));
}

TEST(Translation, FillingClassifiesTheWeightAgainstTheRequirement)
{
    Translation filling(FILLING_CALL, FILLING_REPLY);
    const json subjects = fillingSubjects();
    const auto outcome = [&](json outputs)
    { return filling.reply(outputs, subjects, json::object()); };

    auto in = outcome({{"ErrorID", 0}, {"Weight", 1.95}});
    EXPECT_TRUE(in.ok);
    EXPECT_EQ(in.outcome, "InTolerance");
    EXPECT_EQ(outcome({{"ErrorID", 0}, {"Weight", 2.3}}).outcome, "OutOfTolerance");
    EXPECT_EQ(outcome({{"ErrorID", 0}, {"Weight", 1.0}}).outcome, "OutOfTolerance");
    auto fault = outcome({{"ErrorID", 3}, {"Weight", 0.0}});
    EXPECT_FALSE(fault.ok);
    EXPECT_EQ(fault.error, "PumpFault");
    EXPECT_FALSE(fault.outcome);
}

TEST(Translation, AStationCommandCarriesTheUnitsUuid)
{
    const json subjects = json::array({subject("https://smartproductionlab.aau.dk/aas/DispensingStation"),
                                       subject(UNIT), subject(LAB + "FillVolume", 2.0)});
    EXPECT_EQ(Translation(COMMAND_FOR_UNIT_1, COMMAND_STATE_REPLY).call(subjects, json::object()),
              (json{{"Uuid", UUID}}));
    EXPECT_EQ(Translation(DISPENSING_CALL, COMMAND_STATE_REPLY).call(subjects, json::object()),
              (json{{"Uuid", UUID}, {"Volume", 2.0}}));

    Translation occupying(COMMAND_FOR_UNIT_1, COMMAND_STATE_REPLY);
    EXPECT_TRUE(occupying.reply({{"State", "SUCCESS"}, {"Uuid", UUID}}, subjects, json::object()).ok);
    EXPECT_FALSE(occupying.reply({{"State", "FAILURE"}, {"Uuid", UUID}}, subjects, json::object()).ok);
}

TEST(Translation, AMoveGoesToThePlacesPoseForTheUnitTheShuttleServes)
{
    Translation move(MOVE_TO_PLACE_CALL, COMMAND_STATE_REPLY);
    json subjects = json::array({subject("https://smartproductionlab.aau.dk/aas/PlanarShuttle1", nullptr,
                                         {{LAB + "OccupiedBy", UNIT}}),
                                 subject("https://smartproductionlab.aau.dk/aas/FillingModule#TransferPoint", nullptr,
                                         {{LAB + "AbsoluteX", 240.0}, {LAB + "AbsoluteY", 660.0}})});
    EXPECT_EQ(move.call(subjects, json::object()),
              (json{{"Uuid", UUID}, {"ProductID", UNIT}, {"X", 240}, {"Y", 660}, {"Theta", 0}}));

    subjects[0]["state"].erase(LAB + "OccupiedBy");
    try
    {
        move.call(subjects, json::object());
        FAIL() << "an idle shuttle was moved";
    }
    catch (const LuaError &e)
    {
        EXPECT_NE(std::string(e.what()).find("serves no unit"), std::string::npos) << e.what();
    }
}

TEST(Translation, ASkillWithoutInputsSendsAnEmptyObject)
{
    Translation occupy(NO_INPUTS_CALL, COMPLETED_REPLY);
    EXPECT_EQ(occupy.call(json::array(), json::object()), json::object());
    EXPECT_TRUE(occupy.reply(json::object(), json::array(), json::object()).ok);
}

TEST(Translation, RefusesRepliesAndCallsOfTheWrongShape)
{
    const auto reply = [](const std::string &body)
    { return Translation(NO_INPUTS_CALL, "function reply() return " + body + " end").reply({}, {}, {}); };
    EXPECT_THROW(reply("{ ok = 'yes' }"), LuaError);
    EXPECT_THROW(reply("{ outcome = 'InTolerance' }"), LuaError);
    EXPECT_THROW(reply("{ ok = true, error = 'PumpFault' }"), LuaError);
    EXPECT_THROW(reply("{ ok = false, outcome = 'InTolerance' }"), LuaError);
    EXPECT_THROW(reply("{ ok = true, outcome = 3 }"), LuaError);
    EXPECT_THROW(reply("{ ok = true, note = 'x' }"), LuaError);
    EXPECT_THROW(Translation("function call() return 2 end", COMPLETED_REPLY).call({}, {}), LuaError);
    EXPECT_THROW(Translation("function call() return { 1, 2 } end", COMPLETED_REPLY).call({}, {}), LuaError);
}
