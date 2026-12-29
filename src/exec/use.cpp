#include "exec/use.h"

#include "exec/compile.h"
#include "exec/scheduling.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>

namespace exec::use
{
    namespace
    {
        using graph::Edge;
        using graph::Graph;
        using graph::Relation;
        using reading::Capability;
        using reading::Operand;
        using reading::Subject;
        using reading::Term;
        using Leaves = std::set<std::string>;

        const std::string LAB = reading::LAB;
        const std::string TASK = LAB + "Task", OCCUPIED_BY = LAB + "OccupiedBy";
        const std::string HELD_BY = LAB + "HeldBy", LOCATION = LAB + "Location"; // where something is
        constexpr std::size_t RUNS = 4096;                                       // combinations of outcomes looked at

        /// What a term is about, as every leaf of the graph names it: the unit, the task, a role's resource or an element of it.
        struct Thing
        {
            std::string role; // "" for the unit and the task
            std::string name; // "unit", "task", or the element's path; "" for the resource itself
            std::optional<std::string> path = {}; // an element's as a binding has it, with its submodel

            std::string key() const { return role + "#" + name; }
            bool resource() const { return !role.empty(); }
        };

        struct Effect
        {
            std::string property, op, value; // value: a Thing's key or a literal, "" where there is none
            Thing of;
            std::optional<Thing> refers; // the resource (or the place in one) its value names
            bool start = false;          // as the leaf begins
            bool always = true;          // in every outcome
        };

        struct Asked
        {
            std::string property, op, value;
            Thing of;
        };

        struct Leaf
        {
            std::string role;
            std::vector<Effect> effects;
            std::vector<Asked> asked;
            Leaves takes_part; // the roles whose resource itself is one of its subjects
        };

        std::string element(const std::string &identity)
        {
            const auto hash = identity.find('#');
            return hash == std::string::npos ? "" : identity.substr(hash + 1);
        }

        /// A leaf's terms on what the graph's roles are, its capability as `instance` offers it.
        class Reader
        {
        public:
            Reader(const graph::Process &process, const Capability &capability) : process_(process), capability_(capability) {}

            Leaf read() const
            {
                Leaf leaf;
                leaf.role = process_.binding->role;
                for (const auto &[index, bound] : process_.binding->subjects)
                    if (!bound.path)
                        leaf.takes_part.insert(bound.role);
                leaf.takes_part.insert(leaf.role);
                effects(capability_.start, true, true, leaf);
                effects(capability_.end, false, true, leaf);
                for (const auto *terms : {&capability_.pre, &capability_.invariant})
                    for (const auto &term : *terms)
                        asked(term, false, leaf);
                return leaf;
            }

        private:
            std::optional<Thing> thing(int index) const
            {
                if (index < 0 || index >= static_cast<int>(capability_.subjects.size()))
                    return std::nullopt;
                const auto &subject = capability_.subjects[index];
                if (subject.kind == Subject::Kind::Fixed)
                    return own(subject.target);
                if (subject.kind == Subject::Kind::Requirement)
                    return std::nullopt;
                if (const auto given = process_.binding->subjects.find(index); given != process_.binding->subjects.end())
                    return Thing{given->second.role, given->second.path ? element(*given->second.path) : "", given->second.path};
                return Thing{"", subject.target == TASK ? "task" : "unit"};
            }

            /// The leaf's own resource or an element of it; nothing else is one of the graph's roles by its name alone.
            std::optional<Thing> own(const std::string &identity) const
            {
                if (identity != capability_.aas && identity.compare(0, capability_.aas.size() + 1, capability_.aas + "/") != 0)
                    return std::nullopt;
                const auto hash = identity.find('#');
                if (hash == std::string::npos)
                    return Thing{process_.binding->role, ""};
                const auto submodel = identity.substr(0, hash);
                return Thing{process_.binding->role, element(identity), submodel.substr(submodel.rfind('/') + 1) + identity.substr(hash)};
            }

            std::optional<Thing> named(const Operand &operand) const
            {
                return operand.kind == Operand::Kind::Subject   ? thing(operand.index)
                       : operand.kind == Operand::Kind::Element ? own(operand.identity)
                                                                : std::nullopt;
            }

