#include "exec/graph.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <stdexcept>

namespace exec::graph
{
    namespace
    {
        const std::string STRUCTURE = "https://smartproductionlab.aau.dk/ProcessStructure";
        const std::string PROCESSES = STRUCTURE + "/Processes/1/0", PROCESS = STRUCTURE + "/Process/1/0";
        const std::string PRECEDES_SET = STRUCTURE + "/PrecedesSet/1/0", PRECEDES = STRUCTURE + "/Precedes/1/0";
        const std::string OUTCOME = STRUCTURE + "/Precedes/Outcome/1/0", CONDITION = STRUCTURE + "/Precedes/Condition/1/0",
                          RELATION = STRUCTURE + "/Precedes/Relation/1/0";
        const std::string GUARDS = STRUCTURE + "/Guards/1/0", GUARD = STRUCTURE + "/Guard/1/0";
        const std::string REFINES = STRUCTURE + "/Refines/1/0", JOIN = STRUCTURE + "/Process/Join/1/0";
        constexpr std::size_t JOIN_RUNS = 4096; // combinations of outcomes a Join is judged by (section 17.8)
        const std::string ROLES = STRUCTURE + "/Roles/1/0", ROLE = STRUCTURE + "/Role/1/0";
        const std::string ROLE_TYPE = STRUCTURE + "/Role/Type/1/0", ROLE_ONLY = STRUCTURE + "/Role/Only/1/0",
                          ROLE_DISTINCT = STRUCTURE + "/Role/DistinctFrom/1/0";
        const std::string BINDING = STRUCTURE + "/Binding/1/0";
        const std::string BINDING_RESOURCE = STRUCTURE + "/Binding/Resource/1/0",
                          BINDING_SUBJECTS = STRUCTURE + "/Binding/Subjects/1/0",
                          BINDING_SUBJECT = STRUCTURE + "/Binding/Subject/1/0",
                          BINDING_INPUTS = STRUCTURE + "/Binding/Inputs/1/0",
                          BINDING_INPUT = STRUCTURE + "/Binding/Input/1/0";
        const std::string SUBJECT_ROLE = STRUCTURE + "/Binding/Subject/Role/1/0",
                          SUBJECT_PATH = STRUCTURE + "/Binding/Subject/Path/1/0";
        const std::string INPUT_NAME = STRUCTURE + "/Binding/Input/Name/1/0",
                          INPUT_VARIABLE = STRUCTURE + "/Binding/Input/Variable/1/0",
                          INPUT_VALUE = STRUCTURE + "/Binding/Input/Value/1/0",
                          INPUT_SOURCE = STRUCTURE + "/Binding/Input/SourceElement/1/0";

        const nlohmann::json EMPTY = nlohmann::json::array();

        std::string sid(const nlohmann::json &element)
        {
            if (!element.is_object() || !element.contains("semanticId"))
                return "";
            const auto &keys = element["semanticId"].value("keys", EMPTY);
            return keys.empty() ? "" : keys[0].value("value", "");
        }

        std::string supplemental(const nlohmann::json &element)
        {
            for (const auto &ref : element.value("supplementalSemanticIds", EMPTY))
                for (const auto &key : ref.value("keys", EMPTY))
                    return key.value("value", "");
            return "";
        }

        std::string idShort(const nlohmann::json &element) { return element.value("idShort", ""); }

        /// A collection's or list's children; an annotated relationship's annotations.
        const nlohmann::json &statements(const nlohmann::json &element)
        {
            if (!element.is_object())
                return EMPTY;
            if (element.value("modelType", "") == "AnnotatedRelationshipElement")
                return element.contains("annotations") ? element["annotations"] : EMPTY;
            if (element.contains("value") && element["value"].is_array())
                return element["value"];
            if (element.contains("submodelElements") && element["submodelElements"].is_array())
                return element["submodelElements"];
            return EMPTY;
        }

        const nlohmann::json *one(const nlohmann::json &element, const std::string &semantic_id)
        {
            for (const auto &child : statements(element))
                if (sid(child) == semantic_id)
                    return &child;
            return nullptr;
        }

