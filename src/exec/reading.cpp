#include "exec/reading.h"

#include "exec/capability.h"
#include "exec/graph.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <stdexcept>

namespace exec::reading
{
    namespace
    {
        const nlohmann::json EMPTY = nlohmann::json::array();
        const std::vector<std::string> NO_OWNERS;

        const std::string EXECUTION = "https://smartproductionlab.aau.dk/execution/";
        const std::string RELATIONS = "https://admin-shell.io/idta/CapabilityDescription/CapabilityRelations/1/0";
        const std::string SUBJECTS = EXECUTION + "Subjects/1/0";
        const std::string SUBJECT_SET = EXECUTION + "SubjectSet/1/0";
        const std::string SUBJECT_REQUIREMENT = EXECUTION + "Subject/Requirement/1/0";
        const std::string CONDITION_SET = EXECUTION + "ConditionSet/1/0";
        const std::string EFFECT_SET = EXECUTION + "EffectSet/1/0";
        const std::string PRE = EXECUTION + "ConditionSet/Pre/1/0", INVARIANT = EXECUTION + "ConditionSet/Invariant/1/0",
                          POST = EXECUTION + "ConditionSet/Post/1/0";
        const std::string START = EXECUTION + "EffectSet/Start/1/0", END = EXECUTION + "EffectSet/End/1/0";
        const std::string FLUENT = EXECUTION + "Fluent/1/0";
        const std::string TERM_SUBJECT = EXECUTION + "Term/Subject/1/0";
        const std::string TERM_VALUE = EXECUTION + "Term/Value/1/0";
        const std::string TERM_VALUE_REFERENCE = EXECUTION + "Term/ValueReference/1/0";
        const std::string TERM_FORMULA = EXECUTION + "Term/Formula/1/0";
        const std::string FORMULA_ARGUMENTS = EXECUTION + "Term/Arguments/1/0";
        const std::string RATE = EXECUTION + "Effect/Rate/1/0";
        const std::string QUANTIFIED_VARIABLE = EXECUTION + "Variable/1/0", BODY = EXECUTION + "Body/1/0";
        const std::string OUTCOME = EXECUTION + "OneOf/Outcome/1/0";
        const std::string OUTCOME_CONDITION = EXECUTION + "OneOf/Outcome/Condition/1/0";
        const std::string EXPECTED_OUTCOME = EXECUTION + "ExpectedOutcome/1/0"; // an Outcome's qualifier
        const std::string CALL = EXECUTION + "SkillInvocation/1/0";
        const std::string DURATION = EXECUTION + "Duration/1/0";
        const std::string CALL_INPUTS = EXECUTION + "SkillInvocation/Inputs/1/0";
        const std::string CALL_VARIABLE = EXECUTION + "SkillInvocation/Input/Variable/1/0";
        const std::string BASE = "https://smartproductionlab.aau.dk/";
        const std::string KNOWLEDGE = BASE + "variables/Knowledge/1/0";
        const std::string STATE_VARIABLE = BASE + "state/StateVariable/1/0";
        const std::string VARIABLE_INITIAL = BASE + "state/StateVariable/Initial/1/0";
        const std::string VARIABLE_SUBJECT = BASE + "state/StateVariable/Subject/1/0";
        const std::string VARIABLE_VALUE_TYPE = BASE + "state/StateVariable/ValueType/1/0";
        const std::string DERIVATION = BASE + "state/Derivation/1/0", DERIVATION_HOLDS = BASE + "state/Derivation/Holds/1/0";
        const std::set<std::string> SINKS = {
            "https://admin-shell.io/idta/AssetInterfacesMappingConfiguration/2/0/MappingConfiguration/Sink/Sink",
            BASE + "aimc/ResponseSink/Sink/1/0"};
        const std::string OCCUPYING = std::string(LAB) + "Occupying";
        const std::string RELEASING = std::string(LAB) + "Releasing";
        // modplan's MODULE_COMMANDS: the PackML commands as capabilities (vocabulary 0.29, D64 (4)), commands to the module
        // itself as Occupy and Release are, which a free device takes from anyone.
        const std::set<std::string> MODULE_COMMANDS = {
            std::string(LAB) + "Clearing", std::string(LAB) + "Resetting", std::string(LAB) + "Starting",
            std::string(LAB) + "Stopping", std::string(LAB) + "ChangingMode", std::string(LAB) + "ToMaintenance",
            std::string(LAB) + "ToProduction"};
        const std::string TASK = std::string(LAB) + "Task";
        const std::string OCCUPIED_BY = std::string(LAB) + "OccupiedBy";
        // modplan's _product_types: the type AASs of Product and the kinds below it (aas-model's types, D39)
        const std::set<std::string> PRODUCT_TYPES = {BASE + "aas/types/LiquidProduct", BASE + "aas/types/Product"};
        const std::set<std::string> NUMBER_TYPES = {
            "xs:nonPositiveInteger", "xs:integer", "xs:positiveInteger", "xs:decimal", "xs:nonNegativeInteger",
            "xs:double", "xs:long", "xs:unsignedLong", "xs:byte", "xs:short", "xs:negativeInteger", "xs:unsignedInt",
            "xs:unsignedShort", "xs:float", "xs:unsignedByte", "xs:int"};
        const std::map<std::string, std::string> CONDITION_OPERATORS = {
            {"http://www.openmath.org/cd/relation1#eq", "eq"}, {"http://www.openmath.org/cd/relation1#neq", "neq"},
            {"http://www.openmath.org/cd/relation1#lt", "lt"}, {"http://www.openmath.org/cd/relation1#leq", "leq"},
            {"http://www.openmath.org/cd/relation1#gt", "gt"}, {"http://www.openmath.org/cd/relation1#geq", "geq"},
            {"http://www.openmath.org/cd/set1#in", "in"}, {"http://www.openmath.org/cd/set1#notin", "notin"},
            {"https://smartproductionlab.aau.dk/cd/exec-conditions#unchanged", "unchanged"}};
        const std::map<std::string, std::string> EFFECT_OPERATORS = {
            {"https://smartproductionlab.aau.dk/cd/exec-effects#assign", "assign"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#increase", "increase"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#decrease", "decrease"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#measured", "measured"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#clear", "clear"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#add", "add"},
            {"https://smartproductionlab.aau.dk/cd/exec-effects#remove", "remove"}};

        std::string modelType(const nlohmann::json &element) { return element.value("modelType", ""); }

        bool digits(const std::string &text)
        {
            return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); });
        }

        std::string named(const nlohmann::json &element, size_t index)
        {
            const auto id = element.value("idShort", "");
            return id.empty() ? std::to_string(index) : id;
        }

        const nlohmann::json *find(const nlohmann::json &element, const std::string &semantic_id)
        {
            for (const auto &child : children(element))
                if (semanticId(child) == semantic_id)
                    return &child;
            return nullptr;
        }

        /// The children with their names, sorted by name (modplan's _terms order).
        std::vector<std::pair<std::string, const nlohmann::json *>> sortedChildren(const nlohmann::json &element)
        {
            std::vector<std::pair<std::string, const nlohmann::json *>> found;
            const auto &all = children(element);
            for (size_t i = 0; i < all.size(); ++i)
                found.emplace_back(named(all[i], i), &all[i]);
            std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            return found;
        }

        std::optional<std::string> english(const nlohmann::json &element)
        {
            for (const auto &text : element.value("displayName", EMPTY))
            {
                auto language = text.value("language", "");
                std::transform(language.begin(), language.end(), language.begin(), ::tolower);
                language = language.substr(0, language.find('-'));
                auto value = text.value("text", "");
                const bool blank = std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c); });
                if (language == "en" && !blank)
                    return value;
            }
            return std::nullopt;
        }

        const nlohmann::json *referenceValue(const nlohmann::json &element)
        {
            if (!element.contains("value") || !element["value"].is_object())
                return nullptr;
            const auto &value = element["value"];
            return value.contains("keys") && !value["keys"].empty() ? &value : nullptr;
        }

        struct Target
        {
            enum class Kind
            {
                Aas,
                Submodel,
                Element
            } kind = Kind::Element;
            std::string aas;
            const nlohmann::json *submodel = nullptr;
            std::vector<std::string> path; // idShorts from the submodel's (a list item's index)
            std::vector<const nlohmann::json *> nodes;
            std::optional<size_t> operation_at;

            std::string text() const
            {
                std::string out;
                for (const auto &p : path)
                    out += (out.empty() ? "" : "/") + p;
                return out;
            }
        };

        struct Context
        {
            std::string submodel;
            std::string aas;
            std::string subjects; // the Subjects' path
            std::vector<std::string> subject_names; // what a reference names each by: its index, or its name in a SubjectSet
            std::map<std::string, int> variables = {}; // a quantifier's Variable, by its path -> its number (isVariable)
        };

        class Reader
        {
        public:
            Reader(const Environment &env, const std::set<std::string> &derived) : env_(env), derived_(derived) {}

            Reading read()
            {
                for (const auto &submodel : env_.submodels())
                    sinks(submodel);
                Reading reading;
                for (const auto &submodel : env_.submodels())
                {
                    const auto &top = children(submodel);
                    for (size_t i = 0; i < top.size(); ++i)
                        scan(submodel, top[i], submodel.value("idShort", "") + "/" + named(top[i], i), reading);
                }
                return reading;
            }

        private:
            const Environment &env_;
            const std::set<std::string> &derived_;
            std::map<std::tuple<std::string, std::string, std::string>, int> mappings_;
            std::optional<std::set<std::string>> occupiable_;

            // ── references ──
            static std::pair<const nlohmann::json *, std::string> step(const nlohmann::json &node, const std::string &value)
            {
                if (node.contains("submodelElements"))
                {
                    for (const auto &child : node["submodelElements"])
                        if (child.value("idShort", "") == value)
                            return {&child, value};
                    return {nullptr, value};
                }
                if (modelType(node) == "Operation")
                {
                    for (const char *kind : {"inputVariables", "outputVariables", "inoutVariables"})
                        for (const auto &v : node.contains(kind) && node[kind].is_array() ? node[kind] : EMPTY)
                            if (v.contains("value") && v["value"].is_object() && v["value"].value("idShort", "") == value)
                                return {&v["value"], value};
                    return {nullptr, value};
                }
                const auto &all = children(node);
                if (modelType(node) == "SubmodelElementList")
                {
                    if (digits(value) && std::stoul(value) < all.size())
                        return {&all[std::stoul(value)], value};
                    return {nullptr, value};
                }
                for (const auto &child : all)
                    if (child.value("idShort", "") == value)
                        return {&child, value};
                return {nullptr, value};
            }

            std::optional<Target> resolve(const nlohmann::json *reference) const
            {
                if (reference == nullptr || reference->value("type", "") != "ModelReference")
                    return std::nullopt;
                const auto &keys = reference->value("keys", EMPTY);
                if (keys.empty())
                    return std::nullopt;
                Target target;
                size_t at = 0;
                if (keys[0].value("type", "") == "AssetAdministrationShell")
                {
                    if (!env_.shell(keys[0].value("value", "")))
                        return std::nullopt;
                    target.aas = keys[0].value("value", "");
                    at = 1;
                    if (keys.size() == 1)
                    {
                        target.kind = Target::Kind::Aas;
                        return target;
                    }
                }
                if (keys[at].value("type", "") != "Submodel")
                    return std::nullopt;
                const auto *submodel = env_.submodel(keys[at].value("value", ""));
                if (!submodel)
                    return std::nullopt;
                target.submodel = submodel;
                target.nodes = {submodel};
                target.path = {submodel->value("idShort", "")};
                const nlohmann::json *node = submodel;
                for (size_t i = at + 1; i < keys.size(); ++i)
                {
                    auto [child, name] = step(*node, keys[i].value("value", ""));
                    if (!child)
                        return std::nullopt;
                    if (modelType(*child) == "Operation")
                        target.operation_at = target.path.size();
                    node = child;
                    target.nodes.push_back(child);
                    target.path.push_back(name);
                }
                target.kind = keys.size() > at + 1 ? Target::Kind::Element : Target::Kind::Submodel;
                if (target.aas.empty())
                    target.aas = env_.owner((*submodel)["id"]);
                return target;
            }

            static std::string identity(const Target &target)
            {
                if (target.kind == Target::Kind::Aas)
                    return target.aas;
                if (target.kind == Target::Kind::Submodel)
                    return (*target.submodel)["id"];
                return graph::elementIdentity((*target.submodel)["id"],
                                              std::vector<std::string>(target.path.begin() + 1, target.path.end()));
            }

            static std::string identityOfKeys(const nlohmann::json &keys)
            {
                if (keys[0].value("type", "") == "AssetAdministrationShell")
                    return keys[0].value("value", "");
                std::vector<std::string> parts;
                for (size_t i = 1; i < keys.size(); ++i)
                    parts.push_back(keys[i].value("value", ""));
                return graph::elementIdentity(keys[0].value("value", ""), parts);
            }

            std::string render(const Target &target, size_t count, const std::string &home) const
            {
                std::vector<std::string> parts(target.path.begin(), target.path.begin() + std::min(count, target.path.size()));
                const auto &owners = env_.owners((*target.submodel)["id"]);
                if (std::find(owners.begin(), owners.end(), home) != owners.end())
                {
                    std::string out;
                    for (const auto &p : parts)
                        out += (out.empty() ? "" : "/") + p;
                    return out;
                }
                return graph::elementIdentity((*target.submodel)["id"], std::vector<std::string>(parts.begin() + 1, parts.end()));
            }

            // ── what is read ──
            void sinks(const nlohmann::json &submodel)
            {
                std::function<void(const nlohmann::json &)> walk = [&](const nlohmann::json &element)
                {
                    if (SINKS.count(semanticId(element)) && modelType(element) == "ReferenceElement")
                    {
                        auto target = resolve(referenceValue(element));
                        if (target && target->kind == Target::Kind::Element)
                            for (const auto &aas : env_.owners(submodel["id"]))
                                ++mappings_[{aas, (*target->submodel)["id"], target->text()}];
                    }
                    for (const auto &child : children(element))
                        walk(child);
                };
                for (const auto &element : submodel.value("submodelElements", EMPTY))
                    walk(element);
            }

            const std::set<std::string> &occupiable()
            {
                if (!occupiable_)
                {
                    occupiable_.emplace();
                    std::function<bool(const nlohmann::json &)> offers = [&](const nlohmann::json &node) -> bool
                    {
                        for (const auto &child : children(node))
                        {
                            const auto s = supplemental(child);
                            if ((modelType(child) == "Capability" && std::find(s.begin(), s.end(), OCCUPYING) != s.end()) ||
                                offers(child))
                                return true;
                        }
                        return false;
                    };
                    for (const auto &submodel : env_.submodels())
                        if (offers(submodel))
                            occupiable_->insert(env_.owner(submodel["id"]));
                }
                return *occupiable_;
            }

            void scan(const nlohmann::json &submodel, const nlohmann::json &element, const std::string &path, Reading &reading)
            {
                const auto type = modelType(element);
                if (type != "SubmodelElementCollection" && type != "SubmodelElementList")
                    return;
                const auto *relations = find(element, RELATIONS);
                bool marked = false;
                for (const auto &child : children(element))
                    marked = marked || modelType(child) == "Capability";
                if (relations && marked)
                {
                    if (find(element, SUBJECT_SET) || find(*relations, SUBJECTS) || find(*relations, CONDITION_SET) || find(*relations, EFFECT_SET))
                        reading.capabilities.push_back(capability(submodel, element, *relations, path));
                    return;
                }
                if (semanticId(element) == KNOWLEDGE)
                {
                    const auto &all = children(element);
                    for (size_t i = 0; i < all.size(); ++i)
                        if (semanticId(all[i]) == STATE_VARIABLE)
                            reading.knowledge.push_back(knowledge(submodel, all[i], path + "/" + named(all[i], i)));
                    return;
                }
                const auto &all = children(element);
                for (size_t i = 0; i < all.size(); ++i)
                    scan(submodel, all[i], path + "/" + named(all[i], i), reading);
            }

            std::vector<Subject> subjects(const nlohmann::json &container)
            {
                std::vector<Subject> found;
                for (const auto &held : capabilitySubjects(container))
                    found.push_back(subject(*held.reference, *held.labelled));
                return found;
            }

            /// What a subject's ReferenceElement says it is; its name is `labelled`'s display name.
            Subject subject(const nlohmann::json &item, const nlohmann::json &labelled)
            {
                Subject subject;
                subject.name = english(labelled).value_or("");
                const auto *reference = item.contains("value") && item["value"].is_object() ? &item["value"] : nullptr;
                const auto &keys = reference ? reference->value("keys", EMPTY) : EMPTY;
                if (keys.empty())
                    subject.kind = Subject::Kind::Runtime;
                else if (reference->value("type", "") == "ModelReference")
                {
                    subject.kind = Subject::Kind::Fixed;
                    auto target = resolve(reference);
                    subject.target = target ? identity(*target) : identityOfKeys(keys);
                }
                else
                {
                    const auto s = supplemental(item);
                    subject.kind = std::find(s.begin(), s.end(), SUBJECT_REQUIREMENT) != s.end()
                                       ? Subject::Kind::Requirement
                                       : Subject::Kind::Runtime;
                    subject.target = keys[0].value("value", "");
                }
                return subject;
            }

            /// The resource's LearnedVariables entry (in its Variables) for the Duration at `relations_path` (from the
            /// submodel's idShort).
            std::optional<LearnedDuration> learned(const nlohmann::json &submodel, const std::string &relations_path)
            {
                const auto slash = relations_path.find('/');
                const auto wanted = (slash == std::string::npos ? relations_path : relations_path.substr(slash + 1)) + "/Duration";
                const auto named = [](const nlohmann::json &element, const std::string &id_short) -> const nlohmann::json *
                {
                    for (const auto &child : children(element))
                        if (child.value("idShort", "") == id_short)
                            return &child;
                    return nullptr;
                };
                const auto number = [](const nlohmann::json *element) -> std::optional<double>
                {
                    if (!element)
                        return std::nullopt;
                    try
                    {
                        return std::stod(element->value("value", ""));
                    }
                    catch (const std::exception &)
                    {
                        return std::nullopt;
                    }
                };
                for (const auto *sm : env_.submodelsOf(env_.owner(submodel["id"])))
                {
                    if (semanticId(*sm) != VARIABLES)
                        continue;
                    const nlohmann::json *group = nullptr;
                    for (const auto &child : children(*sm))
                        if (semanticId(child) == LEARNED_VARIABLES || child.value("idShort", "") == "LearnedVariables")
                            group = &child;
                    if (!group)
                        continue;
                    for (const auto &entry : children(*group))
                    {
                        const auto *duration = named(entry, "Duration");
                        if (!duration || !duration->contains("value") || !(*duration)["value"].is_object())
                            continue;
                        const auto &keys = (*duration)["value"].value("keys", EMPTY);
                        if (keys.empty() || keys[0].value("value", "") != submodel.value("id", ""))
                            continue;
                        std::string path;
                        for (std::size_t i = 1; i < keys.size(); ++i)
                            path += (i > 1 ? "/" : "") + keys[i].value("value", "");
                        if (path != wanted)
                            continue;
                        LearnedDuration found;
                        found.count = static_cast<long>(number(named(entry, "Count")).value_or(0));
                        if (const auto *r = named(entry, "Residual"))
                            found.residual = r->value("value", "Duration");
                        if (const auto *f = named(entry, "FittedTo"))
                            found.fitted_to = f->value("value", "");
                        if (const auto *q = named(entry, "Quantiles"))
                        {
                            found.p50 = number(named(*q, "P50")).value_or(0);
                            found.p95 = number(named(*q, "P95"));
                        }
                        if (const auto *listed = named(entry, "Parameters"))
                            for (const auto &parameter : children(*listed))
                            {
                                const auto *replaces = named(parameter, "Replaces");
                                const auto value = number(named(parameter, "Value"));
                                if (!replaces || !value || !replaces->contains("value") || !(*replaces)["value"].is_object())
                                    continue;
                                std::string key;
                                for (const auto &k : (*replaces)["value"].value("keys", EMPTY))
                                    key += (key.empty() ? "" : "/") + k.value("value", "");
                                found.parameters[key] = *value;
                            }
                        return found;
                    }
                }
                return std::nullopt;
            }

            Capability capability(const nlohmann::json &submodel, const nlohmann::json &container,
                                  const nlohmann::json &relations, const std::string &path)
            {
                Capability found;
                found.aas = env_.owner(submodel["id"]);
                found.path = path;
                const auto relations_path = path + "/" + relations.value("idShort", "");
                Context context{submodel["id"], found.aas, "", {}};
                if (const auto *set = find(container, SUBJECT_SET))
                    context.subjects = path + "/" + set->value("idShort", "");
                else if (const auto *s = find(relations, SUBJECTS))
                    context.subjects = relations_path + "/" + s->value("idShort", "");
                for (const auto &subject : capabilitySubjects(container))
                    context.subject_names.push_back(subject.name.empty() ? std::to_string(context.subject_names.size()) : subject.name);
                found.subjects = subjects(container);
                const std::vector<std::tuple<std::string, std::string, std::vector<Term> *>> phases = {
                    {CONDITION_SET, PRE, &found.pre}, {CONDITION_SET, INVARIANT, &found.invariant},
                    {CONDITION_SET, POST, &found.post}, {EFFECT_SET, START, &found.start}, {EFFECT_SET, END, &found.end}};
                for (const auto &[parent_id, phase_id, into] : phases)
                    if (const auto *parent = find(relations, parent_id))
                        if (const auto *phase = find(*parent, phase_id))
                            *into = terms(*phase, relations_path + "/" + parent->value("idShort", "") + "/" +
                                                      phase->value("idShort", ""), context);
                for (const auto &child : children(container))
                    if (modelType(child) == "Capability")
                    {
                        const auto s = supplemental(child);
                        found.meaning = s.empty() ? "" : s[0];
                        break;
                    }
                if (occupiable().count(found.aas))
                    implyOccupancy(found, relations_path);
                if (const auto *duration = find(relations, DURATION))
                {
                    if (const auto *formula = find(*duration, TERM_FORMULA))
                        found.duration_formula = *formula;
                    if (const auto *value = find(*duration, TERM_VALUE))
                        try
                        {
                            found.duration = std::stod(value->value("value", ""));
                        }
                        catch (const std::exception &)
                        {
                        }
                }
                if (found.duration_formula)
                {
                    found.duration_signature = formulaSignature(*found.duration_formula);
                    found.duration_formula = bySubjectIndex(container, *found.duration_formula);
                }
                found.learned = learned(submodel, relations_path);
                if (const auto *call = find(relations, CALL))
                {
                    found.has_call = true;
                    if (const auto *listed = find(*call, CALL_INPUTS))
                        for (const auto &item : children(*listed))
                        {
                            CallInput input;
                            if (const auto *variable = find(item, CALL_VARIABLE))
                                if (auto target = resolve(referenceValue(*variable)))
                                {
                                    input.variable = target->path.back();
                                    input.target = target->text();
                                }
                            if (const auto *fluent = find(item, FLUENT))
                                input.operand = fluentOperand(*fluent, context);
                            else
                                input.operand = operand(item, context);
                            found.inputs.push_back(std::move(input));
                        }
                }
                return found;
            }

            /// modplan's _implied_occupancy (D45, D50): `OccupiedBy(this resource) = occupant` as the Invariant's last
            /// term, the occupant added last where a capability with a unit subject has none. Not on Occupying nor on
            /// Releasing, which ends the occupancy while it runs, nor on the PackML commands (MODULE_COMMANDS).
            void implyOccupancy(Capability &c, const std::string &path)
            {
                if (ofModule(c.meaning))
                    return;
                int resource = -1, occupant = -1;
                bool unit = false;
                for (size_t i = 0; i < c.subjects.size(); ++i)
                {
                    const auto &s = c.subjects[i];
                    if (resource < 0 && s.kind == Subject::Kind::Fixed && s.target == c.aas)
                        resource = static_cast<int>(i);
                    if (occupant < 0 && s.kind == Subject::Kind::Runtime && s.target == TASK)
                        occupant = static_cast<int>(i);
                    unit = unit || (s.kind == Subject::Kind::Runtime && PRODUCT_TYPES.count(s.target));
                }
                if (resource < 0)
                    return;
                bool added = false;
                if (occupant < 0)
                {
                    if (!unit)
                        return;
                    occupant = static_cast<int>(c.subjects.size());
                    added = true;
                }
                const auto at = path + "/Invariant/(implied)";
                Term term;
                term.kind = Term::Kind::Condition;
                term.path = at;
                term.property = OCCUPIED_BY;
                term.subject = resource;
                term.op = "eq";
                term.operand.kind = Operand::Kind::Subject;
                term.operand.index = occupant;
                for (const auto &t : c.invariant)
                    if (t.kind == Term::Kind::Condition && t.property == OCCUPIED_BY && t.subject == resource && t.op == "eq" &&
                        t.operand.kind == Operand::Kind::Subject && t.operand.index == occupant)
                        return;
                c.invariant.push_back(term);
                if (added)
                    c.subjects.push_back({Subject::Kind::Runtime, "Task served (implied)", TASK});
            }

            // ── terms ──
            std::vector<Term> terms(const nlohmann::json &parent, const std::string &path, Context &context)
            {
                std::vector<Term> found;
                for (const auto &[name, child] : sortedChildren(parent))
                    if (auto t = term(*child, path + "/" + name, context))
                        found.push_back(std::move(*t));
                return found;
            }

            std::optional<Term> term(const nlohmann::json &element, const std::string &path, Context &context)
            {
                const auto sid = semanticId(element);
                if (sid.rfind(EXECUTION, 0) != 0)
                    return std::nullopt;
                const auto kind = sid.substr(EXECUTION.size());
                Term t;
                t.path = path;
                if (kind == "Relation/1/0" || kind == "Effect/1/0")
                    return atom(element, path, context, kind == "Relation/1/0");
                if (kind == "And/1/0" || kind == "Or/1/0")
                {
                    t.kind = kind == "And/1/0" ? Term::Kind::And : Term::Kind::Or;
                    t.terms = terms(element, path, context);
                    return t;
                }
                if (kind == "Not/1/0")
                {
                    t.kind = Term::Kind::Not;
                    auto inner = terms(element, path, context);
                    if (inner.size() == 1)
                        t.terms = std::move(inner);
                    else
                    {
                        Term all;
                        all.kind = Term::Kind::And;
                        all.path = path;
                        all.terms = std::move(inner);
                        t.terms.push_back(std::move(all));
                    }
                    return t;
                }
                if (kind == "Exists/1/0")
                {
                    const auto *variable = find(element, QUANTIFIED_VARIABLE), *body = find(element, BODY);
                    if (!variable || !body)
                        return t; // none the compiler takes
                    t.kind = Term::Kind::Exists;
                    t.subject = -2 - static_cast<int>(context.variables.size());
                    context.variables[path + "/" + variable->value("idShort", "")] = t.subject;
                    t.terms = terms(*body, path + "/" + body->value("idShort", ""), context);
                    return t;
                }
                if (kind == "ForAll/1/0" || kind == "When/1/0")
                {
                    t.kind = Term::Kind::Other;
                    return t;
                }
                if (kind == "OneOf/1/0")
                {
                    t.kind = Term::Kind::OneOf;
                    const auto &all = children(element);
                    std::vector<std::pair<std::string, const nlohmann::json *>> outcomes;
                    for (size_t i = 0; i < all.size(); ++i)
                        if (semanticId(all[i]) == OUTCOME)
                            outcomes.emplace_back(named(all[i], i), &all[i]);
                    std::stable_sort(outcomes.begin(), outcomes.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                    for (const auto &[name, o] : outcomes)
                    {
                        Term::Outcome outcome;
                        outcome.id = name;
                        const auto s = supplemental(*o);
                        outcome.meaning = s.empty() ? "" : s[0];
                        nlohmann::json effects = {{"modelType", "SubmodelElementCollection"}, {"value", nlohmann::json::array()}};
                        for (const auto &e : children(*o))
                            if (semanticId(e) != OUTCOME_CONDITION)
                                effects["value"].push_back(e);
                        outcome.effects = terms(effects, path + "/" + name, context);
                        for (const auto &qualifier : o->value("qualifiers", nlohmann::json::array()))
                            if (semanticId(qualifier) == EXPECTED_OUTCOME && qualifier.value("value", "") == "true")
                                outcome.expected = true;
                        t.outcomes.push_back(std::move(outcome));
                    }
                    return t;
                }
                return std::nullopt; // a Fluent where a term is (misplaced), or no term
            }

            int subjectOf(const nlohmann::json &element, Context &context)
            {
                auto target = resolve(referenceValue(element));
                if (!target || target->kind != Target::Kind::Element || (*target->submodel)["id"] != context.submodel)
                    return -1;
                const auto text = target->text();
                if (const auto variable = context.variables.find(text); variable != context.variables.end())
                    return variable->second;
                const auto slash = text.rfind('/');
                if (slash == std::string::npos)
                    return -1;
                const auto parent = text.substr(0, slash), last = text.substr(slash + 1);
                const auto &names = context.subject_names;
                const auto named = std::find(names.begin(), names.end(), last);
                return parent == context.subjects && named != names.end() ? static_cast<int>(named - names.begin()) : -1;
            }

            Operand fluentOperand(const nlohmann::json &element, Context &context)
            {
                Operand found;
                found.kind = Operand::Kind::Fluent;
                const auto s = supplemental(element);
                found.property = s.empty() ? "" : s[0];
                if (const auto *subject = find(element, TERM_SUBJECT))
                    found.index = subjectOf(*subject, context);
                return found;
            }

            Term atom(const nlohmann::json &element, const std::string &path, Context &context, bool condition)
            {
                Term t;
                t.kind = condition ? Term::Kind::Condition : Term::Kind::Effect;
                t.path = path;
                const auto symbols = supplemental(element);
                const auto &table = condition ? CONDITION_OPERATORS : EFFECT_OPERATORS;
                if (symbols.size() == 1 && table.count(symbols[0]))
                    t.op = table.at(symbols[0]);
                std::vector<std::pair<std::string, const nlohmann::json *>> positional;
                for (const auto &entry : sortedChildren(element))
                {
                    const auto sid = semanticId(*entry.second);
                    if (sid != FORMULA_ARGUMENTS && sid != RATE)
                        positional.push_back(entry);
                }
                size_t at = 0;
                if (!positional.empty() && semanticId(*positional[0].second) == FLUENT)
                {
                    auto fluent = fluentOperand(*positional[0].second, context);
                    t.property = fluent.property;
                    t.subject = fluent.index;
                    at = 1;
                }
                if (at < positional.size())
                    t.operand = operandTerm(*positional[at].second, context);
                return t;
            }

            Operand operandTerm(const nlohmann::json &child, Context &context)
            {
                const auto sid = semanticId(child);
                if (sid == TERM_VALUE)
                    return literal(child);
                if (sid == TERM_VALUE_REFERENCE)
                    return valueReference(child, context);
                if (sid == TERM_FORMULA)
                    return formula(child, context);
                if (sid == FLUENT)
                    return fluentOperand(child, context);
                return {};
            }

            Operand operand(const nlohmann::json &element, Context &context)
            {
                if (const auto *value = find(element, TERM_VALUE))
                    return literal(*value);
                if (const auto *reference = find(element, TERM_VALUE_REFERENCE))
                    return valueReference(*reference, context);
                if (const auto *text = find(element, TERM_FORMULA))
                    return formula(*text, context);
                return {};
            }

            /// A Formula: its Text and what each of its Arguments reads, a subject's variable (its meaning is the
            /// Argument's), an element's value or an Operation's variable.
            Operand formula(const nlohmann::json &element, Context &context)
            {
                Operand found;
                found.kind = Operand::Kind::Formula;
                for (const auto &child : children(element))
                    if (child.value("idShort", "") == "Text" && child.contains("value") && child["value"].is_string())
                        found.text = child["value"].get<std::string>();
                    else if (semanticId(child) == FORMULA_ARGUMENTS)
                        for (const auto &argument : children(child))
                            found.arguments.push_back(this->argument(argument, context));
                return found;
            }

            Operand argument(const nlohmann::json &element, Context &context)
            {
                const auto part = [&](const char *side) { return nlohmann::json{{"value", element.value(side, nlohmann::json::object())}}; };
                const auto first = part("first"), second = part("second");
                const auto index = subjectOf(first, context);
                if (index == -1)
                    return valueReference(second, context);
                Operand found;
                const auto meanings = supplemental(element);
                const auto keys = second["value"].value("keys", EMPTY);
                if (meanings.empty() || keys.size() < 2 || keys[1].value("value", "") != "Knowledge")
                    return found; // what the subject's AAS says of it, not its state: not read here
                found.kind = Operand::Kind::Fluent;
                found.property = meanings[0];
                found.index = index;
                return found;
            }

            Operand valueReference(const nlohmann::json &element, Context &context)
            {
                const auto *reference = referenceValue(element);
                if (reference && reference->value("type", "") == "ExternalReference")
                {
                    const auto &keys = (*reference)["keys"];
                    Operand found;
                    if (keys.size() != 1 || keys[0].value("type", "") != "GlobalReference" || keys[0].value("value", "").empty())
                        return found;
                    found.kind = Operand::Kind::Literal;
                    found.type = "iri";
                    found.value = keys[0].value("value", "");
                    return found;
                }
                auto target = resolve(reference);
                Operand found;
                if (!target)
                    return found;
                if (target->kind == Target::Kind::Element && (*target->submodel)["id"] == context.submodel)
                {
                    const auto index = subjectOf(element, context);
                    if (index != -1)
                    {
                        found.kind = Operand::Kind::Subject;
                        found.index = index;
                        return found;
                    }
                }
                if (target->nodes.size() > 1 && (semanticId(*target->nodes[target->nodes.size() - 2]) == SUBJECTS ||
                                                 semanticId(*target->nodes[target->nodes.size() - 2]) == SUBJECT_SET))
                    return found; // a subject of another capability
                if (target->operation_at && target->path.size() > *target->operation_at + 1)
                {
                    const auto &operation = *target->nodes[*target->operation_at];
                    const auto name = target->path[*target->operation_at + 1];
                    found.kind = Operand::Kind::Parameter;
                    found.target = render(*target, *target->operation_at + 1, context.aas) + "/" + name;
                    found.variable = name;
                    for (const auto &v : operation.contains("outputVariables") && operation["outputVariables"].is_array()
                                             ? operation["outputVariables"] : EMPTY)
                        if (v.contains("value") && v["value"].is_object() && v["value"].value("idShort", "") == name)
                            found.output = true;
                    return found;
                }
                found.kind = Operand::Kind::Element;
                found.identity = identity(*target);
                return found;
            }

            static Operand literal(const nlohmann::json &element)
            {
                Operand found;
                const auto declared = element.value("valueType", "xs:string");
                if (!element.contains("value") || element["value"].is_null())
                    return found;
                const auto &raw = element["value"];
                const std::string text = raw.is_string() ? raw.get<std::string>() : raw.dump();
                found.kind = Operand::Kind::Literal;
                if (NUMBER_TYPES.count(declared))
                {
                    found.type = "number";
                    try
                    {
                        found.value = std::stod(text);
                    }
                    catch (const std::exception &)
                    {
                        return {};
                    }
                }
                else if (declared == "xs:boolean")
                {
                    auto lower = text;
                    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                    if (lower != "true" && lower != "1" && lower != "false" && lower != "0")
                        return {};
                    found.type = "boolean";
                    found.value = lower == "true" || lower == "1";
                }
                else
                {
                    found.type = declared == "xs:anyURI" ? "iri" : "string";
                    found.value = text;
                }
                return found;
            }

            Derivation derivation(const nlohmann::json &element, const nlohmann::json &submodel, const std::string &aas,
                                  const std::string &path)
            {
                Derivation found;
                Context context{submodel["id"], aas, "", {}};
                if (const auto *listed = find(element, SUBJECTS))
                {
                    context.subjects = path + "/" + listed->value("idShort", "");
                    for (const auto &item : children(*listed))
                    {
                        context.subject_names.push_back(std::to_string(found.subjects.size()));
                        found.subjects.push_back(subject(item, item));
                    }
                }
                if (const auto *holds = find(element, DERIVATION_HOLDS))
                    found.holds = terms(*holds, path + "/" + holds->value("idShort", ""), context);
                return found;
            }

            Knowledge knowledge(const nlohmann::json &submodel, const nlohmann::json &variable, const std::string &path)
            {
                Knowledge k;
                k.aas = env_.owner(submodel["id"]);
                k.path = path;
                const auto s = supplemental(variable);
                k.property = s.empty() ? "" : s[0];
                if (const auto *subject = find(variable, VARIABLE_SUBJECT))
                    if (const auto *reference = referenceValue(*subject))
                    {
                        auto target = resolve(reference);
                        k.subject = target ? identity(*target) : identityOfKeys((*reference)["keys"]);
                    }
                if (const auto *type = find(variable, VARIABLE_VALUE_TYPE); type && type->contains("value") && !(*type)["value"].is_null())
                    k.value_type = (*type)["value"].is_string() ? (*type)["value"].get<std::string>() : (*type)["value"].dump();
                if (const auto *initial = find(variable, VARIABLE_INITIAL))
                {
                    auto value = literal(*initial);
                    if (value.kind == Operand::Kind::Literal)
                        k.initial = value.value;
                }
                const auto it = mappings_.find({k.aas, submodel["id"], path});
                const int mappings = it == mappings_.end() ? 0 : it->second;
                if (const auto *said = find(variable, DERIVATION))
                    k.derivation = derivation(*said, submodel, k.aas, path + "/" + said->value("idShort", "Derivation"));
                k.kind = mappings == 1 ? "observed" : k.derivation || (!k.property.empty() && derived_.count(k.property)) ? "derived" : "asserted";
                return k;
            }
        };
    }

    const nlohmann::json &children(const nlohmann::json &element)
    {
        if (!element.is_object())
            return EMPTY;
        if (element.contains("submodelElements") && element["submodelElements"].is_array())
            return element["submodelElements"];
        const auto type = element.value("modelType", "");
        if ((type == "SubmodelElementCollection" || type == "SubmodelElementList") && element.contains("value") &&
            element["value"].is_array())
            return element["value"];
        return EMPTY;
    }

    std::string formulaSignature(const nlohmann::json &formula)
    {
        const auto keysOf = [](const nlohmann::json &reference)
        {
            std::string joined;
            if (reference.is_object())
                for (const auto &k : reference.value("keys", EMPTY))
                    joined += (joined.empty() ? "" : "/") + k.value("value", "");
            return joined;
        };
        std::string text, arguments;
        for (const auto &child : children(formula))
        {
            if (child.value("idShort", "") == "Text" && child.contains("value") && child["value"].is_string())
                text = child["value"].get<std::string>();
            else if (child.value("idShort", "") == "Arguments")
                for (const auto &argument : children(child))
                    arguments += "\n" + keysOf(argument.value("first", nlohmann::json::object())) + " -> " +
                                 keysOf(argument.value("second", nlohmann::json::object()));
        }
        return text + arguments;
    }

    std::string semanticId(const nlohmann::json &element)
    {
        if (!element.is_object() || !element.contains("semanticId") || !element["semanticId"].is_object())
            return "";
        const auto &keys = element["semanticId"].value("keys", EMPTY);
        return keys.empty() ? "" : keys[0].value("value", "");
    }

    std::vector<std::string> supplemental(const nlohmann::json &element)
    {
        std::vector<std::string> found;
        for (const auto &reference : element.value("supplementalSemanticIds", EMPTY))
        {
            const auto &keys = reference.value("keys", EMPTY);
            if (!keys.empty())
                found.push_back(keys[0].value("value", ""));
        }
        return found;
    }

    std::vector<std::string> pathParts(const std::string &path)
    {
        std::vector<std::string> parts;
        std::string current;
        for (char c : path)
        {
            if (c == '.' || c == '[' || c == ']')
            {
                if (!current.empty())
                    parts.push_back(current);
                current.clear();
            }
            else
                current += c;
        }
        if (!current.empty())
            parts.push_back(current);
        return parts;
    }

    // ── Environment ──

    Environment Environment::fromEnvironments(const nlohmann::json &environments)
    {
        std::vector<nlohmann::json> shells, submodels;
        for (const auto &env : environments)
        {
            for (const auto &shell : env.value("assetAdministrationShells", EMPTY))
                shells.push_back(shell);
            for (const auto &submodel : env.value("submodels", EMPTY))
                submodels.push_back(submodel);
        }
        return Environment(std::move(shells), std::move(submodels));
    }

    Environment::Environment(std::vector<nlohmann::json> shells, std::vector<nlohmann::json> submodels)
    {
        for (auto &shell : shells)
            if (!shell_index_.count(shell.value("id", "")))
            {
                shell_index_[shell.value("id", "")] = shells_.size();
                shells_.push_back(std::move(shell));
            }
        for (auto &submodel : submodels)
            if (!submodel_index_.count(submodel.value("id", "")))
            {
                submodel_index_[submodel.value("id", "")] = submodels_.size();
                submodels_.push_back(std::move(submodel));
            }
        index();
    }

    void Environment::index()
    {
        owners_.clear();
        for (const auto &shell : shells_)
            for (const auto &reference : shell.value("submodels", EMPTY))
            {
                const auto &keys = reference.value("keys", EMPTY);
                if (!keys.empty())
                    owners_[keys.back().value("value", "")].push_back(shell.value("id", ""));
            }
    }

    const nlohmann::json *Environment::shell(const std::string &id) const
    {
        auto it = shell_index_.find(id);
        return it == shell_index_.end() ? nullptr : &shells_[it->second];
    }

    const nlohmann::json *Environment::submodel(const std::string &id) const
    {
        auto it = submodel_index_.find(id);
        return it == submodel_index_.end() ? nullptr : &submodels_[it->second];
    }

    std::vector<const nlohmann::json *> Environment::submodelsOf(const std::string &aas) const
    {
        std::vector<const nlohmann::json *> found;
        if (const auto *s = shell(aas))
            for (const auto &reference : s->value("submodels", EMPTY))
            {
                const auto &keys = reference.value("keys", EMPTY);
                if (!keys.empty())
                    if (const auto *sm = submodel(keys[0].value("value", "")))
                        found.push_back(sm);
            }
        return found;
    }

    std::string Environment::owner(const std::string &submodel_id) const
    {
        const auto &all = owners(submodel_id);
        return all.empty() ? "" : all.front();
    }

    const std::vector<std::string> &Environment::owners(const std::string &submodel_id) const
    {
        auto it = owners_.find(submodel_id);
        return it == owners_.end() ? NO_OWNERS : it->second;
    }

    const nlohmann::json *Environment::elementAt(const std::string &identity) const
    {
        const auto hash = identity.find('#');
        const auto *node = submodel(identity.substr(0, hash));
        if (!node || hash == std::string::npos)
            return node;
        for (const auto &part : pathParts(identity.substr(hash + 1)))
        {
            const auto &all = node->contains("submodelElements") ? (*node)["submodelElements"]
                              : node->contains("value") && (*node)["value"].is_array() ? (*node)["value"] : EMPTY;
            const nlohmann::json *next = nullptr;
            if (digits(part))
                next = std::stoul(part) < all.size() ? &all[std::stoul(part)] : nullptr;
            else
                for (const auto &child : all)
                    if (child.value("idShort", "") == part)
                    {
                        next = &child;
                        break;
                    }
            if (!next)
                return nullptr;
            node = next;
        }
        return node;
    }

    Environment Environment::only(const std::set<std::string> &aas) const
    {
        std::vector<nlohmann::json> shells, submodels;
        std::set<std::string> held;
        for (const auto &shell : shells_)
            if (aas.count(shell.value("id", "")))
            {
                shells.push_back(shell);
                for (const auto &reference : shell.value("submodels", EMPTY))
                {
                    const auto &keys = reference.value("keys", EMPTY);
                    if (!keys.empty())
                        held.insert(keys[0].value("value", ""));
                }
            }
        for (const auto &submodel : submodels_)
            if (held.count(submodel.value("id", "")))
                submodels.push_back(submodel);
        return Environment(std::move(shells), std::move(submodels));
    }

    bool ofModule(const std::string &meaning)
    {
        return meaning == OCCUPYING || meaning == RELEASING || MODULE_COMMANDS.count(meaning) > 0;
    }

    Reading read(const Environment &environment, const std::set<std::string> &derived)
    {
        return Reader(environment, derived).read();
    }
}
