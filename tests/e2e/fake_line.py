"""A line for the end-to-end test of a recovery: the AASs of tests/fixtures/recovery_envs.json (the recovery's Process and
Task AAS, the line, the table, a shuttle, the operator, the vial) served as the AAS server does, and the devices behind
their skills. A device takes commands from its occupant only, a PackML command only in its states, and drops its occupant
in Maintenance, as planar-controller does; what it reports is in the state store at once, as the DMP writes it.

GET /calls: every call made, in order: [device, skill, session, answer]."""

import base64
import json
import sys
import threading
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

STORE, FIXTURE = sys.argv[1:3]
AAS, LAB = "https://smartproductionlab.aau.dk/aas/", "https://smartproductionlab.aau.dk/semantics/"
STATE = "https://smartproductionlab.aau.dk/state"
ENVS = json.load(open(FIXTURE))
SHELLS = {s["id"]: s for e in ENVS for s in e["assetAdministrationShells"]}
SUBMODELS = {s["id"]: s for e in ENVS for s in e["submodels"]}
CONCEPTS = {c["id"]: c for e in ENVS for c in e.get("conceptDescriptions") or []}
# PackML command -> the states it is taken in, the state it leads to
COMMANDS = {"Clear": ("Aborted", "Stopped"), "Reset": ("Stopped", "Idle"), "Start": ("Idle", "Execute"), "Stop": ("Idle Execute", "Stopped")}
MODES = {"ToMaintenance": "Maintenance", "ToProduction": "Production"}
CALLS, LOCK = [], threading.Lock()


class Device:
    def __init__(self, name):
        self.name, self.state, self.mode, self.occupant = name, None, None, None

    def report(self, **values):
        """The device's variables in the store: property -> value, None where it has none."""
        terms = {p: None if v is None else f"<{v}>" if str(v).startswith("http") else str(v).lower() for p, v in values.items()}
        gone = " ".join(f"<{LAB}{p}>" for p in terms)
        there = " ".join(f"<{AAS}{self.name}> <{LAB}{p}> {t} ." for p, t in terms.items() if t is not None)
        update = (f"DELETE {{ GRAPH <{STATE}> {{ ?s ?p ?o }} }} WHERE {{ VALUES ?s {{ <{AAS}{self.name}> }} VALUES ?p {{ {gone} }} "
                  f"GRAPH <{STATE}> {{ ?s ?p ?o }} }} ;\nINSERT DATA {{ GRAPH <{STATE}> {{ {there} }} }}")
        urllib.request.urlopen(urllib.request.Request(f"{STORE}/update", update.encode(),
                                                      {"Content-Type": "application/sparql-update"}), timeout=10).read()

    def set(self, state=None, mode=None, occupant=None):
        self.state, self.mode, self.occupant = state, mode, occupant
        self.report(PackMLState=state and f"{LAB}PackML{state}", UnitMode=mode and f"{LAB}{mode}Mode", OccupiedBy=occupant)

    def command(self, skill, session, inputs):
        if skill == "Occupy":
            taken = self.occupant in (None, session)
            if taken:
                self.set(self.state, self.mode, session)
            return taken
        if skill == "Release":
            held = self.occupant == session
            if held:
                self.set(self.state, self.mode)
            return held
        if self.occupant not in (None, session):
            return False
        if skill in COMMANDS:
            states, to = COMMANDS[skill]
            if self.state not in states.split():
                return False
            self.set(to, self.mode, self.occupant)
        elif skill in MODES:
            if self.state not in ("Stopped", "Idle", "Aborted"):
                return False
            self.set(self.state, MODES[skill], None if skill == "ToMaintenance" else self.occupant)
        elif skill == "MoveToPosition":
            if self.state != "Execute":
                return False
            self.report(AbsoluteX=float(inputs["X"]), AbsoluteY=float(inputs["Y"]))
        return True                                  # the operator's: done as asked


DEVICES = {n: Device(n) for n in ("PlanarShuttle2", "PlanarTable", "Operator1")}


def element(submodel, dot_path):
    current = submodel
    for name in dot_path.split("."):
        children = current.get("submodelElements") or current.get("value") or []
        current = next(c for c in children if c.get("idShort") == name)
    return current


class Handler(BaseHTTPRequestHandler):
    def reply(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass

    def parts(self):
        return self.path.partition("?")[0].strip("/").split("/")

    @staticmethod
    def of(text):
        return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4)).decode()

    def do_GET(self):
        parts = self.parts()
        kinds = {"shells": SHELLS, "submodels": SUBMODELS, "concept-descriptions": CONCEPTS}
        try:
            if parts == ["calls"]:
                return self.reply(200, CALLS)
            if len(parts) == 1:
                return self.reply(200, {"result": list(kinds[parts[0]].values()), "paging_metadata": {}})
            found = kinds[parts[0]][self.of(parts[1])]
            return self.reply(200, found if len(parts) == 2 else element(found, parts[3]))
        except (KeyError, StopIteration):
            self.reply(404, {"error": self.path})

    def do_POST(self):
        parts = self.parts()
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if parts[0] == "devices":                    # the test sets a device: {state, mode, occupant}
            DEVICES[parts[1]].set(**body)
            return self.reply(200, {})
        submodel = self.of(parts[1])
        device, skill = submodel.removeprefix(AAS).split("/")[0], parts[3].split(".")[0]
        given = {a["value"]["idShort"]: a["value"].get("value") for k in ("inputArguments", "inoutputArguments") for a in body.get(k) or []}
        session = given.get("Uuid") or given.get("Session") or given.get("Task")
        with LOCK:
            done = DEVICES[device].command(skill, session, given)
            CALLS.append([device, skill, session, done])
        answers = {"State": "SUCCESS" if done else "FAILURE", "Accepted": str(done).lower(), "ErrorID": "0" if done else "3", "Outcome": "0"}
        operation = element(SUBMODELS[submodel], parts[3])
        out = [{"value": {**v["value"], "value": answers.get(v["value"]["idShort"], "")}} for v in operation.get("outputVariables") or []]
        inout = [{"value": {**v["value"], "value": given.get(v["value"]["idShort"], "")}} for v in operation.get("inoutputVariables") or []]
        self.reply(200, {"success": True, "executionState": "Completed", "outputArguments": out, "inoutputArguments": inout})


if __name__ == "__main__":
    ThreadingHTTPServer(("0.0.0.0", 8081), Handler).serve_forever()
