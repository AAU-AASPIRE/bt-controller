#include "exec/capability.h"

#include "http.h"
#include "utils.h"

#include <algorithm>
#include <deque>
#include <stdexcept>

namespace exec
{
    namespace
    {
        const std::string LAB = "https://smartproductionlab.aau.dk/";
        const std::string ONE_OF = LAB + "execution/OneOf/1/0";
        const std::string CALL = LAB + "execution/Call/1/0";
        const std::string EFFECT_END = LAB + "execution/EffectSet/End/1/0";
        const std::string CALL_INPUTS = LAB + "execution/Call/Inputs/1/0";
        const std::string CALL_INPUT = LAB + "execution/Call/Input/1/0";
        const std::string CALL_VARIABLE = LAB + "execution/Call/Input/Variable/1/0";
        const std::string TERM_FORMULA = LAB + "execution/Term/Formula/1/0";
        const std::string TERM_VALUE_REFERENCE = LAB + "execution/Term/ValueReference/1/0";
        const std::string SUBJECT_REQUIREMENT = LAB + "execution/Subject/Requirement/1/0";
        const std::string CALCULATED_BY = LAB + "execution/PropertyCalculatedBy/1/0";
        const std::string PROPERTY_SET = "https://admin-shell.io/idta/CapabilityDescription/PropertySet/1/0";
        const std::string PROPERTY_REALIZED_BY = "https://admin-shell.io/idta/CapabilityDescription/PropertyRealizedBy/1/0";
        const std::string REALIZED_BY = "https://admin-shell.io/idta/CapabilityDescription/CapabilityRealizedBy/1/0";

        std::string semanticId(const nlohmann::json &element)
        {
            const auto &sid = element.value("semanticId", nlohmann::json::object());
            const auto &keys = sid.value("keys", nlohmann::json::array());
            return keys.empty() ? "" : keys[0].value("value", "");
        }

        const nlohmann::json &children(const nlohmann::json &element)
        {
            static const nlohmann::json none = nlohmann::json::array();
            if (element.contains("submodelElements"))
                return element["submodelElements"];
            if (element.contains("statements"))
                return element["statements"];
            if (element.contains("value") && element["value"].is_array())
                return element["value"];
            return none;
        }

        const nlohmann::json *child(const nlohmann::json &element, const std::string &id_short)
        {
            for (const auto &c : children(element))
                if (c.value("idShort", "") == id_short)
                    return &c;
            return nullptr;
        }

        nlohmann::json semantic(const std::string &iri)
        {
            return {{"type", "ExternalReference"}, {"keys", nlohmann::json::array({{{"type", "GlobalReference"}, {"value", iri}}})}};
        }

        std::vector<std::string> supplemental(const nlohmann::json &element)
        {
            std::vector<std::string> out;
            for (const auto &id : element.value("supplementalSemanticIds", nlohmann::json::array()))
                if (const auto keys = id.value("keys", nlohmann::json::array()); !keys.empty())
                    out.push_back(keys[0].value("value", ""));
            return out;
        }

        bool has(const std::vector<std::string> &all, const std::string &one)
        {
            return std::find(all.begin(), all.end(), one) != all.end();
        }

        nlohmann::json referenceElement(const std::string &id_short, const std::string &iri, const nlohmann::json &reference)
        {
            return {{"modelType", "ReferenceElement"}, {"idShort", id_short}, {"semanticId", semantic(iri)}, {"value", reference}};
        }

        /// The operand a property linked to an input gives it (withLinkedInputs).
        nlohmann::json linkedOperand(const nlohmann::json &container, const nlohmann::json &property, const nlohmann::json &link)
        {
            const nlohmann::json *value = nullptr;
            for (const auto &c : children(property))
            {
                if (semanticId(c) == CALCULATED_BY)
                {
                    auto formula = c;
                    formula["idShort"] = "Formula";
                    formula["semanticId"] = semantic(TERM_FORMULA);
                    return formula;
                }
                if (!value && !supplemental(c).empty())
                    value = &c;
            }
            const auto first = link.value("first", nlohmann::json::object());
            const auto *relations = child(container, "CapabilityRelations");
            const auto *subjects = relations ? child(*relations, "Subjects") : nullptr;
            const auto keys = first.value("keys", nlohmann::json::array());
            // first names .../<capability>/<property set>/<property>/<value>
            if (value && value->value("modelType", "") == "Range" && subjects && keys.size() > 3)
                for (size_t i = 0; i < children(*subjects).size(); ++i)
                {
                    const auto &subject = children(*subjects)[i];
                    const auto stands_for = subject.value("value", nlohmann::json::object()).value("keys", nlohmann::json::array());
                    if (!has(supplemental(subject), SUBJECT_REQUIREMENT) || stands_for.empty() ||
                        !has(supplemental(*value), stands_for[0].value("value", "")))
                        continue;
                    nlohmann::json at(keys.begin(), keys.end() - 3);
                    at.push_back({{"type", "SubmodelElementCollection"}, {"value", "CapabilityRelations"}});
                    at.push_back({{"type", "SubmodelElementList"}, {"value", "Subjects"}});
                    at.push_back({{"type", "ReferenceElement"}, {"value", std::to_string(i)}});
                    return referenceElement("ValueReference", TERM_VALUE_REFERENCE, {{"type", "ModelReference"}, {"keys", at}});
                }
            return referenceElement("ValueReference", TERM_VALUE_REFERENCE, first);
        }

