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

## Nodes (`include/bt/register_all_nodes.h`)

- `Skill` (`action_ref`: the skill's AAS URL, `.../Skills/<name>`; `action_args`: a JSON array of AAS ids) invokes
  `Skills/<name>/<name>` through the AAS API (`AasActionBackend`) with a fresh `Uuid`, on the asset named by the
  first argument, and succeeds when the call returns.
- `Predicate` (`fluent_ref`: a predicate URI; `fluent_args`) asks the KG (`FusekiQueryClient`, SPARQL ASK) whether
  the predicate holds for the arguments.

Both are stand-ins: the call cycle of D34 and the compiled ASK/SELECT queries replace them.

## Parts

| Where | What |
| --- | --- |
| `include/controller_config.h` | Parameters: `config/controller_config.yaml` (`${VAR:-default}` expanded), then the environment (`BT_METRICS_DIR`, `BT_REST_API_PORT`, `FUSEKI_QUERY_URL`, `FUSEKI_UPDATE_URL`, `KG_ABOX_GRAPH`, `BT_LOCAL_DESCRIPTIONS_DIR`); `-g` writes the node models and exits |
| `backends/backend_registry` | Owns the AAS client and the KG client; hands the nodes their backends |
| `backends/aas/aas_client` | AAS API: the Policy's BT URL, a submodel element by path, Operation invocation |
| `backends/kg/` | SPARQL ASK and raw UPDATE against the store |
| `bt/execution_refs` | Parsing of the nodes' ports |
| `lua/sandbox`, `lua/translation` | The Translations' host (D38): PUC Lua 5.2.4 through sol2, each script in an environment of the DMP's whitelist (no `json`: D38 gives it to the DMP's mappings only), 2 s of wall time per call checked every 10000 instructions and not catchable by `pcall`, a memory cap; arguments and results cross as JSON. `Translation` runs a capability's `call` and `reply` and checks their shapes. Not yet called by a node |

## Build and test

`docker build --target test .` builds the controller with its tests (GoogleTest, `tests/`) and runs them;
`docker build .` builds the image. The third-party libraries are submodules built in the image's first stage.
