# bt-controller

The behaviour-tree controller of AASPIRE: it runs a process's behaviour tree (BehaviorTree.CPP), calls the resources'
skills through their AAS Operations (the AAS API, delegated to the DMP), and executes their capabilities' semantics
around each call: it checks conditions against the state store, translates subjects into the skill's inputs and back
(the capability's Lua Translation), and applies the effects of the outcome
(`aaspire-internal/docs/execution-plan.md`, D1, D34, D37, D38).

> **Moved from AP2030-UNS** (`BT_Controller/`, with its history) on 26 Nov 2026. Being rebuilt on the execution
> model (branch `execution-model`, plan phase 7): the MQTT backend, the JSONata transformations and the old
> execution-model parser are gone; the Lua 5.2 host for the Translations is in (`src/lua`); still to come are the call
> cycle against the state store and reading the tree from the Process AAS as a Blob.

| Where | What |
| --- | --- |
| `src/`, `include/` | The controller: PackML loop and REST API, AAS client, KG client, the BT nodes |
| `config/` | The controller's configuration |
| `tests/` | Its tests (GoogleTest) |
| `third_party/` | Submodules: BehaviorTree.CPP, nlohmann/json, magic_enum, cpp-httplib, sol2 (Lua 5.2 itself is Ubuntu's `liblua5.2`) |
| `dockerfile` | The image: builds the third-party libraries and the controller |
| `docs/ARCHITECTURE.md` | How it works today |

```bash
git clone --recurse-submodules https://github.com/AAU-AASPIRE/bt-controller.git
docker build --target test .                      # build with the tests and run them
docker build -f dockerfile -t bt-controller .
```

Part of [AASPIRE](https://github.com/AAU-AASPIRE/aaspire).
