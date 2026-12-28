#include "exec/scheduling.h"

#include "exec/call.h"
#include "exec/compile.h"
#include "utils.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <set>
#include <stdexcept>
#include <tuple>

namespace exec::scheduling
{
    namespace
    {
        /// The leaves reached from `start` through the edges `follow` accepts (start included).
        std::set<std::string> reached(const graph::Graph &graph, const std::set<std::string> &start,
                                      const std::function<bool(const graph::Edge &)> &follow)
        {
            std::set<std::string> seen;
            std::deque<std::string> queue(start.begin(), start.end());
            while (!queue.empty())
            {
                const auto path = queue.front();
                queue.pop_front();
                if (!seen.insert(path).second)
                    continue;
                for (const auto &edge : graph.edges)
                    if (edge.first == path && follow(edge))
                        queue.push_back(edge.second);
            }
            return seen;
        }

        /// The leaves in an order their Precedes allow (Kahn's, ties by path).
        std::vector<std::string> ordered(const std::set<std::string> &leaves, const std::vector<schedule::Precedes> &precedes)
        {
            std::map<std::string, int> waiting;
            for (const auto &leaf : leaves)
                waiting[leaf] = 0;
            for (const auto &p : precedes)
                ++waiting[p.second];
            std::set<std::string> ready;
            for (const auto &[leaf, n] : waiting)
                if (n == 0)
                    ready.insert(leaf);
            std::vector<std::string> found;
            while (!ready.empty())
            {
                const auto leaf = *ready.begin();
                ready.erase(ready.begin());
                found.push_back(leaf);
                for (const auto &p : precedes)
                    if (p.first == leaf && --waiting[p.second] == 0)
                        ready.insert(p.second);
            }
            return found;
        }

        const nlohmann::json *childNamed(const nlohmann::json &element, const std::string &id_short)
        {
            for (const auto &child : reading::children(element))
                if (child.value("idShort", "") == id_short)
                    return &child;
            return nullptr;
        }

        /// A leaf as run on one instance: what its subjects are, and its Duration's Formula evaluated (with what was
        /// learned of it, `learned`, where that may be taken).
        struct Run
        {
            const graph::Graph &graph;
            const reading::Environment &line;
            const std::map<std::string, std::vector<std::string>> &eligible;
            const Positions &positions;
            const graph::Process &process;
            const reading::Capability &capability;
            const std::string &instance;
            const reading::LearnedDuration *learned;

            std::string holder(const std::string &role) const
            {
                if (process.binding && role == process.binding->role)
                    return instance;
                const auto it = eligible.find(role);
                if (it == eligible.end() || it->second.empty())
                    throw std::runtime_error("no instance for the role " + role);
                return it->second.front();
            }

            /// The identity of subject `index`: a fixed subject's, a place in the AAS of the role bound to it, or that
            /// role's instance.
            std::optional<std::string> subject(int index) const
            {
                if (index >= 0 && index < static_cast<int>(capability.subjects.size()) &&
                    capability.subjects[index].kind == reading::Subject::Kind::Fixed)
                    return capability.subjects[index].target;
                if (!process.binding)
                    return std::nullopt;
                const auto given = process.binding->subjects.find(index);
                if (given == process.binding->subjects.end())
                    return std::nullopt;
                const auto aas = holder(given->second.role);
                if (!given->second.path)
                    return aas;
                const auto &path = *given->second.path;
                const auto hash = path.find('#');
                for (const auto *sm : line.submodelsOf(aas))
                    if (sm->value("idShort", "") == path.substr(0, hash))
                        return graph::elementIdentity((*sm)["id"], reading::pathParts(path.substr(hash + 1)));
                throw std::runtime_error("no submodel " + path.substr(0, hash) + " in " + aas);
            }

            /// Where the leaf leaves the instance: the place that a variable of the instance refers to after its End (a
            /// shuttle's Location), an element of another; its position is then the instance's.
            std::optional<std::string> leaves() const
            {
                for (const auto &term : capability.end)
                    if (term.kind == reading::Term::Kind::Effect && term.op == "assign" &&
                        term.operand.kind == reading::Operand::Kind::Subject && subject(term.subject) == instance)
                        if (const auto place = subject(term.operand.index); place && ofAnother(*place))
                            return place;
                return std::nullopt;
            }

            /// Whether it is an element, and not one of the instance's own (the tool a changer has in is no place).
            bool ofAnother(const std::string &identity) const
            {
                const auto hash = identity.find('#');
                if (hash == std::string::npos)
                    return false;
                const auto own = line.submodelsOf(instance);
                return std::none_of(own.begin(), own.end(),
                                    [&](const auto *sm) { return (*sm)["id"] == identity.substr(0, hash); });
            }

