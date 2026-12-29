// The leaf templates (plan 4.14 step 7 (c)): every leaf of a process graph is one of these SubTrees, so that the
// conditions, the effects and the call are put together the same way in every tree, and a compiled tree only says what
// differs from leaf to leaf (its queries, its capability, its subjects).
#include "bt/nodes.h"

namespace bt_nodes
{
    namespace
    {
        // A leaf: Pre, the Start effects, then the call while the Invariant holds (the call writes the End effects of its
        // outcome itself, step 7 (c)), the plan's outcome, Post. A Start effect on an observed variable (a carrier leaves its
        // place, D86) shows only once the call runs: a leaf that started with this one and needs it waits for its Pre as long
        // as this one runs (execution model 17.2). A port the leaf
        // does not need is given empty: an empty condition holds, empty effects write nothing. Given, not left out:
        // BehaviorTree.CPP 4.11.2 does not apply an empty model default under `_autoremap` (xml_parsing.cpp, the
        // `!default_value.empty()` test), so the template would read the task's key of the port's name; a key it
        // does not find is an error, never an empty condition.
        const char *PORTS = R"(
      <input_port name="node" default="">the graph node's id, the step's span in the trace</input_port>
      <input_port name="resource" default="">the instance it runs on (trace)</input_port>
      <input_port name="role" default="">the role the instance fills (trace)</input_port>
      <input_port name="bindings" default="">the leaf's variables: name=IRI or name={key}, ';'-separated</input_port>
      <input_port name="pre" default="">Pre, an ASK</input_port>
      <input_port name="start" default="">the Start effects, an update</input_port>
      <input_port name="pre_awaited" default="">Pre once more where it is waited for while `started_with` run, an ASK</input_port>
      <input_port name="started_with" default="">the done flags of the leaves it started with whose Start effects its Pre may need, ';'-separated</input_port>
      <input_port name="invariant" default="">the Invariant, an ASK, checked while the call runs</input_port>
      <input_port name="post" default="">Post, an ASK</input_port>
      <input_port name="capability">the capability (ModelReference keys, a JSON array)</input_port>
      <input_port name="subjects">its subjects (a JSON array)</input_port>
      <input_port name="call" default="">the SkillInvocation's hash the plan was made with</input_port>
      <input_port name="parameters" default="">the inputs the plan gives, [{name, value}]</input_port>
      <input_port name="results" default="">the blackboard prefix of the answer's outputs and invocation</input_port>
      <input_port name="ends_after" default="">the done flags of the leaves it ends no earlier than, ';'-separated</input_port>
      <input_port name="ahead_of" default="">the held flags of those, ';'-separated</input_port>
      <input_port name="arrives_at" default="">the resources the task is at once it has ended, ';'-separated</input_port>
      <input_port name="outcomes" default="">the End effects by outcome, [{outcome, update, awaits, bindings}]</input_port>
      <input_port name="planned" default="">the outcome the plan assumed ("" without a OneOf)</input_port>)";

