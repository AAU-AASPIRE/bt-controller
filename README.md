# bt-controller

The behaviour-tree controller of AASPIRE: it runs a process's behaviour tree (BehaviorTree.CPP), calls the resources'
skills through their AAS Operations (the AAS API, delegated to the DMP), and executes their capabilities' semantics
around each call: it checks conditions against the state store, evaluates the capability's declarative SkillInvocation (the skill's
inputs from the subjects and state, how it reads the answer, which outcome happened), and applies the effects of the
outcome (`aaspire-internal/docs/execution-plan.md`, D1, D34, D37, D40).

> **Moved from AP2030-UNS** (`BT_Controller/`, with its history) on 26 Nov 2026. Rebuilt on the execution model
> (branch `execution-model`, plan phase 7): it reads the tree from the process AAS, its SPARQL nodes run the queries the
> planner wrote into it, and its `Skill` nodes run capabilities through their SkillInvocations (D40: data, no script; it replaces the Lua Translation), read from the
> resources' AASs. `docs/ARCHITECTURE.md` says what a tree may hold.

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
