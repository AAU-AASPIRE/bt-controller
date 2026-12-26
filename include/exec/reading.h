#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

/// The capabilities and Knowledge of a line's AASs, as the controller compiles a graph's leaves from them (plan 4.14
/// step 7): the part of aaspire-tools' `modplan.execution.read` the compilation needs, read the same way and named the
/// same way (a capability by its idShort path from its submodel's idShort, a term by its own). What it does not need
/// (findings, goals, dynamics, quantifiers) is not read: a quantifier or When is read as `Other`, which the compilation
/// refuses.
namespace exec::reading
{
    /// AAS environments merged: the shells, the submodels in the order given, and who holds each submodel.
    class Environment
    {
    public:
        Environment() = default;
        /// From AAS environments ({assetAdministrationShells, submodels}), in order; a submodel given twice is the first.
        static Environment fromEnvironments(const nlohmann::json &environments);
        /// From the shells and the submodels of a server's listing.
        Environment(std::vector<nlohmann::json> shells, std::vector<nlohmann::json> submodels);

        const std::vector<nlohmann::json> &shells() const { return shells_; }
        const std::vector<nlohmann::json> &submodels() const { return submodels_; }
        const nlohmann::json *shell(const std::string &id) const;
        const nlohmann::json *submodel(const std::string &id) const;
        /// The submodels of the AAS `aas`, in the order its shell references them.
        std::vector<const nlohmann::json *> submodelsOf(const std::string &aas) const;
        /// The first AAS that references the submodel; "" if none does.
        std::string owner(const std::string &submodel_id) const;
        const std::vector<std::string> &owners(const std::string &submodel_id) const;
        /// The element `<submodel id>#<idShortPath>`; nullptr if there is none.
        const nlohmann::json *elementAt(const std::string &identity) const;
        /// The environment of only these AASs (and their submodels).
        Environment only(const std::set<std::string> &aas) const;

    private:
        std::vector<nlohmann::json> shells_;
        std::vector<nlohmann::json> submodels_;
        std::map<std::string, size_t> shell_index_, submodel_index_;
        std::map<std::string, std::vector<std::string>> owners_;
        void index();
    };

    struct Operand
    {
        enum class Kind
        {
            None,
            Literal,   // type: number, boolean, iri or string; value: a double, bool or string
            Subject,   // index: the capability's subject, or a quantifier's variable (isVariable)
            Element,   // identity: what the store calls it (an AAS's id, or <submodel id>#<path>)
            Parameter, // target: the Operation's variable as a SkillInvocation input names it; output: an output variable
            Fluent,    // property, index (-1: unresolved)
            Formula,   // text, with $0, $1, … for what `arguments` read (each a Fluent, an Element, a Parameter or a requirement Subject)
        };
        Kind kind = Kind::None;
        std::string type;
        nlohmann::json value;
        int index = -1;
        std::string identity;
        std::string target;
        std::string variable;
        bool output = false;
        std::string property;
        std::string text;
        std::vector<Operand> arguments;
    };

    /// The number of a quantifier's variable where a subject's would be: the n-th of its capability is -2 - n (-1: unresolved).
    inline bool isVariable(int index) { return index <= -2; }

    struct Term
    {
        enum class Kind
        {
            And,
            Or,
            Not,
            Condition, // property and subject: its Fluent's; op; operand
            Effect,
            OneOf,
            Exists, // subject: the variable its body is about; terms: the body
            Other,  // ForAll, When: not compiled
        };
        struct Outcome
        {
            std::string id;      // the Outcome's idShort: what the call answers
            std::string meaning; // its supplemental semanticId: what a guarded edge names
            std::vector<Term> effects;
            bool expected = false; // the one that normally happens: its qualifier ExpectedOutcome (spec 5.6, D77 (3))
        };
        Kind kind = Kind::Other;
        std::string path;
        std::vector<Term> terms; // And, Or; Not: one
        std::string property;
        int subject = -1;
        std::string op;
        Operand operand;
        std::vector<Outcome> outcomes;
    };

