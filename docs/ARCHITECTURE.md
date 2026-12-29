# How bt-controller is built

What the code does today. Where it is going is the execution plan's section 4.8 and phase 7
(`aaspire-internal/docs/execution-plan.md`): the controller executes capabilities through their Calls
(D34, D40: declarative, no script), checks conditions and writes effects with the queries and updates the line planner
compiled (D16), and reads its tree from the Process AAS (D28).

## Run

`main` builds a `BehaviorTreeController` and runs its PackML loop (`src/BehaviorTreeController_PackML.cpp`):

| Command (REST, `src/backends/controller_rest_api.cpp`) | Transition |
| --- | --- |
| `POST /operations/Start {"Process": "<aas id>", "Quantity": n, "Instances": k, "TaskKind": "production", "Batch": "<aas id>", "Unit": "<unit IRI>", "Frees": ["<task IRI>"]}` | IDLE → STARTING → EXECUTE (TaskKind and Batch: the trace's, below; Unit: the unit the task is about where it exists already, a recovery's; Frees: tasks that failed on it before and may still hold resources, let go first, below; with Quantity 0 that is all) |
| `Stop`, `Abort` (also SIGINT, SIGTERM) | any → STOPPED, ABORTED (every running tree halted; each unit under way is then an open deviation) |
| `Reset`, `Clear` | STOPPED/COMPLETE/ABORTED → IDLE; ABORTED → STOPPED (the controller comes up STOPPED) |
| `Hold`/`Unhold`, `Suspend`/`Unsuspend` | EXECUTE ⇄ HELD, SUSPENDED: ticking stops, nothing is halted; calls in flight finish, the trees go on where they stopped |
| `Complete` | EXECUTE, HELD, SUSPENDED → COMPLETE, once the units running have ended: no more are admitted (`/health`: `batch.closed`), and a new schedule being solved for those is not taken. Held or suspended, the units go on only after `Unhold` or `Unsuspend` (the answer's `waits_for`). 409 where no batch runs |
| `POST /operations/Confirm {"Call": "<urn:uuid>"}` | none: a person has looked at the resource of a call that got no answer, so the release of its unit goes on (below) |
| `POST /operations/HandOver {"Resource": "<aas id>", "By": "<who>"}` | none: a module the run keeps goes to a person: no unit gets a turn there any more, and once the one there is done it is released (200; 404 where the run does not keep it, 409 where no batch runs or somebody else has it) |
| `POST /operations/TakeBack {"Resource": "<aas id>"}` | none: it is the run's again; the next unit there occupies it. Not taken back, a run that starts leaves it out |
| `GET /units` | the batch as it is now, for whoever looks at it: the `product` where it makes one (its AAS, display name and asset type), the process (`steps`, `edges`) with the tree compiled from it (the steps' `number` in it, what each `has` of what a leaf may have, the `branches` of its Parallel, and once what is inside a leaf, `leaves`), each unit with the steps it has done and when, those it will not take (`skipped`) and those open, since when and what each waits for (its turn at a resource and whose it is, or a condition with what the store has of its subjects), who is on each resource (`held`) and whose turn comes next (`turns`), what the run keeps (`session`, `keeps`) and to whom of that something goes (`handed`), the units to come, the last schedules (`solves`) |
| `GET /health` | the state and the batch: quantity, instances, admitted, running, succeeded, failed, whether it is closed and why (`why_closed`, where the controller ended it early); the calls in question (`in_question`); with a trace, what its sink wrote, dropped and has queued |

Starting registers the nodes, compiles the Process AAS's process graph into the tree (without one: reads its Policy submodel's
`BehaviourTree`, a Blob or a File's attachment), builds one instance to check it (every `Skill`'s capability resolved, below), and runs the batch.

**A batch** (`bt/batch`, plan D31, D35): one tree per unit, at most `Instances` spawned at once (the horizon;
default `BT_INSTANCES`, 1; 0: every unit's at once, each waiting for its turns, step 7 (b)), units admitted until
`Quantity` (default 1). Each instance is built on a blackboard of its own
holding `unit` (`urn:uuid:<uuid>`, minted on admission), `ordinal` and `ProcessAASId`; the tree admits the unit
itself (an `Update` writing its initial state). Every 100 ms each running instance is ticked once; an instance that
ends frees its slot, and the next unit is admitted on the next tick. The batch succeeds if every unit did; a failed
unit is not replaced (open question 3). The instances share the modules through their process queues: a unit's
Occupy answers once it is at the head (D37). Run metrics (`$BT_METRICS_DIR/<run>/bt_controller.json`): each unit with
its status and time, each node's transitions summed over the units by its path. Groot2 follows the instance in
slot 0.

**Rescheduling** (plan D67; `src/BehaviorTreeController_reschedule.cpp`, `exec/scheduling`, `exec/agenda`). With a
schedule, the number spawned at once is not fixed: the next unit in the schedule's order is admitted once every instance
it claims before doing anything else (`openingClaims`) is free and theirs is the turn (D69): it takes them all or waits
with none, and the solver counts them as taken from the first one's start. Until then its instances can still change. The schedule is solved
again, beside the ticking trees, when a unit ends or fails, answers an outcome the schedule did not assume, runs past its
planned end by more than a margin (the learned P95 over the median, else half the duration; at least `BT_LATE_MARGIN`,
3 s) or passes ahead of one not admitted. What has run is taken from the task traces as fact and a running unit keeps its
instances; the order on every instance and the instances of the units to come are free. An answer the line has meanwhile
contradicted is not taken. Meanwhile the next unit in the order may start (D72, `nextUp`): where what it starts on is free
or without another to choose, the new schedule keeps its instances and its place; the units after it wait for the answer. After a failure no unit is admitted until a schedule read after it holds; where none runs and
none can be made, the batch ends (FAILURE) with those it has. `BT_RESCHEDULE_TIME_LIMIT` (3 s; 0: never, N spawned at once
as before) bounds each solve. Every solve is in the trace with its trigger.

One schedule plans the running units and the next `BT_SCHEDULE_WINDOW` (12; 0: all) to come, not the whole order: what a
solve finds in its time does not depend on the order's size then. Since a unit that ends asks for a new schedule, the window
moves on by itself; where half of it or less is left before one ends (`runsOut`, trigger `window`), it is asked for. A unit
not planned yet is not admitted. A makespan in the trace is then that of the units planned; `inputs` says how many come
`later`.

A leaf that starts with a claim (a StartToStart edge) starts with its turn, not with its call. The solver gives such a claim
a turn of its own: after its predecessors, and after every unit before it on the instance has taken it, not left it. A leaf
that ends no earlier than a claim (EndToEnd) is planned to end with it at the earliest; `exec_planned`'s `assumed_ms` is what
it takes without that wait, and it is `late` by its own time only.

Taking a resource and giving it back take time in the schedule, at least 1 ms where nothing is called: with none, units that each
wait for the place of the next, in a circle, could all go at one instant, which no line can do (D93). Since the solver keeps the
same waits as the tree (one unit on a resource, one on its way to it), its order has no such circle.

## The Process AAS

**When a unit uses each resource** (`exec/use`, D93, execution model 17.4). The graph of a product has no Occupying and no Releasing. Before
it is compiled, `withUses` puts a leaf before each use of a resource and one after it on each branch, from three rules: a resource
is in use while a skill of it runs, a place while something is at it, a carrier while it holds something. They are named like the
capabilities they stand for (`Occupying_FillingModule_2`), are marked `derived`, and `GET /units` shows them with the others.
`Graph::uses` says which belong together. A graph that has claims of its own (a task's, or a product's planned before) is run as it says.

**What a run keeps** (`BehaviorTreeController_keeping.cpp`, D93, D94). While a run lasts, only the controller commands the line, so every
resource that can fill a role of its graph, whether it moves or not, is occupied once, for the run and all its units: as it
starts, before the first unit, in the session `<process>/runs/<uuid>`. Every call, and every condition on whom a resource serves, is in
that session (`Graph::occupiedByRun`). Which unit uses a resource is the turn ledger's (`bt/turns`) alone. One that could not be occupied at the start is by the first unit that comes to it. The run gives them back as it ends,
completed, stopped or aborted, but those a unit that did not end is still at: they stay occupied until that is put right
(the run's session in `Frees`). A run that starts first releases what a run that is over still has (its controller had died), unless a
deviation that is not closed is about it, a unit is in it, or a call of that run got no answer. A module where a unit failed gives no
turns: the others wait. A graph with claims of its own keeps nothing.

**When a resource is no longer needed** (D94). Being occupied says who may command a resource, not that it is needed where it is. A
resource may offer a capability for being told that it is not (`lab:Dismissing`, found by that meaning; a shuttle's, after which the
table may move it out of the way). Where one does, the end of a use calls it: `withUses` makes the last leaf of the use that
capability, and `withDismissals` adds it after the last use in a graph that states its claims (a changeover, a recovery), unless the
graph has it already. A run also tells it to what it has just occupied and to what it gives back. Where nothing is offered, nothing is
called. What the capability asks first (its Pre: nothing is on the shuttle) decides whether it may be told; the controller knows no
kind of resource, product or task here. That it could not be told, or refused, fails neither the unit nor the task: the resource stays where it
is. That the unit is gone is asked apart (`gone`), and without it the use does not end.

The controller compiles its process graph (submodel `ProcessStructures`, aas-model's spec 17) into the unit's tree
(`exec/compile`, plan 4.14 step 7). Where it has none, the controller takes the tree from the Policy submodel's element with semanticId
`https://www.behaviortree.dev/BehaviourTree`, best a Blob (`application/xml`) so what was approved is what runs.
Everything else the tree says itself, compiled or given:

- conditions (Pre, Post, branch points), lookups and effects are SPARQL nodes with the query in the XML;
- each `Skill` names its capability by a ModelReference; the controller reads that capability's SkillInvocation, the
  Operation of the skill it is realized by, its outcomes and its skill's errors from the resource's AAS when the tree
  is built; the `call` attribute, the SHA-256 of the SkillInvocation element's JSON (nlohmann's dump: keys sorted, compact), pins the SkillInvocation the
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
| `AwaitQuery query bindings timeout_ms poll_ms phase check` | RUNNING until the ASK holds (SUCCESS) or the timeout (FAILURE): an effect on an observed or derived variable (D36), or a condition waited for (`phase="cond-wait" check="Pre"`: an Occupying waiting for its resource) |
| `Hold resource held timeout_ms` | RUNNING until no other unit of the run has the resource, then this one has it (SUCCESS); FAILURE after the timeout. `held`: set true where another had it when it began (D93) |
| `LetGo resource` | The unit has the resource no longer |
| `Pause msec` | RUNNING for so long on the line's clock, then SUCCESS; instead of BT.CPP's `Sleep`, whose timer runs on real time |
| `Step node capability resource role` | A decorator: the leaf of the process graph its child runs, one span of the unit's trace (below) |
| `Skill capability subjects call outcome error` | Runs the capability: its subjects bound, its state read, the SkillInvocation's inputs evaluated, the Operation invoked, the answer read by the SkillInvocation, on a thread of its own; the outcome on `outcome`, a skill's error on `error`; with `results="<prefix>"` each output of the answer on `<prefix><idShort>` and the call's IRI on `<prefix>invocation` |

A `Skill`'s `subjects` is a JSON array in the order of the capability's Subjects: `{"id": IRI}` or
`{"key": blackboard key}`, with `"value"` (a constant from planning) or `"element"` (ModelReference keys, read once from
the AAS) for what the subject is bound to. Each subject's state comes from the state graph by one standard SELECT.
`parameters` (optional) is a JSON object of the inputs the plan gives, by the Operation's idShorts, sent as given in place
of their operands (D40): what the planner resolved and the tree cannot (Filling's `InsertPosition`, from an absolute Z through
the frame chain), or an output of an earlier call handed on through the blackboard (`parameters="{handed}"`).
The SkillInvocation says what to send and how to read the answer (below); an outcome the model does not declare fails the node. One call node in the tree:

```xml
<Sequence>
  <Predicate query="ASK {…Pre…}" bindings="unit={unit}"/>
  <Update update="…Start effects…" bindings="unit={unit}"/>
  <Skill capability='[{"type":"Submodel","value":"…/CapabilityDescription"},…]'
         subjects='[{"id":"…FillingModule"},{"key":"unit"},{"id":"…FillVolume","value":2.0},…]'
         call="<sha256>" parameters='{"InsertPosition":40.0}' results="a03_"
         outcomes='{"InTolerance":{"update":"…End effects…","awaits":["ASK {…observed effect…}"],
                    "bindings":"unit={unit};out_weight={a03_Weight};invocation={a03_invocation}"},"OutOfTolerance":{…}}'
         outcome="{outcome}" error="{error}"/>
  <Switch2 variable="{outcome}" case_1="InTolerance" case_2="OutOfTolerance">
    <AlwaysSuccess/>  <AlwaysFailure name="not planned, replan"/>  <AlwaysFailure/>
  </Switch2>
  <Predicate query="ASK {…Post…}" bindings="…"/>
</Sequence>
```

The call engine (`exec/call_cycle`) can also run Pre, the Start effects and Post itself (`CallSpec`); the Skill node
leaves those to the tree. The End effects of each outcome (`outcomes`) are the call's (plan 4.14 step 7 (c)): once
sent, the call reads the answer, journals it, writes the outcome's End effects with the journal's settling in the
same request, and awaits the observed ones, on its own thread, so a halt after the call is sent loses nothing. A
binding to the node's `results` (`{a03_Weight}`) is the answer's output of that name; `{a03_invocation}` the call's
own `$invocation`. A halted call's late answer is traced under its ended node.

**The leaves of a use** (D93): `TakeLeaf` waits for the unit's turn as `OccupyLeaf` does, then until no other unit of the run has the resource
(`Hold`), and occupies it for its `occupant` (the run or the unit's task) where it is not already; `FreeLeaf` waits for what the Releasing asks
(the carrier has left), releases it and lets it go. Of what the run keeps, `FreeLeaf` calls the Dismissing the resource offers instead (D94),
and `GiveLeaf`, where it offers none, waits for the same and only lets it go. `HoldLeaf` and `GiveLeaf`
are also those of a resource that offers neither: nothing is called, one unit has it at a time all the same.

**Driving ahead, one at a time.** The way to a resource may begin with the turn there (a StartToStart edge), while another unit is still
served. The next turn comes only once the one before has arrived (`WaitTurn coming`, `EndsAfter arrives_at`, `TurnLedger::arrived`),
not as soon as it has the resource: two that set off at one instant could arrive in the other order, and each would wait for the other.

**The leaf templates** (`bt/templates.cpp`, registered with the nodes): every leaf of a compiled tree is a SubTree,
`<SubTree ID="Leaf" _autoremap="true" .../>` or `OccupyLeaf`, so the conditions, effects and call are put together the
same way everywhere. `Leaf`: a `Step` (`node`, `resource`, `role`) over Pre (`pre`), the Start effects (`start`,
those written; one on an observed variable shows once the call runs, and nothing awaits it), the call while the Invariant holds (`invariant`; `capability`, `subjects`, `call`, `parameters`,
`results`, `outcomes`), the outcome the plan assumed (`planned`), Post (`post`); `bindings` binds them all.
`OccupyLeaf` is the same in the task's turn at `occupies` (`WaitTurn` over the whole leaf, the batch's `@turns`: a
task waiting checks, writes and asks nothing), with the call made only once the store shows `occupies` free of other tasks (`wait_ms`),
and made again while the resource answers `NotPermitted` (`retry_ms`); any other error fails it. What an edge with a
Relation orders (execution model 17.1, D82) is in both: a leaf waits, once its call has ended and before Post, with its Invariant
still checked, for the leaves it ends no earlier than (`ends_after`: their done flags; `EndsAfter`), and an `OccupyLeaf` sets its
`begun` flag as soon as its turn has come, if `approach` then has a row (the resource is free, or held by a task that serves a
unit and could be claimed but for that: the store contradicts no Pre term of the claim about the resource itself), else once the
resource is occupied. The turn comes to one task at a time and for good (`Turns`): nobody
else occupies the resource before that task is on it or has ended. So a carrier is on its way to a module that still serves
another unit, one at a time to each. `approach`'s `?held`, whether another task was on the resource, is the claim's flag `held`; a leaf
that ends after such a claim (`ahead_of`) writes `ahead_ms`, how long it had run when the last of `ends_after` was done, and its
time is then not learned from. JSON objects
cannot pass a SubTree port (BT.CPP reads a value in braces as a blackboard key), so `outcomes` and `parameters` go
as arrays (`[{outcome, update, awaits, bindings}]`, `[{name, value}]`). Every port is given, `""` where the leaf has
nothing: under `_autoremap` BT.CPP 4.11.2 does not apply an empty model default, and an empty condition holds.

## The line's time (`timing.h`, plan D80)

Everything that concerns the line (deadlines, polls, pauses, the schedule's time, the journal's and the trace's times) is read from
`timing::Clock` and `timing::Steady` and waited for with `timing::sleepFor`, never from `std::chrono`'s clocks or
`std::this_thread`. By default they are the real clocks. `timing::install` puts another `Time` in their place, before any
thread starts: with `SimulatedTime` a batch runs as fast as its computing allows.

Simulated time stands still while a thread computes and jumps to the next waiting thread's time once none does. A thread that
runs beside the tick loop (a call, a solve) therefore holds a `timing::Working`, made by the thread that starts it. A reschedule
is taken once the solver's own time has passed on the line's clock too, so that solving is not free in simulated time.
What concerns the computer stays on real time: HTTP timeouts, the trace sink's flushing, waiting for a command. BT.CPP's own
`Sleep`, `Delay` and `Timeout` do too: no tree compiled here has them, and one read from an AAS should not.

`SIMULATED_LINE=host:port` connects the controller to a simulated line (`backends/simulated_line`): it keeps the time and answers the
calls, in place of the AAS server's /invoke. Everything else is as at the real line: the AASs are read, the calls built and their
answers read by `AasInvoker`, the state read from and written to the state store, whose observed values the simulation keeps. A JSON
text a line each way, over TCP, exchanged only when no thread of the controller works:

    -> {"hello": true}                                              <- {"now": ns}
    -> {"now": ns, "until": ns, "calls": [{"id", "url", "body"}]}   <- {"now": ns, "answers": [{"id", "status", "body"}]}

The line goes on until `until`, the next time the controller acts by itself or gives a call up, or until it answers a call,
whichever comes first. The controller's clock is held meanwhile: the line must not wait for a request to the controller that reads
it (`/operations/Confirm`). A controller that finds the line gone, or not where it was asked to go, ends. Never set it at a real line.

## The journal (`exec/journal`, plan 4.9)

In the state store's graph `https://smartproductionlab.aau.dk/state/journal` (terms
`https://smartproductionlab.aau.dk/execution/journal#`), what the controller needs after a crash:

| Event | Written | Holds |
| --- | --- | --- |
| unit admitted | when the batch admits it | `process`, `run`, `writer`, `admittedAt` |
| call sent | before the Operation is invoked; a call that cannot be recorded is not made | `unit`, `capability`, `operation`, `subject`s, `inputs`, `sentAt` |
| call answered | after the answer | `status`, `outcome` or `error`, `outputs`, `answeredAt` |
| call without an answer | when the controller waits for it no longer | `unansweredAt`, `message` |
| call confirmed | when a person confirms it (`Confirm`) | `confirmedAt`, `settledAt` |
| call settled | in the same update request as the unit's next write (an `Update` node), with its next call, or at its end | `settledAt` |
| unit ended | when its tree ends | `result`, `endedAt` |
| task failed: its deviation, `<task>/deviation` (D66; spec 17.12) | when its tree fails, before its release and before what the release waits for | `task`, `unit`, `process`, `batch`, `run`, `writer`, `raisedAt`, and the step that failed: `node`, `capability`, `resource`, `check`, `callStatus`, `error`, `message`, `invocation` |

The deviation's `lab:DeviationState` and `lab:Concerns` go to the state graph in the same request; what the release left
held is added to `Concerns` when it has ended. The failed step is the task trace's last failed node, which is kept in
memory without InfluxDB too.

A unit that a Stop or an Abort halts gets one as well, though it did not fail: nobody goes on with it, and it stays where
it is, with all its task holds. It concerns what the task holds and what the unit is on; its `callStatus` is `Cancelled`,
and where a call was under way it names that call, since the resource goes on with it and nobody may be there for the
answer. A unit of which nothing is on the line yet gets none. A controller that is killed raises none.

A call sent and not answered (did the device act?) or answered and not settled (are its effects in the store?), of a
unit not ended, is in question. At Start the controller lists the process's unfinished units and calls in question
(`/health`, `in_question`); reconciling them (quarantine, rebinding an instance to a unit) is phase 8.

**A call without an answer** (`Unanswered`, plan 4.19 (i)) was sent, and nothing says whether the resource acted: no answer in
time, a connection lost, or an HTTP error other than a refusal (a 4xx but 408, or a 503). BaSyx answers 424 to every
delegated call that failed and names the DMP's status in the text; that one decides (400, 404, 500 and 503: nothing was
sent; 502: the resource answered, with an error; 504: not known). It is not journalled as answered, so nothing the unit writes settles it, and no End
effect of it is written. A call that was never sent, was refused, or that the resource reports as failed fails as before.

A failed unit's release waits while a call of the unit is open (`exec/open_calls`): on its way (a halted call goes on to its
answer and its End effects, which decide what the unit holds), or without an answer, until a person has looked at the
resource and confirms the call. Until then the unit keeps its slot and all it holds (the module, the shuttle), a
scheduled batch admits nothing new, and the units under way go on; its deviation is raised at once and names the call, and its turns pass on.
A unit that needs the blocked module waits there for as long as its claim does (`wait_ms`, 15 min) and then fails too.

    curl -X POST http://<controller>:8090/operations/Confirm -H 'Content-Type: application/json' -d '{"Call": "urn:uuid:..."}'

The answer's `release` says whether the release follows. It does not after a Stop or an Abort, or where the controller
was started anew: what the unit holds then stays held, as after any Stop, until a run is started that frees it. An
unanswered call of a release itself does not keep the unit; it stays listed until somebody confirms it, by the controller
while it runs and by the journal at each Start.

**What a task of a run that is gone still holds** (`src/BehaviorTreeController_freeing.cpp`). A device takes commands only
from its occupant, so it refuses a recovery's while the failed task holds it. Started with `Frees`, the tasks the recovery
follows on, a run begins by doing for each what its own release would have done: the unit's calls without an answer are
confirmed (whoever starts it has looked at the resources), each resource the store shows occupied by the task is released, and
what the unit is on is stopped where it runs and taken into Maintenance, all in that task's name (`exec::compile::frees`).
What cannot be let go is logged, and the run then fails at the step that needs it.

## The trace (`trace/trace`, plan D48, 4.15; aas-model's spec 17.10)

With `TRACE_INFLUX_URL` set, the controller records what it runs in InfluxDB (`TRACE_INFLUX_ORG`, `ap2030`;
`TRACE_INFLUX_BUCKET`, `execution`; `TRACE_INFLUX_TOKEN`): the symbolic side, which the DMP does not see. Each point is a
span (`span_id`, `parent_id`, its start as the point's time, `end_ns`, `duration_ms`), written at its start and again at its
end; every point has the run's tags `process`, `run`, `task_kind` (Start's `TaskKind`, else `BT_TASK_KIND`,
`production`), `controller` and `batch`, and `task` (the unit).

| Measurement | One per | Tags | Fields |
| --- | --- | --- | --- |
| `exec_task` | unit, admitted to ended | | status: running, succeeded, failed, halted |
| `exec_node` | `Step`, first tick to end | node, capability, resource, role | status: succeeded, failed, halted; the Skill's outcome, error, invocation, call_status, message |
| `exec_step` | phase of a call | node, phase (`pre`, `start-effects`, `await`, `call`, `invoke`, `reply`, `end-effects`, `post`, `cond-wait`) | invocation on `invoke` |
| `exec_check` | evaluation episode of a condition (`Predicate`, `AwaitQuery`, the call cycle's Pre, Post, awaits) | node, check (`check` port; else the node's name if Pre, Invariant, Post, Guard, Until; Await; Condition) | result, polls, query; when false, `evidence` |

A false check's `evidence` is JSON: for each IRI the check binds, each state variable the store holds of it, with its
provenance record's writer, source (the invocation or the DMP's mapping) and time, read at once since the store keeps no
history. A `Predicate` ticked again within a second (an Invariant under a `ReactiveSequence`) is recorded when its result
changes, not at every tick. Points go to a queue that a thread of its own writes in batches (500 points or every second),
each batch retried up to 5 times; the queue holds at most 100 000 points, the oldest dropped first. Recording never delays
or fails a node: what cannot be written is a gap in history.

