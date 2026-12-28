#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

/// The process graph of a Process AAS (aas-model's execution model, section 17; plan D53, D54, 4.14 step 7): its
/// ProcessStructure 3.0 (in its ProcessStructures, D77), flat, with the roles the process needs and each process's binding. What the controller compiles
/// each task's tree from. Read as aaspire-tools' `modplan.execution.graph` reads it, and named the same way: a process
/// or an edge by its idShort path from the submodel (`ProcessStructures/Main/Processes/Filling`).
namespace exec::graph
{
    /// A value handed to an input of the leaf's SkillInvocation: a constant (`value`, what the planner resolved) or a product's
    /// element (`source`, a model reference's keys as (type, value)), for the Operation's variable at `variable`.
    struct Input
    {
        std::string name;
        std::string variable;
        std::optional<std::string> value;
        std::vector<std::pair<std::string, std::string>> source;
    };

    /// What a subject of the leaf's capability is at run time: the instance filling `role`, or the element at `path` in
    /// its AAS (`<submodel idShort>#<idShort path>`).
    struct BoundSubject
    {
        std::string role;
        std::optional<std::string> path;
    };

    /// Who runs a leaf, the instance filling `role` (D53), and with what: its capability's subjects by index, and the
    /// inputs handed to its SkillInvocation.
    struct Binding
    {
        std::string role;
        std::map<int, BoundSubject> subjects;
        std::vector<Input> inputs;
    };

    /// A resource the process needs: the type AAS its instances derive from, the instances it is restricted to and the
    /// roles it must be another instance than.
    struct Role
    {
        std::string name;
        std::optional<std::string> type;
        std::vector<std::string> only;
        std::vector<std::string> distinct_from;
    };

    inline constexpr const char *ANY = "Any", *ALL = "All"; // a process's Join

    /// What a derived leaf waits for as the leaf it begins with takes something away: that `property` of `what` (role "": the
    /// unit) is no longer `where`.
    struct Left
    {
        BoundSubject what;
        std::string property;
        BoundSubject where;
    };

    /// A leaf: the capability it requires (its meaning, a vocabulary IRI), its binding, the product step it refines, and
    /// what it needs of several edges into it (its Join): one of them true (Any, also where it states none) or All.
    struct Process
    {
        std::string path;
        std::string name; // its idShort
        std::string capability;
        std::optional<Binding> binding;
        std::optional<std::string> refines;
        std::optional<std::string> join;
        bool derived = false; // of no plan: where a resource is taken and given back (exec/use.h, D93)
        std::vector<Left> left;     // of a derived one that gives back

        bool needsAll() const { return join == ALL; }
    };

    /// One use of a resource by a unit (D93): the leaf that waits for it, and those that give it back, one on each branch.
    struct Use
    {
        std::string role;
        std::string reserve;
        std::vector<std::string> frees;
        /// The run has the resource occupied from its start to its end, and only writes down which unit uses it when. Not one that is
        /// itself moved about: standing where another's work is it would be in the way of whoever comes there next.
        bool kept = false;
    };

    /// Which ends of its two processes an edge orders (17.1, D82): second starts once first has ended (an edge without a
    /// Relation), second starts once first has started, or second ends once first has ended.
    enum class Relation
    {
        EndToStart,
        StartToStart,
        EndToEnd
    };

    /// first ends before second starts, or as its relation says; guarded by an outcome of first's capability (its meaning)
    /// or by a Guard, where it is EndToStart.
    struct Edge
    {
        std::string path;
        std::string first;
        std::string second;
        std::optional<std::string> outcome;
        std::optional<std::string> condition;
        Relation relation = Relation::EndToStart;

        /// Whether it decides that second runs, and when it starts (17.2): every one but an EndToEnd.
        bool decides() const { return relation != Relation::EndToEnd; }
        bool guarded() const { return outcome.has_value() || condition.has_value(); }
    };

    struct Graph
    {
        std::string aas;
        std::string submodel;
        std::string name; // its path, <submodel idShort>/<structure>: the paths start with it
        std::map<std::string, Process> processes;
        std::vector<Edge> edges;
        std::map<std::string, Role> roles;
        std::set<std::string> guards; // the Guards' paths (their terms are not read yet)
        std::vector<Use> uses;        // derived (exec/use.h); empty where the graph says itself what it occupies
        /// Whether the run keeps what fills the role (Use::kept): it is occupied for the run, any other for the unit's task.
        bool kept(const std::string &role) const;
        /// What breaks the rules the graph alone decides (section 17.8): "<code> <path>", as modplan's findings.
        std::vector<std::string> findings;

        /// Each process -> the processes an edge leads to from it.
        std::map<std::string, std::set<std::string>> after() const;
        /// Each process -> the processes an edge leads to it from.
        std::map<std::string, std::set<std::string>> before() const;
        /// Each process -> whether it runs or is skipped (section 17.2 (3)), where `holds` says of each guarded edge whether
        /// its guard holds once its first process has succeeded.
        std::map<std::string, bool> runs(const std::function<bool(const Edge &)> &holds) const;
        /// Whether `first` starts before `second` does by the order, whatever each edge's relation.
        bool startsBefore(const std::string &first, const std::string &second) const;
    };

    /// The submodel of a Process AAS's possible structures, and one of them, a collection in it.
    inline constexpr const char *PROCESS_STRUCTURES = "https://smartproductionlab.aau.dk/ProcessStructures/1/0/Submodel";
    inline constexpr const char *PROCESS_STRUCTURE = "https://smartproductionlab.aau.dk/ProcessStructure/3/0";

    /// Whether a submodel is a Process AAS's graphs, as they are now or as they were (a ProcessStructure submodel, before
    /// D77), which readGraph refuses: it is planned anew, not taken for a Process AAS without a graph.
    bool holdsGraphs(const nlohmann::json &submodel);

    /// `<submodel id>#<idShortPath>` (a list item as `[i]`); the submodel's id where there are no parts.
    std::string elementIdentity(const std::string &submodel_id, const std::vector<std::string> &parts);

    /// The graph of the one structure in a ProcessStructures 1.0 submodel of the Process AAS `aas`; throws
    /// std::invalid_argument if the submodel is none or holds none or several (choosing among them is not built, D77).
    Graph readGraph(const nlohmann::json &submodel, const std::string &aas);

    /// The graph with no step ahead of its claim where its unit comes back (17.4): a step that may start with an Occupying,
    /// and is made again to the same place under the same claim, waits for the Occupying to end instead. The task on the
    /// resource goes by the same graph: gone for now, it needs the place again, and who waits there would be in its way.
    Graph withoutGoingAheadOfAReturn(Graph graph);
}
