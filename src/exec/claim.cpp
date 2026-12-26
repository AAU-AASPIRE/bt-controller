#include "exec/claim.h"

#include "exec/compile.h"

#include <algorithm>
#include <functional>

namespace exec::claim
{
    namespace
    {
        using reading::Operand;
        using reading::Subject;
        using reading::Term;

        const std::string OCCUPIED_BY = std::string(reading::LAB) + "OccupiedBy";

        /// Every condition in the term, however it is combined.
        void conditions(const Term &term, std::vector<const Term *> &out)
        {
            if (term.terms.empty())
                out.push_back(&term);
            for (const auto &t : term.terms)
                conditions(t, out);
        }

        std::vector<const Term *> conditions(const Term &term)
        {
            std::vector<const Term *> found;
            conditions(term, found);
            return found;
        }

        void effects(const std::vector<Term> &terms, std::vector<const Term *> &out)
        {
            for (const auto &t : terms)
            {
                if (t.kind == Term::Kind::Effect)
                    out.push_back(&t);
                effects(t.terms, out);
                for (const auto &outcome : t.outcomes)
                    effects(outcome.effects, out);
            }
        }

        std::string text(const Operand &operand)
        {
            if (operand.kind == Operand::Kind::Element)
                return operand.identity;
            return operand.value.is_string() ? operand.value.get<std::string>() : operand.value.dump();
        }

        std::optional<double> number(const std::string &value)
        {
            try
            {
                std::size_t used = 0;
                const double found = std::stod(value, &used);
                return used == value.size() ? std::optional<double>(found) : std::nullopt;
            }
            catch (const std::exception &)
            {
                return std::nullopt;
            }
        }

        std::string shortened(const std::string &iri) { return iri.substr(iri.find_last_of("/#") + 1); }
    }

    std::vector<const Term *> ownTerms(const reading::Capability &capability, const std::set<std::string> &changing)
    {
        const auto own = [&](const Term &t)
        {
            return t.kind == Term::Kind::Condition && t.subject >= 0 && t.subject < static_cast<int>(capability.subjects.size()) &&
                   capability.subjects[t.subject].kind == Subject::Kind::Fixed &&
                   capability.subjects[t.subject].target == capability.aas && !changing.count(t.property) &&
                   (t.operand.kind == Operand::Kind::Literal || t.operand.kind == Operand::Kind::Element);
        };
        std::vector<const Term *> found;
        const std::function<void(const std::vector<Term> &)> walk = [&](const std::vector<Term> &terms)
        {
            for (const auto &t : terms)
            {
                const auto all = conditions(t);
                if (t.kind == Term::Kind::And)
                    walk(t.terms);
                else if (std::all_of(all.begin(), all.end(), [&](const auto *c) { return own(*c); }))
                    found.push_back(&t);
            }
        };
        walk(capability.pre);
        return found;
    }

    std::set<std::string> changes(const graph::Graph &graph, const reading::Reading &reading, const std::string &role)
    {
        std::set<std::string> found;
        for (const auto &[_, process] : graph.processes)
        {
            if (!process.binding)
                continue;
            for (const auto &capability : reading.capabilities)
            {
                if (capability.meaning != process.capability)
                    continue;
                std::vector<const Term *> all;
                effects(capability.start, all);
                effects(capability.end, all);
                for (const auto *effect : all)
                {
                    if (effect->subject < 0 || effect->subject >= static_cast<int>(capability.subjects.size()))
                        continue;
                    const auto &subject = capability.subjects[effect->subject];
                    const auto bound = process.binding->subjects.find(effect->subject);
                    if (subject.kind == Subject::Kind::Fixed
                            ? subject.target == capability.aas && process.binding->role == role
                            : bound != process.binding->subjects.end() && bound->second.role == role && !bound->second.path)
                        found.insert(effect->property);
                }
            }
        }
        return found;
    }

    std::vector<const reading::Capability *> first(const graph::Graph &graph, const reading::Reading &reading,
                                                   const std::string &role, const std::string &instance)
    {
        const auto before = graph.before();
        const auto its = [&](const std::string &path)
        {
            const auto &binding = graph.processes.at(path).binding;
            return binding && binding->role == role;
        };
        std::vector<const reading::Capability *> found;
        for (const auto &[path, process] : graph.processes)
        {
            if (!its(path))
                continue;
            std::set<std::string> seen;
            const std::function<bool(const std::string &)> preceded = [&](const std::string &of)
            {
                const auto it = before.find(of);
                return it != before.end() && std::any_of(it->second.begin(), it->second.end(), [&](const auto &p)
                                                         { return seen.insert(p).second && (its(p) || preceded(p)); });
            };
            if (preceded(path))
                continue;
            if (const auto *capability = compile::planned(reading, instance, process.capability, process.name))
                if (std::find(found.begin(), found.end(), capability) == found.end())
                    found.push_back(capability);
        }
        return found;
    }

