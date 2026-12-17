"""The expected compilation of a Process AAS's graph (plan 4.14 step 7), for test_compile: each leaf as pddl-planner's
`tree.py` compiles it, from steps rebuilt from the graph as the controller grounds it. Writes graph_tree.json beside
this file from line_envs.json (the line's AAS environments, one per shell, as modorder's `line_environments` lists
them; the Process AAS among them).

    aaspire-tools/.venv/bin/python tests/fixtures/graph_tree.py [<BaSyx URL> <Process AAS id>]

With a server, line_envs.json is written first from it: the Process AAS and what `on_line` keeps of its line.

The grounding is the controller's until the scheduler's (step 8): each role to the eligible instance of the line it is
named after (the exporter names a role after the instance it planned on), else the first eligible by id; eligible: an
Instance derived from the role's type (or one it is restricted to), offering every capability the role's leaves require,
another instance than the roles it is distinct from. A leaf's run-time subject the binding does not name is the task
(one standing for lab:Task) or else the unit. The leaves are indexed in the topological order of the graph, ties by
path."""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).parent
TASK = "https://smartproductionlab.aau.dk/semantics/Task"
PROCESS_TYPE = "https://smartproductionlab.aau.dk/Process"


def fetch(server: str, process: str) -> None:
    from modreg.service import AasServer
    from modorder.planning import line_environments, on_line
    aas = AasServer(server)
    envs = line_environments(aas)
    submodels = {sm["id"]: sm for sm in aas.listing("submodels")}
    shell = next(s for s in aas.listing("shells") if s["id"] == process)
    env = {"assetAdministrationShells": [shell], "conceptDescriptions": [],
           "submodels": [submodels[r["keys"][0]["value"]] for r in shell.get("submodels") or []]}
    info = next(s for s in env["submodels"] if s.get("idShort") == "ProcessInformation")
    line = next(e["value"]["keys"][0]["value"] for e in info["submodelElements"] if e.get("idShort") == "Line")
    kept = [env, *on_line(envs, line)]
    for e in kept:      # what the reading needs: not the interfaces' descriptions nor the nameplates (the mappings stay)
        e["submodels"] = [s for s in e["submodels"] if s.get("idShort") not in ("AssetInterfacesDescription", "Nameplate")]
    (HERE / "line_envs.json").write_text(json.dumps(kept, separators=(",", ":"), sort_keys=True))


def role_name(shell: dict) -> str:
    """The role the exporter names after an instance: its idShort without AAS and the trailing number, capitalised."""
    short = shell.get("idShort") or shell["id"].rstrip("/").rsplit("/", 1)[-1]
    base = re.sub(r"[^A-Za-z0-9_]", "_", re.sub(r"\d+$", "", short.removesuffix("AAS")) or "Resource")
    return base[:1].upper() + base[1:]


