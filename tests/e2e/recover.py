"""Drives the end-to-end test of a recovery (fake_line.py): an order was aborted with a call of a vial without an answer,
so its task still holds the shuttle the vial is on. The recovery is refused; started with the task to free, it runs."""

import json
import sys
import time
import urllib.request

CONTROLLER, LINE, STORE = sys.argv[1:4]
AAS, LAB = "https://smartproductionlab.aau.dk/aas/", "https://smartproductionlab.aau.dk/semantics/"
STATE, J = "https://smartproductionlab.aau.dk/state", "https://smartproductionlab.aau.dk/execution/journal#"
JOURNAL, SHUTTLE = f"{STATE}/journal", f"{AAS}PlanarShuttle2"
SERVICE_POINT = f"{AAS}AAUFillingLine/submodels/Variables#Measurements.Coordinates.Service"
PROCESS, ORDER = f"{AAS}Order9999Recovery01Process", f"{AAS}Order9999Process"
FAILED, UNIT, CALL = f"{ORDER}/tasks/1", "urn:uuid:00000000-0000-4000-8000-000000000001", "urn:uuid:00000000-0000-4000-8000-000000000002"


def call(method, url, body=None, content_type="application/json"):
    data = body.encode() if isinstance(body, str) else (json.dumps(body).encode() if body is not None else None)
    request = urllib.request.Request(url, data=data, method=method, headers={"Content-Type": content_type,
                                                                              "Accept": "application/json, application/sparql-results+json"})
    with urllib.request.urlopen(request, timeout=10) as response:
        return json.loads(response.read() or b"null")


def check(condition, what):
    print(("ok   " if condition else "FAIL ") + what)
    if not condition:
        sys.exit(1)


def value(subject, name):
    rows = call("POST", f"{STORE}/query", f"SELECT ?o WHERE {{ GRAPH <{STATE}> {{ <{subject}> <{LAB}{name}> ?o }} }}",
                "application/sparql-query")["results"]["bindings"]
    return rows[0]["o"]["value"].removeprefix(LAB) if rows else None


def run(**start):
    """Start the controller and wait for its end: its state, the batch and the calls the devices got."""
    before = len(call("GET", f"{LINE}/calls"))
    for wanted, ask in (("IDLE", "Reset"), ("COMPLETE", None)):
        for _ in range(900):
            try:
                health = call("GET", f"{CONTROLLER}/health")
            except OSError:
                health = {}
            if health.get("state") in (wanted, "ABORTED"):
                break
            if ask and health:
                call("POST", f"{CONTROLLER}/operations/{ask}", {})
            time.sleep(0.1)
        if ask:
            call("POST", f"{CONTROLLER}/operations/Start", {"Unit": UNIT, "TaskKind": "maintenance", **start})
            time.sleep(0.5)
    calls = call("GET", f"{LINE}/calls")[before:]
    print(json.dumps(health), *(f"\n     {d} {s} {'by the failed task' if t == FAILED else 'by the recovery'} {'' if ok else 'REFUSED'}"
                                for d, s, t, ok in calls))
    return health, calls


for name, there in {"PlanarTable": {"state": "Execute", "mode": "Production"}, "Operator1": {},
                    "PlanarShuttle2": {"state": "Execute", "mode": "Production", "occupant": FAILED}}.items():
    call("POST", f"{LINE}/devices/{name}", there)
update = f"""INSERT DATA {{ GRAPH <{STATE}> {{
  <{SHUTTLE}> <{LAB}Occupancy> 1.0 ; <{LAB}AbsoluteX> 300.0 ; <{LAB}AbsoluteY> 210.0 ; <{LAB}AbsoluteYaw> 0.0 ; <{LAB}Landed> false .
  <{SERVICE_POINT}> <{LAB}AbsoluteX> 660.0 ; <{LAB}AbsoluteY> 420.0 ; <{LAB}AbsoluteYaw> 0.0 .
  <{AAS}Operator1> <{LAB}Available> true . <{UNIT}> <{LAB}HeldBy> <{SHUTTLE}> ; <{LAB}Rejected> false . }}
  GRAPH <{JOURNAL}> {{ <{UNIT}> <{J}process> <{ORDER}> . <{CALL}> <{J}unit> <{UNIT}> ; <{J}writer> "bt:before" ;
  <{J}capability> "MoveToPosition" ; <{J}sentAt> "2026-12-25T23:40:27Z"^^<http://www.w3.org/2001/XMLSchema#dateTime> ;
  <{J}unansweredAt> "2026-12-25T23:40:47Z"^^<http://www.w3.org/2001/XMLSchema#dateTime> }} }}"""
urllib.request.urlopen(urllib.request.Request(f"{STORE}/update", update.encode(), {"Content-Type": "application/sparql-update"}), timeout=10).read()

health, calls = run(Process=PROCESS)
check(health["batch"]["failed"] == 1 and not any(ok for d, _, _, ok in calls if d == "PlanarShuttle2"),
      "the shuttle refuses the recovery what its occupant alone may ask")

health, calls = run(Process=PROCESS, Frees=[FAILED])
check([c[1:] for c in calls[:2]] == [["Stop", FAILED, True], ["ToMaintenance", FAILED, True]],
      "the failed task first stops the shuttle and takes it into Maintenance, which frees it")
check(all(c[2] != FAILED for c in calls[2:]) and all(c[3] for c in calls), "then the recovery runs, refused by nobody")
check(health.get("state") == "COMPLETE" and health["batch"]["succeeded"] == 1, "it succeeds")
check(value(UNIT, "HeldBy") != SHUTTLE and float(value(SHUTTLE, "Occupancy")) == 0, "the vial is off the shuttle")
check((value(SHUTTLE, "PackMLState"), value(SHUTTLE, "UnitMode"), value(SHUTTLE, "OccupiedBy")) == ("PackMLExecute", "ProductionMode", None),
      "the shuttle is back in production, free")
confirmed = call("POST", f"{STORE}/query", f"ASK {{ GRAPH <{JOURNAL}> {{ <{CALL}> <{J}confirmedAt> ?at ; <{J}settledAt> ?s }} }}",
                 "application/sparql-query")["boolean"]
check(confirmed, "the call without an answer is confirmed")

call("POST", f"{LINE}/devices/Operator1", {"occupant": FAILED})
health, calls = run(Process=PROCESS, Frees=[FAILED], Quantity=0)
check(health.get("state") == "COMPLETE" and calls == [["Operator1", "Release", FAILED, True]], "with nothing to run, what it held is only let go")
print("recovery: ok")
