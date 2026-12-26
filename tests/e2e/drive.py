"""Drives the end-to-end test: Start a batch on the controller, wait until it is complete, then check what the
controller, the state store and the module say. Exits non-zero on the first thing that is not as it should be."""

import json
import sys
import time
import urllib.error
import urllib.request

MODE, CONTROLLER, AAS, STORE = sys.argv[1:5]
QUANTITY, INSTANCES = 4, 2
PROCESS = "https://example.org/aas/TestProcess"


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


JOURNAL = "https://smartproductionlab.aau.dk/state/journal"
J = "https://smartproductionlab.aau.dk/execution/journal#"


def sparql(query):
    return call("POST", f"{STORE}/query", query, "application/sparql-query")["results"]["bindings"]


def start(quantity, instances):
    for _ in range(100):
        try:
            call("GET", f"{CONTROLLER}/health")
            break
        except OSError:
            time.sleep(0.2)
    # PackML: the controller comes up STOPPED; Reset brings it to IDLE, where Start applies.
    call("POST", f"{CONTROLLER}/operations/Reset", {})
    for _ in range(100):
        if call("GET", f"{CONTROLLER}/health").get("state") == "IDLE":
            break
        time.sleep(0.05)
    call("POST", f"{CONTROLLER}/operations/Start", {"Process": PROCESS, "Quantity": quantity, "Instances": instances})


if MODE == "start":
    # Start a batch and return once two units are under way (the controller is then killed by run.sh).
    start(QUANTITY, INSTANCES)
    deadline = time.time() + 20
    while time.time() < deadline:
        batch = call("GET", f"{CONTROLLER}/health").get("batch") or {}
        if batch.get("running", 0) == INSTANCES and batch.get("admitted", 0) >= INSTANCES:
            print("two units under way: " + json.dumps(batch))
            sys.exit(0)
        time.sleep(0.02)
    check(False, "two units under way")

if MODE == "unanswered":
    # A call that gets no answer: its unit fails, and keeps its slot until a person has confirmed the call.
    call("POST", f"{AAS}/silent", {})
    start(1, 1)
    health = {}
    for _ in range(200):
        health = call("GET", f"{CONTROLLER}/health")
        if (health.get("in_question") or {}).get("calls"):
            break
        time.sleep(0.05)
    print(json.dumps(health.get("in_question")))
    calls = (health.get("in_question") or {}).get("calls", [])
    check(len(calls) == 1 and "504" in calls[0].get("message", ""), "/health lists the call without an answer")
    time.sleep(1)
    health = call("GET", f"{CONTROLLER}/health")
    check(health.get("state") == "EXECUTE" and health["batch"]["running"] == 1, "its unit is not released")
    units = call("GET", f"{CONTROLLER}/units")["units"]
    check(len(units) == 1 and units[0]["state"] == "releasing" and "confirm" in units[0].get("release_waits", ""),
          f"/units says that it failed and what its release waits for ({units})")
    raised = sparql(f"SELECT ?d WHERE {{ GRAPH <{JOURNAL}> {{ ?d <{J}process> <{PROCESS}> ; <{J}raisedAt> ?at }} }}")
    check(len(raised) == 1, "its deviation is raised already")
    try:
        call("POST", f"{CONTROLLER}/operations/Confirm", {"Call": "urn:uuid:00000000-0000-0000-0000-000000000000"})
        check(False, "a call that is not in question cannot be confirmed")
    except urllib.error.HTTPError as error:
        check(error.code == 404, "a call that is not in question cannot be confirmed")
    confirmed = call("POST", f"{CONTROLLER}/operations/Confirm", {"Call": calls[0]["call"]})
    check(confirmed.get("release") == "follows", f"confirmed, the release follows ({confirmed})")
    for _ in range(100):
        health = call("GET", f"{CONTROLLER}/health")
        if health.get("state") == "COMPLETE":
            break
        time.sleep(0.05)
    check(health.get("state") == "COMPLETE" and health["batch"]["failed"] == 1, "confirmed, the unit ends, failed")
    check("in_question" not in health, "and nothing is in question")
    settled = sparql(f"SELECT ?at WHERE {{ GRAPH <{JOURNAL}> {{ <{calls[0]['call']}> <{J}confirmedAt> ?at ; <{J}settledAt> ?s }} }}")
    check(len(settled) == 1, "the journal has it confirmed and settled")
    print("no answer: ok")
    sys.exit(0)