            /// The Duration's Formula, in ms, with the instance standing at `start` (meaning -> value) when it begins.
            schedule::Time duration(const std::map<std::string, double> &start) const
            {
                const auto &formula = *capability.duration_formula;
                const auto *text = childNamed(formula, "Text");
                if (!text || !text->contains("value"))
                    throw std::runtime_error("a Formula without its Text");
                std::vector<double> values;
                if (const auto *arguments = childNamed(formula, "Arguments"))
                    for (const auto &argument : reading::children(*arguments))
                    {
                        const auto &keys = argument.value("first", nlohmann::json::object()).value("keys", nlohmann::json::array());
                        if (keys.size() >= 2 && keys.back().value("type", "") == "ReferenceElement" &&
                            keys[keys.size() - 2].value("value", "") == "Subjects")
                        {
                            const auto meanings = reading::supplemental(argument);
                            if (meanings.empty())
                                throw std::runtime_error("an Argument on a subject without its meaning");
                            const auto who = subject(std::stoi(keys.back().value("value", "")));
                            if (!who)
                                throw std::runtime_error("an Argument on a subject bound to nothing");
                            if (*who == instance && start.count(meanings[0]))
                                values.push_back(start.at(meanings[0]));
                            else
                                values.push_back(positions.at(*who).at(meanings[0]));
                        }
                        else
                        {
                            const auto &element = argument.value("second", nlohmann::json::object()).value("keys", nlohmann::json::array());
                            if (element.empty())
                                throw std::runtime_error("an Argument reads nothing");
                            std::string key;
                            for (const auto &k : element)
                                key += (key.empty() ? "" : "/") + k.value("value", "");
                            if (learned)
                                if (const auto it = learned->parameters.find(key); it != learned->parameters.end())
                                {
                                    values.push_back(it->second); // the learned value instead of the authored one
                                    continue;
                                }
                            std::vector<std::string> parts;
                            for (std::size_t i = 1; i < element.size(); ++i)
                                parts.push_back(element[i].value("value", ""));
                            const auto *found = line.elementAt(graph::elementIdentity(element[0].value("value", ""), parts));
                            if (!found)
                                throw std::runtime_error("an Argument's element is not in " + instance);
                            values.push_back(std::stod(found->value("value", "")));
                        }
                    }
                double seconds = evaluateFormula((*text)["value"].get<std::string>(), values);
                if (learned && learned->residual == "Difference")
                    seconds += learned->p50;
                else if (learned && learned->residual == "Ratio")
                    seconds *= learned->p50;
                return static_cast<schedule::Time>(std::llround(seconds * 1000.0));
            }
        };

        /// Each leaf with outcome-guarded edges -> the outcomes they are guarded by.
        std::map<std::string, std::set<std::string>> guardedOutcomes(const graph::Graph &graph)
        {
            std::map<std::string, std::set<std::string>> found;
            for (const auto &edge : graph.edges)
                if (edge.outcome)
                    found[edge.first].insert(*edge.outcome);
            return found;
        }

        bool rejects(const graph::Graph &graph, const std::set<std::string> &leaves)
        {
            return std::any_of(leaves.begin(), leaves.end(), [&](const std::string &path)
                               { return graph.processes.at(path).capability == REJECTING; });
        }
    }

    const reading::LearnedDuration *usableLearned(const reading::Capability &capability)
    {
        if (!capability.learned || capability.learned->count < MIN_LEARNED_RUNS)
            return nullptr;
        const auto &learned = *capability.learned;
        if (capability.duration_formula)
            return learned.residual != "Duration" && learned.fitted_to == capability.duration_signature ? &learned : nullptr;
        return learned.residual == "Duration" ? &learned : nullptr;
    }

    std::set<std::string> positionVariables(const graph::Graph &graph, const reading::Reading &reading)
    {
        std::set<std::string> found, meanings;
        for (const auto &[_, process] : graph.processes)
            meanings.insert(process.capability);
        for (const auto &capability : reading.capabilities)
        {
            if (!capability.duration_formula || !meanings.count(capability.meaning))
                continue;
            if (const auto *arguments = childNamed(*capability.duration_formula, "Arguments"))
                for (const auto &argument : reading::children(*arguments))
                {
                    const auto &keys = argument.value("first", nlohmann::json::object()).value("keys", nlohmann::json::array());
                    const auto said = reading::supplemental(argument);
                    if (keys.size() >= 2 && keys[keys.size() - 2].value("value", "") == "Subjects" && !said.empty())
                        found.insert(said[0]);
                }
        }
        return found;
    }

