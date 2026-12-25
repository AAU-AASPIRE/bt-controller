#pragma once

#include "http.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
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

    /// The call was sent and nothing says how it ended: no answer in time, a connection lost, or a resource the DMP got
    /// no answer from. Whether the Operation ran is not known.
    class NoAnswerError : public InvokeError
    {
    public:
        using InvokeError::InvokeError;
    };

    /// Whether an HTTP error leaves open what the Operation did: every error but a refusal, a 4xx (not 408, a timeout) or
    /// a 503. BaSyx answers 424 to every delegated call that failed and names the DMP's own status in the text, which
    /// then decides: 500 and 503, nothing was sent to the resource; 502, it answered, with an error; 504, not known.
    bool leavesOpen(long status, const std::string &body);

    /// The text's first `size` bytes at most, no character of it cut in two: what is not UTF-8 cannot be told on.
    std::string clipped(const std::string &text, std::size_t size);

    /// Invokes an Operation with inputs by idShort and answers its outputs by idShort. Blocks until the answer.
    /// Throws NoAnswerError where the Operation may have run, an InvokeError where it did not or said that it failed.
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

    /// Invokes through an AAS repository (BaSyx): reads each Operation's declaration once a run (`forget`), then
    /// POST /submodels/<b64 id>/submodel-elements/<dot.path>/invoke. Safe to call from several threads.
    class AasInvoker : public Invoker
    {
    public:
        /// Sends an invocation and waits for its answer: over HTTP, or to a simulated line (backends/simulated_line.h).
        using Post = std::function<http::Response(const std::string &url, const std::string &body, std::chrono::milliseconds timeout)>;

        /// `call_timeout`: how long a call may take; the DMP holds a delegated one up to 15 min. `post`: empty, http::post.
        explicit AasInvoker(std::string aas_server_url,
                            std::chrono::seconds call_timeout = std::chrono::seconds(16 * 60), Post post = {});

        nlohmann::json invoke(const OperationRef &operation, const nlohmann::json &inputs) override;

        /// Reads every declaration again at its next call: an AAS may have been replaced since.
        void forget();

    private:
        std::string base_url_;
        std::chrono::seconds call_timeout_;
        Post post_;
        std::mutex mutex_;
        std::map<std::string, nlohmann::json> declarations_;

        std::string elementUrl(const OperationRef &operation) const;
        nlohmann::json declaration(const OperationRef &operation);
    };
}
