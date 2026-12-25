#include "schedule/construct.h"

#include <algorithm>
#include <limits>
#include <set>
#include <vector>

namespace schedule
{
    namespace
    {
        /// What the units before have left of an instance.
        struct Left
        {
            Time free = 0;    // the end of the last span on it
            Time taken = 0;   // when the last unit to go there had it: no other may set off for it before
            bool any = false; // whether a unit has been on it, or is
        };

        class Builder
        {
        public:
            explicit Builder(const Problem &problem) : problem_(problem)
            {
                for (const auto &process : problem.processes)
                    processes_[process.name] = &process;
                for (const auto &instance : problem.instances)
                    left_[instance.id].free = instance.available;
            }

            std::optional<Constructed> build()
            {
                std::vector<const Unit *> running, waiting;
                for (const auto &unit : problem_.units)
                    (unit.progress.empty() && unit.committed.empty() ? waiting : running).push_back(&unit);
                std::stable_sort(running.begin(), running.end(),
                                 [](const auto *a, const auto *b) { return a->progress.size() > b->progress.size(); });
                for (const auto *unit : running)
                    for (const auto &span : processes_.at(unit->process)->spans)
                        if (const auto on = unit->assigned.find(span.role); on != unit->assigned.end() && ran(*unit, span.first))
                            left_[on->second].any = true;
                while (!running.empty())
                {
                    const auto next = std::find_if(running.begin(), running.end(), [&](const auto *unit)
                                                   { return std::none_of(running.begin(), running.end(), [&](const auto *other)
                                                                         { return other != unit && before(*other, *unit); }); });
                    if (next == running.end())
                        return std::nullopt;
                    if (!add(**next))
                        return std::nullopt;
                    running.erase(next);
                }
                for (const auto *unit : waiting)
                    if (!add(*unit))
                        return std::nullopt;
                return found_;
            }

        private:
            using Key = Constructed::Key;
            const Problem &problem_;
            std::map<std::string, const Process *> processes_;
            std::map<std::string, Left> left_;
            Constructed found_;

            static const Progress *ran(const Unit &unit, const std::string &leaf)
            {
                const auto at = std::find_if(unit.progress.begin(), unit.progress.end(), [&](const auto &p) { return p.leaf == leaf; });
                return at == unit.progress.end() ? nullptr : &*at;
            }

            /// Whether a running unit is on an instance, or the next there, that the other one still goes to.
            bool before(const Unit &unit, const Unit &other) const
            {
                const auto spansOf = [&](const Unit &u, auto &&wanted)
                {
                    std::set<std::string> ids;
                    for (const auto &span : processes_.at(u.process)->spans)
                        if (const auto on = u.assigned.find(span.role); on != u.assigned.end() && wanted(u, span))
                            ids.insert(on->second);
                    return ids;
                };
                const auto next = [](const Unit &u, const std::string &leaf)
                { return std::find(u.committed.begin(), u.committed.end(), leaf) != u.committed.end(); };
                const auto share = [](const auto &some, const auto &others)
                { return std::any_of(some.begin(), some.end(), [&](const auto &id) { return others.count(id) > 0; }); };
                return share(spansOf(unit, [&](const auto &u, const auto &s) { return ran(u, s.first) && !ran(u, s.last); }),
                             spansOf(other, [&](const auto &u, const auto &s) { return !ran(u, s.first); })) ||
                       share(spansOf(unit, [&](const auto &u, const auto &s) { return next(u, s.first) && !ran(u, s.first); }),
                             spansOf(other, [&](const auto &u, const auto &s) { return !next(u, s.first) && !ran(u, s.first); }));
            }

            /// The leaves in an order in which each comes after those its Precedes name first; empty where there is none.
            static std::vector<const Leaf *> ordered(const Process &process)
            {
                std::vector<const Leaf *> found;
                std::set<std::string> done;
                while (found.size() < process.leaves.size())
                {
                    const auto size = found.size();
                    for (const auto &leaf : process.leaves)
                        if (!done.count(leaf.path) &&
                            std::all_of(process.precedes.begin(), process.precedes.end(),
                                        [&](const auto &p) { return p.second != leaf.path || done.count(p.first); }))
                        {
                            found.push_back(&leaf);
                            done.insert(leaf.path);
                        }
                    if (found.size() == size)
                        return {};
                }
                return found;
            }

            Time takes(const Unit &unit, const Leaf &leaf, const std::string &instance) const
            {
                const auto usual = leaf.durations.find(instance);
                const Time duration = usual != leaf.durations.end() ? usual->second : leaf.duration;
                const auto own = leaf.first.find(instance);
                if (own == leaf.first.end() || ran(unit, leaf.path))
                    return duration;
                const auto first = found_.first.find(instance);
                return (first != found_.first.end() ? first->second == unit.task : !left_.at(instance).any) ? own->second : duration;
            }