## Parts

| Where | What |
| --- | --- |
| `include/controller_config.h` | Parameters: `config/controller_config.yaml` (`${VAR:-default}` expanded), then the environment (`BT_METRICS_DIR`, `BT_REST_API_PORT`, `STATE_STORE_URL`, `TRACE_INFLUX_*`, `BT_TASK_KIND`, `SIMULATED_LINE`); `-g` writes the node models and exits |
| `backends/aas/aas_client` | AAS API: the process AAS's behaviour tree, a submodel element by path |
| `timing` | The line's time (above): the real clocks, or simulated time |
| `backends/simulated_line` | A simulated line that keeps the time and answers the calls (above) |
| `state/state_store` | The state store: SPARQL 1.1 Protocol (ASK, SELECT, UPDATE) against Oxigraph; `bindQuery` binds a compiled query's `$variables` |
| `exec/journal` | The journal of units and calls (above) |
| `trace/trace` | The trace (above): line protocol, the InfluxDB sink, a task's spans, a false check's evidence |
| `exec/compile` | The process graph compiled into the unit's tree: its terms as SPARQL over the store. A term on a derived variable (a shuttle's `Location`) is written as what the variable's `Derivation` in its AAS holds (aas-model's spec 7.2): the controller has no rule of its own for any, and refuses one without. An `Exists` in a condition is asked as a nested pattern: its variable is whatever its Body says of it in the store (spec 5.3). A role whose `Only` names a type AAS is that part (spec 17.1) |
| `bt/tree_view` | How a unit's tree stands, for `GET /units`: its leaves' templates, told once from the tree itself, a letter for each node of a leaf under way, and the branches the unit does not take |
| `exec/units` | What `GET /units` tells of the process and of a unit (the picture itself: `BehaviorTreeController_units.cpp`, taken at most every 200 ms while the trees are ticked) |
| `exec/use` | When a unit uses each resource (above) |
| `bt/turns` | Whose turn it is at each resource, who has it, and what is set aside for a person |
| `exec/claim` | Which instances may be used now (spec 17.5): those whose claim, the capability the role does first, has no Pre term about the resource itself that the store contradicts, and that no other task holds |
| `exec/capability` | A capability resolved from its resource's AAS: SkillInvocation (with the End terms and the AAS elements its operands reference), Operation, outcomes, errors (code to idShort), Subjects |
| `exec/operation` | Invoking an Operation as declared: typed input and in-out variables, references where `AcceptsReference` (D27), outputs read by type |
| `exec/open_calls` | The calls on their way and those without an answer, by task: what a failed unit's release waits for, and `/health`'s `in_question` with what the journal held at Start |
| `http` | One HTTP request per handle, safe from any thread |
| `exec/call` | The SkillInvocation (D40; aas-model's `docs/execution-model.md` section 9, reference evaluator `tests/call_reference.py`): `callInputs` (an Input's `Value`, `ValueReference`, `Formula` or `Fluent`; the `Uuid` supplemental id sends the uuid of a `urn:uuid:` IRI), `callReply` (`ErrorCode` before `Success`; a nonzero code names the SkillError with that code), `callOutcome` (the state after the action: the subjects' state with the End effects that assign overlaid; the one Outcome whose `Condition` holds; `eq`, `neq`, `lt`, `leq`, `gt`, `geq`, `in`, `notin`, `And`, `Or`, `Not`), and a recursive-descent formula evaluator (numbers, `pi`, `+ - * /`, parentheses, `min`, `max`). A Fluent the state does not give fails the call before it is made |

## Build and test

`docker build --target test .` builds the controller with its tests (GoogleTest, `tests/`; warnings are errors) and runs them;
`tests/with_state_store.sh` runs them beside an Oxigraph, with the tests that need a store; `tests/e2e/run.sh` runs the
image on a batch of 4 units, 2 at once, against Oxigraph and a fake AAS repository whose module queues, checks the
journal, leaves a call without an answer and confirms it, kills the controller mid-batch and checks that a fresh one reports what was left in question;
`docker build .` builds the image. The third-party libraries are submodules built in the image's first stage.
