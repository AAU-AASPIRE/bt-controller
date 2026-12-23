#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

/// Calling a skill's Operation through the AAS API (plan D2, D27): the DMP answers it on the device's behalf.
namespace exec
{
    /// The Operation a capability is realized by: its submodel's id and the idShort path within it
    /// ("Filling/Start/Start", or with dots).
    struct OperationRef
    {
        std::string submodel_id;
        std::string id_short_path;
    };

    /// An idShort path as the AAS API writes it (IDTA-01002 `IdShortPath`, `PathItem`): idShorts joined by "." and an
    /// item of a SubmodelElementList as "[n]". From "/" or "." separated parts, a part of digits being a list item:
    /// "Steps/0/Value" -> "Steps[0].Value". This is also the path of an element's identity, <submodel id>#<idShortPath>,
    /// as the state store and the journal name it (aas-model's execution model, section 13).
    std::string idShortPath(const std::string &path);

    /// The call did not reach the Operation, was refused, or answered what cannot be read.
    class InvokeError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    /// Invokes an Operation with inputs by idShort and answers its outputs by idShort. Blocks until the answer.
    class Invoker
    {
    public:
        virtual ~Invoker() = default;
        virtual nlohmann::json invoke(const OperationRef &operation, const nlohmann::json &inputs) = 0;
    };

    /// The invocation request for `inputs` (what a SkillInvocation script returned) to the Operation declared by `operation`
    /// (its AAS JSON): each input becomes its variable typed as declared, in inputArguments or inoutputArguments.
    /// A key that is not an input of the Operation, or a reference ({reference = ...}) in a slot without the
    /// qualifier AcceptsReference, is an InvokeError.
    nlohmann::json buildInvocation(const nlohmann::json &operation, const nlohmann::json &inputs,
                                   std::chrono::seconds client_timeout);

    /// The outputs (outputArguments and inoutputArguments) by idShort, typed by their valueType: numbers,
    /// booleans and strings. An unsuccessful result is an InvokeError carrying its messages.
    nlohmann::json readResult(const nlohmann::json &result);

    /// Invokes through an AAS repository (BaSyx): reads each Operation's declaration once, then
    /// POST /submodels/<b64 id>/submodel-elements/<dot.path>/invoke. Safe to call from several threads.
    class AasInvoker : public Invoker
    {
    public:
        /// `call_timeout`: how long a call may take; the DMP holds a delegated one up to 15 min.
        explicit AasInvoker(std::string aas_server_url,
                            std::chrono::seconds call_timeout = std::chrono::seconds(16 * 60));

        nlohmann::json invoke(const OperationRef &operation, const nlohmann::json &inputs) override;

    private:
        std::string base_url_;
        std::chrono::seconds call_timeout_;
        std::mutex mutex_;
        std::map<std::string, nlohmann::json> declarations_;

        std::string elementUrl(const OperationRef &operation) const;
        nlohmann::json declaration(const OperationRef &operation);
    };
}
