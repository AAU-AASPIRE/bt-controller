# bt-controller

The behaviour-tree controller of AASPIRE: it runs a process's behaviour tree (BehaviorTree.CPP), calls the resources'
skills through their AAS Operations (the AAS API, delegated to the DMP), and executes their capabilities' semantics
around each call: it checks conditions against the state store, evaluates the capability's declarative SkillInvocation (the skill's
inputs from the subjects and state, how it reads the answer, which outcome happened), and applies the effects of the
outcome (`aaspire-internal/docs/execution-plan.md`, D1, D34, D37, D40).

It is the centralized way of running the line, beside the agents (aaspire-mas). A run: read the Process AAS, compile its
process graph (`ProcessStructures`) into a tree per unit, schedule the units on the line's instances (OR-Tools CP-SAT), run,
schedule again on events. A Process AAS without a graph is run from the tree in its Policy submodel. Conditions and effects
are read from the resources' AASs and run as SPARQL on the state store. `docs/ARCHITECTURE.md` says how.

> Moved from AP2030-UNS (`BT_Controller/`, with its history) on 26 Nov 2026 and rebuilt on the execution model since.

| Where | What |
| --- | --- |
| `src/`, `include/` | The controller: PackML loop and REST API, the nodes, the call cycle, the state-store and AAS clients, the SkillInvocation evaluator |
| `config/` | The controller's configuration |
| `tests/` | Its tests (GoogleTest) |
| `third_party/` | Submodules: BehaviorTree.CPP, nlohmann/json, magic_enum, cpp-httplib (no Lua since D40: the SkillInvocation is evaluated in C++) |
| `dockerfile` | The image: builds the third-party libraries and the controller |
| `docs/ARCHITECTURE.md` | How it works today |

```bash
git clone --recurse-submodules https://github.com/AAU-AASPIRE/bt-controller.git
docker build --target test .                      # build with the tests and run them
docker build -f dockerfile -t bt-controller .
```

Part of [AASPIRE](https://github.com/AAU-AASPIRE/aaspire).
