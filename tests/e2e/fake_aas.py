"""An AAS repository for the end-to-end test: a process AAS whose Policy holds the tree as a Blob, and a station
whose CapabilityDescription and Skills are laid out as aas-model publishes them (Occupying, Filling, Releasing,
with aas-model's Calls, D40). Invoking a skill behaves like a station with a process queue: Occupy answers once the
unit is at the head, a command for another unit is refused, Release takes the head out. GET /stats tells what the
station saw. After POST /silent the next call gets what BaSyx answers when the DMP had no answer from the device in
time. Standard library only."""

import base64
import hashlib
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

BASE = "https://example.org/aas"
STATION = f"{BASE}/TestStation"
CD = f"{STATION}/submodels/CapabilityDescription"
SKILLS = f"{STATION}/submodels/Skills"
PROCESS = f"{BASE}/TestProcess"
POLICY = f"{PROCESS}/submodels/Policy"
STATE = "https://smartproductionlab.aau.dk/state"

LAB = "https://smartproductionlab.aau.dk/"


def ext(iri):
    return {"type": "ExternalReference", "keys": [{"type": "GlobalReference", "value": iri}]}


def sid(iri):
    return {"semanticId": ext(iri)}


def call(name):
    """The SkillInvocation (D40): the unit's uuid is sent as Uuid, and the command succeeded where State is SUCCESS."""
    subject = ref(("Submodel", CD), ("SubmodelElementCollection", "OfferedCapabilities"),
                  ("SubmodelElementCollection", name), ("SubmodelElementCollection", "CapabilityRelations"),
                  ("SubmodelElementList", "Subjects"), ("ReferenceElement", "1"))
    variable = ref(("Submodel", SKILLS), ("SubmodelElementCollection", COMMANDS[name]),
                   ("SubmodelElementCollection", "Start"), ("Operation", "Start"))
    operation_variable = lambda v: {**variable, "keys": variable["keys"] + [{"type": "Property", "value": v}]}
    return {"idShort": "SkillInvocation", "modelType": "SubmodelElementCollection", **sid(LAB + "execution/SkillInvocation/1/0"), "value": [
        {"idShort": "Inputs", "modelType": "SubmodelElementList", "orderRelevant": True,
         "typeValueListElement": "SubmodelElementCollection", **sid(LAB + "execution/SkillInvocation/Inputs/1/0"), "value": [
             {"modelType": "SubmodelElementCollection", **sid(LAB + "execution/SkillInvocation/Input/1/0"),
              "supplementalSemanticIds": [ext(LAB + "execution/SkillInvocation/Uuid/1/0")], "value": [
                  {"idShort": "Variable", "modelType": "ReferenceElement", "value": operation_variable("Uuid")},
                  {"idShort": "ValueReference", "modelType": "ReferenceElement",
                   **sid(LAB + "execution/Term/ValueReference/1/0"), "value": subject}]}]},
        {"idShort": "Success", "modelType": "SubmodelElementCollection", **sid(LAB + "execution/SkillInvocation/Success/1/0"), "value": [
            {"idShort": "Output", "modelType": "ReferenceElement", "value": operation_variable("State")},
            {"idShort": "Value", "modelType": "Property", "valueType": "xs:string", "value": "SUCCESS"}]}]}


COMMANDS = {"Occupying": "Occupy", "Filling": "Dispense", "Releasing": "Release"}


