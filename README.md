# bt-controller

The behaviour-tree controller of AASPIRE: it runs a process's behaviour tree (BehaviorTree.CPP), calls the resources'
skills through their AAS Operations (the AAS API, delegated to the DMP), and executes their capabilities' semantics
around each call: it checks conditions against the state store, translates subjects into the skill's inputs and back
(the capability's Lua Translation), and applies the effects of the outcome
(`aaspire-internal/docs/execution-plan.md`, D1, D34, D37, D38).

> **Moved from AP2030-UNS** (`BT_Controller/`, with its history) on 26 Nov 2026. Still to be aligned: it parses an
> older Skills layout than ARSO's `Skills/<skill>/Start/Start`, reads its trees from files (`config/`) where they
> are to come from the process AAS as a Blob, and does not yet query the state store or run the Translations.

| Where | What |
| --- | --- |
| `src/`, `include/` | The controller: AAS client and submodel parsers, MQTT and AAS action backends, the BT nodes |
| `config/` | The controller's configuration |
| `tests/` | Its tests |
| `third_party/` | Submodules: BehaviorTree.CPP, paho.mqtt.cpp, nlohmann/json, json-schema-validator, magic_enum, cpp-httplib |
| `dockerfile` | The image: builds the third-party libraries and the controller |
| `docs/ARCHITECTURE.md` | How it is built |

```bash
git clone --recurse-submodules https://github.com/AAU-AASPIRE/bt-controller.git
docker build -f dockerfile -t bt-controller .
```

Part of [AASPIRE](https://github.com/AAU-AASPIRE/aaspire).