        std::vector<const nlohmann::json *> all(const nlohmann::json &element, const std::string &semantic_id)
        {
            std::vector<const nlohmann::json *> found;
            for (const auto &child : statements(element))
                if (sid(child) == semantic_id)
                    found.push_back(&child);
            return found;
        }

        const nlohmann::json &keys(const nlohmann::json *reference)
        {
            if (reference == nullptr || !reference->is_object())
                return EMPTY;
            return reference->contains("keys") ? (*reference)["keys"] : EMPTY;
        }

        const nlohmann::json *valueOf(const nlohmann::json *element)
        {
            return element != nullptr && element->contains("value") ? &(*element)["value"] : nullptr;
        }

        std::string text(const nlohmann::json *element)
        {
            const auto *value = valueOf(element);
            if (value == nullptr || value->is_null())
                return "";
            return value->is_string() ? value->get<std::string>() : value->dump();
        }

        /// The structure an element's references are read in: its submodel's id and its idShort.
        struct At
        {
            std::string submodel, structure;
        };

        /// The idShort of the element of `collection` of the structure `at` a model reference names; none where it names
        /// anything else, another structure's element too.
        std::optional<std::string> inCollection(const nlohmann::json *reference, const At &at, const std::string &collection)
        {
            if (reference == nullptr || !reference->is_object() || reference->value("type", "") != "ModelReference")
                return std::nullopt;
            const auto &k = keys(reference);
            if (k.size() != 4 || k[0].value("value", "") != at.submodel || k[1].value("value", "") != at.structure ||
                k[2].value("value", "") != collection)
                return std::nullopt;
            return k[3].value("value", "");
        }

        std::optional<std::string> shell(const nlohmann::json *reference)
        {
            const auto &k = keys(reference);
            if (k.size() == 1 && k[0].value("type", "") == "AssetAdministrationShell")
                return k[0].value("value", "");
            return std::nullopt;
        }

        bool cyclic(const std::map<std::string, std::set<std::string>> &order)
        {
            std::map<std::string, int> state;
            std::function<bool(const std::string &)> visit = [&](const std::string &n) -> bool
            {
                state[n] = 1;
                if (auto it = order.find(n); it != order.end())
                    for (const auto &m : it->second)
                    {
                        auto s = state.find(m);
                        if ((s != state.end() && s->second == 1) || (s == state.end() && visit(m)))
                            return true;
                    }
                state[n] = 2;
                return false;
            };
            for (const auto &[n, _] : order)
                if (!state.count(n) && visit(n))
                    return true;
            return false;
        }
    }

    namespace
    {
        /// Whether the process at `path` has to state a Join and does not (section 17.8, as modplan's _join_missing): what is
        /// decided before it can make the edges into it true in more than one way, neither always all nor always one.
        bool joinMissing(const Graph &graph, const std::string &path)
        {
            std::map<std::string, std::vector<const Edge *>> into;
            for (const auto &edge : graph.edges)
                if (edge.decides())
                    into[edge.second].push_back(&edge);
            if (graph.processes.at(path).join || into[path].size() < 2)
                return false;
            Graph part; // the processes before it, and it
            std::vector<std::string> open{path};
            while (!open.empty())
            {
                const auto at = open.back();
                open.pop_back();
                if (!part.processes.emplace(at, graph.processes.at(at)).second)
                    continue;
                for (const auto *edge : into[at])
                {
                    part.edges.push_back(*edge);
                    open.push_back(edge->first);
                }
            }
            // what is decided: (process, "") its outcome, "" being one no guard names; (process, guard) whether it holds
            std::map<std::pair<std::string, std::string>, std::vector<std::string>> options;
            for (const auto &edge : part.edges)
                if (edge.outcome)
                {
                    auto &named = options.try_emplace({edge.first, ""}, std::vector<std::string>{""}).first->second;
                    if (std::find(named.begin(), named.end(), *edge.outcome) == named.end())
                        named.push_back(*edge.outcome);
                }
                else if (edge.condition)
                    options[{edge.first, *edge.condition}] = {"holds", ""};
            std::size_t runs = 1;
            for (const auto &[_, values] : options)
                if ((runs *= values.size()) > JOIN_RUNS)
                    return true;
            std::set<std::size_t> counts;
            for (std::size_t run = 0; run < runs; ++run)
            {
                std::map<std::pair<std::string, std::string>, std::string> decided;
                auto rest = run;
                for (const auto &[what, values] : options)
                {
                    decided[what] = values[rest % values.size()];
                    rest /= values.size();
                }
                const auto holds = [&](const Edge &edge)
                {
                    if (edge.outcome)
                        return decided.at({edge.first, ""}) == *edge.outcome;
                    return !edge.condition || !decided.at({edge.first, *edge.condition}).empty();
                };
                const auto ran = part.runs(holds);
                if (const auto n = std::count_if(into[path].begin(), into[path].end(),
                                                 [&](const Edge *edge) { return ran.at(edge->first) && holds(*edge); }))
                    counts.insert(static_cast<std::size_t>(n));
            }
            return counts.size() > 1 || (counts.size() == 1 && *counts.begin() != 1 && *counts.begin() != into[path].size());
        }
    }