            /// The instance of the role on which `leaf` ends earliest, where it may start at `from` for all the unit's graph
            /// says; one the unit's other roles have only where there is no other. Without a leaf the one free first.
            std::optional<std::string> choose(const Unit &unit, const Process &process, const std::string &name, const Leaf *leaf, Time from)
            {
                const auto role = std::find_if(process.roles.begin(), process.roles.end(), [&](const auto &r) { return r.name == name; });
                std::vector<std::string> options;
                if (const auto given = unit.assigned.find(name); given != unit.assigned.end())
                    options = {given->second};
                else
                    for (const auto &instance : problem_.instances)
                        if (instance.type == role->type &&
                            (role->eligible.empty() || std::count(role->eligible.begin(), role->eligible.end(), instance.id)))
                            options.push_back(instance.id);
                std::set<std::string> has;
                for (const auto &other : process.roles)
                    if (const auto it = found_.choice.find({unit.task, other.name}); it != found_.choice.end())
                        has.insert(it->second);
                std::optional<std::string> best;
                std::pair<bool, Time> least{true, std::numeric_limits<Time>::max()};
                for (const auto &id : options)
                {
                    const std::pair<bool, Time> cost{has.count(id) > 0, std::max(from, left_.at(id).free) + (leaf && leaf->role == name ? takes(unit, *leaf, id) : 0)};
                    if (!best || cost < least)
                    {
                        best = id;
                        least = cost;
                    }
                }
                return best;
            }

            bool add(const Unit &unit)
            {
                const auto &process = *processes_.at(unit.process);
                const auto leaves = ordered(process);
                if (leaves.empty() && !process.leaves.empty())
                    return false;
                std::set<std::string> begun; // the leaves another one starts with
                for (const auto &p : process.precedes)
                    if (p.relation == Relation::StartToStart)
                        begun.insert(p.first);
                const Time earliest = std::max(problem_.now, unit.release);
                for (const auto *leaf : leaves)
                {
                    const Key key{unit.task, leaf->path};
                    const auto *run = ran(unit, leaf->path);
                    const bool next = std::find(unit.committed.begin(), unit.committed.end(), leaf->path) != unit.committed.end();
                    Time from = earliest, no_earlier = 0; // its start or turn by the unit's graph; its end by an EndToEnd
                    for (const auto &p : process.precedes)
                    {
                        if (p.second != leaf->path)
                            continue;
                        const Key first{unit.task, p.first};
                        if (p.relation == Relation::EndToEnd)
                            no_earlier = std::max(no_earlier, found_.end.at(first));
                        else if (p.relation == Relation::EndToStart)
                            from = std::max(from, found_.end.at(first) + p.min_delay);
                        else
                            from = std::max(from, found_.turn.count(first) ? found_.turn.at(first) : found_.start.at(first));
                    }
                    std::vector<std::string> occupies; // the roles held from its start
                    for (const auto &span : process.spans)
                        if (span.first == leaf->path)
                            occupies.push_back(span.role);
                    auto roles = occupies;
                    if (leaf->role)
                        roles.push_back(*leaf->role);
                    for (const auto &name : roles)
                        if (!found_.choice.count({unit.task, name}))
                        {
                            const auto id = choose(unit, process, name, leaf, from);
                            if (!id)
                                return false;
                            found_.choice[{unit.task, name}] = *id;
                        }
                    Time start = from;
                    if (run)
                        start = run->start;
                    else
                    {
                        if (!next)
                            for (const auto &name : occupies)
                                start = std::max(start, left_.at(found_.choice.at({unit.task, name})).taken);
                        if (begun.count(leaf->path) && !occupies.empty())
                            found_.turn[key] = next ? from : start;
                        for (const auto &name : occupies)
                        {
                            const auto &id = found_.choice.at({unit.task, name});
                            start = std::max(start, left_.at(id).free);
                            if (!left_.at(id).any)
                                found_.first.emplace(id, unit.task);
                        }
                    }
                    const Time duration = leaf->role ? takes(unit, *leaf, found_.choice.at({unit.task, *leaf->role})) : leaf->duration;
                    found_.start[key] = start;
                    found_.end[key] = run && run->end ? *run->end : std::max({start + duration, run ? problem_.now : 0, no_earlier});
                    for (const auto &span : process.spans)
                    {
                        const auto id = found_.choice.find({unit.task, span.role});
                        if (span.first == leaf->path)
                        {
                            auto &left = left_.at(id->second);
                            left.any = true;
                            left.taken = std::max(left.taken, found_.end.at(key));
                        }
                        if (span.last == leaf->path && !run) // one that is being released excludes nobody any more
                            left_.at(id->second).free = std::max(left_.at(id->second).free, found_.end.at(key));
                    }
                }
                for (const auto &role : process.roles) // one nothing on the assumed path runs on
                    if (!found_.choice.count({unit.task, role.name}))
                    {
                        const auto id = choose(unit, process, role.name, nullptr, earliest);
                        if (!id)
                            return false;
                        found_.choice[{unit.task, role.name}] = *id;
                    }
                return true;
            }
        };
    }

    std::optional<Constructed> construct(const Problem &problem) { return Builder(problem).build(); }
}
