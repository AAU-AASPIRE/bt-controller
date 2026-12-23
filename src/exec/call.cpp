#include "exec/call.h"

#include "exec/capability.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace exec
{
    namespace
    {
        using nlohmann::json;

        const std::string LAB = "https://smartproductionlab.aau.dk/";
        const std::string ONE_OF = LAB + "execution/OneOf/1/0";
        const std::string FLUENT = LAB + "execution/Fluent/1/0";
        const std::string RELATION = LAB + "execution/Relation/1/0";
        const std::string AND = LAB + "execution/And/1/0";
        const std::string OR = LAB + "execution/Or/1/0";
        const std::string NOT = LAB + "execution/Not/1/0";
        const std::string UUID_INPUT = LAB + "execution/SkillInvocation/Uuid/1/0";
        const std::string ASSIGN = LAB + "cd/exec-effects#assign";
        const std::string URN_UUID = "urn:uuid:";

        // ── the AAS JSON ─────────────────────────────────────────────

        std::string semanticId(const json &element)
        {
            const auto &keys = element.value("semanticId", json::object()).value("keys", json::array());
            return keys.empty() ? "" : keys[0].value("value", "");
        }

        std::vector<std::string> supplementalIds(const json &element)
        {
            std::vector<std::string> out;
            for (const auto &reference : element.value("supplementalSemanticIds", json::array()))
                if (const auto &keys = reference.value("keys", json::array()); !keys.empty())
                    out.push_back(keys[0].value("value", ""));
            return out;
        }

        bool hasSupplementalId(const json &element, const std::string &id)
        {
            const auto ids = supplementalIds(element);
            return std::find(ids.begin(), ids.end(), id) != ids.end();
        }

        const json &children(const json &element)
        {
            static const json none = json::array();
            return element.contains("value") && element["value"].is_array() ? element["value"] : none;
        }

        const json *child(const json &element, const std::string &id_short)
        {
            for (const auto &c : children(element))
                if (c.value("idShort", "") == id_short)
                    return &c;
            return nullptr;
        }

        std::string describe(const json &element) { return "'" + element.value("idShort", "?") + "'"; }

        /// The keys of a ReferenceElement's reference, or a RelationshipElement's first / second.
        const json &keysOf(const json &reference)
        {
            static const json none = json::array();
            return reference.is_object() && reference.contains("keys") ? reference["keys"] : none;
        }

        bool isExternal(const json &reference) { return reference.value("type", "") == "ExternalReference"; }

        /// The index of the Subjects item a reference names (keys ending SubmodelElementList "Subjects", item "<n>").
        std::optional<size_t> subjectIndex(const json &reference)
        {
            const auto &keys = keysOf(reference);
            if (keys.size() < 2 || keys[keys.size() - 2].value("value", "") != "Subjects")
                return std::nullopt;
            const std::string index = keys.back().value("value", "");
            if (index.empty() || !std::all_of(index.begin(), index.end(), [](unsigned char c) { return std::isdigit(c); }))
                return std::nullopt;
            return std::stoul(index);
        }

        /// A reference to an input or output variable of an Operation (its keys pass an Operation, then the variable).
        bool isOperationVariable(const json &reference)
        {
            const auto &keys = keysOf(reference);
            return keys.size() >= 2 && keys[keys.size() - 2].value("type", "") == "Operation";
        }

        std::string lastKey(const json &reference)
        {
            const auto &keys = keysOf(reference);
            if (keys.empty())
                throw std::runtime_error("an empty reference");
            return keys.back().value("value", "");
        }

        const json &referenceOf(const json &element)
        {
            static const json none = json::object();
            return element.contains("value") && element["value"].is_object() ? element["value"] : none;
        }

        // ── Formulas (5.5) ───────────────────────────────────────────

        class FormulaParser
        {
        public:
            FormulaParser(const std::string &text, const std::vector<double> &arguments) : s_(text), args_(arguments) {}

            double parse()
            {
                const double value = expression();
                skip();
                if (i_ != s_.size())
                    fail("unexpected '" + std::string(1, s_[i_]) + "'");
                return value;
            }

        private:
            const std::string &s_;
            const std::vector<double> &args_;
            size_t i_ = 0;
            int depth_ = 0; // how deep unary() recurses: brackets, min/max and signs nest through it

            [[noreturn]] void fail(const std::string &why) const
            {
                throw std::runtime_error("the formula '" + s_ + "': " + why + " (at " + std::to_string(i_) + ")");
            }

            void skip()
            {
                while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_])))
                    ++i_;
            }

            bool accept(char c)
            {
                skip();
                if (i_ < s_.size() && s_[i_] == c)
                {
                    ++i_;
                    return true;
                }
                return false;
            }

            double expression()
            {
                double value = term();
                for (;;)
                {
                    if (accept('+'))
                        value += term();
                    else if (accept('-'))
                        value -= term();
                    else
                        return value;
                }
            }

            double term()
            {
                double value = unary();
                for (;;)
                {
                    if (accept('*'))
                        value *= unary();
                    else if (accept('/'))
                    {
                        const double divisor = unary();
                        if (divisor == 0.0)
                            fail("division by zero");
                        value /= divisor;
                    }
                    else
                        return value;
                }
            }

            double unary()
            {
                // A formula nested this deep is broken; refuse it before it spends the call thread's stack.
                struct Depth
                {
                    int &depth;
                    ~Depth() { --depth; }
                } guard{++depth_};
                if (depth_ > 256)
                    fail("it nests more than 256 deep");
                if (accept('-'))
                    return -unary();
                if (accept('+'))
                    return unary();
                return primary();
            }

            double primary()
            {
                skip();
                if (i_ >= s_.size())
                    fail("it ends where an operand is expected");
                const char c = s_[i_];
                if (c == '(')
                {
                    ++i_;
                    const double value = expression();
                    if (!accept(')'))
                        fail("a ')' is missing");
                    return value;
                }
                if (c == '$')
                {
                    ++i_;
                    const size_t start = i_;
                    while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_])))
                        ++i_;
                    if (start == i_)
                        fail("'$' without an argument number");
                    const size_t index = std::stoul(s_.substr(start, i_ - start));
                    if (index >= args_.size())
                        fail("the argument $" + std::to_string(index) + " is not given");
                    return args_[index];
                }
                if (std::isdigit(static_cast<unsigned char>(c)) || c == '.')
                {
                    const char *begin = s_.c_str() + i_;
                    char *end = nullptr;
                    const double value = std::strtod(begin, &end);
                    if (end == begin)
                        fail("a number is expected");
                    i_ += static_cast<size_t>(end - begin);
                    return value;
                }
                if (std::isalpha(static_cast<unsigned char>(c)))
                {
                    const size_t start = i_;
                    while (i_ < s_.size() && std::isalnum(static_cast<unsigned char>(s_[i_])))
                        ++i_;
                    const std::string name = s_.substr(start, i_ - start);
                    if (name == "pi")
                        return M_PI;
                    if (name == "sqrt")
                    {
                        if (!accept('('))
                            fail("'(' after sqrt");
                        const double value = expression();
                        if (!accept(')'))
                            fail("sqrt takes one argument: a ')' is missing");
                        if (value < 0.0)
                            fail("the square root of a negative number");
                        return std::sqrt(value);
                    }
                    if (name == "min" || name == "max")
                    {
                        if (!accept('('))
                            fail("'(' after " + name);
                        double value = expression();
                        while (accept(','))
                        {
                            const double next = expression();
                            value = name == "min" ? std::min(value, next) : std::max(value, next);
                        }
                        if (!accept(')'))
                            fail("a ')' is missing after " + name + "(...");
                        return value;
                    }
                    fail("unknown name '" + name + "'");
                }
                fail(std::string("unexpected '") + c + "'");
            }
        };

        // ── The evaluation ───────────────────────────────────────────

        class Evaluation
        {
        public:
            Evaluation(const CallModel &model, const json &subjects, const json &outputs)
                : model_(model), subjects_(subjects), outputs_(outputs)
            {
                if (!subjects.is_array())
                    throw std::runtime_error("the subjects are not an array");
                for (const auto &subject : subjects)
                    state_.push_back(subject.value("state", json::object()));
            }

            json inputs(const json &planned)
            {
                json sent = json::object();
                const auto *inputs = child(model_.call, "Inputs");
                if (!inputs)
                    return sent;
                for (const auto &item : children(*inputs))
                {
                    const auto *variable = child(item, "Variable");
                    if (!variable)
                        throw std::runtime_error("an Input of the SkillInvocation has no Variable");
                    const auto name = lastKey(referenceOf(*variable));
                    if (planned.is_object() && planned.contains(name))
                    {
                        sent[name] = planned.at(name); // the planner resolved it (an operand the tree cannot evaluate)
                        continue;
                    }
                    json value = operand(item, {"Value", "ValueReference", "Formula", "Fluent"});
                    if (hasSupplementalId(item, UUID_INPUT))
                    {
                        if (!value.is_string() || value.get<std::string>().rfind(URN_UUID, 0) != 0 ||
                            value.get<std::string>().size() == URN_UUID.size())
                            throw std::runtime_error("the Input " + name + " is sent a uuid, but its operand is " +
                                                     value.dump() + ", not a urn:uuid: IRI");
                        value = value.get<std::string>().substr(URN_UUID.size());
                    }
                    sent[name] = std::move(value);
                }
                return sent;
            }

            CallReply reply()
            {
                CallReply out;
                if (const auto *code = child(model_.call, "ErrorCode"))
                {
                    const auto name = lastKey(referenceOf(*code));
                    long long answered = 0;
                    if (auto found = outputs_.find(name); found != outputs_.end())
                        answered = integer(*found, "the ErrorCode output " + name);
                    if (answered != 0)
                    {
                        if (auto known = model_.errors.find(answered); known != model_.errors.end())
                            out.error = known->second;
                        return out;
                    }
                }
                if (const auto *success = child(model_.call, "Success"))
                {
                    const auto *output = child(*success, "Output");
                    const auto *value = child(*success, "Value");
                    if (!output || !value)
                        throw std::runtime_error("the SkillInvocation's Success needs an Output and a Value");
                    const auto name = lastKey(referenceOf(*output));
                    const auto found = outputs_.find(name);
                    if (found == outputs_.end() || *found != valueOnly(*value))
                        return out;
                }
                out.ok = true;
                return out;
            }

            std::optional<std::string> outcome()
            {
                if (model_.end.is_null())
                    return std::nullopt;
                std::vector<const json *> outcomes;
                for (const auto &term : children(model_.end))
                {
                    if (semanticId(term) == ONE_OF)
                    {
                        for (const auto &o : children(term))
                            outcomes.push_back(&o);
                        continue;
                    }
                    apply(term);
                }
                if (outcomes.empty())
                    return std::nullopt;
                std::vector<std::string> held;
                for (const auto *o : outcomes)
                {
                    const auto *condition = child(*o, "Condition");
                    if (!condition)
                        throw std::runtime_error("the Outcome " + o->value("idShort", "?") + " has no Condition");
                    bool all = true;
                    for (const auto &term : children(*condition))
                        if (!holds(term)) // the first false term decides, as the reference does: what follows is not read
                        {
                            all = false;
                            break;
                        }
                    if (all)
                        held.push_back(o->value("idShort", ""));
                }
                if (held.size() != 1)
                {
                    std::string names;
                    for (const auto &name : held)
                        names += (names.empty() ? "" : ", ") + name;
                    throw std::runtime_error(held.empty() ? "no Outcome's Condition holds after the call"
                                                          : "more than one Outcome's Condition holds after the call: " + names);
                }
                return held.front();
            }

        private:
            const CallModel &model_;
            const json &subjects_;
            const json &outputs_;
            std::vector<json> state_; // each subject's state, the End effects that assign overlaid

            static long long integer(const json &value, const std::string &what)
            {
                if (value.is_number())
                    return static_cast<long long>(value.get<double>());
                if (value.is_string())
                {
                    try
                    {
                        return std::stoll(value.get<std::string>());
                    }
                    catch (const std::exception &)
                    {
                    }
                }
                throw std::runtime_error(what + " is " + value.dump() + ", not a code");
            }

            const json &stateOf(size_t index, const std::string &what)
            {
                if (index >= state_.size())
                    throw std::runtime_error(what + " names the subject " + std::to_string(index) + ", but there are " +
                                             std::to_string(state_.size()));
                return state_[index];
            }

            /// A reference as an operand (a ValueReference, or the second of an Argument).
            json reference(const json &ref)
            {
                const auto &keys = keysOf(ref);
                if (keys.empty())
                    throw std::runtime_error("an operand's reference has no keys");
                if (isExternal(ref))
                    return keys[0].value("value", "");
                if (const auto index = subjectIndex(ref))
                {
                    if (*index >= subjects_.size())
                        throw std::runtime_error("an operand names the subject " + std::to_string(*index) +
                                                 ", but there are " + std::to_string(subjects_.size()));
                    const auto &subject = subjects_[*index];
                    if (subject.contains("value") && !subject["value"].is_null())
                        return subject["value"];
                    return subject.value("id", "");
                }
                if (isOperationVariable(ref))
                {
                    const auto name = lastKey(ref);
                    if (auto found = outputs_.find(name); found != outputs_.end())
                        return *found;
                    throw UnknownOperand("the Operation does not answer " + name);
                }
                if (auto found = model_.elements.find(ref["keys"].dump()); found != model_.elements.end())
                    return *found;
                throw UnknownOperand("the element " + ref["keys"].dump() + " was not resolved");
            }

            json fluent(const json &element)
            {
                const auto *subject = child(element, "Subject");
                const auto ids = supplementalIds(element);
                if (!subject || ids.empty())
                    throw std::runtime_error("a Fluent needs a Subject and its meaning as a supplemental semantic id");
                const auto index = subjectIndex(referenceOf(*subject));
                if (!index)
                    throw std::runtime_error("a Fluent's Subject is not an item of Subjects");
                const auto &state = stateOf(*index, "a Fluent");
                if (auto found = state.find(ids[0]); found != state.end() && !found->is_null())
                    return *found;
                throw UnknownOperand("the subject " + std::to_string(*index) + " has no state for " + ids[0]);
            }

            static double number(const json &value, const std::string &what)
            {
                if (value.is_number())
                    return value.get<double>();
                if (value.is_boolean())
                    return value.get<bool>() ? 1.0 : 0.0;
                if (value.is_string()) // a literal the store returns as text (xsd:unsignedShort, ...): as float() reads it
                {
                    const auto &text = value.get_ref<const std::string &>();
                    size_t used = 0;
                    try
                    {
                        const double parsed = std::stod(text, &used);
                        if (used == text.size())
                            return parsed;
                    }
                    catch (const std::exception &)
                    {
                    }
                }
                throw std::runtime_error(what + " is " + value.dump() + ", not a number");
            }

            json formula(const json &element)
            {
                const auto *text = child(element, "Text");
                if (!text || !text->contains("value") || !(*text)["value"].is_string())
                    throw std::runtime_error("a Formula needs a Text");
                std::vector<double> values;
                if (const auto *arguments = child(element, "Arguments"))
                    for (const auto &argument : children(*arguments))
                    {
                        const auto &first = argument.value("first", json::object());
                        json value;
                        if (const auto index = subjectIndex(first))
                        {
                            // a subject's element, by its meaning
                            const auto ids = supplementalIds(argument);
                            if (ids.empty())
                                throw std::runtime_error("an Argument of a Formula on a subject needs its meaning");
                            const auto &state = stateOf(*index, "an Argument");
                            const auto found = state.find(ids[0]);
                            if (found == state.end())
                                throw UnknownOperand("the subject " + std::to_string(*index) + " has no state for " + ids[0]);
                            value = *found;
                        }
                        else
                            value = reference(argument.value("second", json::object()));
                        values.push_back(number(value, "an Argument of '" + (*text)["value"].get<std::string>() + "'"));
                    }
                return evaluateFormula((*text)["value"].get<std::string>(), values);
            }

            /// The value of an operand element: a Property, a ReferenceElement, a Fluent or a Formula.
            json operandOf(const json &element)
            {
                const std::string type = element.value("modelType", "");
                if (type == "Property")
                    return valueOnly(element);
                if (type == "ReferenceElement")
                    return reference(referenceOf(element));
                if (type == "SubmodelElementCollection")
                {
                    if (child(element, "Text"))
                        return formula(element);
                    if (semanticId(element) == FLUENT || child(element, "Subject"))
                        return fluent(element);
                }
                throw std::runtime_error("the operand " + describe(element) + " is not a value, a reference, a formula or a Fluent");
            }

            json operand(const json &holder, const std::vector<std::string> &names)
            {
                for (const auto &name : names)
                    if (const auto *element = child(holder, name))
                        return operandOf(*element);
                throw std::runtime_error(describe(holder) + " has no operand");
            }

            /// An End effect that assigns a Fluent a value we can evaluate now: the state after the action.
            void apply(const json &term)
            {
                if (!hasSupplementalId(term, ASSIGN))
                    return;
                const auto *target = child(term, "Term_00");
                const auto *value = child(term, "Term_01");
                if (!target || !value || semanticId(*target) != FLUENT)
                    return;
                const auto *subject = child(*target, "Subject");
                const auto ids = supplementalIds(*target);
                if (!subject || ids.empty())
                    return;
                const auto index = subjectIndex(referenceOf(*subject));
                if (!index || *index >= state_.size())
                    return;
                try
                {
                    state_[*index][ids[0]] = operandOf(*value);
                }
                catch (const UnknownOperand &)
                {
                    // known only to a later reader of the state (an output the Operation does not answer)
                }
            }

            static bool compare(const std::string &op, const json &left, const json &right)
            {
                if (op == "eq")
                    return left == right;
                if (op == "neq")
                    return left != right;
                int order;
                if (left.is_number() && right.is_number())
                {
                    const double l = left.get<double>(), r = right.get<double>();
                    order = l < r ? -1 : (l > r ? 1 : 0);
                }
                else if (left.is_string() && right.is_string())
                    order = left.get<std::string>().compare(right.get<std::string>());
                else
                    throw std::runtime_error("cannot order " + left.dump() + " and " + right.dump());
                if (op == "lt")
                    return order < 0;
                if (op == "leq")
                    return order <= 0;
                if (op == "gt")
                    return order > 0;
                if (op == "geq")
                    return order >= 0;
                throw std::runtime_error("unknown relation " + op);
            }

            bool holds(const json &term)
            {
                const std::string sid = semanticId(term);
                if (sid == AND || sid == OR)
                {
                    bool result = sid == AND;
                    for (const auto &t : children(term))
                    {
                        const bool h = holds(t); // every term is evaluated: an unknown one is an error either way
                        result = sid == AND ? (result && h) : (result || h);
                    }
                    return result;
                }
                if (sid == NOT)
                {
                    bool any = false;
                    for (const auto &t : children(term))
                        any = holds(t) || any;
                    return !any;
                }
                if (sid != RELATION && !child(term, "Term_00"))
                    throw std::runtime_error("the condition term " + describe(term) + " is not a relation");
                std::string op;
                for (const auto &id : supplementalIds(term))
                    if (id.find('#') != std::string::npos)
                        op = id.substr(id.rfind('#') + 1);
                if (op.empty())
                    throw std::runtime_error("the relation " + describe(term) + " has no operator");
                const json left = operand(term, {"Term_00"});
                const json right = operand(term, {"Term_01"});
                if (op == "in" || op == "notin")
                {
                    bool inside;
                    if (right.is_object() && right.contains("min") && right.contains("max"))
                    {
                        const double v = number(left, "the left of " + op), lo = number(right["min"], "a Range's min"),
                                     hi = number(right["max"], "a Range's max");
                        inside = lo <= v && v <= hi;
                    }
                    else if (left.is_array())
                        inside = std::find(left.begin(), left.end(), right) != left.end();
                    else
                        inside = left == right; // a set of one
                    return op == "in" ? inside : !inside;
                }
                if ((op == "lt" || op == "gt") && right.is_object() && right.contains("min") && right.contains("max"))
                {
                    // Draft 13: below a Range's min (an underfilled unit), above its max.
                    const double v = number(left, "the left of " + op);
                    return op == "lt" ? v < number(right["min"], "a Range's min") : v > number(right["max"], "a Range's max");
                }
                return compare(op, left, right);
            }
        };
    } // namespace

    double evaluateFormula(const std::string &text, const std::vector<double> &arguments)
    {
        return FormulaParser(text, arguments).parse();
    }

    json callInputs(const CallModel &model, const json &subjects, const json &planned)
    {
        if (model.call.is_null())
            throw std::runtime_error("the capability has no SkillInvocation");
        return Evaluation(model, subjects, json::object()).inputs(planned);
    }

    CallReply callReply(const CallModel &model, const json &outputs)
    {
        if (model.call.is_null())
            throw std::runtime_error("the capability has no SkillInvocation");
        return Evaluation(model, json::array(), outputs).reply();
    }

    std::optional<std::string> callOutcome(const CallModel &model, const json &outputs, const json &subjects)
    {
        return Evaluation(model, subjects, outputs).outcome();
    }
}