    std::string elementIdentity(const std::string &submodel_id, const std::vector<std::string> &parts)
    {
        std::string path;
        for (const auto &part : parts)
        {
            const bool index = !part.empty() && std::all_of(part.begin(), part.end(),
                                                            [](unsigned char c) { return std::isdigit(c); });
            path += index ? "[" + part + "]" : (path.empty() ? part : "." + part);
        }
        return path.empty() ? submodel_id : submodel_id + "#" + path;
    }

    std::map<std::string, std::set<std::string>> Graph::after() const
    {
        std::map<std::string, std::set<std::string>> found;
        for (const auto &e : edges)
            found[e.first].insert(e.second);
        return found;
    }

    std::map<std::string, std::set<std::string>> Graph::before() const
    {
        std::map<std::string, std::set<std::string>> found;
        for (const auto &e : edges)
            found[e.second].insert(e.first);
        return found;
    }

    std::map<std::string, bool> Graph::runs(const std::function<bool(const Edge &)> &holds) const
    {
        std::map<std::string, std::vector<const Edge *>> into;
        for (const auto &e : edges)
            if (e.decides())
                into[e.second].push_back(&e);
        std::map<std::string, bool> found;
        const std::function<bool(const std::string &)> run = [&](const std::string &path) -> bool
        {
            if (const auto it = found.find(path); it != found.end())
                return it->second;
            found[path] = false; // a cycle (graph.cycle) decides nothing
            const auto process = processes.find(path);
            if (process == processes.end())
                return false;
            const auto &incoming = into[path];
            const auto edge = [&](const Edge *e) { return run(e->first) && (!e->guarded() || holds(*e)); };
            return found[path] = incoming.empty() || (process->second.needsAll()
                                                          ? std::all_of(incoming.begin(), incoming.end(), edge)
                                                          : std::any_of(incoming.begin(), incoming.end(), edge));
        };
        for (const auto &[path, _] : processes)
            run(path);
        return found;
    }

    bool Graph::kept(const std::string &role) const
    {
        return std::any_of(uses.begin(), uses.end(), [&](const auto &use) { return use.kept && use.role == role; });
    }

    bool Graph::startsBefore(const std::string &first, const std::string &second) const
    {
        using Event = std::pair<std::string, bool>; // a process, and whether it is its end
        std::map<Event, std::set<Event>> next;
        for (const auto &[path, _] : processes)
            next[{path, false}].insert({path, true});
        for (const auto &e : edges)
            next[{e.first, e.relation != Relation::StartToStart}].insert({e.second, e.relation == Relation::EndToEnd});
        std::set<Event> seen;
        std::vector<Event> open{{first, false}};
        while (!open.empty())
        {
            const auto at = open.back();
            open.pop_back();
            for (const auto &event : next[at])
            {
                if (event == Event{second, false})
                    return true;
                if (seen.insert(event).second)
                    open.push_back(event);
            }
        }
        return false;
    }