        std::string keysText(const nlohmann::json &keys)
        {
            std::string out;
            for (const auto &key : keys)
                out += (out.empty() ? "" : "/") + key.value("value", "?");
            return out;
        }

        nlohmann::json keysOf(const nlohmann::json &reference)
        {
            if (reference.is_array())
                return reference;
            if (reference.is_object() && reference.contains("keys"))
                return reference["keys"];
            throw std::runtime_error("not a reference: " + reference.dump());
        }

        bool isSubjectReference(const nlohmann::json &keys)
        {
            return keys.size() >= 2 && keys[keys.size() - 2].value("value", "") == "Subjects";
        }

        /// Collect the ModelReferences of `element` that name an element of an AAS and are read as operands (not a
        /// Subjects item, not an Operation's variable, not an IRI): a ValueReference, the second of an Argument.
        void operandReferences(const nlohmann::json &element, std::vector<nlohmann::json> &out)
        {
            static const std::set<std::string> NOT_OPERANDS{"Variable", "Output", "ErrorCode", "Subject", "Rate"};
            auto take = [&](const nlohmann::json &reference)
            {
                if (!reference.is_object() || reference.value("type", "") == "ExternalReference" || !reference.contains("keys"))
                    return;
                const auto &keys = reference["keys"];
                if (keys.empty() || isSubjectReference(keys))
                    return;
                if (keys.size() >= 2 && keys[keys.size() - 2].value("type", "") == "Operation")
                    return;
                out.push_back(keys);
            };
            for (const auto &c : children(element))
            {
                const std::string type = c.value("modelType", "");
                if (type == "ReferenceElement")
                {
                    if (!NOT_OPERANDS.count(c.value("idShort", "")))
                        take(c.value("value", nlohmann::json()));
                }
                else if (type == "RelationshipElement")
                {
                    // an Argument whose first is a subject takes the subject's state, not its second
                    const auto &first = c.value("first", nlohmann::json::object());
                    if (!(first.contains("keys") && isSubjectReference(first["keys"])))
                        take(c.value("second", nlohmann::json()));
                }
                else
                    operandReferences(c, out);
            }
        }

        /// The first Operation under `element` (breadth first) and its idShort path below it.
        std::optional<std::string> operationPath(const nlohmann::json &element)
        {
            std::deque<std::pair<const nlohmann::json *, std::string>> pending{{&element, ""}};
            while (!pending.empty())
            {
                auto [node, path] = pending.front();
                pending.pop_front();
                if (node->value("modelType", "") == "Operation")
                    return path;
                for (const auto &c : children(*node))
                    pending.emplace_back(&c, path + "/" + c.value("idShort", ""));
            }
            return std::nullopt;
        }

        void findOutcomes(const nlohmann::json &element, std::set<std::string> &outcomes)
        {
            for (const auto &c : children(element))
            {
                if (semanticId(c) == ONE_OF)
                    for (const auto &outcome : children(c))
                        outcomes.insert(outcome.value("idShort", ""));
                else
                    findOutcomes(c, outcomes);
            }
        }

        nlohmann::json typedValue(const nlohmann::json &element, const nlohmann::json &value)
        {
            if (!value.is_string())
                return value;
            const std::string type = element.value("valueType", "xs:string");
            const std::string text = value.get<std::string>();
            if (type == "xs:boolean")
                return text == "true" || text == "1";
            if (type == "xs:double" || type == "xs:float" || type == "xs:decimal")
                return std::stod(text);
            // Every XSD integer type: xs:int, xs:integer, xs:long, xs:short, xs:byte and their (non)negative/unsigned kin.
            for (const char *integral : {"nt", "ong", "hort", "yte"})
                if (type.find(integral) != std::string::npos)
                    return std::stoll(text);
            return text;
        }
    } // namespace