    Outcomes expectedOutcomes(const graph::Graph &graph, const reading::Reading &reading)
    {
        Outcomes found;
        for (const auto &[leaf, options] : guardedOutcomes(graph))
        {
            std::set<std::string> said; // by the line's capabilities of that meaning
            for (const auto &capability : reading.capabilities)
                if (capability.meaning == graph.processes.at(leaf).capability)
                    for (const auto &term : capability.end)
                        for (const auto &outcome : term.outcomes)
                            if (outcome.expected)
                                said.insert(outcome.meaning);
            if (said.size() == 1 && options.count(*said.begin()))
                found[leaf] = *said.begin();
        }
        return found;
    }

    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph, const Outcomes &known,
                                                                     const Outcomes &expected)
    {
        std::vector<std::pair<std::string, std::string>> found;
        for (const auto &[leaf, options] : guardedOutcomes(graph))
        {
            if (const auto it = known.find(leaf); it != known.end())
            {
                found.emplace_back(leaf, it->second);
                continue;
            }
            if (const auto it = expected.find(leaf); it != expected.end())
            {
                found.emplace_back(leaf, it->second);
                continue;
            }
            // what each outcome's edges reach, less what another outcome's reach too (a join after the branches)
            std::map<std::string, std::set<std::string>> branch;
            for (const auto &outcome : options)
            {
                std::set<std::string> first;
                for (const auto &edge : graph.edges)
                    if (edge.first == leaf && edge.outcome == outcome)
                        first.insert(edge.second);
                branch[outcome] = reached(graph, first, [](const graph::Edge &) { return true; });
            }
            std::string chosen = *options.begin();
            for (const auto &outcome : options)
            {
                std::set<std::string> own;
                for (const auto &path : branch[outcome])
                {
                    bool shared = false;
                    for (const auto &other : options)
                        if (other != outcome && branch[other].count(path))
                            shared = true;
                    if (!shared)
                        own.insert(path);
                }
                if (!rejects(graph, own))
                {
                    chosen = outcome;
                    break;
                }
            }
            found.emplace_back(leaf, chosen);
        }
        return found;
    }

    std::set<std::string> assumedLeaves(const graph::Graph &graph, const Outcomes &known, const Outcomes &expected)
    {
        const auto assumed = assumedOutcomes(graph, known, expected);
        const std::map<std::string, std::string> outcome_of(assumed.begin(), assumed.end());
        std::set<std::string> found;
        for (const auto &[path, runs] : graph.runs([&](const graph::Edge &edge)
                                                   {
                                                       if (!edge.outcome)
                                                           return false; // a Guard's condition: not foreseen
                                                       auto it = outcome_of.find(edge.first);
                                                       return it != outcome_of.end() && it->second == *edge.outcome; }))
            if (runs)
                found.insert(path);
        return found;
    }

    schedule::Problem problem(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks, const Positions &positions, const Outcomes &known)
    {
        schedule::Problem found;
        schedule::Process process;
        process.name = graph.aas;
        const auto expected = expectedOutcomes(graph, reading);
        process.assumed = assumedOutcomes(graph, known, expected);
        const auto leaves = assumedLeaves(graph, known, expected);

        std::set<std::string> listed;
        for (const auto &[name, role] : graph.roles)
        {
            const std::string type = role.type.value_or(name);
            const auto it = eligible.find(name);
            schedule::Role scheduled{name, type, it != eligible.end() ? it->second : std::vector<std::string>{}};
            for (const auto &id : scheduled.eligible)
                if (listed.insert(id).second)
                    found.instances.push_back({id, type, 0});
            process.roles.push_back(std::move(scheduled));
        }

        // A Value's duration: the learned median where it may be taken (also where no Value is authored: a Rate's
        // capability, D65), else the nominal Value.
        const auto duration = [&](const std::string &instance, const graph::Process &p, bool &learned) -> std::optional<schedule::Time>
        {
            learned = false;
            const auto *c = compile::planned(reading, instance, p.capability, p.name);
            if (!c)
                return std::nullopt;
            if (const auto *l = usableLearned(*c); l && !c->duration_formula)
            {
                learned = true;
                return static_cast<schedule::Time>(std::llround(l->p50 * 1000.0));
            }
            if (c->duration)
                return static_cast<schedule::Time>(std::llround(*c->duration * 1000.0));
            return std::nullopt;
        };
        for (const auto &path : leaves)
        {
            const auto &p = graph.processes.at(path);
            // Taking a resource and giving it back take the time of the call, or next to none where nothing is called, but
            // never none: units that each wait for the place of the next, in a circle, could else all go at one instant.
            const schedule::Time least = p.derived ? 1 : 0, nominal = p.derived ? least : DEFAULT_DURATION;
            schedule::Leaf leaf{path, std::nullopt, nominal, {}, p.capability};
            if (p.binding)
            {
                leaf.role = p.binding->role;
                const auto it = eligible.find(p.binding->role);
                bool first = true;
                for (const auto &instance : it != eligible.end() ? it->second : std::vector<std::string>{})
                {
                    bool learned = false;
                    const auto d = std::max(least, duration(instance, p, learned).value_or(nominal));
                    if (learned)
                        found.learned[path].insert(instance);
                    if (first)
                        leaf.duration = d;
                    else if (d != leaf.duration)
                        leaf.durations[instance] = d;
                    first = false;
                }
            }
            process.leaves.push_back(std::move(leaf));
        }
        for (const auto &edge : graph.edges)
            if (leaves.count(edge.first) && leaves.count(edge.second))
                process.precedes.push_back({edge.first, edge.second, 0, std::nullopt,
                                            edge.relation == graph::Relation::StartToStart ? schedule::Relation::StartToStart
                                            : edge.relation == graph::Relation::EndToEnd   ? schedule::Relation::EndToEnd
                                                                                           : schedule::Relation::EndToStart});

        // Formula Durations (D60): walked in order, each role's instance where the leaf before it left it.
        const auto capabilityOf = [&](const std::string &instance, const graph::Process &p)
        { return compile::planned(reading, instance, p.capability, p.name); };
        const auto order = ordered(leaves, process.precedes);
        std::map<std::string, std::map<std::string, std::string>> at; // role -> instance -> the place it stands at
        std::map<std::string, std::set<std::string>> arrived;         // role -> the instances a leaf has moved already
        for (const bool settle : {true, false}) // first where the path leaves each instance, then the durations
            for (const auto &path : order)
            {
                const auto &p = graph.processes.at(path);
                if (!p.binding || p.derived)
                    continue;
                const auto it = eligible.find(p.binding->role);
                auto scheduled = std::find_if(process.leaves.begin(), process.leaves.end(),
                                              [&](const schedule::Leaf &l) { return l.path == path; });
                bool first = true;
                for (const auto &instance : it != eligible.end() ? it->second : std::vector<std::string>{})
                {
                    const auto *capability = capabilityOf(instance, p);
                    if (!capability)
                        continue;
                    const Run run{graph, line, eligible, positions, p, *capability, instance, usableLearned(*capability)};
                    try
                    {
                        const auto left = run.leaves();
                        if (!settle && capability->duration_formula)
                        {
                            std::map<std::string, double> start;
                            auto &stands = at[p.binding->role];
                            if (const auto where = stands.find(instance); where != stands.end())
                                start = positions.at(where->second);
                            const auto d = run.duration(start);
                            if (run.learned)
                                found.learned[path].insert(instance);
                            if (first)
                                scheduled->duration = d;
                            else if (d != scheduled->duration)
                                scheduled->durations[instance] = d;
                            // its first trip: from where the instance stands now, nearer or farther
                            if (stands.count(instance) && positions.count(instance) && !arrived[p.binding->role].count(instance))
                            {
                                if (const auto now = run.duration(positions.at(instance)); now != d)
                                    scheduled->first[instance] = now;
                            }
                        }
                        if (left)
                        {
                            if (!settle)
                                arrived[p.binding->role].insert(instance);
                            at[p.binding->role][instance] = *left;
                        }
                    }
                    catch (const std::exception &)
                    {
                        // no positions, or an Argument not found: the nominal Value stands
                    }
                    first = false;
                }
            }

        // Each use's span: from the leaf that takes the resource to the one that gives it back on the assumed path.
        for (const auto &use : graph.uses)
            for (const auto &free : use.frees)
                if (leaves.count(use.reserve) && leaves.count(free))
                    process.spans.push_back({use.role, use.reserve, free});
        // Where the graph says them itself, each Occupying's: to the Releasing of the same role that it reaches there.
        for (const auto &path : leaves)
        {
            const auto &occupying = graph.processes.at(path);
            if (occupying.capability != OCCUPYING || !occupying.binding || occupying.derived)
                continue;
            const auto after = reached(graph, {path}, [&](const graph::Edge &edge)
                                       { return leaves.count(edge.second) > 0; });
            for (const auto &other : after)
            {
                const auto &releasing = graph.processes.at(other);
                if (releasing.capability == RELEASING && releasing.binding && releasing.binding->role == occupying.binding->role)
                {
                    process.spans.push_back({occupying.binding->role, path, other});
                    break;
                }
            }
        }
        // What a unit starts with it takes together (openingClaims): each is held from the first one's start.
        const auto opening = openingClaims(graph);
        for (auto &span : process.spans)
            if (std::find(opening.begin(), opening.end(), span.first) != opening.end())
                for (const auto &path : opening)
                    if (path == span.first || reached(graph, {path}, [&](const graph::Edge &edge)
                                                      { return leaves.count(edge.second) > 0; }).count(span.first))
                    {
                        span.first = path;
                        break;
                    }
        found.processes.push_back(std::move(process));
        for (const auto &task : tasks)
            found.units.push_back({task, graph.aas, 0, std::nullopt, std::nullopt, {}, {}, {}});
        return found;
    }

    // ── Rescheduling (D67) ───────────────────────────────────────────────────

    namespace
    {
        std::string lastOf(const std::string &iri)
        {
            const auto cut = iri.find_last_of("/#");
            return cut == std::string::npos ? iri : iri.substr(cut + 1);
        }

        std::map<std::string, std::string> pathsByName(const graph::Graph &graph)
        {
            std::map<std::string, std::string> found;
            for (const auto &[path, process] : graph.processes)
                found[process.name] = path;
            return found;
        }

        /// The unit's nodes by leaf path, the last run of each (a node run again after a failure).
        std::map<std::string, const Ran *> lastRuns(const std::map<std::string, std::string> &paths, const Running &unit)
        {
            std::map<std::string, const Ran *> found;
            for (const auto &ran : unit.ran)
                if (const auto it = paths.find(compile::leafName(ran.node)); it != paths.end())
                    found[it->second] = &ran;
            return found;
        }

        bool done(const Ran &ran) { return ran.end && (ran.status == "succeeded" || ran.status == "skipped"); }
    }

    Outcomes outcomesOf(const graph::Graph &graph, const reading::Reading &reading, const Running &unit)
    {
        Outcomes found;
        // the call answers the Outcome's idShort, an edge names its meaning
        const auto means = [&](const std::string &capability, const std::string &id, const std::string &meaning)
        {
            for (const auto &c : reading.capabilities)
                if (c.meaning == capability)
                    for (const auto &t : c.end)
                        if (t.kind == reading::Term::Kind::OneOf)
                            for (const auto &o : t.outcomes)
                                if (o.id == id && o.meaning == meaning)
                                    return true;
            return false;
        };
        for (const auto &[path, ran] : lastRuns(pathsByName(graph), unit))
            if (done(*ran) && !ran->outcome.empty())
                for (const auto &edge : graph.edges)
                    if (edge.first == path && edge.outcome &&
                        means(graph.processes.at(path).capability, ran->outcome, *edge.outcome))
                        found[path] = *edge.outcome;
        return found;
    }

    std::map<std::string, std::string> held(const graph::Graph &graph, const std::vector<Running> &running)
    {
        std::map<std::string, std::string> found;
        const auto paths = pathsByName(graph);
        for (const auto &unit : running)
        {
            std::map<std::string, std::pair<schedule::Time, bool>> last; // instance -> the last time it was occupied or released
            for (const auto &[path, ran] : lastRuns(paths, unit))
            {
                const auto &p = graph.processes.at(path);
                if (!p.binding || ran->status != "succeeded" || !ran->end || (p.capability != OCCUPYING && p.capability != RELEASING))
                    continue;
                const auto instance = unit.assigned.find(p.binding->role);
                if (instance == unit.assigned.end())
                    continue;
                const auto it = last.find(instance->second);
                if (it == last.end() || *ran->end >= it->second.first)
                    last[instance->second] = {*ran->end, p.capability == OCCUPYING};
            }
            for (const auto &[instance, state] : last)
                if (state.second)
                    found[instance] = unit.task;
        }
        return found;
    }

    schedule::Problem remaining(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                                const std::map<std::string, std::vector<std::string>> &eligible,
                                const std::vector<Running> &running, const std::vector<std::string> &pending,
                                const Positions &positions, schedule::Time now)
    {
        schedule::Problem found;
        std::set<std::string> used, listed;
        for (const auto &unit : running)
            for (const auto &[_, instance] : unit.assigned)
                used.insert(instance);
        const auto merge = [&](const schedule::Problem &part)
        {
            for (auto instance : part.instances)
                if (listed.insert(instance.id).second)
                    found.instances.push_back(std::move(instance));
            for (const auto &[leaf, instances] : part.learned)
                found.learned[leaf].insert(instances.begin(), instances.end());
        };
        if (!pending.empty())
        {
            auto part = problem(graph, line, reading, eligible, pending, positions);
            for (auto &leaf : part.processes.front().leaves) // one a running unit has comes from where that unit leaves it
                for (const auto &instance : used)
                    leaf.first.erase(instance);
            merge(part);
            found.processes.push_back(part.processes.front());
            found.units = part.units;
        }
        const auto paths = pathsByName(graph);
        const auto on = held(graph, running);
        const auto claims = openingClaims(graph);
        for (const auto &unit : running)
        {
            std::map<std::string, std::vector<std::string>> own;
            for (const auto &[role, instance] : unit.assigned)
                own[role] = {instance};
            auto part = problem(graph, line, reading, own, {unit.task}, positions, outcomesOf(graph, reading, unit));
            merge(part);
            auto &process = part.processes.front();
            for (auto &leaf : process.leaves) // the unit's own first trip, where it is on the instance already
            {
                for (const auto &[instance, d] : leaf.first)
                    if (const auto it = on.find(instance); it != on.end() && it->second == unit.task)
                        leaf.durations[instance] = d;
                leaf.first.clear();
            }
            for (auto &span : process.spans) // what it has not taken yet it does not hold, whatever it started with
                for (const auto &path : claims)
                    if (graph.processes.at(path).binding->role == span.role)
                        span.first = path;
            process.name += "#" + unit.task;
            auto &scheduled = part.units.front();
            scheduled.process = process.name;
            scheduled.assigned = unit.assigned;
            const auto runs = lastRuns(paths, unit);
            for (const auto &leaf : process.leaves)
            {
                const bool occupying = leaf.capability == OCCUPYING;
                const auto it = runs.find(leaf.path);
                if (it == runs.end() || (it->second->end ? !done(*it->second) : occupying))
                {
                    // next there: its turn has passed, or it was admitted for it and has not come to it yet
                    const bool opening = std::find(claims.begin(), claims.end(), leaf.path) != claims.end();
                    if (occupying && leaf.role && unit.assigned.count(*leaf.role) && (it == runs.end() ? opening : !it->second->end) &&
                        (opening || unit.passing.count(unit.assigned.at(*leaf.role))))
                        scheduled.committed.push_back(leaf.path);
                    continue;
                }
                // the clocks are the trace's: never after now, never ending before it began
                const auto start = std::min(it->second->start, now);
                std::optional<schedule::Time> end;
                if (it->second->end)
                    end = std::max(start, std::min(*it->second->end, now));
                scheduled.progress.push_back({leaf.path, std::max<schedule::Time>(start, 0), end ? std::optional(std::max<schedule::Time>(*end, 0)) : end});
            }
            found.processes.push_back(std::move(process));
            found.units.push_back(std::move(scheduled));
        }
        found.now = now;
        return found;
    }

    std::string unassumed(const graph::Graph &graph, const reading::Reading &reading, const schedule::Schedule &schedule,
                          const std::vector<Running> &running, const std::set<std::string> &known)
    {
        for (const auto &unit : running)
        {
            auto it = schedule.assumed.find(graph.aas + "#" + unit.task);
            if (it == schedule.assumed.end())
                it = schedule.assumed.find(graph.aas);
            if (it == schedule.assumed.end())
                continue;
            const auto outcomes = outcomesOf(graph, reading, unit);
            for (const auto &[leaf, outcome] : it->second)
                if (const auto own = outcomes.find(leaf); own != outcomes.end() && own->second != outcome)
                    if (auto name = unit.task + " " + graph.processes.at(leaf).name + "=" + lastOf(own->second); !known.count(name))
                        return name;
        }
        return "";
    }

    std::string late(const graph::Graph &graph, const reading::Reading &reading, const schedule::Schedule &schedule,
                     const std::vector<Running> &running, schedule::Time now, const std::set<std::string> &known,
                     schedule::Time least)
    {
        const auto paths = pathsByName(graph);
        for (const auto &unit : running)
        {
            const auto runs = lastRuns(paths, unit);
            for (const auto &[path, ran] : runs)
            {
                const auto &p = graph.processes.at(path);
                // an Occupying waits for another unit: what that one runs is what is late
                if (ran->end || p.capability == OCCUPYING || known.count(unit.task + " " + p.name))
                    continue;
                const auto *planned = schedule.at(unit.task, path);
                if (!planned)
                    continue;
                // one that ends no earlier than another (an EndToEnd) waits for that one, and is as late as it was
                bool waits = false;
                schedule::Time behind = 0;
                for (const auto &edge : graph.edges)
                {
                    if (edge.second != path || edge.relation != graph::Relation::EndToEnd)
                        continue;
                    const auto *before = schedule.at(unit.task, edge.first);
                    if (!before)
                        continue; // on a branch not taken
                    const auto first = runs.find(edge.first);
                    if (first == runs.end() || !first->second->end)
                        waits = true;
                    else
                        behind = std::max(behind, *first->second->end - before->end);
                }
                if (waits)
                    continue;
                schedule::Time margin = planned->duration / 2;
                if (planned->instance)
                    if (const auto *c = compile::planned(reading, *planned->instance, p.capability, p.name))
                        if (const auto *l = usableLearned(*c); l && l->p95)
                            margin = std::llround(l->residual == "Ratio" && l->p50 > 0
                                                      ? planned->duration * (*l->p95 / l->p50 - 1)
                                                      : (*l->p95 - l->p50) * 1000.0);
                if (now > planned->end + behind + std::max(margin, least))
                    return unit.task + " " + p.name;
            }
        }
        return "";
    }

    std::vector<std::string> startOrder(const schedule::Schedule &schedule, std::vector<std::string> tasks)
    {
        std::map<std::string, std::pair<schedule::Time, schedule::Time>> starts; // the first, the sum
        for (const auto &p : schedule.planned)
        {
            const auto [at, fresh] = starts.try_emplace(p.task, p.start, 0);
            at->second.first = std::min(at->second.first, p.start);
            at->second.second += p.start;
        }
        const auto later = std::stable_partition(tasks.begin(), tasks.end(), [&](const std::string &t) { return starts.count(t) > 0; });
        std::stable_sort(tasks.begin(), later, [&](const std::string &a, const std::string &b)
                         { return starts.at(a) < starts.at(b); });
        return tasks;
    }

    std::vector<std::string> ahead(const std::vector<std::string> &pending, std::size_t window)
    {
        if (window == 0 || pending.size() <= window)
            return pending;
        return {pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(window)};
    }

    bool runsOut(const schedule::Schedule &schedule, const std::vector<std::string> &pending, std::size_t window)
    {
        const auto planned = static_cast<std::size_t>(std::count_if(
            pending.begin(), pending.end(), [&](const std::string &t) { return schedule.assignments.count(t) > 0; }));
        return planned < pending.size() && 2 * planned <= window;
    }

    std::vector<std::string> openingClaims(const graph::Graph &graph)
    {
        const auto leaves = assumedLeaves(graph);
        const auto before = graph.before();
        std::vector<std::string> found;
        const auto listed = [&](const std::string &path) { return std::find(found.begin(), found.end(), path) != found.end(); };
        for (bool more = true; more;)
        {
            more = false;
            for (const auto &path : leaves)
            {
                const auto &p = graph.processes.at(path);
                if (p.capability != OCCUPYING || !p.binding || listed(path))
                    continue;
                const auto it = before.find(path);
                if (it != before.end() && !std::all_of(it->second.begin(), it->second.end(), listed))
                    continue;
                found.push_back(path);
                more = true;
            }
        }
        return found;
    }

    std::map<std::string, std::string> taken(const graph::Graph &graph, const std::vector<Running> &running)
    {
        auto found = held(graph, running);
        for (const auto &unit : running)
            for (const auto &instance : unit.passing)
                found.emplace(instance, unit.task);
        return found;
    }

    bool mayStart(const graph::Graph &graph, const schedule::Schedule &schedule,
                  const std::map<std::string, std::deque<std::string>> &order,
                  const std::map<std::string, std::string> &held, const std::string &task)
    {
        const auto assigned = schedule.assignments.find(task);
        if (assigned == schedule.assignments.end())
            return true;
        for (const auto &path : openingClaims(graph))
        {
            const auto &p = graph.processes.at(path);
            const auto instance = assigned->second.find(p.binding->role);
            if (instance == assigned->second.end())
                continue;
            if (held.count(instance->second))
                return false;
            const auto queue = order.find(instance->second);
            if (queue != order.end() && std::find(queue->second.begin(), queue->second.end(), task) != queue->second.end() &&
                queue->second.front() != task)
                return false;
        }
        return true;
    }

    std::optional<std::string> sooner(const schedule::Process &now, const schedule::Schedule &schedule,
                                      const std::map<std::string, std::deque<std::string>> &order,
                                      const std::map<std::string, std::vector<std::string>> &eligible,
                                      const std::vector<std::string> &pending,
                                      const std::map<std::string, std::string> &held, const std::string &task,
                                      const std::string &role)
    {
        const auto in = [](const std::vector<std::string> &all, const std::string &one)
        { return std::find(all.begin(), all.end(), one) != all.end(); };
        const auto assigned = schedule.assignments.find(task);
        if (assigned == schedule.assignments.end() || !assigned->second.count(role))
            return std::nullopt;
        const auto given = assigned->second.at(role);

        // Free, and no unit under way has a turn there still.
        const auto open = [&](const std::string &instance)
        {
            const auto queue = order.find(instance);
            return !held.count(instance) &&
                   (queue == order.end() || std::all_of(queue->second.begin(), queue->second.end(),
                                                        [&](const std::string &t) { return in(pending, t); }));
        };
        // Each pending unit's roles on either may be filled by the other.
        const auto exchangeable = [&](const std::string &other)
        {
            for (const auto &t : pending)
                if (const auto roles = schedule.assignments.find(t); roles != schedule.assignments.end())
                    for (const auto &[name, instance] : roles->second)
                        if (instance == given || instance == other)
                        {
                            const auto may = eligible.find(name);
                            if (may == eligible.end() || !in(may->second, given) || !in(may->second, other))
                                return false;
                        }
            return true;
        };
        const auto duration = [](const schedule::Leaf &leaf, const std::string &instance)
        {
            const auto own = leaf.durations.find(instance);
            return own == leaf.durations.end() ? leaf.duration : own->second;
        };
        const auto alike = [&](const std::string &other)
        {
            return std::all_of(now.leaves.begin(), now.leaves.end(), [&](const schedule::Leaf &leaf)
                               { return leaf.role != role || duration(leaf, given) == duration(leaf, other); });
        };
        const auto takes = [&](const std::string &instance)
        {
            schedule::Time sum = 0;
            for (const auto &leaf : now.leaves)
                if (leaf.role == role)
                {
                    const auto first = leaf.first.find(instance);
                    sum += first == leaf.first.end() ? duration(leaf, instance) : first->second;
                }
            return sum;
        };

        const auto may = eligible.find(role);
        if (may == eligible.end() || !in(may->second, given) || !open(given))
            return std::nullopt;
        std::optional<std::string> best;
        auto least = takes(given);
        for (const auto &other : may->second)
            if (other != given && open(other) && takes(other) < least && alike(other) && exchangeable(other))
            {
                best = other;
                least = takes(other);
            }
        return best;
    }

    std::vector<std::string> exchange(schedule::Schedule &schedule, const std::vector<std::string> &pending,
                                      const std::string &a, const std::string &b)
    {
        const auto other = [&](const std::string &instance) { return instance == a ? b : instance == b ? a : instance; };
        const auto waits = [&](const std::string &task)
        { return std::find(pending.begin(), pending.end(), task) != pending.end(); };
        std::vector<std::string> changed;
        for (const auto &task : pending)
            if (const auto roles = schedule.assignments.find(task); roles != schedule.assignments.end())
            {
                bool any = false;
                for (auto &[_, instance] : roles->second)
                    if (const auto next = other(instance); next != instance)
                    {
                        instance = next;
                        any = true;
                    }
                if (any)
                    changed.push_back(task);
            }
        for (auto &planned : schedule.planned)
            if (planned.instance && waits(planned.task))
                planned.instance = other(*planned.instance);
        std::vector<schedule::Held> moved[2];
        const std::string *of[2] = {&a, &b};
        for (int i : {0, 1})
            if (const auto held = schedule.order.find(*of[i]); held != schedule.order.end())
            {
                auto &all = held->second;
                const auto from = std::stable_partition(all.begin(), all.end(), [&](const auto &h) { return !waits(h.task); });
                moved[i].assign(from, all.end());
                all.erase(from, all.end());
            }
        for (int i : {0, 1})
            if (!moved[1 - i].empty())
            {
                auto &all = schedule.order[*of[i]];
                all.insert(all.end(), moved[1 - i].begin(), moved[1 - i].end());
            }
        return changed;
    }

    std::vector<std::string> nextUp(const graph::Graph &graph, const schedule::Schedule &schedule,
                                    const std::map<std::string, std::deque<std::string>> &order,
                                    const std::map<std::string, std::string> &held,
                                    const std::map<std::string, std::vector<std::string>> &eligible,
                                    const std::vector<std::string> &pending)
    {
        const auto claims = openingClaims(graph);
        const auto kept = [&](const std::string &task)
        {
            const auto assigned = schedule.assignments.find(task);
            if (assigned == schedule.assignments.end())
                return false;
            for (const auto &[role, instance] : assigned->second)
                if (const auto it = eligible.find(role);
                    it != eligible.end() && std::find(it->second.begin(), it->second.end(), instance) == it->second.end())
                    return false;
            for (const auto &path : claims)
            {
                const auto &role = graph.processes.at(path).binding->role;
                const auto instance = assigned->second.find(role);
                if (instance == assigned->second.end())
                    return false;
                const auto queue = order.find(instance->second);
                if (queue == order.end() || queue->second.empty() || queue->second.front() != task)
                    return false;
                const auto others = eligible.find(role);
                if (held.count(instance->second) && (others == eligible.end() || others->second.size() > 1))
                    return false;
            }
            return true;
        };
        std::vector<std::string> found;
        for (const auto &task : pending)
        {
            if (!kept(task))
                break; // they are admitted in this order
            found.push_back(task);
        }
        return found;
    }

    void keep(schedule::Problem &problem, const graph::Graph &graph, const schedule::Schedule &schedule,
              const std::vector<std::string> &tasks)
    {
        for (auto &unit : problem.units)
            if (std::find(tasks.begin(), tasks.end(), unit.task) != tasks.end())
            {
                unit.assigned = schedule.assignments.at(unit.task);
                unit.committed = openingClaims(graph);
            }
    }

    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule)
    {
        return turns(schedule, schedule::Problem{});
    }

    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule, const schedule::Problem &problem)
    {
        std::set<std::tuple<std::string, std::string, schedule::Time>> over; // task, role, start of its spans begun
        for (const auto &unit : problem.units)
            for (const auto &process : problem.processes)
                if (process.name == unit.process)
                    for (const auto &span : process.spans)
                        for (const auto &ran : unit.progress)
                            if (ran.leaf == span.first)
                                over.insert({unit.task, span.role, ran.start});
        std::map<std::string, std::deque<std::string>> found;
        for (const auto &[instance, held] : schedule.order)
            for (const auto &h : held)
                if (!over.count({h.task, h.role, h.start}))
                    found[instance].push_back(h.task); // each of its uses has a turn of its own
        return found;
    }

    namespace
    {
        long long nanosOf(trace::Clock::time_point t)
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        }

        std::string shortName(const std::string &iri)
        {
            const auto cut = iri.find_last_of("/#");
            return cut == std::string::npos ? iri : iri.substr(cut + 1);
        }
    }

    std::string record(const trace::Tracer &tracer, const graph::Graph &graph, const schedule::Problem &problem,
                       const schedule::Schedule &schedule, trace::Clock::time_point solved,
                       trace::Clock::time_point origin, const std::string &trigger, std::size_t later)
    {
        if (!tracer.enabled())
            return "";
        const auto nodeOf = [&](const std::string &path) -> const graph::Process *
        {
            const auto it = graph.processes.find(path);
            return it == graph.processes.end() ? nullptr : &it->second;
        };
        const auto name = [&](const std::string &path)
        {
            const auto *p = nodeOf(path);
            return p ? p->name : path.substr(path.rfind('/') + 1);
        };
        // What the solve assumed: the instances, each leaf's durations, the outcomes taken at the guarded edges.
        nlohmann::json inputs{{"instances", nlohmann::json::array()}, {"leaves", nlohmann::json::array()},
                              {"assumed", nlohmann::json::array()}, {"time_limit_s", problem.time_limit}};
        if (problem.wip)
            inputs["wip"] = *problem.wip;
        for (const auto &instance : problem.instances)
            inputs["instances"].push_back({{"id", instance.id}, {"type", instance.type}, {"available_ms", instance.available}});
        if (problem.now > 0)
            inputs["now_ms"] = problem.now;
        if (later > 0)
            inputs["later"] = later;
        if (!problem.processes.empty())
        {
            const auto &process = problem.processes.front();
            for (const auto &leaf : process.leaves)
            {
                nlohmann::json item{{"node", name(leaf.path)}, {"capability", shortName(leaf.capability)},
                                    {"duration_ms", leaf.duration}};
                if (leaf.role)
                    item["role"] = *leaf.role;
                if (!leaf.durations.empty())
                    item["durations_ms"] = leaf.durations;
                if (!leaf.first.empty())
                    item["first_ms"] = leaf.first;
                if (const auto it = problem.learned.find(leaf.path); it != problem.learned.end())
                    item["learned"] = it->second; // the instances whose duration was learned, not authored (D65)
                inputs["leaves"].push_back(std::move(item));
            }
            for (const auto &[leaf, outcome] : process.assumed)
                inputs["assumed"].push_back({{"node", name(leaf)}, {"outcome", shortName(outcome)}});
        }
        const auto solve_ms = static_cast<long long>(schedule.solve_time * 1000.0);
        const auto started = solved - std::chrono::milliseconds(solve_ms);
        const auto id = bt_utils::generateUuid();
        std::map<std::string, trace::Field> fields{
            {"span_id", id},
            {"status", schedule.status},
            {"duration_ms", static_cast<double>(solve_ms)},
            {"end_ns", nanosOf(solved)},
            {"origin_ns", nanosOf(origin)},
            {"units", static_cast<long long>(problem.units.size())},
            {"instances", static_cast<long long>(problem.instances.size())},
            {"inputs", inputs.dump()}};
        if (schedule.objective)
            fields["objective"] = static_cast<long long>(*schedule.objective);
        if (schedule.makespan)
            fields["makespan_ms"] = static_cast<long long>(*schedule.makespan);
        if (schedule.n)
            fields["n"] = static_cast<long long>(*schedule.n);
        if (!schedule.conflicts.empty())
            fields["conflicts"] = nlohmann::json(schedule.conflicts).dump();
        tracer.write({"exec_solve", {{"trigger", trigger}}, std::move(fields), started});

        for (const auto &planned : schedule.planned)
        {
            if (planned.reason == "ran" || planned.reason == "running")
                continue;
            const auto *p = nodeOf(planned.leaf);
            std::map<std::string, std::string> tags{{"task", planned.task}, {"node", name(planned.leaf)}};
            if (p)
            {
                tags["capability"] = shortName(p->capability);
                if (p->binding)
                    tags["role"] = p->binding->role;
            }
            if (planned.instance)
                tags["resource"] = *planned.instance;
            const auto at = origin + std::chrono::milliseconds(planned.start);
            tracer.write({"exec_planned", std::move(tags),
                          {{"span_id", bt_utils::generateUuid()},
                           {"parent_id", id},
                           {"status", std::string("planned")},
                           {"start_ms", static_cast<long long>(planned.start)},
                           {"end_ns", nanosOf(origin + std::chrono::milliseconds(planned.end))},
                           {"duration_ms", static_cast<double>(planned.end - planned.start)},
                           {"assumed_ms", static_cast<long long>(planned.duration)},
                           {"reason", planned.reason},
                           {"path", planned.leaf},
                           {"solve_ns", nanosOf(solved)}},
                          at});
        }
        return id;
    }
}