            std::string value(const Operand &operand) const
            {
                if (const auto what = named(operand))
                    return what->key();
                return operand.kind == Operand::Kind::Literal ? operand.value.dump() : "";
            }

            void effects(const std::vector<Term> &terms, bool start, bool always, Leaf &leaf) const
            {
                for (const auto &term : terms)
                    if (term.kind == Term::Kind::And)
                        effects(term.terms, start, always, leaf);
                    else if (term.kind == Term::Kind::OneOf)
                        for (const auto &outcome : term.outcomes)
                            effects(outcome.effects, start, everyOutcome(term, outcome), leaf);
                    else if (term.kind == Term::Kind::Effect)
                        if (const auto of = thing(term.subject))
                        {
                            Effect effect{term.property, term.op, value(term.operand), *of, std::nullopt, start, always};
                            if (term.op == "assign")
                                if (const auto refers = named(term.operand); refers && refers->resource())
                                    effect.refers = refers;
                            leaf.effects.push_back(std::move(effect));
                        }
            }

            /// Whether every outcome has effects on what this one's are on: then it changes whatever comes out.
            static bool everyOutcome(const Term &oneof, const Term::Outcome &outcome)
            {
                return std::all_of(outcome.effects.begin(), outcome.effects.end(), [&](const Term &effect)
                                   { return std::all_of(oneof.outcomes.begin(), oneof.outcomes.end(), [&](const auto &other)
                                                        { return std::any_of(other.effects.begin(), other.effects.end(), [&](const Term &e)
                                                                             { return e.property == effect.property && e.subject == effect.subject; }); }); });
            }

            void asked(const Term &term, bool negated, Leaf &leaf) const
            {
                if (term.kind == Term::Kind::Condition)
                {
                    if (const auto of = thing(term.subject))
                        leaf.asked.push_back({term.property, negated && term.op == "eq" ? "neq" : term.op, value(term.operand), *of});
                    return;
                }
                if (term.kind == Term::Kind::Exists)
                    return; // of whatever is found, none of the unit's
                for (const auto &inner : term.terms)
                    asked(inner, negated != (term.kind == Term::Kind::Not), leaf);
            }

            const graph::Process &process_;
            const Capability &capability_;
        };

        /// Whether a change is what makes a later condition on the same variable hold: not a quantity used up, which only takes
        /// from what was there.
        bool establishes(const Effect &effect, const Asked &asked)
        {
            if (effect.op == "assign")
                return asked.op != "eq" || effect.value.empty() || effect.value == asked.value;
            if (effect.op == "increase")
                return asked.op == "geq" || asked.op == "gt" || asked.op == "eq";
            if (effect.op == "decrease")
                return asked.op == "leq" || asked.op == "lt" || asked.op == "eq";
            return true;
        }

        /// What a resource is in use for: the leaves, and those as whose start it ends.
        struct Stretch
        {
            Leaves leaves;
            std::map<std::string, std::vector<graph::Left>> left_by; // leaves that begin as the use ends -> what leaves with each
            Leaves wanted_by_end; // leaves that need it by their end only: the way there
        };

        class Uses
        {
        public:
            Uses(const Graph &graph, const reading::Reading &reading, const std::map<std::string, std::vector<std::string>> &eligible)
                : graph_(graph), after_(graph.after()), before_(graph.before())
            {
                for (const auto &[path, process] : graph.processes)
                {
                    if (!process.binding)
                        throw compile::Refused(path + " is bound to no role");
                    const auto may = eligible.find(process.binding->role);
                    if (may == eligible.end() || may->second.empty())
                        throw compile::Refused("no instance of the line for the role " + process.binding->role);
                    const auto *capability = compile::planned(reading, may->second.front(), process.capability, process.name);
                    if (!capability)
                        throw compile::Refused(may->second.front() + " offers no " + process.capability + " for " + path);
                    leaves_[path] = Reader(process, *capability).read();
                    runs_.insert(process.binding->role);
                    reach(path, after_, later_[path]);
                    reach(path, before_, earlier_[path]);
                }
                own();
                for (bool more = true; more;)
                    more = places();
            }