    std::string callHash(const nlohmann::json &call)
    {
        return bt_utils::sha256Hex(call.dump());
    }

    nlohmann::json withLinkedInputs(const nlohmann::json &container, nlohmann::json call)
    {
        auto linked = nlohmann::json::array();
        std::set<std::string> stated;
        for (const auto &c : children(call))
            if (semanticId(c) == CALL_INPUTS)
                for (const auto &input : children(c))
                    if (const auto *variable = child(input, "Variable"))
                        stated.insert(keysText(keysOf(variable->at("value"))));
        for (const auto &set : children(container))
            if (semanticId(set) == PROPERTY_SET)
                for (const auto &property : children(set))
                    for (const auto &link : children(property))
                        if (semanticId(link) == PROPERTY_REALIZED_BY && stated.insert(keysText(keysOf(link.at("second")))).second)
                            linked.push_back({{"modelType", "SubmodelElementCollection"},
                                              {"semanticId", semantic(CALL_INPUT)},
                                              {"value", nlohmann::json::array({referenceElement("Variable", CALL_VARIABLE, link["second"]),
                                                                               linkedOperand(container, property, link)})}});
        if (linked.empty())
            return call;
        for (auto &c : call["value"])
            if (semanticId(c) == CALL_INPUTS)
            {
                for (auto &input : linked)
                    c["value"].push_back(std::move(input));
                return call;
            }
        call["value"].push_back({{"modelType", "SubmodelElementList"}, {"idShort", "Inputs"}, {"semanticId", semantic(CALL_INPUTS)},
                                 {"value", std::move(linked)}});
        return call;
    }

    nlohmann::json resolveElement(const SubmodelSource &submodels, const nlohmann::json &reference)
    {
        const auto keys = keysOf(reference);
        if (keys.empty() || keys[0].value("type", "") != "Submodel")
            throw std::runtime_error("a reference must start at a Submodel: " + keys.dump());
        nlohmann::json current = submodels(keys[0].at("value").get<std::string>());
        for (size_t i = 1; i < keys.size(); ++i)
        {
            const std::string name = keys[i].at("value").get<std::string>();
            const nlohmann::json *next = nullptr;
            if (current.value("modelType", "") == "SubmodelElementList")
            {
                const size_t index = std::stoul(name);
                const auto &items = children(current);
                if (index < items.size())
                    next = &items[index];
            }
            else
                next = child(current, name);
            if (!next)
                throw std::runtime_error("no " + name + " in " + keysText(keys));
            current = *next;
        }
        return current;
    }

    nlohmann::json valueOnly(const nlohmann::json &element)
    {
        const std::string type = element.value("modelType", "");
        if (type == "Property")
            return element.contains("value") ? typedValue(element, element["value"]) : nlohmann::json();
        if (type == "Range")
            return {{"min", element.contains("min") ? typedValue(element, element["min"]) : nlohmann::json()},
                    {"max", element.contains("max") ? typedValue(element, element["max"]) : nlohmann::json()}};
        if (type == "ReferenceElement")
            return element.value("value", nlohmann::json());
        if (type == "SubmodelElementList")
        {
            nlohmann::json out = nlohmann::json::array();
            for (const auto &c : children(element))
                out.push_back(valueOnly(c));
            return out;
        }
        if (type == "SubmodelElementCollection" || type == "Submodel" || type == "Entity")
        {
            nlohmann::json out = nlohmann::json::object();
            for (const auto &c : children(element))
                out[c.value("idShort", "")] = valueOnly(c);
            return out;
        }
        return element.value("value", nlohmann::json());
    }