if MODE == "aborted":
    # An Abort with units under way and nothing failed: each is an open deviation, since nobody goes on with it.
    known = {b["d"]["value"] for b in sparql(f"SELECT ?d WHERE {{ GRAPH <{JOURNAL}> {{ ?d <{J}raisedAt> ?at }} }}")}
    earlier = {b["u"]["value"] for b in sparql(f"SELECT ?u WHERE {{ GRAPH <{JOURNAL}> {{ ?u <{J}process> <{PROCESS}> }} }}")}
    start(QUANTITY, INSTANCES)
    under_way = set()
    for _ in range(200):
        # a call each, sent and not answered yet
        under_way = {b["u"]["value"] for b in sparql(f"SELECT ?u WHERE {{ GRAPH <{JOURNAL}> {{ ?u <{J}process> <{PROCESS}> . "
                                                      f"?c <{J}unit> ?u ; <{J}sentAt> ?s . FILTER NOT EXISTS {{ ?c <{J}answeredAt>|<{J}settledAt> ?a }} "
                                                      f"FILTER NOT EXISTS {{ ?u <{J}endedAt> ?e }} }} }}")} - earlier
        if len(under_way) == INSTANCES:
            break
        time.sleep(0.01)
    check(len(under_way) == INSTANCES, f"{INSTANCES} units have a call under way")
    call("POST", f"{CONTROLLER}/operations/Abort", {})
    raised = []
    for _ in range(100):
        raised = [b for b in sparql(f"SELECT ?d ?task ?status ?capability ?message WHERE {{ GRAPH <{JOURNAL}> {{ ?d <{J}raisedAt> ?at ; <{J}task> ?task ; "
                                    f"<{J}callStatus> ?status ; <{J}message> ?message . OPTIONAL {{ ?d <{J}capability> ?capability }} }} "
                                    f"GRAPH <https://smartproductionlab.aau.dk/state> {{ ?d <https://smartproductionlab.aau.dk/semantics/DeviationState> "
                                    f"<https://smartproductionlab.aau.dk/semantics/DeviationOpen> }} }}") if b["d"]["value"] not in known]
        if len(raised) >= INSTANCES:
            break
        time.sleep(0.05)
    print(json.dumps(raised))
    check(len({b["task"]["value"] for b in raised}) == len(raised) == INSTANCES, "each of them is an open deviation")
    check(all(b["status"]["value"] == "Cancelled" and "aborted" in b["message"]["value"] for b in raised), "it says that the run was aborted")
    check(any("OfferedCapabilities" in b.get("capability", {}).get("value", "") for b in raised), "and which call was under way")
    print("aborted: ok")
    sys.exit(0)

if MODE == "in-question":
    # A fresh controller, after the last one was killed: Start reports what the journal holds of that run.
    killed = {b["u"]["value"] for b in sparql(f"SELECT ?u WHERE {{ GRAPH <{JOURNAL}> {{ ?u <{J}process> <{PROCESS}> ; <{J}admittedAt> ?a . "
                                                f"FILTER NOT EXISTS {{ ?u <{J}endedAt> ?e }} }} }}")}
    start(1, 1)
    health = {}
    for _ in range(100):
        health = call("GET", f"{CONTROLLER}/health")
        if health.get("state") == "EXECUTE":
            break
        time.sleep(0.05)
    print(json.dumps(health.get("in_question")))
    question = health.get("in_question") or {}
    check(len(killed) >= 2, f"the journal holds the killed run's unfinished units ({len(killed)})")
    check(set(question.get("units", [])) >= killed, "Start reports them")
    calls = question.get("calls", [])
    check(len(calls) >= 1 and all(c["unit"] in killed for c in calls), f"and their calls in question ({len(calls)})")
    call("POST", f"{CONTROLLER}/operations/Abort", {})
    print("crash: ok")
    sys.exit(0)

start(QUANTITY, INSTANCES)
most_running = most_listed = 0
health = {}
deadline = time.time() + 60
while time.time() < deadline:
    health = call("GET", f"{CONTROLLER}/health")
    most_running = max(most_running, (health.get("batch") or {}).get("running", 0))
    most_listed = max(most_listed, sum(u["state"] == "running" for u in call("GET", f"{CONTROLLER}/units").get("units", [])))
    if health.get("state") in ("COMPLETE", "ABORTED", "STOPPED"):
        break
    time.sleep(0.05)
print(json.dumps(health))

check(health.get("state") == "COMPLETE", "the batch completed")
units = call("GET", f"{CONTROLLER}/units")
check(most_listed == INSTANCES and [u["state"] for u in units["units"]] == ["succeeded"] * QUANTITY and units["to_come"] == 0,
      f"/units listed those running ({most_listed} at once) and how each ended")
batch = health["batch"]
check(batch["admitted"] == QUANTITY and batch["succeeded"] == QUANTITY, f"{QUANTITY} units admitted and made")
check(most_running == INSTANCES, f"{INSTANCES} instances ran at once (the WIP limit), seen {most_running}")

stats = call("GET", f"{AAS}/stats")
check(stats["longest_queue"] >= 2, "units waited in the module's process queue")
check(stats["most_dispensing"] == 1, "the module served one unit at a time")
check(stats["refused"] == 0, "no command came for a unit the module was not serving")
check(len(set(stats["served"])) == QUANTITY, "every unit was dispensed once")

rows = call("POST", f"{STORE}/query", "SELECT ?u WHERE { GRAPH <https://smartproductionlab.aau.dk/state> "
            "{ ?u <urn:test#filled> true . ?u <urn:test#admitted> true } }", "application/sparql-query")
units = {b["u"]["value"] for b in rows["results"]["bindings"]}
check(len(units) == QUANTITY and all(u.startswith("urn:uuid:") for u in units), "the store holds every unit's effects")
check({u[len("urn:uuid:"):] for u in units} == set(stats["served"]), "the units in the store are those the module served")
ended = sparql(f"SELECT ?u ?r WHERE {{ GRAPH <{JOURNAL}> {{ ?u <{J}process> <{PROCESS}> ; <{J}result> ?r }} }}")
check(sorted(b["r"]["value"] for b in ended if b["u"]["value"] in units) == ["SUCCESS"] * QUANTITY,
      "the journal has every unit ended, succeeded")
journal_calls = sparql(f"SELECT ?c ?answered ?settled WHERE {{ GRAPH <{JOURNAL}> {{ ?c <{J}sentAt> ?s ; <{J}unit> ?u . "
                       f"OPTIONAL {{ ?c <{J}answeredAt> ?answered }} OPTIONAL {{ ?c <{J}settledAt> ?settled }} "
                       f"VALUES ?u {{ {' '.join('<' + u + '>' for u in units)} }} }} }}")
check(len(journal_calls) == 3 * QUANTITY, f"the journal has every call ({len(journal_calls)})")
check(all("answered" in b and "settled" in b for b in journal_calls), "every call answered and settled")
print("end-to-end: ok")
