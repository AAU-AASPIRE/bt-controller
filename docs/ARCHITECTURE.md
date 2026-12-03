# How bt-controller is built

What the code does today. Where it is going is the execution plan's section 4.8 and phase 7
(`aaspire-internal/docs/execution-plan.md`): the controller executes capabilities through their Calls
(D34, D40: declarative, no script), checks conditions and writes effects with the queries and updates the line planner
compiled (D16), and reads its tree from the Process AAS (D28).

## Run

`main` builds a `BehaviorTreeController` and runs its PackML loop (`src/BehaviorTreeController_PackML.cpp`):

| Command (REST, `src/backends/controller_rest_api.cpp`) | Transition |
| --- | --- |
| `POST /operations/Start {"Process": "<aas id>", "Quantity": n, "Instances": k}` | IDLE → STARTING → EXECUTE |
| `Stop`, `Abort` (also SIGINT, SIGTERM) | any → STOPPED, ABORTED (every running tree halted) |
| `Reset`, `Clear` | STOPPED/COMPLETE/ABORTED → IDLE; ABORTED → STOPPED (the controller comes up STOPPED) |
| `Hold`/`Unhold`, `Suspend`/`Unsuspend` | EXECUTE ⇄ HELD, SUSPENDED: ticking stops, nothing is halted; calls in flight finish, the trees go on where they stopped |
| `GET /health` | the state and the batch: quantity, instances, admitted, running, succeeded, failed |

Starting registers the nodes, reads the tree from the process AAS (its Policy submodel's `BehaviourTree`: a Blob, or
a File's attachment), builds one instance to check it (every `Skill`'s capability resolved, below), and runs the batch.

**A batch** (`bt/batch`, plan D31, D35): one tree per unit, at most `Instances` at once (the WIP limit; default
`BT_INSTANCES`, 1), units admitted until `Quantity` (default 1). Each instance is built on a blackboard of its own
holding `unit` (`urn:uuid:<uuid>`, minted on admission), `ordinal` and `ProcessAASId`; the tree admits the unit
itself (an `Update` writing its initial state). Every 100 ms each running instance is ticked once; an instance that
ends frees its slot, and the next unit is admitted on the next tick. The batch succeeds if every unit did; a failed
unit is not replaced (open question 3). The instances share the stations through their process queues: a unit's
Occupy answers once it is at the head (D37). Run metrics (`$BT_METRICS_DIR/<run>/bt_controller.json`): each unit with
its status and time, each node's transitions summed over the units by its path. Groot2 follows the instance in
slot 0.

## The Process AAS

The controller needs one thing from it: the tree, in the Policy submodel's element with semanticId
`https://www.behaviortree.dev/BehaviourTree`, best a Blob (`application/xml`) so what was approved is what runs.
Everything else the tree says itself, as the planner generates it:

- conditions (Pre, Post, branch points), lookups and effects are SPARQL nodes with the query in the XML;
- each `Skill` names its capability by a ModelReference; the controller reads that capability's Call, the
  Operation of the skill it is realized by, its outcomes and its skill's errors from the resource's AAS when the tree
  is built; the `call` attribute, the SHA-256 of the Call element's JSON (nlohmann's dump: keys sorted, compact), pins the Call the
  planner checked.

The state store is `STATE_STORE_URL`.

## Nodes (`include/bt/nodes.h`)

Queries name their subjects as pre-bound variables, `$name`, so each is valid SPARQL alone; a node's `bindings` lists
`name=value` pairs separated by `;`, `{key}` what the blackboard holds (text as an IRI, a number or a boolean as a literal),
anything else an IRI.

| Node | What it does |
| --- | --- |
| `MintUnit unit="{unit}"` | Mints the instance's unit, `urn:uuid:<uuid>` (D35) |
| `Predicate query bindings` | SUCCESS when the ASK holds; FAILURE when not, or when the store cannot answer |
| `Bind query bindings` | The first row of a SELECT onto the blackboard, by column; FAILURE without a row |
| `Update update bindings` | One update: an effect phase, a unit's admission; it also binds `$writer` and `$time` for the provenance record |
| `AwaitQuery query bindings timeout_ms poll_ms` | RUNNING until the ASK holds (SUCCESS) or the timeout (FAILURE): an effect on an observed or derived variable (D36) |
| `Skill capability subjects call outcome error` | Runs the capability: its subjects bound, its state read, the Call's inputs evaluated, the Operation invoked, the answer read by the Call, on a thread of its own; the outcome on `outcome`, a skill's error on `error`; with `results="<prefix>"` each output of the answer on `<prefix><idShort>` and the call's IRI on `<prefix>invocation` |