        const char *CONDITIONS_BEFORE = R"(
        <AwaitQuery name="Pre awaited" query="{pre_awaited}" bindings="{bindings}" until="{started_with}" timeout_ms="900000"
                    phase="cond-wait" check="Pre"/>
        <Predicate name="Pre" query="{pre}" bindings="{bindings}" check="Pre"/>
        <Update name="Start" update="{start}" bindings="{bindings}"/>)";

        const char *INVARIANT = R"(
          <Predicate name="Invariant" query="{invariant}" bindings="{bindings}" check="Invariant"/>)";

        // Under the Invariant, which is checked while the leaf waits for another's end too (17.2 (4)).
        const char *ENDS_AFTER = R"(
          <EndsAfter name="No earlier than" firsts="{ends_after}" held="{ahead_of}" arrives_at="{arrives_at}">)";

        const char *SKILL = R"(
          <Skill name="Call" capability="{capability}" subjects="{subjects}" call="{call}" parameters="{parameters}"
                 results="{results}" outcomes="{outcomes}" outcome="{outcome}" error="{error}"/>)";

        const char *CONDITIONS_AFTER = R"(
        <ScriptCondition name="Planned outcome" code="planned == '' || outcome == planned"/>
        <Predicate name="Post" query="{post}" bindings="{bindings}" check="Post"/>)";
    }

    std::string leafTemplates(const std::string &state_graph)
    {
        const std::string occupied_by = "https://smartproductionlab.aau.dk/semantics/OccupiedBy";
        // The Occupying of a resource for the task (D45, D50), the whole leaf in the task's turn there by the schedule
        // (WaitTurn, step 7 (b)): a task waiting for its turn checks nothing, writes nothing and asks the store nothing,
        // so every task of a batch can be spawned at once. The call is made once the store shows the resource free
        // of other tasks, and made again while the resource refuses it (NotPermitted: another task took it first and
        // the store does not show it yet); any other failure fails the leaf (open question 24). What waits only for the turn
        // (a StartToStart edge from it: the task's way there, D82) begins as soon as it has come, where nobody is on the
        // resource but a task that leaves by its own graph (`approach`, asked once); else once the resource is occupied.
        const auto claimFor = [&](const std::string &occupant)
        { return R"(
          <Sequence name="Claim">
            <Script name="Claim begins" code="_claim_failed:=false"/>
            <RetryUntilSuccessful name="Until the resource serves the task" num_attempts="-1">
              <Fallback name="Claim attempt">
                <Sequence name="Claim when free">
                  <Script name="Claim clears the error" code="error:=''"/>
                  <AwaitQuery name="Free of other tasks"
                              query="ASK { FILTER NOT EXISTS { GRAPH &lt;)" + state_graph + R"(&gt; { $occupied &lt;)" +
                                  occupied_by + R"(&gt; ?other } FILTER(?other != $)" + occupant + R"() } }"
                              bindings="occupied={occupies};)" + occupant + "={" + occupant + R"(}" timeout_ms="{wait_ms}" phase="cond-wait" check="Pre"/>)" +
                                  std::string(SKILL) + R"(
                </Sequence>
                <Sequence name="Claim failed otherwise">
                  <ScriptCondition name="Not a refusal" code="error != 'NotPermitted'"/>
                  <Script name="Claim gives up" code="_claim_failed:=true"/>
                </Sequence>
                <Sequence name="Claim refused">
                  <Pause name="Claim pauses" msec="{retry_ms}"/>
                  <AlwaysFailure name="Claim again"/>
                </Sequence>
              </Fallback>
            </RetryUntilSuccessful>
            <ScriptCondition name="Claimed" code="_claim_failed == false"/>
          </Sequence>)"; };
        const std::string claim = claimFor("task");
        const auto approach = [](const std::string &occupant)
        { return R"(
        <ForceSuccess name="What waits for the turn">
          <Sequence name="The turn has come">
            <ScriptCondition name="Something waits" code="approach != ''"/>
            <Bind name="Free, or with a unit" query="{approach}" bindings="occupied={occupies};)" + occupant + "={" + occupant + R"(}"/>
            <Script name="May begin" code="begun:='ran'"/>
          </Sequence>
        </ForceSuccess>)"; };
        // Where the graph does not say when a resource is occupied (D93), the run keeps which of its units has what: a use
        // begins (TakeLeaf) in the unit's turn, once no other unit of the run has the resource, and the resource is occupied where it
        // is not already, for `occupant`: the run, which keeps it until its end. It ends once what was there is gone: that is only
        // written down (GiveLeaf), and first said to a resource to which it makes a difference (FreeLeaf: its Dismissing, D94). A
        // resource nothing is called of is only written down (HoldLeaf, GiveLeaf). The unit does not have it where the taking fails.
        const std::string hold = approach("occupant") + R"(
        <Hold name="No other unit has it" resource="{occupies}" held="{held}" timeout_ms="{wait_ms}"/>)";
        const std::string begins = R"(
    <Step node="{node}" resource="{resource}" role="{role}">
      <WaitTurn name="Turn" resource="{occupies}" coming="{coming}">
      <Sequence>)" + hold + R"(
        <Fallback name="Taken, or let go">
        <Sequence name="Take">)", begun = R"(
        </Sequence>
        <Sequence name="Not taken">
          <LetGo name="Let go" resource="{occupies}"/>
          <AlwaysFailure name="Failed"/>
        </Sequence>
        </Fallback>
      </Sequence>
      </WaitTurn>
    </Step>)";
        const std::string serves = R"(
          <Fallback name="It serves whom it is to">
            <Bind name="Already" query="SELECT ?serves WHERE { GRAPH &lt;)" + state_graph + R"(&gt; { $occupied &lt;)" + occupied_by +
                                   R"(&gt; ?serves FILTER(?serves = $occupant) } }" bindings="occupied={occupies};occupant={occupant}"/>)" +
                                   claimFor("occupant") + R"(
          </Fallback>)";
        const std::string let_go = R"(
        <LetGo name="Let go" resource="{occupies}"/>)";
        const std::string call = std::string(R"(
        <ReactiveSequence name="While the call runs">)") + INVARIANT + ENDS_AFTER + SKILL + R"(
          </EndsAfter>
        </ReactiveSequence>)";
        // A resource told that it is needed no longer (D94). That it is not told, or refuses, harms no unit: it stays where it is.
        const std::string told = std::string(R"(
        <ForceSuccess name="Told, where it may be">
          <Sequence>
            <Predicate name="Pre" query="{pre}" bindings="{bindings}" check="Pre"/>
            <Update name="Start" update="{start}" bindings="{bindings}"/>)") + call + CONDITIONS_AFTER + R"(
          </Sequence>
        </ForceSuccess>)";
        const std::string turn_ports = R"(
      <input_port name="occupies">the resource the task occupies: its IRI, or {key}</input_port>
      <input_port name="approach" default="">a SELECT on $occupied and who it is occupied for ($task or $occupant): a row where what waits for its turn may begin once it has come, its ?held whether another task is on the resource still</input_port>
      <inout_port name="begun">the flag those wait for: "ran"</inout_port>
      <inout_port name="held">that ?held: "true" or "false"</inout_port>
      <input_port name="coming" default="">true: a leaf that waits for the turn ends as the task is there; the next task's turn comes then, not before</input_port>
      <input_port name="wait_ms" default="900000">how long to wait for another task to release it (a skill's longest run)</input_port>
      <input_port name="retry_ms" default="200">the pause before a refused claim is made again</input_port>)";
        const std::string take_ports = turn_ports + R"(
      <input_port name="occupant" default="">whom it is occupied for: the run ({session})</input_port>)";
        const std::string give_ports = R"(
      <input_port name="occupies">the resource the task has: its IRI, or {key}</input_port>)";
        const std::string free_ports = give_ports + R"(
      <input_port name="gone" default="">that the unit, and what came with it, is not there any more, an ASK: without it the use does not end</input_port>
      <input_port name="gone_bindings" default="">its variables, as `bindings`</input_port>)";

        return std::string(R"(<root BTCPP_format="4">
  <BehaviorTree ID="Leaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <Sequence>)") + CONDITIONS_BEFORE + call + CONDITIONS_AFTER + R"(
      </Sequence>
    </Step>
  </BehaviorTree>
  <BehaviorTree ID="OccupyLeaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <WaitTurn name="Turn" resource="{occupies}" coming="{coming}">
      <Sequence>)" + CONDITIONS_BEFORE + approach("task") + R"(
        <ReactiveSequence name="While the call runs">)" + INVARIANT + ENDS_AFTER + claim + R"(
          </EndsAfter>
        </ReactiveSequence>)" + CONDITIONS_AFTER + R"(
      </Sequence>
      </WaitTurn>
    </Step>
  </BehaviorTree>
  <BehaviorTree ID="TakeLeaf">)" + begins + R"(
          <Script name="Nothing asked yet" code="outcome:=''; error:=''"/>)" + CONDITIONS_BEFORE + R"(
        <ReactiveSequence name="While the call runs">)" + INVARIANT + ENDS_AFTER + serves + R"(
          </EndsAfter>
        </ReactiveSequence>)" + CONDITIONS_AFTER + begun + R"(
  </BehaviorTree>
  <BehaviorTree ID="HoldLeaf">)" + begins + CONDITIONS_BEFORE + begun + R"(
  </BehaviorTree>
  <BehaviorTree ID="FreeLeaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <Sequence>
        <AwaitQuery name="Gone awaited" query="{pre_awaited}" bindings="{gone_bindings}" until="{started_with}" timeout_ms="900000"
                    phase="cond-wait" check="Pre"/>
        <Predicate name="Gone" query="{gone}" bindings="{gone_bindings}" check="Pre"/>)" + told + let_go + R"(
      </Sequence>
    </Step>
  </BehaviorTree>
  <BehaviorTree ID="TellLeaf">
    <Step node="{node}" resource="{resource}" role="{role}">)" + told + R"(
    </Step>
  </BehaviorTree>
  <BehaviorTree ID="GiveLeaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <Sequence>)" + CONDITIONS_BEFORE + let_go + R"(
      </Sequence>
    </Step>
  </BehaviorTree>
  <TreeNodesModel>
    <SubTree ID="Leaf">)" + PORTS + R"(
    </SubTree>
    <SubTree ID="OccupyLeaf">)" + PORTS + turn_ports + R"(
    </SubTree>
    <SubTree ID="TakeLeaf">)" + PORTS + take_ports + R"(
    </SubTree>
    <SubTree ID="HoldLeaf">)" + PORTS + take_ports + R"(
    </SubTree>
    <SubTree ID="FreeLeaf">)" + PORTS + free_ports + R"(
    </SubTree>
    <SubTree ID="TellLeaf">)" + PORTS + R"(
    </SubTree>
    <SubTree ID="GiveLeaf">)" + PORTS + give_ports + R"(
    </SubTree>
  </TreeNodesModel>
</root>)";
    }
}
