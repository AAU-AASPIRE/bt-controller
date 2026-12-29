#include "exec/compile.h"

#include "exec/capability.h"
#include "exec/claim.h"
#include "exec/scheduling.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <regex>
#include <sstream>

namespace exec::compile
{
    namespace
    {
        using reading::Capability;
        using reading::Operand;
        using reading::Subject;
        using reading::Term;

        const nlohmann::json EMPTY = nlohmann::json::array();
        const std::string LAB = reading::LAB;
        const std::string STATE = "https://smartproductionlab.aau.dk/state";
        const std::string PROVENANCE = STATE + "/provenance";
        const std::string RECORD = "https://smartproductionlab.aau.dk/dmp/state#";
        const std::string XSD = "http://www.w3.org/2001/XMLSchema#";
        const std::string OCCUPYING = LAB + "Occupying", RELEASING = LAB + "Releasing", DISMISSING = LAB + "Dismissing";
        const std::string OCCUPIED_BY = LAB + "OccupiedBy", SERVES = LAB + "Serves", TASK = LAB + "Task";
        const std::map<std::string, std::string> COMPARISONS = {{"eq", "="}, {"neq", "!="}, {"lt", "<"},
                                                                {"leq", "<="}, {"gt", ">"}, {"geq", ">="}};
        const std::string CLAIM_WAIT_MS = "900000"; // a unit waits this long for a resource another holds (PT15M)
        const std::string CLAIM_RETRY_MS = "200";   // the pause before a refused claim is made again
        const std::string BASE = "https://smartproductionlab.aau.dk/";
        const std::string CATALOG = BASE + "aas/types/";
        const std::string RESOURCE_TYPE = BASE + "Resource";
        const std::string TASK_TYPE = BASE + "Task";       // a task AAS (D64 (4)): work that makes no unit

        std::string iri(const std::string &value) { return "<" + value + ">"; }

        /// tree.py's name_of: the subject's name, non-alphanumerics as _, stripped of _, lower case.
        std::string nameOf(const std::string &name)
        {
            std::string out;
            for (unsigned char c : name)
                out += (std::isalnum(c) || c == '_') ? static_cast<char>(std::tolower(c)) : '_';
            const auto first = out.find_first_not_of('_');
            if (first == std::string::npos)
                return "";
            return out.substr(first, out.find_last_not_of('_') - first + 1);
        }

        std::string word(const std::string &text)
        {
            std::string out;
            for (unsigned char c : text)
                out += (std::isalnum(c) || c == '_') ? static_cast<char>(std::tolower(c)) : '_';
            return out;
        }

        std::string two(size_t index)
        {
            char buffer[16];
            std::snprintf(buffer, sizeof buffer, "%02zu", index);
            return buffer;
        }

        std::vector<std::string> allSupplemental(const nlohmann::json &element)
        {
            std::vector<std::string> found;
            for (const auto &reference : element.value("supplementalSemanticIds", EMPTY))
                for (const auto &key : reference.value("keys", EMPTY))
                    found.push_back(key.value("value", ""));
            return found;
        }

        const nlohmann::json &childrenOf(const nlohmann::json &element)
        {
            if (element.contains("submodelElements") && element["submodelElements"].is_array())
                return element["submodelElements"];
            if (element.contains("value") && element["value"].is_array())
                return element["value"];
            return EMPTY;
        }

        std::string join(const std::vector<std::string> &parts, const std::string &by)
        {
            std::string out;
            for (size_t i = 0; i < parts.size(); ++i)
                out += (i ? by : "") + parts[i];
            return out;
        }

        std::vector<std::string> split(const std::string &text, char by)
        {
            std::vector<std::string> parts;
            std::string current;
            std::istringstream in(text);
            while (std::getline(in, current, by))
                parts.push_back(current);
            return parts;
        }

        /// A Python json.dumps of a value with its default separators (", ", ": "), for the ports tree.py writes so.
        std::string pyJson(const nlohmann::json &value)
        {
            if (value.is_array())
            {
                std::vector<std::string> items;
                for (const auto &v : value)
                    items.push_back(pyJson(v));
                return "[" + join(items, ", ") + "]";
            }
            if (value.is_object())
            {
                std::vector<std::string> items;
                for (const auto &[k, v] : value.items())
                    items.push_back(nlohmann::json(k).dump(-1, ' ', true) + ": " + pyJson(v));
                return "{" + join(items, ", ") + "}";
            }
            if (value.is_number_float())
                return pyFloat(value.get<double>());
            return value.dump(-1, ' ', true);
        }

        struct Step
        {
            std::string action;
            const Capability *capability = nullptr;
            std::map<int, std::string> bound;
            std::optional<std::string> within;
            std::vector<graph::Input> inputs;
            std::string role;
        };

        struct Output // a value only the call answers
        {
        };

        class TreeCompiler;

        /// What a state variable is of or refers to, in a query: its term there ($name or an IRI), and the identity.
        struct Named
        {
            std::string term, identity;
        };

        /// The subjects of the terms being written where those are not the leaf's own: a Derivation's (`of`: the variable
        /// it derives), each what the term it stands in for says.
        struct Frame
        {
            std::string of;
            const std::vector<Subject> *subjects;
            std::vector<std::optional<Named>> named;
        };

        class Scope
        {
        public:
            Scope(TreeCompiler &c, const Step &step, std::optional<std::string> results = std::nullopt)
                : c_(c), step_(step), results_(std::move(results)) {}

            std::map<std::string, std::string> used;

            std::string fresh(const std::string &stem = "v") { return "?" + stem + std::to_string(++n_); }
            std::string var(int index);
            std::string holder(int index);
            /// What an operand refers to: a subject, an element, an IRI.
            Named named(const Operand &operand);
            /// The number a Formula gives, as an expression; `reads` gets the patterns that read its arguments.
            std::string expression(const Operand &formula, std::string &reads);
            const reading::Knowledge *variable(int index, const std::string &prop);
            const std::string &bound(int index) const
            {
                if (!frames_.empty())
                    return inFrame(index).identity;
                auto it = step_.bound.find(index);
                if (it == step_.bound.end())
                    throw Refused(step_.capability->path + ": subject " + std::to_string(index) + " is bound to nothing");
                return it->second;
            }
            std::string bindings() const
            {
                std::vector<std::string> parts;
                for (const auto &[k, v] : used)
                    parts.push_back(k + "=" + v);
                return join(parts, ";");
            }
            std::string value(const Operand &operand, bool numeric);
            std::optional<std::string> source()
            {
                if (!results_)
                    return std::nullopt;
                used["invocation"] = "{" + *results_ + "invocation}";
                return std::string("$invocation");
            }
            std::string kind(int index, const std::string &prop);
            const Capability &capability() const { return *step_.capability; }
            const Step &step() const { return step_; }

            /// Writes terms with other subjects than the leaf's, while it lives.
            class Within
            {
            public:
                Within(Scope &scope, Frame frame) : scope_(scope)
                {
                    for (const auto &outer : scope.frames_)
                        if (!frame.of.empty() && outer.of == frame.of)
                            throw Refused(frame.of + " is derived from itself");
                    scope.frames_.push_back(std::move(frame));
                }
                ~Within() { scope_.frames_.pop_back(); }
                Within(const Within &) = delete;
                Within &operator=(const Within &) = delete;

            private:
                Scope &scope_;
            };

        private:
            const Named &inFrame(int index) const
            {
                const auto &frame = frames_.back();
                if (index < 0 || index >= static_cast<int>(frame.named.size()) || !frame.named[index])
                    throw Refused(step_.capability->path + ": a term on no subject of " + (frame.of.empty() ? "its claim" : frame.of));
                return *frame.named[index];
            }
            std::vector<Frame> frames_;
            TreeCompiler &c_;
            const Step &step_;
            std::optional<std::string> results_;
            int n_ = 0;
        };

        std::string write(const std::string &s, const std::string &p, const std::optional<std::string> &value,
                          Scope &scope, const std::optional<std::pair<std::string, std::string>> &add = std::nullopt,
                          const std::string &reads = "", // what `add` reads of the store besides the old value
                          const std::optional<bool> &member = std::nullopt) // of a set: `value` into it (true) or out of it, the others stay
        {
            const auto old = scope.fresh("old"), fresh_new = scope.fresh("new"), record = scope.fresh("record"),
                       rp = scope.fresh("rp"), ro = scope.fresh("ro");
            const auto g = iri(STATE), pg = iri(PROVENANCE);
            const auto source = scope.source();
            const auto fields = record + " <" + RECORD + "subject> " + s + " ; <" + RECORD + "property> " + p + " ; <" +
                                RECORD + "writer> $writer ; <" + RECORD + "time> $time" +
                                (source ? " ; <" + RECORD + "source> " + *source : "");
            const auto where_old = "GRAPH " + g + " { " + s + " " + p + " " + old + " }";
            std::optional<std::string> inserted;
            std::string where, removed = "GRAPH " + g + " { " + s + " " + p + " " + old + " } ";
            if (member)
            {
                removed = *member ? "" : "GRAPH " + g + " { " + s + " " + p + " " + *value + " } ";
                inserted = *member ? value : std::nullopt;
            }
            else if (add)
            {
                inserted = fresh_new;
                where = where_old + reads + " BIND(" + old + " " + add->first + " " + add->second + " AS " + fresh_new + ")";
            }
            else
            {
                inserted = value;
                where = "OPTIONAL { " + where_old + " }";
            }
            const auto insert = (inserted ? "GRAPH " + g + " { " + s + " " + p + " " + *inserted + " } " : std::string()) +
                                "GRAPH " + pg + " { " + fields + " }";
            return "DELETE { " + removed + "GRAPH " + pg + " { " + record + " " + rp +
                   " " + ro + " } } INSERT { " + insert + " } WHERE { " + where +
                   R"( BIND(IRI(CONCAT("urn:dmp:state:", SHA256(CONCAT(STR()" + s + R"(), "\n", STR()" + p +
                   "))))) AS " + record + ") OPTIONAL { GRAPH " + pg + " { " + record + " <" + RECORD + "subject> " + s +
                   " ; <" + RECORD + "property> " + p + " ; " + rp + " " + ro + " } } }"; // found by these, not all read
        }

        void flatConditions(const std::vector<Term> &terms, std::vector<const Term *> &out)
        {
            for (const auto &t : terms)
                if (t.kind == Term::Kind::And)
                    flatConditions(t.terms, out);
                else
                    out.push_back(&t);
        }

        void flatEffects(const std::vector<Term> &terms, std::vector<const Term *> &out)
        {
            for (const auto &t : terms)
                if (t.kind == Term::Kind::And)
                    flatEffects(t.terms, out);
                else if (t.kind == Term::Kind::OneOf)
                    for (const auto &o : t.outcomes)
                        flatEffects(o.effects, out);
                else if (t.kind == Term::Kind::Effect)
                    out.push_back(&t);
        }

        /// Whether a subject of the capability is its own resource (or an element of it), the task or the unit: no other resource.
        bool ownSubject(const Capability &c, int index)
        {
            if (index < 0 || index >= static_cast<int>(c.subjects.size()))
                return false;
            const auto &s = c.subjects[index];
            if (s.kind == Subject::Kind::Fixed)
                return s.target == c.aas || s.target.compare(0, c.aas.size() + 1, c.aas + "/") == 0;
            return s.kind == Subject::Kind::Runtime &&
                   (s.target == TASK || (s.target.size() >= 7 && s.target.compare(s.target.size() - 7, 7, "Product") == 0));
        }

        /// Whether everything a condition is about is `ownSubject`.
        bool ownCondition(const Capability &c, const Term &t)
        {
            return (t.kind != Term::Kind::Condition || ownSubject(c, t.subject)) &&
                   std::all_of(t.terms.begin(), t.terms.end(), [&](const auto &x) { return ownCondition(c, x); });
        }