A `Skill`'s `subjects` is a JSON array in the order of the capability's Subjects: `{"id": IRI}` or
`{"key": blackboard key}`, with `"value"` (a constant from planning) or `"element"` (ModelReference keys, read once from
the AAS) for what the subject is bound to. Each subject's state comes from the state graph by one standard SELECT.
`parameters` (optional) is a JSON object of the inputs the plan gives, by the Operation's idShorts, sent as given in place
of their operands (D40): what the planner resolved and the tree cannot (Filling's `NestPosition`, an absolute Z through the
frame chain), or an output of an earlier call handed on through the blackboard (`parameters="{handed}"`).
The Call says what to send and how to read the answer (below); an outcome the model does not declare fails the node. One call node in the tree:

```xml
<Sequence>
  <Predicate query="ASK {…Pre…}" bindings="unit={unit}"/>
  <Update update="…Start effects…" bindings="unit={unit}"/>
  <Skill capability='[{"type":"Submodel","value":"…/CapabilityDescription"},…]'
         subjects='[{"id":"…FillingModuleAAS"},{"key":"unit"},{"id":"…FillVolume","value":2.0},…]'
         call="<sha256>" parameters='{"NestPosition":70.0}' outcome="{outcome}" error="{error}"/>
  <Switch2 variable="{outcome}" case_1="InTolerance" case_2="OutOfTolerance">
    <Update update="…End effects…"/>  <Update update="…"/>  <AlwaysFailure/>
  </Switch2>
  <AwaitQuery query="ASK {…observed effect…}" bindings="…"/>
  <Predicate query="ASK {…Post…}" bindings="…"/>
</Sequence>
```

The call engine (`exec/call_cycle`) can also run Pre, the effects and Post itself (`CallSpec`); the Skill node leaves
them to the tree.

## The journal (`exec/journal`, plan 4.9)

In the state store's graph `https://smartproductionlab.aau.dk/state/journal` (terms
`https://smartproductionlab.aau.dk/execution/journal#`), what the controller needs after a crash:

| Event | Written | Holds |
| --- | --- | --- |
| unit admitted | when the batch admits it | `process`, `run`, `writer`, `admittedAt` |
| call sent | before the Operation is invoked; a call that cannot be recorded is not made | `unit`, `capability`, `operation`, `subject`s, `inputs`, `sentAt` |
| call answered | after the answer | `status`, `outcome` or `error`, `outputs`, `answeredAt` |
| call settled | in the same update request as the unit's next write (an `Update` node), with its next call, or at its end | `settledAt` |
| unit ended | when its tree ends | `result`, `endedAt` |

A call sent and not answered (did the device act?) or answered and not settled (are its effects in the store?), of a
unit not ended, is in question. At Start the controller lists the process's unfinished units and calls in question
(`/health`, `in_question`); reconciling them (quarantine, confirmation, rebinding an instance to a unit) is phase 8.

## Parts

| Where | What |
| --- | --- |
| `include/controller_config.h` | Parameters: `config/controller_config.yaml` (`${VAR:-default}` expanded), then the environment (`BT_METRICS_DIR`, `BT_REST_API_PORT`, `STATE_STORE_URL`); `-g` writes the node models and exits |
| `backends/aas/aas_client` | AAS API: the process AAS's behaviour tree, a submodel element by path |
| `state/state_store` | The state store: SPARQL 1.1 Protocol (ASK, SELECT, UPDATE) against Oxigraph; `bindQuery` binds a compiled query's `$variables` |
| `exec/journal` | The journal of units and calls (above) |
| `exec/capability` | A capability resolved from its resource's AAS: Call (with the End terms and the AAS elements its operands reference), Operation, outcomes, errors (code to idShort), Subjects |
| `exec/operation` | Invoking an Operation as declared: typed input and in-out variables, references where `AcceptsReference` (D27), outputs read by type |
| `http` | One HTTP request per handle, safe from any thread |
| `exec/call` | The Call (D40; aas-model's `docs/execution-model.md` section 9, reference evaluator `tests/call_reference.py`): `callInputs` (an Input's `Value`, `ValueReference`, `Formula` or `Fluent`; the `Uuid` supplemental id sends the uuid of a `urn:uuid:` IRI), `callReply` (`ErrorCode` before `Success`; a nonzero code names the SkillError with that code), `callOutcome` (the state after the action: the subjects' state with the End effects that assign overlaid; the one Outcome whose `Condition` holds; `eq`, `neq`, `lt`, `leq`, `gt`, `geq`, `in`, `notin`, `And`, `Or`, `Not`), and a recursive-descent formula evaluator (numbers, `pi`, `+ - * /`, parentheses, `min`, `max`). A Fluent the state does not give fails the call before it is made |

## Build and test

`docker build --target test .` builds the controller with its tests (GoogleTest, `tests/`; warnings are errors) and runs them;
`tests/with_state_store.sh` runs them beside an Oxigraph, with the tests that need a store; `tests/e2e/run.sh` runs the
image on a batch of 4 units, 2 at once, against Oxigraph and a fake AAS repository whose station queues, checks the
journal, kills the controller mid-batch and checks that a fresh one reports what was left in question;
`docker build .` builds the image. The third-party libraries are submodules built in the image's first stage.
