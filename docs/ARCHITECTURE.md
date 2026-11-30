# How bt-controller is built

What the code does today. Where it is going is the execution plan's section 4.8 and phase 7
(`aaspire-internal/docs/execution-plan.md`): the controller executes capabilities through their Translations
(D34) in an embedded Lua 5.2 (D38), checks conditions and writes effects with the queries and updates the line planner
compiled (D16), and reads its tree from the Process AAS (D28).

## Run

`main` builds a `BehaviorTreeController` and runs its PackML loop (`src/BehaviorTreeController_PackML.cpp`):

| Command (REST, `src/backends/controller_rest_api.cpp`) | Transition |
| --- | --- |
| `POST /operations/Start {"Process": "<aas id>"}` | IDLE → STARTING → EXECUTE |
| `Stop`, `Abort` (also SIGINT, SIGTERM) | any → STOPPED, ABORTED |
| `Reset`, `Clear` | STOPPED/COMPLETE/ABORTED → IDLE; ABORTED → STOPPED |
| `Hold`/`Unhold`, `Suspend`/`Unsuspend` | EXECUTE ⇄ HELD, SUSPENDED |
| `GET /health` | status |

Starting registers the nodes, fetches the tree's URL from the process AAS's Policy submodel (or a file under
`BT_LOCAL_DESCRIPTIONS_DIR`), builds the tree with the process AAS id on the blackboard, and ticks it every 100 ms.
On completion the run's metrics (per node and category, from BehaviorTree.CPP's observer) are written to
`$BT_METRICS_DIR/<run>/bt_controller.json`. Groot2 can attach on the configured port.

## Nodes (`include/bt/nodes.h`)

Each condition, lookup and write is a query the line planner compiled (plan 4.7); a node binds its pre-bound
`$variables` from its `bindings` port, `name=value` pairs separated by `;` where `{key}` reads an IRI from the
blackboard (provisional: open question 5).

| Node | What it does |
| --- | --- |
| `MintUnit unit="{unit}"` | Mints the instance's unit, `urn:uuid:<uuid>` (D35) |
| `Predicate query bindings` | SUCCESS when the ASK holds; FAILURE when not, or when the store cannot answer |
| `Bind query bindings` | The first row of a SELECT onto the blackboard, by column; FAILURE without a row |
| `Update update bindings` | One update outside a call (admitting a unit, D35) |
| `Skill call bindings outcome error` | The call cycle of the compiled call `call` (below), on a thread of its own; the outcome on `outcome` for the tree's branches, a skill's error on `error` |

**The call cycle** (`exec/call_cycle`, D34): Pre (ASK) → Start effects (one update) → the subjects' state (SELECT
per subject) → `call` (Lua) → invoke → `reply` (Lua) → the End effects of the outcome named (one update), or
FAILURE with the error named → await the effects on observed and derived variables (ASK, polled until a timeout)
→ Post (ASK). The host binds `$invocation`, `$writer` (`bt:<controller id>`) and `$time` for the provenance the
updates write. A Reply naming an outcome or error the model does not declare fails the node (open question 8). A
halt before the call is sent stops it; after, the cycle still writes what the device did. What the planner
compiled for each call node (`exec::CallSpec`) is put in a registry by id; reading it from the Process AAS is
still to come.

## Parts

| Where | What |
| --- | --- |
| `include/controller_config.h` | Parameters: `config/controller_config.yaml` (`${VAR:-default}` expanded), then the environment (`BT_METRICS_DIR`, `BT_REST_API_PORT`, `STATE_STORE_URL`, `BT_LOCAL_DESCRIPTIONS_DIR`); `-g` writes the node models and exits |
| `backends/aas/aas_client` | AAS API: the Policy's BT URL, a submodel element by path |
| `state/state_store` | The state store: SPARQL 1.1 Protocol (ASK, SELECT, UPDATE) against Oxigraph; `bindQuery` binds a compiled query's `$variables` |
| `exec/operation` | Invoking an Operation as declared: typed input and in-out variables, references where `AcceptsReference` (D27), outputs read by type |
| `http` | One HTTP request per handle, safe from any thread |
| `lua/sandbox`, `lua/translation` | The Translations' host (D38): PUC Lua 5.2.4 through sol2, each script in an environment of the DMP's whitelist (no `json`: D38 gives it to the DMP's mappings only), 2 s of wall time per call checked every 10000 instructions and not catchable by `pcall`, a memory cap; arguments and results cross as JSON. `Translation` runs a capability's `call` and `reply` and checks their shapes |

## Build and test

`docker build --target test .` builds the controller with its tests (GoogleTest, `tests/`; warnings are errors) and runs them;
`tests/with_state_store.sh` runs them beside an Oxigraph, with the tests that need a store;
`docker build .` builds the image. The third-party libraries are submodules built in the image's first stage.
