#pragma once

// Builders for the AAS JSON of a SkillInvocation (D40) in the tests: references, operands, terms, and the CallModel the
// evaluator reads; and the fixtures taken from aas-model.

#include <nlohmann/json.hpp>

#include <fstream>
#include <memory>
#include <string>

#include "exec/call.h"
#include "exec/capability.h"

namespace call_helpers
{
    using nlohmann::json;

    const std::string LAB = "https://smartproductionlab.aau.dk/";
    const std::string SEMANTICS = LAB + "semantics/";
    const std::string CD = "urn:cd";
    const std::string SKILLS = "urn:skills";

    inline json loadFixture(const std::string &file)
    {
        std::ifstream in(std::string(FIXTURES_DIR) + "/" + file);
        return json::parse(in);
    }

    inline exec::SubmodelSource source(const json &all)
    {
        return [all](const std::string &id) -> json
        {
            for (const auto &submodel : all["submodels"])
                if (submodel["id"] == id)
                    return submodel;
            throw std::runtime_error("no submodel " + id);
        };
    }

    inline exec::SubmodelSource fixture(const std::string &file) { return source(loadFixture(file)); }

    inline json list(std::initializer_list<json> items)
    {
        json out = json::array();
        for (const auto &item : items)
            out.push_back(item);
        return out;
    }

    inline json key(const std::string &type, const std::string &value) { return {{"type", type}, {"value", value}}; }

    inline json external(const std::string &iri)
    {
        return {{"type", "ExternalReference"}, {"keys", json::array({key("GlobalReference", iri)})}};
    }

    inline json modelReference(std::initializer_list<json> keys)
    {
        return {{"type", "ModelReference"}, {"keys", list(keys)}};
    }

    /// An item of the capability's Subjects.
    inline json subject(int index)
    {
        return modelReference({key("Submodel", CD), key("SubmodelElementCollection", "Cap"),
                               key("SubmodelElementCollection", "CapabilityRelations"),
                               key("SubmodelElementList", "Subjects"), key("ReferenceElement", std::to_string(index))});
    }

    /// An input or output variable of the Operation.
    inline json variable(const std::string &name)
    {
        return modelReference({key("Submodel", SKILLS), key("SubmodelElementCollection", "Filling"),
                               key("SubmodelElementCollection", "Start"), key("Operation", "Start"), key("Property", name)});
    }

    /// An element of an AAS (an operand read once from it: the model's \`elements\`).
    inline json element(const std::string &name)
    {
        return modelReference({key("Submodel", "urn:other"), key("Property", name)});
    }

    inline json semantic(const std::string &iri) { return {{"keys", json::array({key("GlobalReference", iri)})}, {"type", "ExternalReference"}}; }

    inline json withSupplemental(json e, std::initializer_list<std::string> ids)
    {
        e["supplementalSemanticIds"] = json::array();
        for (const auto &id : ids)
            e["supplementalSemanticIds"].push_back(semantic(id));
        return e;
    }

    inline json reference(const std::string &id_short, const json &ref)
    {
        return {{"idShort", id_short}, {"modelType", "ReferenceElement"}, {"value", ref}};
    }

    inline json property(const std::string &id_short, const std::string &value, const std::string &type)
    {
        return {{"idShort", id_short}, {"modelType", "Property"}, {"valueType", type}, {"value", value}};
    }

    inline json collection(const std::string &id_short, std::initializer_list<json> children, const std::string &semantic_id = "")
    {
        json c = {{"idShort", id_short}, {"modelType", "SubmodelElementCollection"}, {"value", list(children)}};
        if (!semantic_id.empty())
            c["semanticId"] = semantic(semantic_id);
        return c;
    }

    /// An Input: its Variable and one operand (a Value, ValueReference, Formula or Fluent element).
    inline json input(const std::string &variable_name, const json &operand, bool uuid = false)
    {
        json item = collection("", {reference("Variable", variable(variable_name)), operand});
        item.erase("idShort");
        if (uuid)
            item = withSupplemental(item, {LAB + "execution/SkillInvocation/Uuid/1/0"});
        return item;
    }

    inline json value(const std::string &text, const std::string &type = "xs:double") { return property("Value", text, type); }
    inline json valueReference(const json &ref) { return reference("ValueReference", ref); }