    struct Subject
    {
        enum class Kind
        {
            Fixed,       // target: the identity it names
            Runtime,     // target: what it stands for (a type)
            Requirement, // target: the requirement's meaning
        };
        Kind kind = Kind::Runtime;
        std::string name;
        std::string target;
    };

    struct CallInput
    {
        std::string variable; // the Operation variable's idShort
        std::string target;   // its idShort path from its submodel's idShort
        Operand operand;
    };

    /// What the learner wrote of a capability's Duration on its resource (spec 17.11, D65): the resource AAS's
    /// LearnedVariables entry (in its Variables) whose Duration reference names this capability's Duration.
    struct LearnedDuration
    {
        long count = 0;
        std::string residual = "Duration"; // Duration (a Value), Difference or Ratio (a Formula's)
        double p50 = 0;
        std::optional<double> p95;          // from enough runs on (modlearn's MIN_TAILS)
        std::string fitted_to;              // a Formula's signature when fitted
        std::map<std::string, double> parameters; // by the replaced element's key values joined with '/'
    };

    inline constexpr const char *VARIABLES = "https://smartproductionlab.aau.dk/submodels/Variables/1/0";
    inline constexpr const char *LEARNED_VARIABLES = "https://smartproductionlab.aau.dk/variables/LearnedVariables/1/0";

    /// A Formula's signature (spec 17.11): its Text, then per Argument `<first's key values>/… -> <second's>/…`, a line each.
    std::string formulaSignature(const nlohmann::json &formula);

    struct Capability
    {
        std::string aas;
        std::string path;      // the container's idShort path from its submodel's idShort
        std::string meaning;   // the Capability's supplemental semanticId
        std::vector<Subject> subjects;
        std::vector<Term> pre, start, invariant, post, end;
        bool has_call = false;
        std::vector<CallInput> inputs;
        std::optional<double> duration; // its Duration's nominal Value, seconds
        std::optional<nlohmann::json> duration_formula; // its Duration's Formula (Text and Arguments), the scheduler's to evaluate
        std::string duration_signature;                  // that Formula's signature
        std::optional<LearnedDuration> learned;          // what was learned of it, where anything was
    };

    /// How a derived variable follows from others (spec 7.2): it is true, or its value is subject 1, exactly when `holds`
    /// does. Subject 0 is the variable's own.
    struct Derivation
    {
        std::vector<Subject> subjects;
        std::vector<Term> holds;

        /// Whether the variable's value is a reference: subject 1 stands for it (a carrier's Location, a kind of place).
        bool ofReference() const { return subjects.size() > 1 && subjects[1].kind == Subject::Kind::Runtime; }
    };

    struct Knowledge
    {
        std::string aas;
        std::string path;
        std::optional<std::string> subject; // none: the type's unit
        std::string property;
        std::string value_type;
        std::optional<nlohmann::json> initial; // a double, bool or string
        std::string kind;                      // observed (one mapping), derived (it or the vocabulary says so), asserted
        std::optional<Derivation> derivation;
    };

    struct Reading
    {
        std::vector<Capability> capabilities;
        std::vector<Knowledge> knowledge;
    };

    inline constexpr const char *LAB = "https://smartproductionlab.aau.dk/semantics/";

    /// Whether a capability of this meaning is a claim, a release or a PackML command: a command to the device itself, not work
    /// it does for a unit.
    bool ofModule(const std::string &meaning);

    /// The capabilities and Knowledge of the environment; `derived`: the properties the vocabulary derives (lab:derived).
    Reading read(const Environment &environment, const std::set<std::string> &derived);

    /// An element's children (a collection's or list's value), the submodel's elements for a submodel.
    const nlohmann::json &children(const nlohmann::json &element);
    std::string semanticId(const nlohmann::json &element);
    std::vector<std::string> supplemental(const nlohmann::json &element);
    /// The parts of an idShortPath (`Steps[0].Value` -> Steps, 0, Value).
    std::vector<std::string> pathParts(const std::string &path);
}