    std::optional<bool> holds(const Term &term, const std::string &resource, const State &state)
    {
        if (term.kind == Term::Kind::Not)
        {
            const auto inner = term.terms.empty() ? std::nullopt : holds(term.terms.front(), resource, state);
            return inner ? std::optional<bool>(!*inner) : std::nullopt;
        }
        if (term.kind == Term::Kind::And || term.kind == Term::Kind::Or)
        {
            const bool decides = term.kind == Term::Kind::Or; // one that is so decides it
            std::optional<bool> found = !decides;
            for (const auto &t : term.terms)
            {
                const auto one = holds(t, resource, state);
                if (one == decides)
                    return decides;
                if (!one)
                    found.reset();
            }
            return found;
        }
        if (term.kind != Term::Kind::Condition)
            return std::nullopt;
        const auto variables = state.find(resource);
        if (variables == state.end())
            return std::nullopt;
        const auto values = variables->second.find(term.property);
        if (values == variables->second.end() || values->second.empty())
            return std::nullopt;
        if (term.operand.kind == Operand::Kind::Literal && term.operand.type == "number")
        {
            const auto shown = number(values->second.front());
            if (!shown)
                return std::nullopt;
            const double asked = term.operand.value.get<double>();
            static const std::map<std::string, std::function<bool(double, double)>> COMPARED = {
                {"eq", std::equal_to<double>()}, {"neq", std::not_equal_to<double>()},
                {"lt", std::less<double>()}, {"leq", std::less_equal<double>()},
                {"gt", std::greater<double>()}, {"geq", std::greater_equal<double>()}};
            const auto compared = COMPARED.find(term.op);
            return compared == COMPARED.end() ? std::nullopt : std::optional<bool>(compared->second(*shown, asked));
        }
        if (term.op != "eq" && term.op != "neq")
            return std::nullopt;
        if (term.operand.kind == Operand::Kind::Element && number(values->second.front()))
            return std::nullopt; // an element's own number, which only the compiled query reads
        const bool there = std::find(values->second.begin(), values->second.end(), text(term.operand)) != values->second.end();
        return there == (term.op == "eq");
    }

    std::set<std::string> asked(const graph::Graph &graph, const reading::Reading &reading,
                                const std::map<std::string, std::vector<std::string>> &eligible)
    {
        std::set<std::string> found = {OCCUPIED_BY};
        for (const auto &[role, instances] : eligible)
            for (const auto &instance : instances)
                for (const auto *capability : first(graph, reading, role, instance))
                    for (const auto *term : ownTerms(*capability))
                        for (const auto *condition : conditions(*term))
                            found.insert(condition->property);
        return found;
    }

    bool butForItsState(const reading::Reading &reading, const std::string &resource, const State &state)
    {
        const auto *claim = compile::planned(reading, resource, std::string(reading::LAB) + "Occupying", "Occupying");
        if (!claim)
            return false;
        const auto terms = ownTerms(*claim, {std::string(reading::LAB) + "PackMLState"});
        return std::none_of(terms.begin(), terms.end(), [&](const auto *term) { return holds(*term, resource, state) == false; });
    }

    std::map<std::string, std::vector<std::string>> usable(const graph::Graph &graph, const reading::Reading &reading,
                                                           std::map<std::string, std::vector<std::string>> eligible,
                                                           const State &state, const std::set<std::string> &running,
                                                           std::vector<LeftOut> *left)
    {
        const auto shown = [&](const std::string &instance, const std::string &variable) -> std::vector<std::string>
        {
            const auto of = state.find(instance);
            if (of == state.end())
                return {};
            const auto values = of->second.find(variable);
            return values == of->second.end() ? std::vector<std::string>{} : values->second;
        };
        for (auto &[role, instances] : eligible)
        {
            const auto changing = changes(graph, reading, role);
            const auto unfit = [&, &role = role](const std::string &instance) -> std::optional<std::string>
            {
                const auto tasks = shown(instance, OCCUPIED_BY);
                for (const auto &task : tasks)
                    if (!running.count(task))
                        return "OccupiedBy is " + shortened(task);
                for (const auto *capability : first(graph, reading, role, instance))
                    for (const auto *term : ownTerms(*capability, tasks.empty() ? std::set<std::string>{} : changing))
                        if (holds(*term, instance, state) == false)
                        {
                            std::map<std::string, std::string> why;
                            for (const auto *condition : conditions(*term))
                                for (const auto &value : shown(instance, condition->property))
                                    why[condition->property] = shortened(condition->property) + " is " + shortened(value);
                            std::string all;
                            for (const auto &[_, one] : why)
                                all += (all.empty() ? "" : ", ") + one;
                            return all;
                        }
                return std::nullopt;
            };
            std::vector<std::string> kept;
            for (const auto &instance : instances)
                if (const auto why = unfit(instance))
                {
                    if (left)
                        left->push_back({role, instance, *why});
                }
                else
                    kept.push_back(instance);
            instances = std::move(kept);
        }
        return eligible;
    }
}