        /// `terms` without the conditions that a resource is occupied for the task, of those `which` says it of.
        std::vector<Term> withoutOccupancy(const Capability &c, const std::vector<Term> &terms, const std::function<bool(int)> &which)
        {
            std::vector<Term> kept;
            for (const auto &t : terms)
                if (t.kind == Term::Kind::And)
                {
                    auto inner = t;
                    inner.terms = withoutOccupancy(c, t.terms, which);
                    if (!inner.terms.empty())
                        kept.push_back(std::move(inner));
                }
                else if (!(t.kind == Term::Kind::Condition && t.property == OCCUPIED_BY && t.op == "eq" &&
                           t.operand.kind == Operand::Kind::Subject && t.operand.index >= 0 &&
                           t.operand.index < static_cast<int>(c.subjects.size()) && c.subjects[t.operand.index].target == TASK &&
                           which(t.subject)))
                    kept.push_back(t);
            return kept;
        }

        /// A Releasing as what a failed unit's task holds is let go by (17.4, draft 29): of its Pre what is about the resource
        /// itself, the unit and the task. What another resource has to have done first (the shuttle has left the module, D86)
        /// it will not do by itself any more: it stands there with the failed unit.
        Capability letGo(const Capability &c)
        {
            std::vector<const Term *> pre;
            flatConditions(c.pre, pre);
            Capability own = c;
            own.pre.clear();
            for (const auto *t : pre)
                if (ownCondition(c, *t))
                    own.pre.push_back(*t);
            return own;
        }

        /// Whether the capability's own conditions or effects name another resource (the shuttle the unit is on).
        bool namesAnother(const Capability &c)
        {
            const std::function<bool(const Term &)> names = [&](const Term &t)
            {
                return ((t.kind == Term::Kind::Condition || t.kind == Term::Kind::Effect) &&
                        (!ownSubject(c, t.subject) || (t.operand.kind == Operand::Kind::Subject && !ownSubject(c, t.operand.index)))) ||
                       std::any_of(t.terms.begin(), t.terms.end(), names);
            };
            return std::any_of(c.pre.begin(), c.pre.end(), names) || std::any_of(c.end.begin(), c.end.end(), names);
        }

        /// Whether the leaf waits for its turn at a resource.
        bool takesTurns(const std::map<std::string, std::string> &leaf)
        {
            static const std::set<std::string> TURNS = {"OccupyLeaf", "TakeLeaf", "HoldLeaf"};
            return TURNS.count(leaf.at("ID")) > 0;
        }

        /// `terms` without those that read a subject of `unbound`: nothing in the graph is what they are about.
        std::vector<Term> without(const std::vector<Term> &terms, const std::set<int> &unbound)
        {
            const std::function<bool(const Term &)> reads = [&](const Term &t)
            {
                return unbound.count(t.subject) || (t.operand.kind == Operand::Kind::Subject && unbound.count(t.operand.index)) ||
                       std::any_of(t.terms.begin(), t.terms.end(), reads);
            };
            std::vector<Term> kept;
            for (const auto &t : terms)
                if (t.kind == Term::Kind::And)
                {
                    auto inner = t;
                    inner.terms = without(t.terms, unbound);
                    if (!inner.terms.empty())
                        kept.push_back(std::move(inner));
                }
                else if (!reads(t))
                    kept.push_back(t);
            return kept;
        }

        /// An Occupying or a Releasing as a run makes it for itself (D93): of its Pre what is about the resource and whom it serves,
        /// nothing of a unit nor of what carries one.
        Capability forNoUnit(const Capability &c)
        {
            std::set<int> none;
            for (size_t s = 0; s < c.subjects.size(); ++s)
                if (c.subjects[s].kind == Subject::Kind::Runtime && c.subjects[s].target != TASK)
                    none.insert(static_cast<int>(s));
            Capability own = c;
            own.pre = without(own.pre, none);
            return own;
        }

        class TreeCompiler
        {
        public:
            TreeCompiler(const reading::Environment &line, const reading::Reading &reading, const std::string &product,
                         std::map<std::string, nlohmann::json> unit)
                : line_(line), reading_(reading), product_(product), unit_(std::move(unit)) {}

            std::vector<std::string> unwritten;

            // ── the model ──
            const nlohmann::json &element(const std::string &identity) const
            {
                const auto *found = line_.elementAt(identity);
                if (!found)
                    throw Refused("no element " + identity);
                return *found;
            }

            double number(const std::string &identity) const
            {
                const auto &e = element(identity);
                const auto &v = e.value("value", nlohmann::json());
                try
                {
                    return v.is_number() ? v.get<double>() : std::stod(v.get<std::string>());
                }
                catch (const std::exception &)
                {
                    throw Refused(identity + " holds no number");
                }
            }

            const reading::Knowledge *variable(const std::string &subject, const std::string &prop) const
            {
                for (const auto &k : reading_.knowledge)
                    if (k.property == prop && k.subject && *k.subject == subject)
                        return &k;
                if (subject == UNIT_KEY)
                    for (const auto &k : reading_.knowledge)
                        if (k.property == prop && !k.subject)
                            return &k;
                return nullptr;
            }

            std::string kind(const std::string &subject, const std::string &prop) const
            {
                const auto *found = variable(subject, prop);
                return found ? found->kind : "asserted";
            }

            bool isDerived(const std::string &prop) const
            {
                return std::any_of(reading_.knowledge.begin(), reading_.knowledge.end(),
                                   [&](const auto &k) { return k.property == prop && k.kind == "derived"; });
            }

            std::string valueType(const std::string &prop) const
            {
                for (const auto &k : reading_.knowledge)
                    if (k.property == prop)
                        return k.value_type;
                return "";
            }

            /// The product's requirement with `meaning`: its value (a number, a boolean, a text: what a reference names; null for a
            /// range) and its path.
            std::pair<nlohmann::json, std::string> requirement(const std::string &meaning, const std::string &capability_meaning,
                                                                      const std::optional<std::string> &within) const
            {
                struct Found
                {
                    int rank;
                    const nlohmann::json *value;
                    std::string path;
                };
                std::vector<Found> found;
                for (const auto *sm : line_.submodelsOf(product_))
                    for (const auto &container : childrenOf(*sm))
                        for (const auto &capability : childrenOf(container))
                        {
                            const nlohmann::json *set = nullptr, *marker = nullptr;
                            for (const auto &c : childrenOf(capability))
                            {
                                if (c.value("idShort", "") == "PropertySet")
                                    set = &c;
                                if (!marker && c.value("modelType", "") == "Capability")
                                    marker = &c;
                            }
                            if (!set)
                                continue;
                            for (const auto &prop : childrenOf(*set))
                                for (const auto &value : childrenOf(prop))
                                {
                                    const auto vs = allSupplemental(value), ps = allSupplemental(prop);
                                    if (std::find(vs.begin(), vs.end(), meaning) == vs.end() &&
                                        std::find(ps.begin(), ps.end(), meaning) == ps.end())
                                        continue;
                                    const auto path = join({sm->value("idShort", ""), container.value("idShort", ""),
                                                            capability.value("idShort", ""), "PropertySet",
                                                            prop.value("idShort", ""), value.value("idShort", "")}, "/");
                                    const bool mine = within && path.rfind(*within + "/", 0) == 0;
                                    const auto ms = marker ? allSupplemental(*marker) : std::vector<std::string>{};
                                    const int rank = mine ? 0 : std::find(ms.begin(), ms.end(), capability_meaning) != ms.end() ? 1 : 2;
                                    found.push_back({rank, &value, path});
                                }
                        }
                if (found.empty())
                    throw Refused("the product states no " + meaning);
                std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.rank < b.rank; });
                const auto &value = *found[0].value;
                if (value.value("modelType", "") == "Range")
                    return {nullptr, found[0].path};
                const auto &v = value.value("value", nlohmann::json());
                const auto type = value.value("valueType", "xs:string");
                if (v.is_number())
                    return {v.get<double>(), found[0].path};
                if (type == "xs:boolean")
                    return {v.is_boolean() ? v.get<bool>() : v == "true" || v == "1", found[0].path};
                if (type == "xs:anyURI" || type == "xs:string")
                    return {v, found[0].path};
                return {std::stod(v.get<std::string>()), found[0].path};
            }

            /// skill.py's capability_reference: the ModelReference keys of the element at `path` of the AAS `aas`.
            nlohmann::json reference(const std::string &aas, const std::string &path) const
            {
                const auto parts = split(path, '/');
                const nlohmann::json *node = nullptr;
                for (const auto *sm : line_.submodelsOf(aas))
                    if (sm->value("idShort", "") == parts[0])
                    {
                        node = sm;
                        break;
                    }
                if (!node)
                    throw Refused("no submodel " + parts[0] + " in " + aas);
                auto keys = nlohmann::json::array({{{"type", "Submodel"}, {"value", (*node)["id"]}}});
                for (size_t i = 1; i < parts.size(); ++i)
                {
                    const nlohmann::json *next = nullptr;
                    for (const auto &c : childrenOf(*node))
                        if (c.is_object() && c.value("idShort", "") == parts[i])
                        {
                            next = &c;
                            break;
                        }
                    if (!next)
                        throw Refused("no element " + parts[i] + " on " + path);
                    keys.push_back({{"type", (*next)["modelType"]}, {"value", parts[i]}});
                    node = next;
                }
                return keys;
            }

            const nlohmann::json &at(const std::string &aas, const std::string &path) const
            {
                const auto parts = split(path, '/');
                const nlohmann::json *node = nullptr;
                for (const auto *sm : line_.submodelsOf(aas))
                    if (sm->value("idShort", "") == parts[0])
                        node = sm;
                for (size_t i = 1; node && i < parts.size(); ++i)
                {
                    const nlohmann::json *next = nullptr;
                    for (const auto &c : childrenOf(*node))
                        if (c.is_object() && c.value("idShort", "") == parts[i])
                            next = &c;
                    node = next;
                }
                if (!node)
                    throw Refused("no element " + path + " in " + aas);
                return *node;
            }

            // ── conditions ──
            std::string pattern(const Term &term, Scope &scope)
            {
                if (term.kind == Term::Kind::And)
                {
                    std::vector<std::string> parts;
                    for (const auto &t : term.terms)
                        parts.push_back(pattern(t, scope));
                    return join(parts, " ");
                }
                if (term.kind == Term::Kind::Or)
                {
                    std::vector<std::string> parts;
                    for (const auto &t : term.terms)
                        parts.push_back("{ " + pattern(t, scope) + " }");
                    return join(parts, " UNION ");
                }
                if (term.kind == Term::Kind::Not)
                {
                    const auto &inner = term.terms.at(0);
                    return "FILTER NOT EXISTS { " + (inner.kind == Term::Kind::Exists ? there(inner, scope) : pattern(inner, scope)) + " }";
                }
                if (term.kind == Term::Kind::Exists)
                    return "FILTER EXISTS { " + there(term, scope) + " }";
                if (term.kind != Term::Kind::Condition)
                    throw Refused(scope.capability().path + ": a term that is no condition in a condition (" + term.path + ")");
                if (term.op == "unchanged")
                    return "";
                // what a place is occupied by is what its resource is (execution model 17.4)
                const auto s = term.property == OCCUPIED_BY ? scope.holder(term.subject) : scope.var(term.subject);
                if (const auto *variable = scope.variable(term.subject, term.property); variable && variable->kind == "derived")
                    return derived(term, *variable, scope);
                Operand counted; // against what another state variable holds (as much as is wanted): the formula of it alone
                counted.kind = Operand::Kind::Formula;
                counted.text = "$0";
                counted.arguments = {term.operand};
                const bool fluent = term.operand.kind == Operand::Kind::Fluent && valueType(term.property) == "number";
                const bool formula = fluent || term.operand.kind == Operand::Kind::Formula;
                const bool numeric = formula || (term.operand.kind == Operand::Kind::Literal && term.operand.type == "number") ||
                                     valueType(term.property) == "number";
                std::string reads;
                const auto value = formula ? "(" + scope.expression(fluent ? counted : term.operand, reads) + ")" : scope.value(term.operand, numeric);
                const auto p = iri(term.property);
                if (numeric)
                {
                    if (!COMPARISONS.count(term.op))
                        throw Refused(term.path + ": " + term.op + " in a query");
                    const auto v = scope.fresh();
                    return "GRAPH <" + STATE + "> { " + s + " " + p + " " + v + " }" + reads + " FILTER(" + v + " " +
                           COMPARISONS.at(term.op) + " " + value + ")";
                }
                if (term.op == "eq" || term.op == "in") // in a set: one of its values
                    return "GRAPH <" + STATE + "> { " + s + " " + p + " " + value + " }";
                if (term.op == "neq" || term.op == "notin")
                    return "FILTER NOT EXISTS { GRAPH <" + STATE + "> { " + s + " " + p + " " + value + " } }";
                throw Refused(term.path + ": " + term.op + " in a query");
            }