    bool holdsGraphs(const nlohmann::json &submodel)
    {
        const auto id = sid(submodel);
        return id == PROCESS_STRUCTURES || id.rfind(STRUCTURE + "/", 0) == 0;
    }

    Graph readGraph(const nlohmann::json &submodel, const std::string &aas)
    {
        if (sid(submodel) != PROCESS_STRUCTURES)
            throw std::invalid_argument(aas + ": " + idShort(submodel) + " is no ProcessStructures 1.0 (" + sid(submodel) +
                                        "); a Process AAS of an older form is planned anew");
        const auto structures = all(submodel, PROCESS_STRUCTURE);
        if (structures.size() != 1)
            throw std::invalid_argument(aas + ": " + idShort(submodel) + " holds " + std::to_string(structures.size()) +
                                        " process structures; one is taken, choosing among several is not built (D77)");
        const auto &structure = *structures.front();
        Graph graph;
        graph.aas = aas;
        graph.submodel = submodel.value("id", "");
        graph.name = idShort(submodel) + "/" + idShort(structure);
        const At id{graph.submodel, idShort(structure)};
        const auto &name = graph.name;
        const auto report = [&](const std::string &code, const std::string &path)
        { graph.findings.push_back(code + " " + path); };

        const nlohmann::json *processes = nullptr, *precedes = nullptr, *guards = nullptr, *roles = nullptr;
        for (const auto &e : statements(structure))
        {
            const auto s = sid(e);
            if (s == PROCESSES && !processes)
                processes = &e;
            else if (s == PRECEDES_SET && !precedes)
                precedes = &e;
            else if (s == GUARDS && !guards)
                guards = &e;
            else if (s == ROLES && !roles)
                roles = &e;
        }

        if (roles)
            for (const auto &role : statements(*roles))
            {
                if (sid(role) != ROLE)
                    continue;
                Role found{idShort(role), shell(valueOf(one(role, ROLE_TYPE))), {}, {}};
                if (const auto *only = one(role, ROLE_ONLY))
                    for (const auto &item : statements(*only))
                        if (auto s = shell(valueOf(&item)))
                            found.only.push_back(*s);
                if (const auto *distinct = one(role, ROLE_DISTINCT))
                    for (const auto &item : statements(*distinct))
                        if (auto r = inCollection(valueOf(&item), id, "Roles"))
                            found.distinct_from.push_back(*r);
                std::sort(found.distinct_from.begin(), found.distinct_from.end());
                graph.roles[found.name] = std::move(found);
            }

        if (processes)
            for (const auto *element : all(*processes, PROCESS))
            {
                Process process;
                process.name = idShort(*element);
                process.path = name + "/Processes/" + process.name;
                for (const auto &container : statements(*element))
                    if (container.value("modelType", "") == "SubmodelElementCollection")
                        for (const auto &x : statements(container))
                            if (x.value("modelType", "") == "Capability")
                            {
                                process.capability = supplemental(x);
                                break;
                            }
                if (const auto *refines = one(*element, REFINES); refines && !keys(valueOf(refines)).empty())
                {
                    const auto &k = keys(valueOf(refines));
                    if (k[0].value("type", "") == "AssetAdministrationShell")
                        process.refines = k[0].value("value", "");
                    else
                    {
                        std::vector<std::string> parts;
                        for (size_t i = 1; i < k.size(); ++i)
                            parts.push_back(k[i].value("value", ""));
                        process.refines = elementIdentity(k[0].value("value", ""), parts);
                    }
                }
                if (const auto *join = one(*element, JOIN))
                    process.join = text(join);
                if (const auto *binding = one(*element, BINDING))
                {
                    Binding b;
                    b.role = inCollection(valueOf(one(*binding, BINDING_RESOURCE)), id, "Roles").value_or("");
                    if (const auto *subjects = one(*binding, BINDING_SUBJECTS))
                        for (const auto &item : statements(*subjects))
                        {
                            const auto n = idShort(item);
                            if (sid(item) != BINDING_SUBJECT || n.rfind("Subject_", 0) != 0 || n.size() == 8 ||
                                !std::all_of(n.begin() + 8, n.end(), [](unsigned char c) { return std::isdigit(c); }))
                                continue;
                            BoundSubject subject{inCollection(valueOf(one(item, SUBJECT_ROLE)), id, "Roles").value_or(""),
                                                 std::nullopt};
                            if (const auto p = text(one(item, SUBJECT_PATH)); !p.empty())
                                subject.path = p;
                            b.subjects[std::stoi(n.substr(8))] = subject;
                        }
                    if (const auto *inputs = one(*binding, BINDING_INPUTS))
                        for (const auto &item : statements(*inputs))
                        {
                            if (sid(item) != BINDING_INPUT)
                                continue;
                            Input input{text(one(item, INPUT_NAME)), text(one(item, INPUT_VARIABLE)), std::nullopt, {}};
                            if (const auto *value = one(item, INPUT_VALUE))
                                input.value = text(value);
                            for (const auto &k : keys(valueOf(one(item, INPUT_SOURCE))))
                                input.source.emplace_back(k.value("type", ""), k.value("value", ""));
                            b.inputs.push_back(std::move(input));
                        }
                    process.binding = std::move(b);
                }
                graph.processes[process.path] = std::move(process);
            }

        if (guards)
            for (const auto *g : all(*guards, GUARD))
                graph.guards.insert(name + "/Guards/" + idShort(*g));

        std::vector<const nlohmann::json *> edges = precedes ? all(*precedes, PRECEDES) : std::vector<const nlohmann::json *>{};
        std::sort(edges.begin(), edges.end(), [](const auto *a, const auto *b) { return idShort(*a) < idShort(*b); });
        std::set<std::string> unknown; // the edges whose Relation is neither
        for (const auto *element : edges)
        {
            Edge edge;
            edge.path = name + "/Precedes/" + idShort(*element);
            const auto first = inCollection(element->contains("first") ? &(*element)["first"] : nullptr, id, "Processes");
            const auto second = inCollection(element->contains("second") ? &(*element)["second"] : nullptr, id, "Processes");
            edge.first = first ? name + "/Processes/" + *first : "";
            edge.second = second ? name + "/Processes/" + *second : "";
            if (const auto *outcome = one(*element, OUTCOME); outcome && !keys(valueOf(outcome)).empty())
                edge.outcome = keys(valueOf(outcome))[0].value("value", "");
            if (const auto *condition = one(*element, CONDITION))
            {
                const auto guard = inCollection(valueOf(condition), id, "Guards");
                edge.condition = guard ? name + "/Guards/" + *guard : "";
            }
            if (const auto *relation = one(*element, RELATION))
            {
                const auto kind = text(relation);
                if (kind == "StartToStart")
                    edge.relation = Relation::StartToStart;
                else if (kind == "EndToEnd")
                    edge.relation = Relation::EndToEnd;
                else
                    unknown.insert(edge.path);
            }
            graph.edges.push_back(std::move(edge));
        }

        // The rules the graph alone decides (section 17.8), as modplan's _check.
        if (graph.processes.empty())
            report("graph.leaf", name);
        for (const auto &[path, process] : graph.processes)
        {
            if (process.capability.empty())
                report("graph.leaf", path);
            else if (!process.binding || !graph.roles.count(process.binding->role) ||
                     std::any_of(process.binding->subjects.begin(), process.binding->subjects.end(),
                                 [&](const auto &s) { return !graph.roles.count(s.second.role); }))
                report("graph.binding", path);
        }
        std::map<std::string, std::set<std::string>> order;
        bool sound = true; // the edges: whether the joins can be judged
        for (const auto &[path, _] : graph.processes)
            order[path];
        for (size_t i = 0; i < graph.edges.size(); ++i)
        {
            const auto &edge = graph.edges[i];
            if (!graph.processes.count(edge.first) || !graph.processes.count(edge.second) || edge.first == edge.second)
            {
                report("graph.precedes", edge.path);
                sound = false;
                continue;
            }
            order[edge.first].insert(edge.second);
            const bool annotated = edges[i]->value("modelType", "") == "AnnotatedRelationshipElement";
            const bool timed = edge.relation != Relation::EndToStart || unknown.count(edge.path);
            if (timed && (unknown.count(edge.path) || edge.guarded())) // one of the two, and without a guard
            {
                report("graph.relation", edge.path);
                sound = false;
            }
            else if (!timed && annotated && edge.outcome.has_value() == edge.condition.has_value())
            {
                report("graph.guard", edge.path);
                sound = false;
            }
            if (edge.condition && !graph.guards.count(*edge.condition))
            {
                report("graph.guard-condition", edge.path);
                sound = false;
            }
        }
        if (cyclic(order))
        {
            report("graph.cycle", name);
            sound = false;
        }
        for (const auto &edge : graph.edges) // second waits at its end only for what is on its way by then
            if (sound && edge.relation == Relation::EndToEnd && !graph.startsBefore(edge.first, edge.second))
                report("graph.relation", edge.path);
        for (const auto &[path, process] : graph.processes)
            if ((process.join && process.join != ANY && process.join != ALL) || (sound && joinMissing(graph, path)))
                report("graph.join", path);
        std::sort(graph.findings.begin(), graph.findings.end());
        graph.findings.erase(std::unique(graph.findings.begin(), graph.findings.end()), graph.findings.end());
        return graph;
    }