    ResolvedCapability resolveCapability(const SubmodelSource &submodels, const nlohmann::json &reference)
    {
        auto keys = keysOf(reference);
        if (!keys.empty() && keys.back().value("type", "") == "Capability")
            keys.erase(keys.size() - 1); // the Capability element: its container holds the relations
        ResolvedCapability out;
        out.container = keysText(keys);
        const auto container = resolveElement(submodels, keys);
        const auto *relations = child(container, "CapabilityRelations");
        if (!relations)
            throw std::runtime_error(out.container + " has no CapabilityRelations");

        const nlohmann::json *realized_by = nullptr;
        const nlohmann::json *call = nullptr;
        const nlohmann::json *effects = nullptr;
        for (const auto &c : children(*relations))
        {
            if (semanticId(c) == REALIZED_BY || c.value("idShort", "").rfind("RealizedBy", 0) == 0)
            {
                if (realized_by)
                    throw std::runtime_error(out.container + " is realized by more than one skill");
                realized_by = &c;
            }
            if (semanticId(c) == CALL || c.value("idShort", "") == "Call")
                call = &c;
            if (c.value("idShort", "") == "Subjects")
                for (const auto &subject : children(c))
                    out.subjects.push_back(subject.value("value", nlohmann::json()));
            if (c.value("idShort", "") == "EffectSet")
            {
                findOutcomes(c, out.outcomes);
                effects = &c;
            }
        }
        if (!realized_by)
            throw std::runtime_error(out.container + " is realized by no skill (RealizedBy)");
        if (!call)
            throw std::runtime_error(out.container + " has no Call");
        auto model = std::make_shared<CallModel>();
        model->call = withLinkedInputs(container, *call);
        out.call_hash = callHash(*call);
        if (effects)
            for (const auto &section : children(*effects))
                if (semanticId(section) == EFFECT_END || section.value("idShort", "") == "End")
                    model->end = section;

        const auto skill_keys = keysOf(realized_by->at("second"));
        const auto skill = resolveElement(submodels, skill_keys);
        const auto path = operationPath(skill);
        if (!path)
            throw std::runtime_error(keysText(skill_keys) + " holds no Operation");
        std::string skill_path;
        for (size_t i = 1; i < skill_keys.size(); ++i)
            skill_path += (skill_path.empty() ? "" : "/") + skill_keys[i].at("value").get<std::string>();
        const std::string skills_submodel = skill_keys[0].at("value").get<std::string>();
        out.operation = {skills_submodel, skill_path + *path};
        const auto skills = submodels(skills_submodel); // child() points into it: keep it alive
        if (const auto *errors = child(skills, "Errors"))
            for (const auto &error : children(*errors))
            {
                const auto code = valueOnly(error);
                if (code.is_number_integer())
                    out.errors.emplace(code.get<long long>(), error.value("idShort", ""));
            }
        model->errors = out.errors;

        // the AAS elements the operands reference, resolved once: the Call's must resolve, the End terms' may not
        std::vector<nlohmann::json> references;
        operandReferences(model->call, references);
        for (const auto &keys : references)
        {
            try
            {
                model->elements[keys.dump()] = valueOnly(resolveElement(submodels, keys));
            }
            catch (const std::exception &e)
            {
                throw std::runtime_error(out.container + "'s Call references " + keysText(keys) + ": " + e.what());
            }
        }
        references.clear();
        operandReferences(model->end, references);
        for (const auto &keys : references)
        {
            if (model->elements.contains(keys.dump()))
                continue;
            try
            {
                model->elements[keys.dump()] = valueOnly(resolveElement(submodels, keys));
            }
            catch (const std::exception &)
            {
                // an operand of an End effect that is not read: the evaluator takes it as unknown
            }
        }
        out.call = std::move(model);
        return out;
    }

    AasCapabilityResolver::AasCapabilityResolver(std::string aas_server_url) : base_url_(std::move(aas_server_url))
    {
        while (!base_url_.empty() && base_url_.back() == '/')
            base_url_.pop_back();
    }

    nlohmann::json AasCapabilityResolver::submodel(const std::string &id)
    {
        if (auto found = submodels_.find(id); found != submodels_.end())
            return found->second;
        const std::string url = base_url_ + "/submodels/" + bt_utils::base64urlEncode(id);
        const auto response = http::get(url, std::chrono::seconds(10));
        if (!response.ok())
            throw std::runtime_error("GET " + url + ": " +
                                     (response.error.empty() ? "HTTP " + std::to_string(response.status) : response.error));
        return submodels_.emplace(id, nlohmann::json::parse(response.body)).first->second;
    }

    std::shared_ptr<const ResolvedCapability> AasCapabilityResolver::capability(const nlohmann::json &keys)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string key = keysOf(keys).dump();
        if (auto found = capabilities_.find(key); found != capabilities_.end())
            return found->second;
        auto resolved = std::make_shared<const ResolvedCapability>(
            resolveCapability([this](const std::string &id) { return submodel(id); }, keys));
        return capabilities_.emplace(key, std::move(resolved)).first->second;
    }

    nlohmann::json AasCapabilityResolver::elementValue(const nlohmann::json &keys)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return valueOnly(resolveElement([this](const std::string &id) { return submodel(id); }, keys));
    }

    void AasCapabilityResolver::clear()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        submodels_.clear();
        capabilities_.clear();
    }
}