            /// What an Exists asks: something in the store its body holds of. What kind of thing it is the store does not say, as
            /// of a run-time subject; so its body has to name it: a value it has, or whose value it is.
            std::string there(const Term &term, Scope &scope)
            {
                std::vector<const Term *> body;
                flatConditions(term.terms, body);
                const auto names = [&](const Term *t)
                {
                    return t->kind == Term::Kind::Condition && t->op != "unchanged" && t->op != "neq" &&
                           (t->subject == term.subject || (t->operand.kind == Operand::Kind::Subject && t->operand.index == term.subject));
                };
                if (std::none_of(body.begin(), body.end(), names))
                    throw Refused(scope.capability().path + ": an Exists whose body names nothing it holds of (" + term.path + ")");
                std::vector<std::string> parts;
                for (const auto &t : term.terms)
                    if (auto p = pattern(t, scope); !p.empty())
                        parts.push_back(p);
                return join(parts, " ");
            }

            /// A term on a derived variable (7.2): what its Derivation holds instead, its subject 0 the term's subject and, of
            /// one whose value is a reference, its subject 1 the term's value. The store has no value of it.
            std::string derived(const Term &term, const reading::Knowledge &variable, Scope &scope)
            {
                if (!variable.derivation || variable.derivation->subjects.empty())
                    throw Refused(term.path + ": " + variable.property + " is derived, and " + variable.path + " of " +
                                  variable.aas + " does not say how (no Derivation)");
                if (term.op != "eq" && term.op != "neq")
                    throw Refused(term.path + ": " + term.op + " on a derived variable");
                const auto &derivation = *variable.derivation;
                Frame frame{variable.property, &derivation.subjects, {}};
                for (const auto &subject : derivation.subjects)
                    frame.named.push_back(subject.kind == Subject::Kind::Fixed
                                              ? std::optional<Named>(Named{iri(subject.target), subject.target})
                                              : std::nullopt);
                frame.named[0] = Named{scope.var(term.subject), scope.bound(term.subject)};
                bool holds = term.op == "eq";
                if (variable.value_type != "boolean" && derivation.ofReference())
                    frame.named[1] = scope.named(term.operand);
                else if (term.operand.kind == Operand::Kind::Literal && term.operand.value.is_boolean())
                    holds = holds == term.operand.value.get<bool>();
                else
                    throw Refused(term.path + ": a value " + variable.property + " cannot have");
                std::vector<std::string> parts;
                {
                    const Scope::Within within(scope, std::move(frame));
                    for (const auto &t : derivation.holds)
                        if (auto p = pattern(t, scope); !p.empty())
                            parts.push_back(p);
                }
                if (parts.empty())
                    throw Refused(term.path + ": the Derivation of " + variable.property + " holds nothing");
                const auto all = join(parts, " ");
                return holds ? all : "FILTER NOT EXISTS { " + all + " }";
            }

            /// An expression that is true where the store contradicts the term: it has a value, and that does not fit; with
            /// `fits`, where it has one that does. Empty where nothing can.
            std::string contradicted(const Term &term, Scope &scope, bool fits = false)
            {
                if (term.kind == Term::Kind::And || term.kind == Term::Kind::Or)
                {
                    const bool all = (term.kind == Term::Kind::And) == fits; // it takes each of them, or one
                    std::vector<std::string> parts;
                    for (const auto &t : term.terms)
                        if (auto one = contradicted(t, scope, fits); !one.empty())
                            parts.push_back(one);
                        else if (all)
                            return "";
                    return parts.empty() ? "" : "(" + join(parts, all ? " && " : " || ") + ")";
                }
                if (term.kind == Term::Kind::Not)
                    return contradicted(term.terms.at(0), scope, !fits);
                if (term.kind == Term::Kind::Exists)
                    return fits ? "EXISTS { " + there(term, scope) + " }" : ""; // that there is none may only be unknown
                if (term.op == "unchanged")
                    return "";
                const auto known = scope.fresh("known");
                const auto asked = pattern(term, scope);
                return "(EXISTS { GRAPH <" + STATE + "> { " + scope.var(term.subject) + " " + iri(term.property) + " " + known +
                       " } } && " + (fits ? "" : "NOT ") + "EXISTS { " + asked + " })";
            }

            /// Whether what comes with a claim's turn may begin (execution model 17.4), a row where it may: nobody else is on
            /// the resource, or (?held) a task that serves a unit is, which goes by its own graph, and the resource could be
            /// claimed but for that: the store contradicts no term of the claim's Pre about the resource itself (17.5),
            /// those aside on what the graph changes (`changing`). So not one an operator's session is on, nor one that a
            /// failed task took out of production. On $occupied and $task.
            /// For a use of the run's (`run`, D93), on $occupied and $occupant: nobody else is on it, or a task that serves a unit is,
            /// and it is fit; which unit of the run has it, its ledger says.
            std::string approach(const Step &claim, const std::set<std::string> &changing, bool run)
            {
                Scope scope(*this, claim);
                const auto &capability = *claim.capability;
                Frame frame{"", &capability.subjects, {}};
                for (const auto &subject : capability.subjects)
                    frame.named.push_back(subject.kind == Subject::Kind::Fixed && subject.target == capability.aas
                                              ? std::optional<Named>(Named{"$occupied", capability.aas})
                                              : std::nullopt);
                const Scope::Within within(scope, std::move(frame));
                std::string unfit;
                for (const auto *term : claim::ownTerms(capability, changing))
                    if (const auto one = contradicted(*term, scope); !one.empty())
                        unfit += " || " + one;
                const auto on = "GRAPH <" + STATE + "> { $occupied <" + OCCUPIED_BY + "> ";
                if (run)
                    return "SELECT ?held WHERE { BIND(EXISTS { " + on + "?on } FILTER(?on != $occupant) } AS ?held) FILTER NOT EXISTS { " +
                           on + "?other } FILTER(?other != $occupant) FILTER NOT EXISTS { GRAPH <" + STATE + "> { ?other <" + SERVES +
                           "> ?unit } } }" + (unfit.empty() ? "" : " FILTER(!(" + unfit.substr(4) + "))") + " }";
                return "SELECT ?held WHERE { BIND(EXISTS { " + on + "?on } FILTER(?on != $task) } AS ?held) FILTER NOT EXISTS { " +
                       on + "?other } FILTER(?other != $task) FILTER(NOT EXISTS { GRAPH <" + STATE + "> { ?other <" + SERVES +
                       "> ?unit } }" + unfit + ") } }";
            }

            std::optional<std::string> ask(const std::vector<Term> &terms, Scope &scope)
            {
                std::vector<std::string> parts;
                for (const auto &t : terms)
                    if (auto p = pattern(t, scope); !p.empty())
                        parts.push_back(p);
                if (parts.empty())
                    return std::nullopt;
                return "ASK { " + join(parts, " ") + " }";
            }

            // ── effects ──
            std::pair<std::optional<std::string>, std::vector<std::string>> effects(const std::vector<Term> &terms, Scope &scope)
            {
                std::vector<std::string> operations, awaits;
                std::vector<const Term *> flat;
                std::function<void(const std::vector<Term> &)> walk = [&](const std::vector<Term> &ts)
                {
                    for (const auto &t : ts)
                        if (t.kind == Term::Kind::And)
                            walk(t.terms);
                        else if (t.kind == Term::Kind::Effect)
                            flat.push_back(&t);
                        else
                            throw Refused(scope.capability().path + ": a term that is no effect as an effect (" + t.path + ")");
                };
                walk(terms);
                for (const auto *e : flat)
                {
                    if (e->op == "measured")
                    {
                        skip(e->path);
                        continue;
                    }
                    const auto s = scope.var(e->subject);
                    const auto p = iri(e->property);
                    const auto kind = scope.kind(e->subject, e->property);
                    try
                    {
                        if (kind == "observed" && e->op == "clear")
                        {
                            awaits.push_back(cleared(*e, scope));
                            continue;
                        }
                        if (kind == "observed" || kind == "derived")
                        {
                            if (e->op != "assign")
                                throw Refused(e->path + ": " + e->op + " on an " + kind + " variable");
                            Term condition = *e;
                            condition.kind = Term::Kind::Condition;
                            condition.op = "eq";
                            awaits.push_back(*ask({condition}, scope));
                            continue;
                        }
                        const bool numeric = valueType(e->property) == "number";
                        if (e->op == "clear")
                            operations.push_back(write(s, p, std::nullopt, scope));
                        else if (e->op == "assign")
                        {
                            const auto value = scope.value(e->operand, numeric);
                            operations.push_back(write(s, p, value, scope));
                        }
                        else if (e->op == "add" || e->op == "remove")
                            operations.push_back(write(s, p, scope.value(e->operand, false), scope, std::nullopt, "", e->op == "add"));
                        else if (e->op == "increase" || e->op == "decrease")
                        {
                            std::string reads;
                            const auto value = e->operand.kind == Operand::Kind::Formula
                                                   ? "(" + scope.expression(e->operand, reads) + ")"
                                                   : scope.value(e->operand, true);
                            operations.push_back(write(s, p, std::nullopt, scope,
                                                       std::make_pair(std::string(e->op == "increase" ? "+" : "-"), value), reads));
                        }
                        else
                            throw Refused(e->path + ": " + e->op);
                    }
                    catch (const Output &)
                    {
                        skip(e->path);
                    }
                }
                std::optional<std::string> update;
                if (!operations.empty())
                    update = join(operations, " ;\n");
                return {update, awaits};
            }

            std::string cleared(const Term &effect, Scope &scope)
            {
                const auto s = scope.var(effect.subject), p = iri(effect.property);
                std::vector<const Term *> pre;
                flatConditions(scope.capability().pre, pre);
                const Term *required = nullptr;
                for (const auto *t : pre)
                    if (t->kind == Term::Kind::Condition && t->op == "eq" && t->property == effect.property &&
                        t->subject == effect.subject)
                    {
                        required = t;
                        break;
                    }
                const auto value = required ? scope.value(required->operand, false) : scope.fresh();
                return "ASK { FILTER NOT EXISTS { GRAPH <" + STATE + "> { " + s + " " + p + " " + value + " } } }";
            }

            void skip(const std::string &path)
            {
                if (std::find(unwritten.begin(), unwritten.end(), path) == unwritten.end())
                    unwritten.push_back(path);
            }

            // ── nodes ──
            nlohmann::json ending(const std::vector<Term> &terms, const Step &step, const std::string &results)
            {
                Scope scope(*this, step, results);
                auto [update, awaits] = effects(terms, scope);
                nlohmann::json found = nlohmann::json::object();
                if (update)
                    found["update"] = *update;
                if (!awaits.empty())
                    found["awaits"] = awaits;
                if (!scope.used.empty())
                    found["bindings"] = scope.bindings();
                return found;
            }

            nlohmann::json subjects(const Step &step) const
            {
                const auto &capability = *step.capability;
                auto found = nlohmann::json::array();
                for (size_t i = 0; i < capability.subjects.size(); ++i)
                {
                    const auto &s = capability.subjects[i];
                    const auto bound = step.bound.find(static_cast<int>(i));
                    if (s.kind == Subject::Kind::Requirement)
                    {
                        const auto [_, path] = requirement(s.target, capability.meaning, step.within);
                        found.push_back({{"id", s.target}, {"element", reference(product_, path)}});
                    }
                    else if (bound != step.bound.end() && bound->second == UNIT_KEY)
                        found.push_back({{"key", "unit"}});
                    else if (bound != step.bound.end() && bound->second == TASK_KEY)
                        found.push_back({{"key", "task"}});
                    else if (bound != step.bound.end() && bound->second == SESSION_KEY)
                        found.push_back({{"key", "session"}});
                    else if (bound != step.bound.end())
                        found.push_back({{"id", bound->second}});
                    else
                        throw Refused(capability.path + ": subject " + std::to_string(i) + " is bound to nothing");
                }
                return found;
            }