def main() -> None:
    if len(sys.argv) == 3:
        fetch(*sys.argv[1:])
    from modorder.planning import merged
    from modplan.execution import element_identity, read
    from modplan.execution import model as m
    from modplan.execution.graph import read_graph
    from pddl_planner.execution.problem import TASK_KEY, UNIT_KEY, Step
    from pddl_planner.execution.tree import _TreeCompiler

    envs = json.loads((HERE / "line_envs.json").read_text())
    process_env = next(e for e in envs if (e["assetAdministrationShells"][0].get("assetInformation") or {})
                       .get("assetType") == PROCESS_TYPE)
    line = [e for e in envs if e is not process_env]
    graph = read_graph(process_env).graphs[0]
    reading = read(merged(line))
    shells = {e["assetAdministrationShells"][0]["id"]: e["assetAdministrationShells"][0] for e in line}
    info = next(s for s in process_env["submodels"] if s.get("idShort") == "ProcessInformation")
    product_id = next(e["value"]["keys"][0]["value"] for e in info["submodelElements"] if e.get("idShort") == "Product")
    product = next(e for e in line if e["assetAdministrationShells"][0]["id"] == product_id)

    def offers(aas: str, meaning: str):
        return sorted((c for c in reading.capabilities if c.aas == aas and c.meaning == meaning), key=lambda c: c.path)

    # Grounding
    chosen: dict[str, str] = {}
    for name in sorted(graph.roles):
        role = graph.roles[name]
        leaves = [p for p in graph.processes.values() if p.binding and p.binding.role == name]
        eligible = []
        for aas, shell in sorted(shells.items()):
            derived = ((shell.get("derivedFrom") or {}).get("keys") or [{}])[0].get("value")
            if (shell.get("assetInformation") or {}).get("assetKind") != "Instance":
                continue
            if role.only and aas not in role.only or not role.only and derived != role.type:
                continue
            if any(not offers(aas, p.capability) for p in leaves):
                continue
            if any(chosen.get(other) == aas for other in role.distinct_from):
                continue
            eligible.append(aas)
        if not eligible:
            raise SystemExit(f"no instance for the role {name}")
        named = [a for a in eligible if role_name(shells[a]) == name]
        chosen[name] = (named or eligible)[0]

    # The leaves in topological order, ties by path
    before = {p: set() for p in graph.processes}
    for e in graph.edges:
        before[e.second].add(e.first)
    order, done = [], set()
    while len(order) < len(before):
        ready = sorted(p for p in before if p not in done and before[p] <= done)
        order.append(ready[0])
        done.add(ready[0])

    def within(refines):
        if not refines:
            return None
        held, _, path = refines.partition("#")
        sm = next(s for e in line for s in e["submodels"] if s["id"] == held)
        node = {"value": sm["submodelElements"]}
        for part in re.findall(r"[^.\[\]]+", path):
            node = (node["value"][int(part)] if part.isdigit() else
                    next(c for c in node["value"] if c.get("idShort") == part))
        required = next(c for c in node["value"] if c.get("idShort") == "RequiredCapabilities")
        keys = required["value"][0]["value"]["keys"]
        owner = next(s for e in line for s in e["submodels"] if s["id"] == keys[0]["value"])
        return "/".join([owner["idShort"], *(k["value"] for k in keys[1:] if k["type"] != "Capability")])

    def unit_values():
        found = {}
        for k in reading.knowledge:
            if k.subject is None and k.initial is not None and k.aas == product_id:
                found.setdefault(k.property, k.initial.value)
        # where the unit starts: its material's supply nest, as modorder plans it (plan D57)
        from pddl_planner.execution.goal import supply_nest
        found["https://smartproductionlab.aau.dk/semantics/HeldBy"] = supply_nest(reading, product)
        return found

    compiler = _TreeCompiler(SimpleNamespace(unit=unit_values()), line, product, reading)
    leaves = {}
    for index, path in enumerate(order):
        process = graph.processes[path]
        instance = chosen[process.binding.role]
        capability = offers(instance, process.capability)[0]
        bound = {}
        for i, subject in enumerate(capability.subjects):
            given = dict(process.binding.subjects).get(i)
            if isinstance(subject, m.FixedSubject):
                bound[i] = subject.target
            elif isinstance(subject, m.RequirementSubject):
                continue
            elif given is not None and given.path:
                first, _, rest = given.path.partition("#")
                env = next(e for e in line if e["assetAdministrationShells"][0]["id"] == chosen[given.role])
                sm = next(s for s in env["submodels"] if s.get("idShort") == first)
                bound[i] = element_identity(sm["id"], re.findall(r"[^.\[\]]+", rest))
            elif given is not None:
                bound[i] = chosen[given.role]
            else:
                bound[i] = TASK_KEY if subject.stands_for == TASK else UNIT_KEY
        step = Step(process.path.rsplit("/", 1)[-1], capability, bound, None, within(process.refines))
        node = compiler.action(step, index)
        attrib = dict(node.attrib)
        leaves[path] = attrib
    admit = compiler.admit().attrib
    out = {"roles": chosen, "order": order, "admit": admit, "leaves": leaves, "unwritten": compiler.unwritten}
    (HERE / "graph_tree.json").write_text(json.dumps(out, indent=1, sort_keys=True))
    print(f"{len(leaves)} leaves, roles {chosen}, unwritten {compiler.unwritten}")


if __name__ == "__main__":
    main()
