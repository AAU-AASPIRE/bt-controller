#include "exec/scheduling.h"

#include "exec/call.h"
#include "utils.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <set>
#include <stdexcept>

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

        const std::string LOCATION = std::string(reading::LAB) + "Location";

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

            /// Where the leaf leaves the instance: the place its End effect `Location := <subject>` names, on the instance.
            std::optional<std::string> leaves() const
            {
                for (const auto &term : capability.end)
                    if (term.kind == reading::Term::Kind::Effect && term.property == LOCATION && term.op == "assign" &&
                        term.operand.kind == reading::Operand::Kind::Subject && subject(term.subject) == instance)
                        return subject(term.operand.index);
                return std::nullopt;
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

    std::vector<std::pair<std::string, std::string>> assumedOutcomes(const graph::Graph &graph)
    {
        std::map<std::string, std::set<std::string>> outcomes; // leaf -> the outcomes its edges are guarded by
        for (const auto &edge : graph.edges)
            if (edge.outcome)
                outcomes[edge.first].insert(*edge.outcome);
        std::vector<std::pair<std::string, std::string>> found;
        for (const auto &[leaf, options] : outcomes)
        {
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

    std::set<std::string> assumedLeaves(const graph::Graph &graph)
    {
        const auto assumed = assumedOutcomes(graph);
        const std::map<std::string, std::string> outcome_of(assumed.begin(), assumed.end());
        std::set<std::string> start;
        const auto before = graph.before();
        for (const auto &[path, _] : graph.processes)
            if (auto it = before.find(path); it == before.end() || it->second.empty())
                start.insert(path);
        return reached(graph, start, [&](const graph::Edge &edge)
                       {
                           if (edge.condition)
                               return false;
                           if (!edge.outcome)
                               return true;
                           auto it = outcome_of.find(edge.first);
                           return it != outcome_of.end() && it->second == *edge.outcome; });
    }

    schedule::Problem problem(const graph::Graph &graph, const reading::Environment &line, const reading::Reading &reading,
                              const std::map<std::string, std::vector<std::string>> &eligible,
                              const std::vector<std::string> &tasks, const Positions &positions)
    {
        schedule::Problem found;
        schedule::Process process;
        process.name = graph.aas;
        process.assumed = assumedOutcomes(graph);
        const auto leaves = assumedLeaves(graph);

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
        const auto duration = [&](const std::string &instance, const std::string &meaning, bool &learned) -> std::optional<schedule::Time>
        {
            learned = false;
            for (const auto &c : reading.capabilities)
                if (c.aas == instance && c.meaning == meaning)
                {
                    if (const auto *l = usableLearned(c); l && !c.duration_formula)
                    {
                        learned = true;
                        return static_cast<schedule::Time>(std::llround(l->p50 * 1000.0));
                    }
                    if (c.duration)
                        return static_cast<schedule::Time>(std::llround(*c.duration * 1000.0));
                }
            return std::nullopt;
        };
        for (const auto &path : leaves)
        {
            const auto &p = graph.processes.at(path);
            schedule::Leaf leaf{path, std::nullopt, DEFAULT_DURATION, {}, p.capability};
            if (p.binding)
            {
                leaf.role = p.binding->role;
                const auto it = eligible.find(p.binding->role);
                bool first = true;
                for (const auto &instance : it != eligible.end() ? it->second : std::vector<std::string>{})
                {
                    bool learned = false;
                    const auto d = duration(instance, p.capability, learned).value_or(DEFAULT_DURATION);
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
                process.precedes.push_back({edge.first, edge.second, 0, std::nullopt});

        // Formula Durations (D60): walked in order, each role's instance where the leaf before it left it.
        const auto capabilityOf = [&](const std::string &instance, const std::string &meaning) -> const reading::Capability *
        {
            for (const auto &c : reading.capabilities)
                if (c.aas == instance && c.meaning == meaning)
                    return &c;
            return nullptr;
        };
        const auto order = ordered(leaves, process.precedes);
        std::map<std::string, std::map<std::string, std::string>> at; // role -> instance -> the place it stands at
        std::map<std::string, std::set<std::string>> arrived;         // role -> the instances a leaf has moved already
        for (const bool settle : {true, false}) // first where the path leaves each instance, then the durations
            for (const auto &path : order)
            {
                const auto &p = graph.processes.at(path);
                if (!p.binding)
                    continue;
                const auto it = eligible.find(p.binding->role);
                auto scheduled = std::find_if(process.leaves.begin(), process.leaves.end(),
                                              [&](const schedule::Leaf &l) { return l.path == path; });
                bool first = true;
                for (const auto &instance : it != eligible.end() ? it->second : std::vector<std::string>{})
                {
                    const auto *capability = capabilityOf(instance, p.capability);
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
                            // its first trip: from where the instance stands now, the rest of the way
                            if (stands.count(instance) && positions.count(instance) && !arrived[p.binding->role].count(instance))
                            {
                                const auto now = run.duration(positions.at(instance));
                                for (auto &listed : found.instances)
                                    if (listed.id == instance)
                                        listed.available = std::max<schedule::Time>(listed.available, now - d);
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

        // Each Occupying's span: to the Releasing of the same role that it reaches on the assumed path.
        for (const auto &path : leaves)
        {
            const auto &occupying = graph.processes.at(path);
            if (occupying.capability != OCCUPYING || !occupying.binding)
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
        found.processes.push_back(std::move(process));
        for (const auto &task : tasks)
            found.units.push_back({task, graph.aas, 0, std::nullopt, std::nullopt, {}, {}, {}});
        return found;
    }

    std::map<std::string, std::deque<std::string>> turns(const schedule::Schedule &schedule)
    {
        std::map<std::string, std::deque<std::string>> found;
        for (const auto &[instance, held] : schedule.order)
            for (const auto &h : held)
                if (found[instance].empty() || found[instance].back() != h.task)
                    found[instance].push_back(h.task);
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
                       trace::Clock::time_point origin, const std::string &trigger)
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
        for (const auto &process : problem.processes)
        {
            for (const auto &leaf : process.leaves)
            {
                nlohmann::json item{{"node", name(leaf.path)}, {"capability", shortName(leaf.capability)},
                                    {"duration_ms", leaf.duration}};
                if (leaf.role)
                    item["role"] = *leaf.role;
                if (!leaf.durations.empty())
                    item["durations_ms"] = leaf.durations;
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