def call_hash(name):
    """What the controller hashes: sha256 of the SkillInvocation's JSON, compact, keys sorted."""
    text = json.dumps(call(name), sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(text.encode()).hexdigest()


def b64(text):
    return base64.b64encode(text.encode()).decode()


def ref(*keys):
    return {"type": "ModelReference", "keys": [{"type": t, "value": v} for t, v in keys]}


def capability(name):
    return {"idShort": name, "modelType": "SubmodelElementCollection", "value": [
        {"idShort": "Capability", "modelType": "Capability"},
        {"idShort": "CapabilityRelations", "modelType": "SubmodelElementCollection", "value": [
            {"idShort": "RealizedBy", "modelType": "RelationshipElement",
             "first": ref(("Submodel", CD), ("SubmodelElementCollection", "OfferedCapabilities"),
                          ("SubmodelElementCollection", name), ("Capability", "Capability")),
             "second": ref(("Submodel", SKILLS), ("SubmodelElementCollection", COMMANDS[name]))},
            {"idShort": "Subjects", "modelType": "SubmodelElementList", "value": [
                {"modelType": "ReferenceElement", "value": ref(("AssetAdministrationShell", STATION))},
                {"modelType": "ReferenceElement",
                 "value": {"type": "ExternalReference", "keys": [{"type": "GlobalReference",
                                                                   "value": "https://smartproductionlab.aau.dk/Product"}]}}]},
            call(name)]}]}


def operation(command):
    return {"idShort": command, "modelType": "SubmodelElementCollection", "value": [
        {"idShort": "Start", "modelType": "SubmodelElementCollection", "value": [
            {"idShort": "Start", "modelType": "Operation",
             "inoutputVariables": [{"value": {"idShort": "Uuid", "modelType": "Property", "valueType": "xs:string"}}],
             "outputVariables": [{"value": {"idShort": "State", "modelType": "Property", "valueType": "xs:string"}}]}]}]}


def skill(name):
    keys = json.dumps([{"type": "Submodel", "value": CD}, {"type": "SubmodelElementCollection", "value": "OfferedCapabilities"},
                       {"type": "SubmodelElementCollection", "value": name}])
    subjects = json.dumps([{"id": STATION}, {"key": "unit"}])
    return f"<Skill name=\"{name}\" capability='{keys}' subjects='{subjects}' call=\"{call_hash(name)}\"/>"


def update(triple):
    return f'<Update update="INSERT DATA {{ GRAPH &lt;{STATE}&gt; {{ {triple} }} }}" bindings="unit={{unit}}"/>'


TREE = ('<root BTCPP_format="4"><BehaviorTree ID="Unit"><Sequence>'
        + update("$unit &lt;urn:test#admitted&gt; true")
        + skill("Occupying") + skill("Filling")
        + update("$unit &lt;urn:test#filled&gt; true")
        + skill("Releasing")
        + f'<Predicate query="ASK {{ GRAPH &lt;{STATE}&gt; {{ $unit &lt;urn:test#filled&gt; true }} }}" bindings="unit={{unit}}"/>'
        + "</Sequence></BehaviorTree></root>")

SUBMODELS = {
    CD: {"id": CD, "idShort": "CapabilityDescription", "modelType": "Submodel", "submodelElements": [
        {"idShort": "OfferedCapabilities", "modelType": "SubmodelElementCollection",
         "value": [capability(n) for n in COMMANDS]}]},
    SKILLS: {"id": SKILLS, "idShort": "Skills", "modelType": "Submodel",
             "submodelElements": [operation(c) for c in COMMANDS.values()]
             + [{"idShort": "Errors", "modelType": "SubmodelElementCollection", "value": []}]},
    POLICY: {"id": POLICY, "idShort": "Policy", "modelType": "Submodel", "submodelElements": [
        {"idShort": "BehaviourTree", "modelType": "Blob", "contentType": "application/xml", "value": b64(TREE),
         "semanticId": {"type": "ExternalReference",
                        "keys": [{"type": "GlobalReference", "value": "https://www.behaviortree.dev/BehaviourTree"}]}}]},
}
SHELLS = {PROCESS: {"id": PROCESS, "submodels": [ref(("Submodel", POLICY))]}}


class Station:
    def __init__(self):
        self.lock = threading.Condition()
        self.queue = []
        self.stats = {"served": [], "longest_queue": 0, "most_dispensing": 0, "refused": 0}
        self.dispensing = 0

    def command(self, name, uuid):
        with self.lock:
            if name == "Occupy":
                self.queue.append(uuid)
                self.stats["longest_queue"] = max(self.stats["longest_queue"], len(self.queue))
                self.lock.wait_for(lambda: self.queue[0] == uuid)
                return "SUCCESS"
            if not self.queue or self.queue[0] != uuid:
                self.stats["refused"] += 1
                return "FAILURE"
            if name == "Release":
                self.queue.pop(0)
                self.lock.notify_all()
                return "SUCCESS"
            self.dispensing += 1
            self.stats["most_dispensing"] = max(self.stats["most_dispensing"], self.dispensing)
        time.sleep(0.3)
        with self.lock:
            self.dispensing -= 1
            self.stats["served"].append(uuid)
        return "SUCCESS"


STATION_QUEUE = Station()
SILENT = threading.Event()
NO_ANSWER = [{"messageType": "Error", "code": "424", "text": "Unable to delegate the invocation operation on the URI: "
              "'http://dmp:8080/submodels/Skills/invoke' the response code is 504 GATEWAY_TIMEOUT"}]


def unb64(text):
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4)).decode()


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

    def do_GET(self):
        parts = self.path.strip("/").split("/")
        try:
            if parts == ["stats"]:
                return self.reply(200, STATION_QUEUE.stats)
            if parts[0] == "shells":
                return self.reply(200, SHELLS[unb64(parts[1])])
            if parts[0] == "submodels":
                submodel = SUBMODELS[unb64(parts[1])]
                if len(parts) == 2:
                    return self.reply(200, submodel)
                return self.reply(200, element(submodel, parts[3]))
        except (KeyError, StopIteration):
            pass
        self.reply(404, {"error": self.path})

    def do_POST(self):
        parts = self.path.strip("/").split("/")
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if parts == ["silent"]:
            SILENT.set()
            return self.reply(200, {})
        if parts[-1] == "invoke" and SILENT.is_set():
            SILENT.clear()
            return self.reply(424, NO_ANSWER)
        if len(parts) == 5 and parts[0] == "submodels" and parts[4] == "invoke" and unb64(parts[1]) == SKILLS:
            uuid = next(a["value"]["value"] for a in body.get("inoutputArguments", []) if a["value"]["idShort"] == "Uuid")
            state = STATION_QUEUE.command(parts[3].split(".")[0], uuid)
            return self.reply(200, {"success": True, "executionState": "Completed",
                                    "outputArguments": [{"value": {"idShort": "State", "modelType": "Property",
                                                                   "valueType": "xs:string", "value": state}}],
                                    "inoutputArguments": [{"value": {"idShort": "Uuid", "modelType": "Property",
                                                                     "valueType": "xs:string", "value": uuid}}]})
        self.reply(404, {"error": self.path})


if __name__ == "__main__":
    ThreadingHTTPServer(("0.0.0.0", 8081), Handler).serve_forever()