            const std::map<std::string, std::vector<Stretch>> &found() const { return found_; }
            const Leaves &later(const std::string &path) const { return later_.at(path); }

        private:
            static void reach(const std::string &from, const std::map<std::string, Leaves> &next, Leaves &seen)
            {
                std::vector<std::string> open = {from};
                while (!open.empty())
                {
                    const auto at = open.back();
                    open.pop_back();
                    if (const auto it = next.find(at); it != next.end())
                        for (const auto &path : it->second)
                            if (seen.insert(path).second)
                                open.push_back(path);
                }
            }

            /// The leaves strictly between two.
            Leaves between(const std::string &first, const std::string &last) const
            {
                Leaves both;
                std::set_intersection(later_.at(first).begin(), later_.at(first).end(), earlier_.at(last).begin(), earlier_.at(last).end(),
                                      std::inserter(both, both.end()));
                return both;
            }

            /// The leaves after `from` that change the variable next: with no other change between.
            Leaves next(const std::string &from, const std::string &thing, const std::string &property) const
            {
                Leaves changing;
                for (const auto &path : later_.at(from))
                    if (changes(path, thing, property))
                        changing.insert(path);
                Leaves first;
                for (const auto &path : changing)
                    if (std::none_of(changing.begin(), changing.end(), [&](const auto &other) { return later_.at(other).count(path) > 0; }))
                        first.insert(path);
                return first;
            }

            bool changes(const std::string &path, const std::string &thing, const std::string &property) const
            {
                const auto &effects = leaves_.at(path).effects;
                return std::any_of(effects.begin(), effects.end(), [&](const Effect &e)
                                   { return e.always && e.property == property && e.of.key() == thing; });
            }

            /// Whether the variable changes as the leaf begins.
            bool changesAtStart(const std::string &path, const std::string &thing, const std::string &property) const
            {
                const auto &effects = leaves_.at(path).effects;
                return std::any_of(effects.begin(), effects.end(), [&](const Effect &e)
                                   { return e.start && e.property == property && e.of.key() == thing; });
            }

            /// The value the unit finds a variable with: what the first leaves that ask for it ask, before any that changes it.
            std::optional<std::string> found(const std::string &thing, const std::string &property) const
            {
                std::set<std::string> values;
                for (const auto &[path, leaf] : leaves_)
                {
                    if (std::any_of(earlier_.at(path).begin(), earlier_.at(path).end(), [&](const auto &p) { return changes(p, thing, property); }))
                        continue;
                    for (const auto &asked : leaf.asked)
                        if (asked.property == property && asked.of.key() == thing && asked.op == "eq")
                            values.insert(asked.value);
                }
                return values.size() == 1 ? std::optional<std::string>(*values.begin()) : std::nullopt;
            }

            void add(const std::string &role, Stretch stretch)
            {
                auto &all = found_[role];
                const auto common = [](const Leaves &a, const Leaves &b)
                { return std::any_of(a.begin(), a.end(), [&](const auto &x) { return b.count(x) > 0; }); };
                const auto ended_by = [](const Stretch &a, const Leaves &b)
                { return std::any_of(a.left_by.begin(), a.left_by.end(), [&](const auto &x) { return b.count(x.first) > 0; }); };
                for (bool more = true; more;)
                {
                    more = false;
                    for (auto it = all.begin(); it != all.end(); ++it)
                        // one begins with the leaf the other ends by: it never was another's in between
                        if (common(it->leaves, stretch.leaves) || ended_by(stretch, it->leaves) || ended_by(*it, stretch.leaves))
                        {
                            for (const auto &path : it->leaves)
                                if (stretch.leaves.insert(path).second && it->wanted_by_end.count(path))
                                    stretch.wanted_by_end.insert(path);
                                else if (!it->wanted_by_end.count(path))
                                    stretch.wanted_by_end.erase(path);
                            stretch.left_by.insert(it->left_by.begin(), it->left_by.end());
                            all.erase(it);
                            more = true;
                            break;
                        }
                }
                Leaves within;
                for (const auto &a : stretch.leaves)
                    for (const auto &b : stretch.leaves)
                        if (later_.at(a).count(b))
                            within.merge(between(a, b));
                stretch.leaves.merge(within);
                for (const auto &path : stretch.leaves)
                    stretch.left_by.erase(path);
                all.push_back(std::move(stretch));
            }