            std::optional<int> claimed(const Step &step) const
            {
                std::vector<const Term *> flat;
                flatEffects(step.capability->end, flat);
                for (const auto *t : flat)
                {
                    if (t->property != OCCUPIED_BY || t->op != "assign" || t->operand.kind != Operand::Kind::Subject)
                        continue;
                    const auto occupant = step.bound.find(t->operand.index);
                    const auto subject = step.bound.find(t->subject);
                    if (occupant != step.bound.end() && (occupant->second == TASK_KEY || occupant->second == SESSION_KEY) && subject != step.bound.end() &&
                        kind(subject->second, OCCUPIED_BY) == "observed")
                        return t->subject;
                }
                return std::nullopt;
            }

            /// The Start effects the store is to show (`shown`: on an observed or derived variable), or those written. What is
            /// shown follows from the call, so nothing is awaited before it (5.6, draft 29).
            std::vector<Term> atStart(const Step &step, bool shown)
            {
                std::vector<const Term *> flat;
                flatConditions(step.capability->start, flat);
                Scope scope(*this, step);
                std::vector<Term> found;
                for (const auto *t : flat)
                {
                    const auto kind = t->kind == Term::Kind::Effect ? scope.kind(t->subject, t->property) : "";
                    if ((kind == "observed" || kind == "derived") == shown)
                        found.push_back(*t);
                }
                return found;
            }

            std::map<std::string, std::string> action(const Step &step, size_t index)
            {
                const auto &capability = *step.capability;
                const auto label = stepName(index, step.action);
                std::map<std::string, std::string> used;
                const auto merge = [&](const Scope &scope)
                {
                    for (const auto &[name, value] : scope.used)
                    {
                        auto [it, added] = used.emplace(name, value);
                        if (!added && it->second != value)
                            throw Refused(capability.path + ": $" + name + " bound to " + it->second + " and " + value);
                    }
                };
                const auto check = [&](const std::vector<Term> &terms) -> std::string
                {
                    if (terms.empty())
                        return "";
                    Scope scope(*this, step);
                    const auto query = ask(terms, scope);
                    merge(scope);
                    return query.value_or("");
                };
                const auto pre = check(capability.pre);
                std::string start;
                if (const auto written = atStart(step, false); !written.empty())
                {
                    Scope scope(*this, step);
                    start = effects(written, scope).first.value_or("");
                    merge(scope);
                }
                const auto invariant = check(capability.invariant), post = check(capability.post);
                const auto results = "a" + two(index) + "_";
                const auto skill_subjects = subjects(step);
                std::vector<Term> end;
                const Term *oneof = nullptr;
                for (const auto &t : capability.end)
                    if (t.kind == Term::Kind::OneOf)
                        oneof = oneof ? oneof : &t;
                    else
                        end.push_back(t);
                auto endings = nlohmann::json::array();
                if (!oneof)
                {
                    auto found = ending(end, step, results);
                    found["outcome"] = "";
                    endings.push_back(found);
                }
                else
                    for (const auto &o : oneof->outcomes)
                    {
                        auto terms = end;
                        terms.insert(terms.end(), o.effects.begin(), o.effects.end());
                        auto found = ending(terms, step, results);
                        found["outcome"] = o.id;
                        endings.push_back(found);
                    }
                auto parameters = nlohmann::json::array();
                for (const auto &input : step.inputs)
                    if (input.value)
                    {
                        nlohmann::json value = *input.value;
                        try
                        {
                            size_t used_chars = 0;
                            const double number = std::stod(*input.value, &used_chars);
                            if (used_chars == input.value->size())
                                value = number;
                        }
                        catch (const std::exception &)
                        {
                        }
                        parameters.push_back({{"name", input.name}, {"value", value}});
                    }
                std::vector<std::string> binding_parts;
                for (const auto &[k, v] : used)
                    binding_parts.push_back(k + "=" + v);
                std::map<std::string, std::string> attrib = {
                    {"ID", "Leaf"}, {"_autoremap", "true"}, {"name", label}, {"node", label}, {"resource", capability.aas},
                    {"role", step.role}, {"bindings", join(binding_parts, ";")}, {"pre", pre}, {"start", start},
                    {"pre_awaited", ""}, {"started_with", ""}, {"invariant", invariant}, {"post", post},
                    {"capability", capability.path.empty() ? "" : reference(capability.aas, capability.path).dump()},
                    {"subjects", capability.path.empty() ? "" : skill_subjects.dump()},
                    {"call", capability.has_call ? callHash(at(capability.aas, capability.path + "/CapabilityRelations/SkillInvocation")) : ""},
                    {"parameters", parameters.empty() ? "" : pyJson(parameters)}, {"results", results},
                    {"outcomes", endings.dump()}, {"planned", ""}};
                if (const auto subject = claimed(step))
                {
                    attrib["ID"] = "OccupyLeaf";
                    attrib["occupies"] = step.bound.at(*subject);
                    attrib["wait_ms"] = CLAIM_WAIT_MS;
                    attrib["retry_ms"] = CLAIM_RETRY_MS;
                }
                return attrib;
            }

            std::map<std::string, std::string> admit()
            {
                static const Capability none;
                Step step{"admit", &none, {}, std::nullopt, {}, ""};
                Scope scope(*this, step);
                std::vector<std::string> operations = {write("$task", iri(SERVES), std::string("$unit"), scope)};
                for (const auto &[p, v] : unit_)
                    if (!v.is_null())
                        operations.push_back(write("$unit", iri(p), literal(v), scope));
                return {{"name", "Admit the unit"}, {"update", join(operations, " ;\n")}, {"bindings", "unit={unit};task={task}"}};
            }

            const reading::Environment &line() const { return line_; }
            const std::string &product() const { return product_; }

