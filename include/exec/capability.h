#pragma once

#include "exec/call.h"
#include "exec/call_cycle.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

/// What a capability the tree runs needs from its resource's AAS (plan D34, D40): the SkillInvocation, the Operation of the
/// skill it is realized by, the outcomes of its OneOf, the errors of the skill, and its Subjects. Read from the AAS
/// once when the tree is built, so the Process AAS holds only the tree.
namespace exec
{
    struct ResolvedCapability
    {
        std::string container;                         // its idShort path, for messages
        std::string call_hash;                         // sha256 of the SkillInvocation element's JSON (callHash)
        std::shared_ptr<const CallModel> call;         // the SkillInvocation, the End terms, the elements they reference, the errors
        OperationRef operation;
        std::set<std::string> outcomes;                // empty: its End effects hold no OneOf
        std::map<long long, std::string> errors;       // the skill's SkillErrors: code -> idShort
        std::vector<nlohmann::json> subjects;          // its Subjects' references, in order
    };

    /// The hash the planner writes into the tree for a SkillInvocation it checked: sha256 of the SkillInvocation element's JSON dump.
    std::string callHash(const nlohmann::json &call);

    /// A subject of a capability: its name in the SubjectSet beside the PropertySet (D75), or none where the capability has its
    /// subjects in its relations' Subjects, named by index; the ReferenceElement, and the element its display name is on.
    struct CapabilitySubject
    {
        std::string name;
        const nlohmann::json *reference;
        const nlohmann::json *labelled;
    };
    /// The capability's subjects in order, pointing into `container`.
    std::vector<CapabilitySubject> capabilitySubjects(const nlohmann::json &container);

    /// `element` with every reference to a subject of `container`'s SubjectSet by name written as one to
    /// CapabilityRelations/Subjects/<index>, as the evaluation of a SkillInvocation and the End terms takes it.
    nlohmann::json bySubjectIndex(const nlohmann::json &container, nlohmann::json element);

    /// A submodel by its id.
    using SubmodelSource = std::function<nlohmann::json(const std::string &submodel_id)>;

    /// The element a ModelReference's keys name (the first key a Submodel); std::runtime_error when there is none.
    nlohmann::json resolveElement(const SubmodelSource &submodels, const nlohmann::json &keys);

    /// The element's value-only form: a Property's typed value, a Range as {min, max}, a collection as an object of
    /// its members, a list as an array, a ReferenceElement as its reference.
    nlohmann::json valueOnly(const nlohmann::json &element);

    /// Resolve the capability a ModelReference's keys name (its container, or the Capability inside it).
    ResolvedCapability resolveCapability(const SubmodelSource &submodels, const nlohmann::json &keys);

    class CapabilityResolver
    {
    public:
        virtual ~CapabilityResolver() = default;
        virtual std::shared_ptr<const ResolvedCapability> capability(const nlohmann::json &keys) = 0;
        /// The value-only form of the element the keys name (a subject bound to an element, D19).
        virtual nlohmann::json elementValue(const nlohmann::json &keys) = 0;
    };

    /// Reads submodels from an AAS repository, each once, and resolves capabilities from them, each once.
    class AasCapabilityResolver : public CapabilityResolver
    {
    public:
        explicit AasCapabilityResolver(std::string aas_server_url);
        std::shared_ptr<const ResolvedCapability> capability(const nlohmann::json &keys) override;
        nlohmann::json elementValue(const nlohmann::json &keys) override;
        /// Forget what was read (a new run reads the AAS again).
        void clear();
        /// Take submodels read already, instead of reading them again.
        void keep(const std::vector<nlohmann::json> &submodels);

    private:
        std::string base_url_;
        std::mutex mutex_;
        std::map<std::string, nlohmann::json> submodels_;
        std::map<std::string, std::shared_ptr<const ResolvedCapability>> capabilities_;
        nlohmann::json submodel(const std::string &id);
    };
}