    inline json fluent(int subject_index, const std::string &meaning, const std::string &id_short = "Term_00")
    {
        return withSupplemental(collection(id_short, {reference("Subject", subject(subject_index))}, LAB + "execution/Fluent/1/0"),
                                {meaning});
    }

    /// A Formula; \`arguments\` are RelationshipElements (see argumentOnSubject and argumentOnElement).
    inline json formula(const std::string &text, std::initializer_list<json> arguments)
    {
        return collection("Formula", {property("Text", text, "xs:string"),
                                      {{"idShort", "Arguments"}, {"modelType", "SubmodelElementList"}, {"value", list(arguments)}}});
    }

    inline json argumentOnSubject(int subject_index, const std::string &meaning)
    {
        return withSupplemental({{"modelType", "RelationshipElement"}, {"first", subject(subject_index)}, {"second", subject(subject_index)}},
                                {meaning});
    }

    inline json argumentOnReference(const json &second)
    {
        return {{"modelType", "RelationshipElement"}, {"first", modelReference({key("AssetAdministrationShell", "urn:aas")})},
                {"second", second}};
    }

    inline json call(std::initializer_list<json> inputs, std::initializer_list<json> more = {})
    {
        json c = collection("SkillInvocation", {}, LAB + "execution/SkillInvocation/1/0");
        c["value"].push_back({{"idShort", "Inputs"}, {"modelType", "SubmodelElementList"}, {"value", list(inputs)}});
        for (const auto &m : more)
            c["value"].push_back(m);
        return c;
    }

    inline json success(const std::string &output, const std::string &text)
    {
        return collection("Success", {reference("Output", variable(output)), property("Value", text, "xs:string")});
    }

    inline json errorCode(const std::string &output) { return reference("ErrorCode", variable(output)); }

    // ── End effects and conditions ──

    inline json relation(const std::string &op_iri, const json &left, const json &right, const std::string &id_short = "Term_00")
    {
        json l = left, r = right;
        l["idShort"] = "Term_00";
        r["idShort"] = "Term_01";
        return withSupplemental(collection(id_short, {l, r}, LAB + "execution/Relation/1/0"), {op_iri});
    }

    inline const std::string OM = "http://www.openmath.org/cd/";

    inline json connective(const std::string &kind, std::initializer_list<json> terms, const std::string &id_short = "Term_00")
    {
        return collection(id_short, terms, LAB + "execution/" + kind + "/1/0");
    }

    inline json assign(int subject_index, const std::string &meaning, const json &operand, const std::string &id_short = "Term_00")
    {
        json o = operand;
        o["idShort"] = "Term_01";
        return withSupplemental(collection(id_short, {fluent(subject_index, meaning), o}, LAB + "execution/Effect/1/0"),
                                {LAB + "cd/exec-effects#assign"});
    }

    inline json outcome(const std::string &name, std::initializer_list<json> condition)
    {
        json cond = collection("Condition", {}, LAB + "execution/OneOf/Outcome/Condition/1/0");
        for (const auto &term : condition)
            cond["value"].push_back(term);
        json o = collection(name, {}, LAB + "execution/OneOf/Outcome/1/0");
        o["value"].push_back(cond);
        return o;
    }

    inline json oneOf(std::initializer_list<json> outcomes, const std::string &id_short = "Term_09")
    {
        return collection(id_short, outcomes, LAB + "execution/OneOf/1/0");
    }

    inline json end(std::initializer_list<json> terms) { return collection("End", terms, LAB + "execution/EffectSet/End/1/0"); }

    inline std::shared_ptr<exec::CallModel> model(const json &call, const json &end = nullptr, json elements = json::object(),
                                                  std::map<long long, std::string> errors = {})
    {
        auto m = std::make_shared<exec::CallModel>();
        m->call = call;
        m->end = end;
        m->elements = std::move(elements);
        m->errors = std::move(errors);
        return m;
    }

    /// The subjects as the cycle reads them.
    inline json subjectState(const std::string &id, json state = json::object(), const json &value = nullptr)
    {
        json s = {{"id", id}, {"state", std::move(state)}};
        if (!value.is_null())
            s["value"] = value;
        return s;
    }
}
