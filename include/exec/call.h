#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

/// A capability's SkillInvocation (plan D40, aas-model's docs/execution-model.md section 9): what the tree sends the realizing
/// Operation and how it reads the answer, as data (no script). This is the evaluator; the Python reference of the
/// same semantics is aas-model's tests/call_reference.py.
namespace exec
{
    /// What the evaluator needs of a capability, read from its AAS once (capability.cpp: resolveCapability).
    struct CallModel
    {
        nlohmann::json call;     // the SkillInvocation SMC as the AAS holds it (null: none)
        nlohmann::json end;      // the capability's EffectSet/End SMC (null: none)
        /// The value-only form of each AAS element an operand references, by the reference's keys (keys.dump()).
        nlohmann::json elements = nlohmann::json::object();
        std::map<long long, std::string> errors; // the skill's SkillErrors: code -> idShort
    };

    /// An operand the state or the answer does not give: the call cannot be made (or the outcome not decided).
    struct UnknownOperand : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    /// What SkillInvocation says of the Operation's answer: whether the call succeeded, and with which SkillError if it did not.
    struct CallReply
    {
        bool ok = false;
        std::optional<std::string> error;
    };

    /// The inputs to send, by the Operation's idShorts. `subjects` as the cycle reads them, in the order of the
    /// capability's Subjects: [{"id": IRI, "value": the bound element's value (absent: none), "state": {meaning: value}}].
    /// `planned`: the values the plan gives inputs by idShort, sent as given in place of their operands (what the planner
    /// resolved and the tree cannot, as a coordinate's absolute position; an output handed on through the blackboard).
    /// Throws UnknownOperand (a Fluent the state does not give) or std::runtime_error (a malformed SkillInvocation).
    nlohmann::json callInputs(const CallModel &model, const nlohmann::json &subjects,
                              const nlohmann::json &planned = nlohmann::json::object());

    /// Whether the call succeeded: ErrorCode (nonzero fails, with the SkillError of that code if there is one), then
    /// Success (the output must equal its Value); with neither the call succeeded when the Operation completed.
    CallReply callReply(const CallModel &model, const nlohmann::json &outputs);

    /// The outcome of the End effects' OneOf that happened, decided on the state after the action: `subjects`' state
    /// with the End effects that assign applied (where their operand can be evaluated); exactly one Outcome's Condition
    /// must hold. nullopt where the End effects hold no OneOf. Throws std::runtime_error when none or several hold.
    std::optional<std::string> callOutcome(const CallModel &model, const nlohmann::json &outputs,
                                           const nlohmann::json &subjects);

    /// A Formula's text (5.5) over arguments $0, $1, ...: numbers, pi, + - * /, parentheses, min(...), max(...),
    /// sqrt(...).
    double evaluateFormula(const std::string &text, const std::vector<double> &arguments);
}