            /// Rules 1 and 3, and a carrier that holds the unit.
            void own()
            {
                for (const auto &[path, leaf] : leaves_)
                {
                    for (const auto &role : leaf.takes_part)
                        if (runs_.count(role))
                            add(role, Stretch{{path}, {}, {}});
                    for (const auto &effect : leaf.effects)
                        if (effect.property == HELD_BY && effect.of.key() == "#unit" && effect.refers && runs_.count(effect.refers->role))
                            add(effect.refers->role, from(path, effect, nullptr));
                        else if (effect.of.resource() && runs_.count(effect.of.role) && effect.property != OCCUPIED_BY)
                            state(path, effect);
                }
            }

            /// A state of a resource that a later leaf needs, or that is not as the unit found it until it is put back.
            void state(const std::string &path, const Effect &effect)
            {
                const auto thing = effect.of.key();
                const auto as_found = found(thing, effect.property);
                if (effect.op == "assign" && as_found && *as_found == effect.value)
                    return;
                const auto put_back = next(path, thing, effect.property);
                for (const auto &other : later_.at(path))
                {
                    if (std::any_of(put_back.begin(), put_back.end(), [&](const auto &p) { return later_.at(p).count(other) > 0; }))
                        continue; // changed again before
                    const auto &asked = leaves_.at(other).asked;
                    const bool needs = std::any_of(asked.begin(), asked.end(), [&](const Asked &a)
                                                   { return a.property == effect.property && a.of.key() == thing && establishes(effect, a); });
                    if (!needs && !(effect.op == "assign" && as_found && put_back.count(other)))
                        continue;
                    Stretch stretch{between(path, other), {}, {}};
                    stretch.leaves.insert({path, other});
                    add(effect.of.role, std::move(stretch));
                }
            }

            /// From the leaf that sets where something is until the ones that change it, or the end of a branch; within the `carrier`'s
            /// own use where it is one's place.
            Stretch from(const std::string &path, const Effect &sets, const Stretch *carrier) const
            {
                const auto thing = sets.of.key();
                const auto &property = sets.property;
                const graph::BoundSubject what{sets.of.role, std::nullopt}, where{sets.refers->role, sets.refers->path};
                const auto within = [&](const std::string &p) { return !carrier || carrier->leaves.count(p) > 0; };
                Stretch stretch;
                const auto changed = next(path, thing, property);
                for (const auto &other : later_.at(path))
                    if (within(other) && !changed.count(other) &&
                        std::none_of(changed.begin(), changed.end(), [&](const auto &c) { return later_.at(c).count(other) > 0; }))
                        stretch.leaves.insert(other);
                for (const auto &c : changed)
                    if (changesAtStart(c, thing, property))
                        stretch.left_by[c] = {{what, property, where}};
                    else if (within(c))
                        stretch.leaves.insert(c);
                stretch.leaves.insert(path);
                stretch.wanted_by_end.insert(path);
                return stretch;
            }

            /// Rule 2 for the places: a resource is in use while a carrier that is itself in use stands at one of its. True where a use
            /// was found that was not there yet.
            bool places()
            {
                const auto before = found_;
                for (const auto &[carrier, stretches] : before)
                    for (const auto &stretch : stretches)
                        for (const auto &path : stretch.leaves)
                            for (const auto &effect : leaves_.at(path).effects)
                                if (effect.property == LOCATION && effect.of.role == carrier && effect.of.name.empty() && effect.refers &&
                                    effect.refers->role != carrier)
                                    add(effect.refers->role, from(path, effect, &stretch));
                const auto same = [](const Stretch &a, const Stretch &b) { return a.leaves == b.leaves; };
                return !std::equal(before.begin(), before.end(), found_.begin(), found_.end(), [&](const auto &a, const auto &b)
                                   { return a.first == b.first && std::is_permutation(a.second.begin(), a.second.end(), b.second.begin(), b.second.end(), same); });
            }

