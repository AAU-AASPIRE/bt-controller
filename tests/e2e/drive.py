"""Drives the end-to-end test: Start a batch on the controller, wait until it is complete, then check what the
controller, the state store and the station say. Exits non-zero on the first thing that is not as it should be."""

import json
import sys
import time
import urllib.request

CONTROLLER, AAS, STORE = sys.argv[1:4]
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
call("POST", f"{CONTROLLER}/operations/Start", {"Process": PROCESS, "Quantity": QUANTITY, "Instances": INSTANCES})
most_running = 0
health = {}
deadline = time.time() + 60
while time.time() < deadline:
    health = call("GET", f"{CONTROLLER}/health")
    most_running = max(most_running, (health.get("batch") or {}).get("running", 0))
    if health.get("state") in ("COMPLETE", "ABORTED", "STOPPED"):
        break
    time.sleep(0.05)
print(json.dumps(health))

check(health.get("state") == "COMPLETE", "the batch completed")
batch = health["batch"]
check(batch["admitted"] == QUANTITY and batch["succeeded"] == QUANTITY, f"{QUANTITY} units admitted and made")
check(most_running == INSTANCES, f"{INSTANCES} instances ran at once (the WIP limit), seen {most_running}")

stats = call("GET", f"{AAS}/stats")
check(stats["longest_queue"] >= 2, "units waited in the station's process queue")
check(stats["most_dispensing"] == 1, "the station served one unit at a time")
check(stats["refused"] == 0, "no command came for a unit the station was not serving")
check(len(set(stats["served"])) == QUANTITY, "every unit was dispensed once")

rows = call("POST", f"{STORE}/query", "SELECT ?u WHERE { GRAPH <https://smartproductionlab.aau.dk/state> "
            "{ ?u <urn:test#filled> true . ?u <urn:test#admitted> true } }", "application/sparql-query")
units = {b["u"]["value"] for b in rows["results"]["bindings"]}
check(len(units) == QUANTITY and all(u.startswith("urn:uuid:") for u in units), "the store holds every unit's effects")
check({u[len("urn:uuid:"):] for u in units} == set(stats["served"]), "the units in the store are those the station served")
print("end-to-end: ok")