        private:
            const reading::Environment &line_;
            const reading::Reading &reading_;
            std::string product_;
            std::map<std::string, nlohmann::json> unit_;
        };

        std::string Scope::var(int index)
        {
            if (reading::isVariable(index))
                return "?any" + std::to_string(-2 - index);
            if (!frames_.empty())
                return inFrame(index).term;
            const auto &capability = *step_.capability;
            if (index < 0 || index >= static_cast<int>(capability.subjects.size()))
                throw Refused(capability.path + ": a term on no subject");
            const auto &subject = capability.subjects[index];
            if (subject.kind == Subject::Kind::Requirement)
                throw Refused(capability.path + ": a requirement as a state subject");
            const auto name = nameOf(subject.name);
            used[name] = bound(index);
            return "$" + name;
        }

        /// The variable of the AAS subject `index` is: itself, or for an element the one it is part of.
        std::string Scope::holder(int index)
        {
            const auto variable = var(index);
            if (reading::isVariable(index)) // it is whatever the store says it of
                return variable;
            const auto &identity = bound(index);
            const auto hash = identity.find('#');
            if (hash == std::string::npos)
                return variable;
            const auto owner = c_.line().owner(identity.substr(0, hash));
            if (owner.empty()) // a subject's own IRI may have a fragment and be no element
                return variable;
            if (variable.front() != '$')
                return iri(owner);
            const auto name = variable.substr(1) + "_holder";
            used[name] = owner;
            return "$" + name;
        }

        std::string Scope::kind(int index, const std::string &prop) { return c_.kind(bound(index), prop); }

        const reading::Knowledge *Scope::variable(int index, const std::string &prop)
        {
            if (!reading::isVariable(index))
                return c_.variable(bound(index), prop);
            if (c_.isDerived(prop))
                throw Refused(step_.capability->path + ": " + prop + ", which is derived, of whatever an Exists finds");
            return nullptr;
        }

        Named Scope::named(const Operand &operand)
        {
            if (operand.kind == Operand::Kind::Subject)
                return {var(operand.index), reading::isVariable(operand.index) ? "" : bound(operand.index)};
            if (operand.kind == Operand::Kind::Element)
                return {iri(operand.identity), operand.identity};
            if (operand.kind == Operand::Kind::Literal && operand.type == "iri")
                return {iri(operand.value.get<std::string>()), operand.value.get<std::string>()};
            throw Refused(step_.capability->path + ": a value that refers to nothing");
        }

        std::string Scope::expression(const Operand &formula, std::string &reads)
        {
            const auto refuse = [&](const std::string &why) -> std::string
            { throw Refused(step_.capability->path + ": the formula '" + formula.text + "' in a query: " + why); };
            std::vector<std::string> values;
            for (const auto &argument : formula.arguments)
            {
                if (argument.kind != Operand::Kind::Fluent)
                {
                    values.push_back(value(argument, true));
                    continue;
                }
                if (const auto *of = variable(argument.index, argument.property); of && of->kind == "derived")
                    refuse(argument.property + " is derived");
                values.push_back(fresh());
                reads += " GRAPH <" + STATE + "> { " + var(argument.index) + " " + iri(argument.property) + " " + values.back() + " }";
            }
            std::string out;
            const auto &text = formula.text;
            const auto digit = [&](std::size_t at) { return at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])); };
            for (std::size_t i = 0; i < text.size();)
            {
                if (std::isspace(static_cast<unsigned char>(text[i])))
                {
                    ++i;
                    continue;
                }
                out += out.empty() ? "" : " ";
                if (text[i] == '$' && digit(i + 1))
                {
                    std::size_t index = 0;
                    for (++i; digit(i); ++i)
                        index = index * 10 + static_cast<std::size_t>(text[i] - '0');
                    out += index < values.size() ? values[index] : refuse("no argument " + std::to_string(index));
                }
                else if (digit(i) || (text[i] == '.' && digit(i + 1)))
                {
                    std::size_t used = 0;
                    out += literal(std::stod(text.substr(i), &used));
                    i += used;
                }
                else if (std::string("+-*/()").find(text[i]) != std::string::npos)
                    out += text[i++];
                else
                    refuse(std::string("'") + text[i] + "' is not written as one");
            }
            return out.empty() ? refuse("nothing") : out;
        }

        std::string Scope::value(const Operand &operand, bool numeric)
        {
            const auto &capability = *step_.capability;
            if (operand.kind == Operand::Kind::Subject && reading::isVariable(operand.index))
                return var(operand.index);
            if (!frames_.empty() && (operand.kind == Operand::Kind::Subject || operand.kind == Operand::Kind::Parameter))
                return named(operand).term;
            switch (operand.kind)
            {
            case Operand::Kind::Literal:
                return literal(operand.value);
            case Operand::Kind::Subject:
            {
                if (operand.index < 0 || operand.index >= static_cast<int>(capability.subjects.size()))
                    throw Refused(capability.path + ": a value of no subject");
                const auto &subject = capability.subjects[operand.index];
                if (subject.kind == Subject::Kind::Requirement)
                {
                    const auto [found, _] = c_.requirement(subject.target, capability.meaning, step_.within);
                    if (found.is_null())
                        throw Refused(capability.path + ": a range as a value");
                    return literal(found);
                }
                return var(operand.index);
            }
            case Operand::Kind::Element:
                return numeric ? literal(c_.number(operand.identity)) : iri(operand.identity);
            case Operand::Kind::Parameter:
            {
                const reading::CallInput *source = nullptr;
                for (const auto &input : capability.inputs)
                    if (input.target == operand.target)
                    {
                        source = &input;
                        break;
                    }
                if (operand.output || !source)
                {
                    if (!results_)
                        throw Output{};
                    const auto name = "out_" + word(operand.variable);
                    used[name] = "{" + *results_ + operand.variable + "}";
                    return "$" + name;
                }
                return value(source->operand, numeric);
            }
            default:
                throw Refused(capability.path + ": an operand that is no value in a query");
            }
        }

        std::string xmlEscape(const std::string &text)
        {
            std::string out;
            for (char c : text)
                switch (c)
                {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                case '\n': out += "&#10;"; break;
                case '\r': out += "&#13;"; break;
                case '\t': out += "&#9;"; break;
                default: out += c;
                }
            return out;
        }

        std::string element(const std::string &tag, const std::map<std::string, std::string> &attrib, const std::string &indent,
                            const std::string &inner = "")
        {
            std::string out = indent + "<" + tag;
            if (auto id = attrib.find("ID"); id != attrib.end())
                out += " ID=\"" + xmlEscape(id->second) + "\"";
            for (const auto &[k, v] : attrib)
                if (k != "ID")
                    out += " " + k + "=\"" + xmlEscape(v) + "\"";
            if (inner.empty())
                return out + "/>\n";
            return out + ">\n" + inner + indent + "</" + tag + ">\n";
        }

        std::string firstKey(const nlohmann::json &reference)
        {
            const auto &keys = reference.value("keys", EMPTY);
            return keys.empty() ? "" : keys[0].value("value", "");
        }

        /// The exporter's name for a role of an instance: its idShort without AAS and the trailing number, capitalised.
        std::string roleName(const nlohmann::json &shell)
        {
            auto id = shell.value("idShort", "");
            if (id.empty())
            {
                id = shell.value("id", "");
                while (!id.empty() && id.back() == '/')
                    id.pop_back();
                id = id.substr(id.rfind('/') + 1);
            }
            if (id.size() >= 3 && id.compare(id.size() - 3, 3, "AAS") == 0)
                id.erase(id.size() - 3);
            while (!id.empty() && std::isdigit(static_cast<unsigned char>(id.back())))
                id.pop_back();
            std::string base;
            for (unsigned char c : id)
                base += (std::isalnum(c) || c == '_') ? static_cast<char>(c) : '_';
            if (base.empty())
                base = "Resource";
            base[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(base[0])));
            return base;
        }
    }

    std::string pyFloat(double value)
    {
        if (std::isnan(value))
            return "nan";
        if (std::isinf(value))
            return value < 0 ? "-inf" : "inf";
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::scientific);
        std::string text(buffer, result.ptr);
        const bool negative = text[0] == '-';
        if (negative)
            text.erase(0, 1);
        const auto e = text.find('e');
        std::string digits;
        for (char c : text.substr(0, e))
            if (c != '.')
                digits += c;
        const int exponent = std::stoi(text.substr(e + 1));
        const int point = exponent + 1; // value = 0.<digits> * 10^point
        std::string out;
        if (point > -4 && point <= 16)
        {
            if (point <= 0)
                out = "0." + std::string(-point, '0') + digits;
            else if (point >= static_cast<int>(digits.size()))
                out = digits + std::string(point - digits.size(), '0') + ".0";
            else
                out = digits.substr(0, point) + "." + digits.substr(point);
        }
        else
        {
            out = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "");
            char tail[16];
            std::snprintf(tail, sizeof tail, "e%c%02d", exponent < 0 ? '-' : '+', std::abs(exponent));
            out += tail;
        }
        return (negative ? "-" : "") + out;
    }

    std::string literal(const nlohmann::json &value)
    {
        if (value.is_boolean())
            return value.get<bool>() ? "true" : "false";
        if (value.is_number())
            return "\"" + pyFloat(value.get<double>()) + "\"^^<" + XSD + "double>";
        if (value.is_string())
        {
            static const std::regex IRI_LIKE("^[a-z][a-z0-9+.-]*:");
            const auto text = value.get<std::string>();
            if (std::regex_search(text, IRI_LIKE))
                return iri(text);
        }
        return value.dump(-1, ' ', true);
    }

    ProcessInformation processInformation(const reading::Environment &process)
    {
        ProcessInformation found;
        for (const auto &submodel : process.submodels())
            if (submodel.value("idShort", "") == "ProcessInformation")
                for (const auto &e : submodel.value("submodelElements", EMPTY))
                {
                    if (e.value("idShort", "") == "Line" && e.contains("value") && e["value"].is_object())
                        found.line = firstKey(e["value"]);
                    if (e.value("idShort", "") == "Product" && e.contains("value") && e["value"].is_object())
                        found.product = firstKey(e["value"]);
                }
        return found;
    }

    std::set<std::string> onLine(const reading::Environment &environment, const std::string &line)
    {
        const auto resource = [](const nlohmann::json &shell)
        {
            return shell.value("assetInformation", nlohmann::json::object()).value("assetType", "").rfind(RESOURCE_TYPE, 0) == 0;
        };
        std::set<std::string> ids;
        std::map<std::string, std::string> by_asset;
        for (const auto &shell : environment.shells())
        {
            const auto id = shell.value("id", "");
            const auto info = shell.value("assetInformation", nlohmann::json::object());
            if (id.find(CATALOG) != std::string::npos || (info.value("assetKind", "") == "Type" && resource(shell)))
                continue;
            ids.insert(id);
            by_asset[info.value("globalAssetId", "")] = id;
        }
        if (!ids.count(line))
            return ids;
        std::map<std::string, std::set<std::string>> edges;
        std::set<std::string> in_hierarchy;
        for (const auto &id : ids)
        {
            const auto &shell = *environment.shell(id);
            const std::set<std::string> own = {id, shell.value("assetInformation", nlohmann::json::object()).value("globalAssetId", "")};
            std::set<std::string> linked;
            std::function<void(const nlohmann::json &)> walk = [&](const nlohmann::json &elements)
            {
                for (const auto &e : elements)
                {
                    if (e.value("modelType", "") == "Entity")
                    {
                        const auto asset = e.value("globalAssetId", "");
                        if (!asset.empty() && !own.count(asset))
                            linked.insert(asset);
                        walk(e.value("statements", EMPTY));
                    }
                    else if (e.contains("value") && e["value"].is_array())
                        walk(e["value"]);
                }
            };
            for (const auto *sm : environment.submodelsOf(id))
                if (sm->value("idShort", "") == "HierarchicalStructures")
                    walk(sm->value("submodelElements", EMPTY));
            for (const auto &asset : linked)
            {
                const auto it = by_asset.find(asset);
                const auto other = it != by_asset.end() ? it->second : (ids.count(asset) ? asset : "");
                if (other.empty())
                    continue;
                edges[id].insert(other);
                edges[other].insert(id);
                in_hierarchy.insert(id);
                in_hierarchy.insert(other);
            }
        }
        std::set<std::string> reached = {line};
        std::vector<std::string> stack = {line};
        while (!stack.empty())
        {
            const auto at = stack.back();
            stack.pop_back();
            for (const auto &next : edges[at])
                if (reached.insert(next).second)
                    stack.push_back(next);
        }
        std::set<std::string> kept;
        for (const auto &id : ids)
            if (!resource(*environment.shell(id)) || !in_hierarchy.count(id) || reached.count(id))
                kept.insert(id);
        return kept;
    }

    namespace
    {
        const std::string HELD_BY = LAB + "HeldBy", MATERIAL_AMOUNT = LAB + "MaterialAmount";

        /// `terms` and what their Ands hold, each once.
        void leaves(const std::vector<Term> &terms, std::vector<const Term *> &out)
        {
            for (const auto &t : terms)
                if (t.kind == Term::Kind::And)
                    leaves(t.terms, out);
                else
                    out.push_back(&t);
        }

        std::vector<const Term *> leaves(const std::vector<Term> &terms)
        {
            std::vector<const Term *> found;
            leaves(terms, found);
            return found;
        }

        /// The subject `c` takes a unit from as it makes the unit of a piece of what its own resource is loaded with; none where
        /// it does not (a closing step uses a stopper up, but the unit stays where it is).
        std::optional<size_t> takesIn(const reading::Capability &c)
        {
            const auto subject = [&](int index) { return index >= 0 && index < static_cast<int>(c.subjects.size()); };
            bool uses = false;
            for (const auto *t : leaves(c.start))
                uses = uses || (t->kind == Term::Kind::Effect && t->property == MATERIAL_AMOUNT && t->op == "decrease" && subject(t->subject) &&
                                c.subjects[t->subject].kind == reading::Subject::Kind::Fixed && c.subjects[t->subject].target == c.aas);
            if (!uses)
                return std::nullopt;
            std::set<int> moved;
            for (const auto *t : leaves(c.end))
                if (t->kind == Term::Kind::Effect && t->property == HELD_BY && t->op == "assign")
                    moved.insert(t->subject);
            for (const auto *t : leaves(c.pre))
                if (t->kind == Term::Kind::Condition && t->property == HELD_BY && t->op == "eq" && moved.count(t->subject) &&
                    t->operand.kind == reading::Operand::Kind::Subject && subject(t->operand.index))
                    return static_cast<size_t>(t->operand.index);
            return std::nullopt;
        }
    }

    std::string start(const reading::Reading &reading, const std::set<std::string> &among)
    {
        std::map<std::string, std::map<std::string, nlohmann::json>> asserted; // holder -> what its AAS says it starts with
        for (const auto &k : reading.knowledge)
            if (k.kind == "asserted" && k.initial && (!k.subject || *k.subject == k.aas))
                asserted[k.aas].emplace(k.property, *k.initial);
        std::set<std::string> found;
        for (const auto &c : reading.capabilities)
        {
            if (!among.count(c.aas))
                continue;
            const auto of = takesIn(c);
            if (!of)
                continue;
            if (c.subjects[*of].kind == reading::Subject::Kind::Fixed)
            {
                found.insert(c.subjects[*of].target);
                continue;
            }
            std::vector<std::pair<std::string, nlohmann::json>> asked; // what the Pre asks of the holder; null: not known before
            for (const auto *t : leaves(c.pre))
                if (t->kind == Term::Kind::Condition && t->subject == static_cast<int>(*of))
                {
                    nlohmann::json value;
                    if (t->op == "eq" && t->operand.kind == reading::Operand::Kind::Literal)
                        value = t->operand.value;
                    else if (t->op == "eq" && t->operand.kind == reading::Operand::Kind::Subject && t->operand.index >= 0 &&
                             c.subjects.at(t->operand.index).kind == reading::Subject::Kind::Fixed)
                        value = c.subjects[t->operand.index].target;
                    asked.emplace_back(t->property, std::move(value));
                }
            for (const auto &[holder, values] : asserted)
                if (!asked.empty() && std::all_of(asked.begin(), asked.end(), [&values = values](const auto &a)
                                                  {
                                                      const auto it = values.find(a.first);
                                                      return !a.second.is_null() && it != values.end() && it->second == a.second;
                                                  }))
                    found.insert(holder);
        }
        if (found.empty())
            throw Refused("a unit has nowhere to start: no capability of the graph's resources uses up a piece of what its resource is loaded "
                          "with and hands the unit on from a place the line has");
        if (found.size() > 1)
        {
            std::string named;
            for (const auto &holder : found)
                named += (named.empty() ? "" : ", ") + holder.substr(holder.rfind('/') + 1);
            throw Refused("a unit can start in more than one place: " + named);
        }
        return *found.begin();
    }

    namespace
    {
        // The PackML commands as capabilities (vocabulary 0.29, 0.30), what a takeout may run before ToMaintenance where
        // the device offers one whose End is a state ToMaintenance takes (none offers Stopping yet: a plan would use it).
        const std::set<std::string> COMMANDS = {LAB + "Clearing", LAB + "Resetting", LAB + "Starting", LAB + "Stopping"};
        const std::string TO_MAINTENANCE = LAB + "ToMaintenance", PACKML_STATE = LAB + "PackMLState";

        void literals(const std::vector<Term> &terms, const std::string &property, std::set<std::string> &out)
        {
            for (const auto &t : terms)
            {
                literals(t.terms, property, out);
                if (t.property == property && t.operand.kind == reading::Operand::Kind::Literal && t.operand.value.is_string())
                    out.insert(t.operand.value.get<std::string>());
            }
        }

        /// A capability's subjects bound for what a failed task does by itself: itself, the task, the unit; another
        /// resource it needs is `other`, and without one it is nullopt (a shuttle's Reset needs its table, which a takeout
        /// does not plan).
        std::optional<std::map<int, std::string>> takeoutBound(const Capability &c, const std::string &other = "",
                                                               const std::string &occupant = TASK_KEY)
        {
            std::map<int, std::string> bound;
            for (size_t s = 0; s < c.subjects.size(); ++s)
            {
                const auto &subject = c.subjects[s];
                if (subject.kind == Subject::Kind::Fixed)
                    bound[s] = subject.target;
                else if (subject.kind == Subject::Kind::Requirement)
                    continue;
                else if (subject.target == TASK)
                    bound[s] = occupant;
                else if (subject.target.size() >= 7 && subject.target.compare(subject.target.size() - 7, 7, "Product") == 0)
                    bound[s] = UNIT_KEY;
                else if (!other.empty())
                    bound[s] = other;
                else
                    return std::nullopt;
            }
            return bound;
        }

        /// One resource's Releasing, its leaf's attributes given: tried again where it fails, and never failing the tree.
        std::string releaseOf(const std::string &resource, const std::map<std::string, std::string> &attrib, int attempts, int pause_ms)
        {
            const auto pause = element("Sequence", {{"name", "Pause before trying again"}}, "            ",
                                       element("Pause", {{"msec", std::to_string(pause_ms)}}, "              ") +
                                           element("AlwaysFailure", {}, "              "));
            const auto attempt = element("Fallback", {{"name", "Release attempt"}}, "          ",
                                         element("SubTree", attrib, "            ") + pause);
            return element("ForceSuccess", {{"name", "Release " + resource.substr(resource.rfind('/') + 1)}}, "      ",
                           element("RetryUntilSuccessful", {{"name", "Tried again"}, {"num_attempts", std::to_string(attempts)}},
                                   "        ", attempt));
        }

        /// The tree "Release" of the Releasings (`inner`), then the `takeout`; empty where there is neither.
        std::string releaseTree(const std::string &inner, const std::string &takeout)
        {
            if (inner.empty() && takeout.empty())
                return "";
            // What the planned Releasings leave held (the shuttle the vial is on): taken out of production by the failed task
            // itself, the only one the device takes its commands from, and still held by it until the recovery (D64 (7)).
            std::string body;
            if (!inner.empty())
                body += element("Parallel", {{"name", "Release what the failed task holds"}, {"success_count", "-1"},
                                             {"failure_count", "1"}}, "    ", inner);
            if (!takeout.empty())
                body += element("Parallel", {{"name", "Take what it still holds out of production"}, {"success_count", "-1"},
                                             {"failure_count", "1"}}, "    ", takeout);
            return "<root BTCPP_format=\"4\" main_tree_to_execute=\"Release\">\n  <BehaviorTree ID=\"Release\">\n" +
                   element("Sequence", {{"name", "After the failure"}}, "    ", body) + "  </BehaviorTree>\n</root>\n";
        }
    }

    std::string takeouts(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &held,
                         const std::set<std::string> &kept)
    {
        TreeCompiler compiler(line, reading, "", {});
        size_t index = 0;
        const auto leaf = [&](const Capability &c, const std::map<int, std::string> &bound, const std::string &indent)
        {
            Step step{word(c.path.substr(c.path.rfind('/') + 1)), &c, bound, std::nullopt, {}, ""};
            auto attrib = compiler.action(step, index);
            attrib["outcome"] = "{takeout_outcome_" + two(index) + "}";
            attrib["error"] = "{takeout_error_" + two(index) + "}";
            ++index;
            return element("SubTree", attrib, indent);
        };
        std::string inner;
        for (const auto &resource : held)
        {
            const std::string occupant = kept.count(resource) ? SESSION_KEY : TASK_KEY;
            const Capability *to_maintenance = nullptr;
            std::vector<const Capability *> commands;
            for (const auto &c : reading.capabilities)
                if (c.aas == resource)
                {
                    if (c.meaning == TO_MAINTENANCE)
                        to_maintenance = &c;
                    else if (COMMANDS.count(c.meaning))
                        commands.push_back(&c);
                }
            const auto bound = to_maintenance ? takeoutBound(*to_maintenance, "", occupant) : std::nullopt;
            if (!bound)
                continue;
            // ToMaintenance where its Pre holds; else first one command whose End gives a state its Pre takes.
            std::set<std::string> taken;
            literals(to_maintenance->pre, PACKML_STATE, taken);
            std::string ways = leaf(*to_maintenance, *bound, "            ");
            std::sort(commands.begin(), commands.end(), [](const auto *a, const auto *b) { return a->path < b->path; });
            for (const auto *c : commands)
            {
                std::set<std::string> leads;
                literals(c->end, PACKML_STATE, leads);
                const auto command_bound = takeoutBound(*c, "", occupant);
                if (!command_bound || std::none_of(leads.begin(), leads.end(), [&](const auto &s) { return taken.count(s); }))
                    continue;
                ways += element("Sequence", {{"name", "After " + word(c->path.substr(c->path.rfind('/') + 1))}}, "            ",
                                leaf(*c, *command_bound, "              ") + leaf(*to_maintenance, *bound, "              "));
            }
            const auto name = resource.substr(resource.rfind('/') + 1);
            // Keyed on the unit, not the claim: a device that restarted forgets its claims, and the store with it
            // (OccupiedBy is observed), but where the unit is survives (HeldBy, asserted).
            const auto serves = element("Predicate", {{"name", "Still holds the failed unit"},
                                                      {"query", "ASK { GRAPH <" + STATE + "> { $unit <" + LAB + "HeldBy> <" +
                                                                    resource + "> } }"},
                                                      {"bindings", std::string("unit=") + UNIT_KEY}, {"check", "Pre"}},
                                        "          ");
            inner += element("ForceSuccess", {{"name", "Take " + name + " out of production"}}, "      ",
                             element("Sequence", {}, "        ",
                                     serves + element("Fallback", {{"name", "Into Maintenance"}}, "          ", ways)));
        }
        return inner;
    }

    std::string releases(const Compiled &compiled, const graph::Graph &graph, const std::vector<std::string> &held,
                         int attempts, int pause_ms, const std::string &takeout)
    {
        std::string inner;
        std::set<std::string> done;
        for (size_t i = 0; i < compiled.order.size(); ++i)
        {
            const auto &path = compiled.order[i];
            const auto &process = graph.processes.at(path);
            const auto leaf = compiled.leaves.find(path);
            if (!scheduling::givesBack(process) || leaf == compiled.leaves.end())
                continue;
            const auto &resource = leaf->second.at("resource");
            if (std::find(held.begin(), held.end(), resource) == held.end() || !done.insert(resource).second)
                continue;
            auto attrib = leaf->second;
            attrib[attrib.count("gone") ? "gone" : "pre"] = compiled.let_go.at(path);
            attrib["outcome"] = "{release_outcome_" + two(i) + "}";
            attrib["error"] = "{release_error_" + two(i) + "}";
            inner += releaseOf(resource, attrib, attempts, pause_ms);
        }
        return releaseTree(inner, takeout);
    }

    namespace
    {
        /// `resource` told that it is needed no longer (D94), where it offers that: "" where it does not. Nothing is called where what
        /// that does is so already, and nothing fails where it may not be: something is on it.
        std::string dismissal(TreeCompiler &compiler, const reading::Reading &reading, const std::string &resource, const std::string &occupant,
                              size_t index)
        {
            const auto *c = planned(reading, resource, DISMISSING, "Dismissing");
            if (!c)
                return "";
            const auto own = forNoUnit(*c);
            const auto bound = takeoutBound(own, resource, occupant);
            Step step{word(c->path.substr(c->path.rfind('/') + 1)), &own, *bound, std::nullopt, {}, ""};
            auto attrib = compiler.action(step, index);
            attrib["outcome"] = "{dismiss_outcome_" + two(index) + "}";
            attrib["error"] = "{dismiss_error_" + two(index) + "}";
            auto so = own;
            so.pre.clear();
            std::vector<const Term *> effects;
            flatEffects(own.end, effects);
            for (const auto *effect : effects)
                if (effect->op == "assign")
                {
                    auto term = *effect;
                    term.kind = Term::Kind::Condition;
                    term.op = "eq";
                    so.pre.push_back(std::move(term));
                }
            std::string ways;
            if (!so.pre.empty())
            {
                auto there = step;
                there.capability = &so;
                const auto conditions = compiler.action(there, index);
                ways = element("Predicate", {{"name", "Is so already"}, {"query", conditions.at("pre")}, {"bindings", conditions.at("bindings")},
                                             {"check", "Pre"}}, "            ");
            }
            return element("ForceSuccess", {{"name", "Dismiss " + resource.substr(resource.rfind('/') + 1)}}, "        ",
                           element("Fallback", {}, "          ", ways + element("SubTree", attrib, "            ")));
        }
    }

    std::string occupies(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &resources)
    {
        TreeCompiler compiler(line, reading, "", {});
        std::string inner;
        size_t index = 0;
        for (const auto &resource : resources)
        {
            const auto *c = planned(reading, resource, OCCUPYING, "Occupying");
            if (!c)
                continue;
            const auto own = forNoUnit(*c);
            const auto bound = takeoutBound(own, resource, SESSION_KEY); // the resource stands for what no condition reads
            Step step{word(c->path.substr(c->path.rfind('/') + 1)), &own, *bound, std::nullopt, {}, ""};
            auto attrib = compiler.action(step, index);
            attrib["ID"] = "Leaf"; // asked once: where another has it, a unit's own taking waits for it
            for (const auto *port : {"occupies", "wait_ms", "retry_ms"})
                attrib.erase(port);
            attrib["outcome"] = "{occupy_outcome_" + two(index) + "}";
            attrib["error"] = "{occupy_error_" + two(index) + "}";
            // where one stood for a task that is over it is in nobody's way
            const auto told = dismissal(compiler, reading, resource, SESSION_KEY, index);
            ++index;
            inner += element("ForceSuccess", {{"name", "Occupy " + resource.substr(resource.rfind('/') + 1)}}, "      ",
                             told.empty() ? element("SubTree", attrib, "        ")
                                          : element("Sequence", {}, "       ", element("SubTree", attrib, "        ") + told));
        }
        if (inner.empty())
            return "";
        return "<root BTCPP_format=\"4\" main_tree_to_execute=\"Occupy\">\n  <BehaviorTree ID=\"Occupy\">\n" +
               element("Parallel", {{"name", "Occupy what the run uses"}, {"success_count", "-1"}, {"failure_count", "1"}}, "    ", inner) +
               "  </BehaviorTree>\n</root>\n";
    }

    std::string frees(const reading::Environment &line, const reading::Reading &reading, const std::vector<std::string> &held,
                      const std::string &carrier, int attempts, int pause_ms, bool of_run, bool dismiss)
    {
        TreeCompiler compiler(line, reading, "", {});
        std::string inner;
        size_t index = 0;
        for (const auto &resource : held)
        {
            if (resource == carrier)
                continue; // not released with the unit on it
            const auto *c = planned(reading, resource, LAB + "Releasing", "Releasing");
            if (!c)
                continue;
            const auto own = of_run ? forNoUnit(*c) : letGo(*c);
            // nothing has the unit, and nothing asks for what has it: the resource stands for the subject no condition reads
            const auto bound = takeoutBound(own, carrier.empty() && !namesAnother(own) ? resource : carrier);
            if (!bound)
                continue;
            Step step{word(c->path.substr(c->path.rfind('/') + 1)), &own, *bound, std::nullopt, {}, ""};
            auto attrib = compiler.action(step, index);
            attrib["outcome"] = "{release_outcome_" + two(index) + "}";
            attrib["error"] = "{release_error_" + two(index) + "}";
            const auto told = dismiss ? dismissal(compiler, reading, resource, TASK_KEY, index) : "";
            ++index;
            const auto released = releaseOf(resource, attrib, attempts, pause_ms);
            inner += told.empty() ? released : element("Sequence", {}, "     ", told + released);
        }
        return releaseTree(inner, carrier.empty() ? "" : takeouts(line, reading, {carrier}));
    }

    namespace
    {
    /// Each role -> the line's instances of its type (or its Only) that offer every capability its leaves require.
    std::map<std::string, std::vector<std::string>> ableInstances(const graph::Graph &graph, const reading::Environment &line,
                                                                  const reading::Reading &reading)
    {
        std::map<std::string, std::vector<std::string>> found;
        std::vector<std::string> shells;
        for (const auto &shell : line.shells())
            shells.push_back(shell.value("id", ""));
        std::sort(shells.begin(), shells.end());
        const auto offers = [&](const std::string &aas, const std::string &meaning)
        {
            for (const auto &c : reading.capabilities)
                if (c.aas == aas && c.meaning == meaning)
                    return true;
            return false;
        };
        for (const auto &[name, role] : graph.roles)
        {
            auto &eligible = found[name];
            for (const auto &aas : shells)
            {
                const auto &shell = *line.shell(aas);
                if (role.only.empty() && shell.value("assetInformation", nlohmann::json::object()).value("assetKind", "") != "Instance")
                    continue; // one an Only names may be a type: the part a module is loaded with (D85)
                const auto derived = shell.contains("derivedFrom") ? firstKey(shell["derivedFrom"]) : "";
                if (!role.only.empty() ? std::find(role.only.begin(), role.only.end(), aas) == role.only.end()
                                       : (!role.type || derived != *role.type))
                    continue;
                bool offering = true;
                for (const auto &[_, p] : graph.processes)
                    if (p.binding && p.binding->role == name && !p.derived && !offers(aas, p.capability))
                        offering = false;
                if (offering)
                    eligible.push_back(aas);
            }
        }
        return found;
    }

    }

    std::map<std::string, std::vector<std::string>> eligibleInstances(const graph::Graph &graph, const reading::Environment &line,
                                                                      const reading::Reading &reading)
    {
        auto found = ableInstances(graph, line, reading);
        for (auto &[name, eligible] : found)
        {
            // A role named after an instance (the exporter names it after the one it planned on) is filled by that
            // instance or one interchangeable with it: of its type, offering the same capabilities, at least one
            // (D58; where an order's Eligibility says which may, D76, the overload below). The nests share a type but offer nothing: each keeps its own.
            const auto named = std::find_if(eligible.begin(), eligible.end(), [&](const std::string &aas)
                                            { return roleName(*line.shell(aas)) == name; });
            if (named != eligible.end())
            {
                const auto offered = [&](const std::string &aas)
                {
                    std::set<std::string> meanings;
                    for (const auto &c : reading.capabilities)
                        if (c.aas == aas)
                            meanings.insert(c.meaning);
                    return meanings;
                };
                const auto own = offered(*named);
                const std::string chosen = *named;
                std::vector<std::string> kept;
                for (const auto &aas : eligible)
                    if (aas == chosen || (!own.empty() && offered(aas) == own))
                        kept.push_back(aas);
                eligible = std::move(kept);
            }
        }
        return found;
    }

    std::map<std::string, std::vector<std::string>> eligibleInstances(
        const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
        const std::map<std::string, std::vector<std::string>> &declared)
    {
        auto found = ableInstances(graph, line, reading);
        for (auto &[name, able] : found)
        {
            const auto given = declared.find(name);
            if (given == declared.end())
                throw Refused("the order's Eligibility says of no instance that it may fill the role " + name);
            std::vector<std::string> kept;
            for (const auto &aas : able)
                if (std::find(given->second.begin(), given->second.end(), aas) != given->second.end())
                    kept.push_back(aas);
            able = std::move(kept);
        }
        return found;
    }

    std::map<std::string, std::vector<std::string>> declaredInstances(const nlohmann::json &eligibility)
    {
        const auto named = [](const nlohmann::json &elements, const std::string &name) -> const nlohmann::json &
        {
            for (const auto &e : elements)
                if (e.value("idShort", "") == name)
                    return e;
            throw Refused("the order's Eligibility has no " + name);
        };
        std::map<std::string, std::vector<std::string>> found;
        const auto submodel = eligibility.value("submodelElements", nlohmann::json::array()); // kept: `named` refers into it
        for (const auto &item : named(submodel, "Roles").value("value", nlohmann::json::array()))
        {
            const auto &elements = item.at("value");
            auto &instances = found[named(elements, "Role").at("value").get<std::string>()];
            for (const auto &reference : named(elements, "Instances").value("value", nlohmann::json::array()))
                instances.push_back(firstKey(reference.at("value")));
        }
        return found;
    }

    std::string stepName(std::size_t index, const std::string &leaf) { return two(index) + " " + leaf; }

    std::string leafName(const std::string &step)
    {
        const auto digits = step.find_first_not_of("0123456789");
        return digits != 0 && digits != std::string::npos && step[digits] == ' ' ? step.substr(digits + 1) : step;
    }

    const Capability *planned(const reading::Reading &reading, const std::string &instance, const std::string &meaning,
                              const std::string &process)
    {
        const Capability *best = nullptr, *first = nullptr;
        std::size_t length = 0;
        for (const auto &c : reading.capabilities)
        {
            if (c.aas != instance || c.meaning != meaning)
                continue;
            if (!first || c.path < first->path)
                first = &c;
            const auto name = c.path.substr(c.path.find_last_of('/') + 1);
            if (name.size() > length && (process == name || process.rfind(name + "_", 0) == 0))
                best = &c, length = name.size();
        }
        return best ? best : first;
    }

    Compiled compile(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                     const std::string &product, const std::map<std::string, std::string> &assigned,
                     const std::map<std::string, std::vector<std::string>> &among)
    {
        if (!graph.findings.empty())
            throw Refused(graph.aas + "'s graph breaks its rules: " + join(graph.findings, ", "));
        Compiled compiled;

        const auto offers = [&](const std::string &aas, const std::string &meaning)
        {
            std::vector<const Capability *> found;
            for (const auto &c : reading.capabilities)
                if (c.aas == aas && c.meaning == meaning)
                    found.push_back(&c);
            std::stable_sort(found.begin(), found.end(), [](const auto *a, const auto *b) { return a->path < b->path; });
            return found;
        };

        // Grounding: the instance the schedule assigned the role (step 8), else the eligible instance the role is named
        // after, else the first.
        std::vector<std::string> shells;
        for (const auto &shell : line.shells())
            shells.push_back(shell.value("id", ""));
        std::sort(shells.begin(), shells.end());
        for (const auto &[name, role] : graph.roles)
        {
            std::vector<std::string> eligible;
            for (const auto &aas : shells)
            {
                const auto &shell = *line.shell(aas);
                if (role.only.empty() && shell.value("assetInformation", nlohmann::json::object()).value("assetKind", "") != "Instance")
                    continue; // one an Only names may be a type: the part a module is loaded with (D85)
                const auto derived = shell.contains("derivedFrom") ? firstKey(shell["derivedFrom"]) : "";
                if (!role.only.empty() ? std::find(role.only.begin(), role.only.end(), aas) == role.only.end()
                                       : (!role.type || derived != *role.type))
                    continue;
                bool offering = true;
                for (const auto &[_, p] : graph.processes)
                    if (p.binding && p.binding->role == name && !p.derived && offers(aas, p.capability).empty())
                        offering = false;
                if (const auto given = among.find(name); given != among.end() &&
                    std::find(given->second.begin(), given->second.end(), aas) == given->second.end())
                    offering = false;
                if (!offering)
                    continue;
                bool taken = false;
                for (const auto &other : role.distinct_from)
                    if (auto it = compiled.roles.find(other); it != compiled.roles.end() && it->second == aas)
                        taken = true;
                if (!taken)
                    eligible.push_back(aas);
            }
            if (eligible.empty())
                throw Refused("no instance of the line for the role " + name);
            if (auto given = assigned.find(name); given != assigned.end())
            {
                if (std::find(eligible.begin(), eligible.end(), given->second) == eligible.end())
                    throw Refused("the role " + name + " is assigned " + given->second + ", which cannot fill it");
                compiled.roles[name] = given->second;
                continue;
            }
            auto chosen = eligible.front();
            for (const auto &aas : eligible)
                if (roleName(*line.shell(aas)) == name)
                {
                    chosen = aas;
                    break;
                }
            compiled.roles[name] = chosen;
        }

        // The leaves in topological order, ties by path: their index.
        const auto before = graph.before(), after = graph.after();
        std::set<std::string> done;
        while (compiled.order.size() < graph.processes.size())
            for (const auto &[path, _] : graph.processes)
            {
                if (done.count(path))
                    continue;
                bool ready = true;
                if (auto it = before.find(path); it != before.end())
                    for (const auto &p : it->second)
                        ready = ready && done.count(p);
                if (ready)
                {
                    compiled.order.push_back(path);
                    done.insert(path);
                    break;
                }
            }
        std::map<std::string, size_t> index;
        for (size_t i = 0; i < compiled.order.size(); ++i)
            index[compiled.order[i]] = i;

        // The unit's initial values: its type's Knowledge. A task's graph (the process is of a task AAS, D64 (4)) makes no
        // unit: nothing is admitted.
        const auto *shell = line.shell(product);
        const bool task = shell && shell->value("assetInformation", nlohmann::json::object()).value("assetType", "") == TASK_TYPE;
        std::map<std::string, nlohmann::json> unit;
        if (!task)
        {
            for (const auto &k : reading.knowledge)
                if (!k.subject && k.initial && k.aas == product)
                    unit.emplace(k.property, *k.initial);
            std::set<std::string> instances;
            for (const auto &[role, instance] : compiled.roles)
                instances.insert(instance);
            const auto from = start(reading, instances);
            unit[HELD_BY] = from;
            // The role of what it is taken from follows from who takes it in, as the plan's instance did: of two loading modules each has
            // its own nest.
            for (const auto &[path, process] : graph.processes)
            {
                if (process.derived)
                    continue;
                const auto &instance = compiled.roles.at(process.binding->role);
                const auto of = takesIn(*planned(reading, instance, process.capability, process.name));
                if (!of)
                    continue;
                const auto given = process.binding->subjects.find(static_cast<int>(*of));
                if (given != process.binding->subjects.end() && !given->second.path)
                    compiled.roles[given->second.role] = from;
            }
        }

        TreeCompiler compiler(line, reading, product, unit);
        if (!task)
            compiled.admit = compiler.admit();

        const auto within = [&](const std::optional<std::string> &refines) -> std::optional<std::string>
        {
            if (!refines)
                return std::nullopt;
            const auto *step = line.elementAt(*refines);
            if (!step)
                throw Refused("no product step " + *refines);
            for (const auto &c : childrenOf(*step))
                if (c.value("idShort", "") == "RequiredCapabilities" && !childrenOf(c).empty())
                {
                    const auto &keys = childrenOf(c)[0]["value"]["keys"];
                    const auto *owner = line.submodel(keys[0].value("value", ""));
                    if (!owner)
                        break;
                    std::vector<std::string> parts = {owner->value("idShort", "")};
                    for (size_t i = 1; i < keys.size(); ++i)
                        if (keys[i].value("type", "") != "Capability")
                            parts.push_back(keys[i].value("value", ""));
                    return join(parts, "/");
                }
            throw Refused(*refines + " names no required capability");
        };

        // Where the graph does not say when each resource is occupied (D93), the run sees to it: a leaf is not asked to check it of
        // what offers no Occupying. All of it is occupied for the run, whose session the calls are made in.
        const bool derived = graph.occupiedByRun();
        const std::string occupant = derived ? SESSION_KEY : TASK_KEY;
        const auto elementOf = [&](const std::string &role, const std::string &path, const std::string &of)
        {
            const auto hash = path.find('#');
            const auto &holder = compiled.roles.at(role);
            const nlohmann::json *sm = nullptr;
            for (const auto *candidate : line.submodelsOf(holder))
                if (candidate->value("idShort", "") == path.substr(0, hash))
                    sm = candidate;
            if (!sm)
                throw Refused(of + ": no submodel " + path.substr(0, hash) + " in " + holder);
            return graph::elementIdentity((*sm)["id"], reading::pathParts(path.substr(hash + 1)));
        };
        const auto identity = [&](const graph::BoundSubject &bound, const std::string &of) -> std::string
        { return bound.role.empty() ? UNIT_KEY : bound.path ? elementOf(bound.role, *bound.path, of) : compiled.roles.at(bound.role); };
        const auto occupiable = [&](const graph::Process &process, const Capability &of, int subject) // the resource it is, or is part of
        {
            const auto bound = process.binding->subjects.find(subject);
            const auto &role = bound == process.binding->subjects.end() ? process.binding->role : bound->second.role;
            return !role.empty() && (ownSubject(of, subject) || bound != process.binding->subjects.end()) &&
                   !offers(compiled.roles.at(role), OCCUPYING).empty();
        };

        std::map<std::string, const Capability *> capability_of;
        std::map<std::string, std::string> approach; // a claim -> whether what waits for its turn may begin
        std::set<std::string> showing;               // the leaves that change something observed as they start
        for (size_t i = 0; i < compiled.order.size(); ++i)
        {
            const auto &process = graph.processes.at(compiled.order[i]);
            const auto &instance = compiled.roles.at(process.binding->role);
            const auto *capability = planned(reading, instance, process.capability, process.name);
            Capability own; // the capability as this leaf asks it
            if (process.derived || derived)
            {
                if (capability)
                    own = *capability;
                else if (!derived)
                    throw Refused(process.path + ": " + instance + " offers no " + process.capability);
                own.aas = instance;
                capability = &own;
            }
            capability_of[process.path] = planned(reading, instance, process.capability, process.name);
            Step step{process.name, capability, {}, within(process.refines), process.binding->inputs, process.binding->role};
            std::set<int> nothing; // subjects of a derived leaf that nothing in the graph is
            for (size_t s = 0; s < capability->subjects.size(); ++s)
            {
                const auto &subject = capability->subjects[s];
                const auto given = process.binding->subjects.find(static_cast<int>(s));
                if (subject.kind == Subject::Kind::Fixed)
                    step.bound[s] = subject.target;
                else if (subject.kind == Subject::Kind::Requirement)
                    continue;
                else if (given != process.binding->subjects.end())
                    step.bound[s] = identity(given->second, process.path);
                else if (process.derived && subject.target != TASK && !ownSubject(*capability, static_cast<int>(s)))
                {
                    step.bound[s] = instance; // read by no term that is kept
                    nothing.insert(static_cast<int>(s));
                }
                else
                    step.bound[s] = subject.target == TASK ? occupant : UNIT_KEY;
            }
            if (process.derived && derived)
            {
                // The run itself keeps which unit has what (TurnLedger); the resource is asked where it offers to be occupied.
                own.pre = without(own.pre, nothing);
                const bool gives = process.ends_use, dismisses = process.capability == DISMISSING && !own.path.empty();
                if (gives && !dismisses) // no call is made: only that the unit is done there
                {
                    own.pre = withoutOccupancy(own, own.pre, [](int) { return true; });
                    for (auto *terms : {&own.start, &own.invariant, &own.end, &own.post})
                        terms->clear();
                }
                auto attrib = compiler.action(step, i);
                if (gives && (dismisses || withoutOccupancy(own, own.pre, [](int) { return true; }).empty()))
                { // it asks nothing of what was there: that this is gone
                    auto asked = own;
                    auto gone_from = step;
                    gone_from.capability = &asked;
                    const auto isGone = [&](const std::string &property, const std::string &what, const std::string &where)
                    {
                        const auto subject = [&](const std::string &bound)
                        {
                            asked.subjects.push_back({Subject::Kind::Runtime, "gone" + std::to_string(asked.subjects.size()), ""}); // its variable
                            gone_from.bound[static_cast<int>(asked.subjects.size()) - 1] = bound;
                            return static_cast<int>(asked.subjects.size()) - 1;
                        };
                        Term there, gone;
                        there.kind = Term::Kind::Condition;
                        there.path = process.path;
                        there.property = property;
                        there.op = "eq";
                        there.subject = subject(what);
                        there.operand.kind = Operand::Kind::Subject;
                        there.operand.index = subject(where);
                        gone.kind = Term::Kind::Not;
                        gone.path = process.path;
                        gone.terms.push_back(std::move(there));
                        asked.pre.push_back(std::move(gone));
                    };
                    if (dismisses) // whether it may be told is asked apart: only that the unit is gone ends the use
                    {
                        asked.pre.clear();
                        isGone(LAB + "HeldBy", UNIT_KEY, instance);
                        compiled.let_go[process.path] = compiler.action(gone_from, i).at("pre"); // once it has failed: not what came with it
                    }
                    for (const auto &left : process.left)
                        isGone(left.property, identity(left.what, process.path), identity(left.where, process.path));
                    const auto conditions = compiler.action(gone_from, i);
                    attrib[dismisses ? "gone" : "pre"] = conditions.at("pre");
                    attrib[dismisses ? "gone_bindings" : "bindings"] = conditions.at("bindings");
                }
                attrib["ID"] = gives ? (dismisses ? "FreeLeaf" : "GiveLeaf") : (own.path.empty() ? "HoldLeaf" : "TakeLeaf");
                attrib["occupies"] = instance;
                if (!gives)
                {
                    attrib["occupant"] = occupant;
                    attrib["wait_ms"] = CLAIM_WAIT_MS;
                    attrib["retry_ms"] = CLAIM_RETRY_MS;
                }
                compiled.leaves[process.path] = std::move(attrib);
            }
            else if (derived)
            {
                const auto taken = [&](int subject) { return subject < 0 || !occupiable(process, own, subject); };
                own.pre = withoutOccupancy(own, own.pre, taken);
                own.invariant = withoutOccupancy(own, own.invariant, taken);
                own.post = withoutOccupancy(own, own.post, taken);
                compiled.leaves[process.path] = compiler.action(step, i);
            }
            else
            {
                compiled.leaves[process.path] = compiler.action(step, i);
                if (process.derived) // told beside what the graph says (use::withDismissals): the task does not depend on it
                    compiled.leaves[process.path]["ID"] = "TellLeaf";
            }
            if (!compiler.atStart(step, true).empty())
                showing.insert(process.path);
            if (scheduling::givesBack(process) && !compiled.let_go.count(process.path))
            {
                const auto own = letGo(*step.capability);
                auto alone = step;
                alone.capability = &own;
                compiled.let_go[process.path] = compiler.action(alone, i).at("pre");
            }
            if (takesTurns(compiled.leaves[process.path]))
                approach[process.path] = compiler.approach(step, claim::changes(graph, reading, process.binding->role), derived);
        }
        compiled.unwritten = compiler.unwritten;

        // The tree: the maximal chains, each a Sequence, in one Parallel; each after the chains before it.
        const auto only = [](const std::map<std::string, std::set<std::string>> &m, const std::string &k) -> std::optional<std::string>
        {
            auto it = m.find(k);
            return it != m.end() && it->second.size() == 1 ? std::optional<std::string>(*it->second.begin()) : std::nullopt;
        };
        const auto guarded = [&](const std::string &first, const std::string &second)
        {
            for (const auto &e : graph.edges)
                if (e.first == first && e.second == second && e.guarded())
                    return true;
            return false;
        };
        // An edge with a Relation orders its two leaves' starts or ends: neither is the other's next in a Sequence, and a
        // leaf another one starts with is the first of its own.
        std::set<std::pair<std::string, std::string>> timed;
        std::set<std::string> begun;                              // the leaves another one starts with
        std::map<std::string, std::vector<std::string>> ends_after; // a leaf -> those it ends no earlier than
        std::set<std::string> coming;                               // the claims another leaf starts with and ends after: the way there
        for (const auto &e : graph.edges)
        {
            if (e.relation == graph::Relation::EndToStart)
                continue;
            timed.insert({e.first, e.second});
            if (e.relation == graph::Relation::StartToStart)
                begun.insert(e.first);
            else
                ends_after[e.second].push_back(e.first);
        }
        for (const auto &[_, firsts] : ends_after)
            for (const auto &first : firsts)
                if (begun.count(first) && takesTurns(compiled.leaves.at(first)))
                    coming.insert(first);
        std::map<std::string, std::string> linked; // a leaf -> the next in its chain
        std::set<std::string> continued;
        for (const auto &path : compiled.order)
            if (auto next = only(after, path); next && only(before, *next) == path && !guarded(path, *next) &&
                                               !timed.count({path, *next}) && !begun.count(*next))
            {
                linked[path] = *next;
                continued.insert(*next);
            }
        const auto key = [&](const char *stem, const std::string &path) { return std::string(stem) + two(index.at(path)); };
        std::string chains;
        for (const auto &head : compiled.order)
        {
            if (continued.count(head))
                continue;
            std::string inner, tail = head;
            std::vector<std::string> members;
            for (std::string at = head;;)
            {
                members.push_back(at);
                tail = at;
                auto it = linked.find(at);
                if (it == linked.end())
                    break;
                at = it->second;
            }
            for (const auto &path : members)
            {
                auto attrib = compiled.leaves.at(path);
                attrib["outcome"] = "{" + key("outcome_", path) + "}";
                attrib["error"] = "{" + key("error_", path) + "}";
                std::vector<std::string> ends, held, arrives;
                if (auto it = ends_after.find(path); it != ends_after.end())
                    for (const auto &first : it->second)
                    {
                        ends.push_back(key("done_", first));
                        if (coming.count(first))
                        {
                            held.push_back(key("held_", first));
                            arrives.push_back(compiled.leaves.at(first).at("occupies"));
                        }
                    }
                attrib["ends_after"] = join(ends, ";");
                attrib["ahead_of"] = join(held, ";");
                attrib["arrives_at"] = join(arrives, ";");
                // What it started with may bring its Pre about only now (a shuttle leaves the module): waited for while that runs.
                std::vector<std::string> with;
                for (const auto &e : graph.edges)
                    if (e.second == path && e.relation == graph::Relation::StartToStart && showing.count(e.first))
                        with.push_back(key("done_", e.first));
                if (!with.empty())
                {
                    attrib["started_with"] = join(with, ";");
                    attrib["pre_awaited"] = attrib.at(attrib.count("gone") ? "gone" : "pre");
                }
                if (takesTurns(attrib))
                {
                    attrib["begun"] = "{" + key("begun_", path) + "}";
                    attrib["held"] = "{" + key("held_", path) + "}";
                    attrib["approach"] = begun.count(path) ? approach.at(path) : "";
                    attrib["coming"] = coming.count(path) ? "true" : "";
                }
                for (const auto &[port, value] : attrib)
                    if (!value.empty())
                        compiled.given[path].insert(port);
                inner += element("SubTree", attrib, members.size() > 1 ? "          " : "        ");
            }
            compiled.branches.push_back(members);
            if (members.size() > 1)
                inner = element("Sequence", {{"name", graph.processes.at(head).name + " to " + graph.processes.at(tail).name}},
                                "        ", inner);
            // What it waits for: that each leaf before it has ended, or has started where the edge says so. An edge that
            // orders their ends says nothing of whether it runs, nor when it starts (17.2).
            std::vector<std::string> waits, guards;
            std::set<std::pair<std::string, std::string>> flags; // the leaf before it, its flag
            for (const auto &e : graph.edges)
                if (e.second == head && e.decides())
                    flags.insert({e.first, key(e.relation == graph::Relation::StartToStart ? "begun_" : "done_", e.first)});
            for (const auto &[_, flag] : flags)
                waits.push_back(flag);
            // An edge alone, or every one needed: what is not true skips it. Of several, any: each edge is a guard, an
            // unguarded one that the leaf before it ran.
            const auto into = std::count_if(graph.edges.begin(), graph.edges.end(), [&](const auto &e) { return e.second == head && e.decides(); });
            const bool any = into > 1 && !graph.processes.at(head).needsAll();
            for (const auto &e : graph.edges)
            {
                if (e.second != head || !e.decides())
                    continue;
                if (!e.guarded())
                {
                    if (any)
                        guards.push_back(key(e.relation == graph::Relation::StartToStart ? "begun_" : "done_", e.first) + "=ran");
                    continue;
                }
                if (e.condition)
                    throw Refused(e.path + ": a Guard's condition is not compiled yet");
                const auto *first = capability_of.at(e.first);
                std::string id;
                for (const auto &t : first->end)
                    if (t.kind == Term::Kind::OneOf)
                        for (const auto &o : t.outcomes)
                            if (o.meaning == *e.outcome)
                                id = o.id;
                if (id.empty())
                    throw Refused(e.path + ": " + first->path + " has no outcome " + *e.outcome);
                guards.push_back(key("outcome_", e.first) + "=" + id);
            }
            std::map<std::string, std::string> after = {{"name", "After " + graph.processes.at(head).name}, {"after", join(waits, ";")},
                                                        {"when", join(guards, ";")}, {"done", key("done_", tail)}};
            if (any)
                after["join"] = graph::ANY;
            if (begun.count(head))
            {
                after["begun"] = key("begun_", head);
                if (takesTurns(compiled.leaves.at(head)))
                    after["turn"] = "true";
            }
            chains += element("After", after, "      ", inner);
        }
        const auto sequence = (compiled.admit.empty() ? std::string() : element("Update", compiled.admit, "      ")) +
                              element("Parallel", {{"name", "The graph"}, {"success_count", "-1"}, {"failure_count", "1"}},
                                      "      ", chains);
        compiled.xml = "<root BTCPP_format=\"4\" main_tree_to_execute=\"Unit\">\n  <BehaviorTree ID=\"Unit\">\n" +
                       element("Sequence", {{"name", task ? "One task" : "One unit"}}, "    ", sequence) +
                       "  </BehaviorTree>\n</root>\n";
        return compiled;
    }
}