            const Graph &graph_;
            const std::map<std::string, Leaves> after_, before_;
            std::map<std::string, Leaf> leaves_;
            std::map<std::string, Leaves> later_, earlier_;
            Leaves runs_; // the roles that run a leaf
            std::map<std::string, std::vector<Stretch>> found_;
        };

        /// Every way a unit can go through the graph: which leaves run, and the outcome each leaf with guarded edges ends with.
        std::vector<std::pair<Leaves, std::map<std::string, std::string>>> ways(const Graph &graph)
        {
            std::map<std::string, std::vector<std::string>> options;
            for (const auto &edge : graph.edges)
                if (edge.condition)
                    throw compile::Refused(edge.path + ": a Guard's condition is not compiled yet");
                else if (edge.outcome)
                    if (auto &named = options[edge.first]; std::find(named.begin(), named.end(), *edge.outcome) == named.end())
                        named.push_back(*edge.outcome);
            std::size_t runs = 1;
            for (const auto &[_, outcomes] : options)
                if ((runs *= outcomes.size()) > RUNS)
                    throw compile::Refused(graph.name + " has more than " + std::to_string(RUNS) + " ways through it");
            std::vector<std::pair<Leaves, std::map<std::string, std::string>>> found;
            for (std::size_t run = 0; run < runs; ++run)
            {
                std::map<std::string, std::string> decided;
                auto rest = run;
                for (const auto &[leaf, outcomes] : options)
                {
                    decided[leaf] = outcomes[rest % outcomes.size()];
                    rest /= outcomes.size();
                }
                Leaves ran;
                for (const auto &[path, runs_too] : graph.runs([&](const Edge &e) { return decided.at(e.first) == *e.outcome; }))
                    if (runs_too)
                        ran.insert(path);
                found.emplace_back(std::move(ran), std::move(decided));
            }
            return found;
        }

        /// How a use ends on one way: after a leaf, with the outcome it had where that decides the way, or as one begins.
        struct Ending
        {
            std::string leaf;
            bool start = false;
            std::string outcome;

            auto operator<=>(const Ending &) const = default;
        };
    }

    bool stated(const Graph &graph)
    {
        return std::any_of(graph.processes.begin(), graph.processes.end(), [](const auto &p)
                           { return p.second.capability == scheduling::OCCUPYING || p.second.capability == scheduling::RELEASING; });
    }

    Graph withDismissals(Graph graph, const reading::Reading &reading, const std::map<std::string, std::vector<std::string>> &eligible)
    {
        const Graph planned = graph;
        const auto before = planned.before();
        const auto offered = [&](const std::string &role) // by whatever fills it: which one does is not known here
        {
            const auto may = eligible.find(role);
            return may != eligible.end() && !may->second.empty() &&
                   std::all_of(may->second.begin(), may->second.end(), [&](const auto &instance)
                               { return compile::planned(reading, instance, scheduling::DISMISSING, "Dismissing") != nullptr; });
        };
        const auto dismissed = [&](const std::string &path, const std::string &role) // by the graph itself, on a way there
        {
            Leaves seen;
            std::vector<std::string> open = {path};
            while (!open.empty())
            {
                const auto at = open.back();
                open.pop_back();
                if (const auto &p = planned.processes.at(at); p.capability == scheduling::DISMISSING && p.binding && p.binding->role == role)
                    return true;
                if (const auto it = before.find(at); it != before.end())
                    for (const auto &earlier : it->second)
                        if (seen.insert(earlier).second)
                            open.push_back(earlier);
            }
            return false;
        };
        std::size_t edges = 0;
        for (const auto &[path, releasing] : planned.processes)
        {
            if (releasing.capability != scheduling::RELEASING || !releasing.binding || !offered(releasing.binding->role) ||
                dismissed(path, releasing.binding->role))
                continue;
            graph::Process process;
            process.name = "Dismissing_" + releasing.name;
            process.path = planned.name + "/Processes/" + process.name;
            process.capability = scheduling::DISMISSING;
            process.binding = graph::Binding{releasing.binding->role, {}, {}};
            process.join = releasing.join;
            process.derived = true;
            for (auto &edge : graph.edges) // it waits for what the Releasing waited for, and that for it
                if (edge.second == path && edge.decides())
                    edge.second = process.path;
            graph.edges.push_back({planned.name + "/Precedes/dismissed_" + std::to_string(++edges), process.path, path, std::nullopt, std::nullopt});
            graph.processes.at(path).join = std::nullopt;
            graph.processes[process.path] = std::move(process);
        }
        return graph;
    }

