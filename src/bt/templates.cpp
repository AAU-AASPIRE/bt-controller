// The leaf templates (plan 4.14 step 7 (c)): every leaf of a process graph is one of two SubTrees, so that the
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
          <EndsAfter name="No earlier than" firsts="{ends_after}" held="{ahead_of}">)";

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
        const std::string claim = R"(
          <Sequence name="Claim">
            <Script name="Claim begins" code="_claim_failed:=false"/>
            <RetryUntilSuccessful name="Until the resource serves the task" num_attempts="-1">
              <Fallback name="Claim attempt">
                <Sequence name="Claim when free">
                  <Script name="Claim clears the error" code="error:=''"/>
                  <AwaitQuery name="Free of other tasks"
                              query="ASK { FILTER NOT EXISTS { GRAPH &lt;)" + state_graph + R"(&gt; { $occupied &lt;)" +
                                  occupied_by + R"(&gt; ?other } FILTER(?other != $task) } }"
                              bindings="occupied={occupies};task={task}" timeout_ms="{wait_ms}" phase="cond-wait" check="Pre"/>)" +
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
          </Sequence>)";

        return std::string(R"(<root BTCPP_format="4">
  <BehaviorTree ID="Leaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <Sequence>)") + CONDITIONS_BEFORE + R"(
        <ReactiveSequence name="While the call runs">)" + INVARIANT + ENDS_AFTER + SKILL + R"(
          </EndsAfter>
        </ReactiveSequence>)" + CONDITIONS_AFTER + R"(
      </Sequence>
    </Step>
  </BehaviorTree>
  <BehaviorTree ID="OccupyLeaf">
    <Step node="{node}" resource="{resource}" role="{role}">
      <WaitTurn name="Turn" resource="{occupies}">
      <Sequence>)" + CONDITIONS_BEFORE + R"(
        <ForceSuccess name="What waits for the turn">
          <Sequence name="The turn has come">
            <ScriptCondition name="Something waits" code="approach != ''"/>
            <Bind name="Free, or with a unit" query="{approach}" bindings="occupied={occupies};task={task}"/>
            <Script name="May begin" code="begun:='ran'"/>
          </Sequence>
        </ForceSuccess>
        <ReactiveSequence name="While the call runs">)" + INVARIANT + ENDS_AFTER + claim + R"(
          </EndsAfter>
        </ReactiveSequence>)" + CONDITIONS_AFTER + R"(
      </Sequence>
      </WaitTurn>
    </Step>
  </BehaviorTree>
  <TreeNodesModel>
    <SubTree ID="Leaf">)" + PORTS + R"(
    </SubTree>
    <SubTree ID="OccupyLeaf">)" + PORTS + R"(
      <input_port name="occupies">the resource the task occupies: its IRI, or {key}</input_port>
      <input_port name="approach" default="">a SELECT on $occupied and $task: a row where what waits for its turn may begin once it has come, its ?held whether another task is on the resource still</input_port>
      <inout_port name="begun">the flag those wait for: "ran"</inout_port>
      <inout_port name="held">that ?held: "true" or "false"</inout_port>
      <input_port name="wait_ms" default="900000">how long to wait for another task to release it (a skill's longest run)</input_port>
      <input_port name="retry_ms" default="200">the pause before a refused claim is made again</input_port>
    </SubTree>
  </TreeNodesModel>
</root>)";
    }
}