    Graph withoutGoingAheadOfAReturn(Graph graph)
    {
        const std::string occupying = "https://smartproductionlab.aau.dk/semantics/Occupying";
        const auto after = graph.after();
        const auto reached = [&](const std::string &from)
        {
            std::set<std::string> seen;
            std::vector<std::string> open = {from};
            while (!open.empty())
            {
                const auto at = open.back();
                open.pop_back();
                if (const auto it = after.find(at); it != after.end())
                    for (const auto &next : it->second)
                        if (seen.insert(next).second)
                            open.push_back(next);
            }
            return seen;
        };
        const auto claims = [&](const std::string &path, const std::string &role)
        {
            const auto &process = graph.processes.at(path);
            return process.capability == occupying && process.binding && process.binding->role == role;
        };
        std::set<std::pair<std::string, std::string>> back; // an Occupying, the step that starts with it
        for (const auto &e : graph.edges)
        {
            const auto first = graph.processes.find(e.first), second = graph.processes.find(e.second);
            if (e.relation != Relation::StartToStart || first == graph.processes.end() || second == graph.processes.end() ||
                !first->second.binding || !second->second.binding || !claims(e.first, first->second.binding->role))
                continue;
            const auto &role = first->second.binding->role;
            const auto &step = second->second;
            const auto later = reached(e.second);
            const auto again = [&](const std::string &path)
            {
                const auto &other = graph.processes.at(path);
                if (path == e.second || other.capability != step.capability || !other.binding)
                    return false;
                bool there = false;
                for (const auto &[i, subject] : step.binding->subjects)
                {
                    if (subject.role != role)
                        continue;
                    const auto same = other.binding->subjects.find(i);
                    if (same == other.binding->subjects.end() || same->second.role != role || same->second.path != subject.path)
                        return false;
                    there = true;
                }
                // Claimed anew in between, it has let go of the resource before: it comes back in its turn.
                return there && std::none_of(later.begin(), later.end(), [&](const std::string &p)
                                             { return p != e.first && claims(p, role) && reached(p).count(path); });
            };
            if (std::any_of(later.begin(), later.end(), again))
                back.insert({e.first, e.second});
        }
        std::erase_if(graph.edges, [&](const Edge &e) { return e.relation == Relation::EndToEnd && back.count({e.first, e.second}); });
        for (auto &e : graph.edges)
            if (e.relation == Relation::StartToStart && back.count({e.first, e.second}))
                e.relation = Relation::EndToStart;
        return graph;
    }
}