    Graph withUses(Graph graph, const reading::Reading &reading, const std::map<std::string, std::vector<std::string>> &eligible)
    {
        if (!graph.findings.empty())
            return graph;
        if (stated(graph))
            return withDismissals(std::move(graph), reading, eligible);
        const Graph planned = graph;
        const Uses uses(planned, reading, eligible);
        const auto all = ways(planned);

        std::map<std::string, std::vector<Edge>> into, out;
        std::map<std::string, std::set<std::string>> guards; // a leaf -> the outcomes its edges are guarded by
        for (const auto &edge : planned.edges)
        {
            into[edge.second].push_back(edge);
            out[edge.first].push_back(edge);
            if (edge.outcome)
                guards[edge.first].insert(*edge.outcome);
        }
        const auto processes = planned.name + "/Processes/", precedes = planned.name + "/Precedes/";
        std::size_t edges = 0;
        const auto connect = [&](const std::string &first, const std::string &second, Relation relation, std::optional<std::string> outcome)
        {
            graph.edges.push_back({precedes + "derived_" + std::to_string(++edges), first, second, std::move(outcome), std::nullopt, relation});
        };

        /// The capability of that meaning as the first of `role`'s instances that offers one has it.
        const auto offered = [&](const std::string &role, const std::string &meaning, const std::string &plain) -> const Capability *
        {
            if (const auto may = eligible.find(role); may != eligible.end())
                for (const auto &instance : may->second)
                    if (const auto *capability = compile::planned(reading, instance, meaning, plain))
                        return capability;
            return nullptr;
        };
        /// The leaf that takes `role`'s resource or gives it back: as the capability of that meaning is planned, its subjects what
        /// those of the same kind are in the leaves the use is of.
        const auto leaf = [&](const std::string &role, const std::string &meaning, const std::string &plain, const Leaves &of)
        {
            graph::Process process;
            const auto *capability = offered(role, meaning, plain);
            const auto stem = (capability ? capability->path.substr(capability->path.find_last_of('/') + 1) : plain) + "_" + role;
            process.name = stem;
            for (int n = 2; graph.processes.count(processes + process.name); ++n)
                process.name = stem + "_" + std::to_string(n);
            process.path = processes + process.name;
            process.capability = meaning;
            process.derived = true;
            process.binding = graph::Binding{role, {}, {}};
            for (std::size_t s = 0; capability && s < capability->subjects.size(); ++s)
            {
                const auto &subject = capability->subjects[s];
                if (subject.kind != Subject::Kind::Runtime || subject.target == TASK)
                    continue;
                for (const auto &path : of)
                {
                    const auto &other = planned.processes.at(path);
                    const auto *does = compile::planned(reading, eligible.at(other.binding->role).front(), other.capability, other.name);
                    for (const auto &[index, bound] : other.binding->subjects)
                        if (!bound.path && does->subjects.at(index).target == subject.target)
                            process.binding->subjects.emplace(static_cast<int>(s), bound);
                }
            }
            graph.processes[process.path] = process;
            return process.path;
        };

        std::map<std::string, std::vector<std::string>> waits; // a leaf -> those that take what it needs first
        for (const auto &[role, stretches] : uses.found())
            for (const auto &stretch : stretches)
            {
                std::set<Leaves> begins;                       // on each way, the leaves it begins with
                std::map<std::set<Ending>, Leaves> ends;       // on each way, how it ends -> the leaves run by then
                for (const auto &[ran, outcomes] : all)
                {
                    Leaves here;
                    std::set_intersection(ran.begin(), ran.end(), stretch.leaves.begin(), stretch.leaves.end(), std::inserter(here, here.end()));
                    if (here.empty())
                        continue;
                    Leaves first;
                    std::set<Ending> last;
                    for (const auto &path : here)
                    {
                        if (std::none_of(here.begin(), here.end(), [&](const auto &p) { return uses.later(p).count(path) > 0; }))
                            first.insert(path);
                        if (std::any_of(here.begin(), here.end(), [&](const auto &p) { return uses.later(path).count(p) > 0; }))
                            continue;
                        std::optional<std::string> leaves_by;
                        for (const auto &edge : out[path])
                            if (stretch.left_by.count(edge.second) && ran.count(edge.second))
                                leaves_by = edge.second;
                        const auto decided = outcomes.find(path);
                        last.insert(leaves_by ? Ending{*leaves_by, true, ""} : Ending{path, false, decided == outcomes.end() ? "" : decided->second});
                    }
                    begins.insert(first);
                    ends[last].insert(here.begin(), here.end());
                }
                // Whatever the last leaf ends with, it ends there: one leaf for all of them.
                for (const auto &[path, outcomes] : guards)
                {
                    const auto each = [&](const std::string &outcome) { return std::set<Ending>{{path, false, outcome}}; };
                    if (!std::all_of(outcomes.begin(), outcomes.end(), [&](const auto &o) { return ends.count(each(o)) > 0; }))
                        continue;
                    Leaves of;
                    for (const auto &outcome : outcomes)
                        of.merge(ends.extract(each(outcome)).mapped());
                    ends[each("")] = of;
                }
                std::vector<std::string> reserves, frees;
                for (const auto &first : begins)
                {
                    const auto reserve = leaf(role, scheduling::OCCUPYING, "Occupying", stretch.leaves);
                    reserves.push_back(reserve);
                    std::size_t most = 0;
                    for (const auto &path : first)
                    {
                        waits[path].push_back(reserve);
                        most = std::max(most, into[path].size());
                        for (const auto &edge : into[path])
                            if (edge.relation != Relation::EndToEnd)
                                connect(edge.first, reserve, edge.relation, edge.outcome);
                        const bool by_end = stretch.wanted_by_end.count(path) > 0; // the way there: it may overlap the wait
                        connect(reserve, path, by_end ? Relation::StartToStart : Relation::EndToStart, std::nullopt);
                        if (by_end)
                            connect(reserve, path, Relation::EndToEnd, std::nullopt);
                    }
                    if (first.size() == 1)
                        graph.processes.at(reserve).join = planned.processes.at(*first.begin()).join;
                    else if (most > 1)
                        throw compile::Refused(role + ": where its use begins depends on more than one way there");
                    else
                        graph.processes.at(reserve).join = graph::ALL;
                }
                for (const auto &[last, of] : ends)
                {
                    const bool dismisses = offered(role, scheduling::DISMISSING, "Dismissing") != nullptr;
                    const auto free = leaf(role, dismisses ? scheduling::DISMISSING : scheduling::RELEASING, dismisses ? "Dismissing" : "Releasing", of);
                    graph.processes.at(free).ends_use = true;
                    frees.push_back(free);
                    for (const auto &ending : last)
                        if (ending.start)
                            for (const auto &left : stretch.left_by.at(ending.leaf))
                                graph.processes.at(free).left.push_back(left);
                    for (const auto &ending : last)
                        connect(ending.leaf, free, ending.start ? Relation::StartToStart : Relation::EndToStart,
                                ending.outcome.empty() ? std::nullopt : std::optional(ending.outcome));
                    if (last.size() > 1)
                        graph.processes.at(free).join = graph::ALL;
                }
                for (const auto &reserve : reserves)
                    graph.uses.push_back({role, reserve, frees});
            }

        // What a leaf waited for it still does, by what takes the resources it needs: that waits for the same.
        std::erase_if(graph.edges, [&](const Edge &e)
                      { return e.relation != Relation::EndToEnd && waits.count(e.second) && !graph.processes.at(e.first).derived; });
        for (const auto &[path, reserves] : waits) // each is needed, on the ways that lead there
            if (reserves.size() > 1)
                graph.processes.at(path).join = graph::ALL;
        return graph;
    }
}
