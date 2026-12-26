// What GET /units tells of a unit's tree (bt/tree_view.h): its leaves' templates, how the nodes of an open leaf stand, and the
// branches the unit does not take.
#include "bt/nodes.h"
#include "bt/tree_view.h"

#include <gtest/gtest.h>

#include <functional>

namespace
{
    // The first branch runs its leaf's call, the second is over, the third needs another outcome than the second had.
    const char *TREE = R"(
<root BTCPP_format="4" main_tree_to_execute="Unit">
  <BehaviorTree ID="Unit">
    <Parallel success_count="-1" failure_count="1">
      <After name="a" after="" when="" done="done_00"><SubTree ID="Leaf" node="00 Moving" pre="" ends_after=""/></After>
      <After name="b" after="" when="" done="done_01"><AlwaysSuccess/></After>
      <After name="c" after="done_01" when="outcome_01=Failed" done="done_02"><SubTree ID="Leaf" node="02 Rejecting" pre="" ends_after=""/></After>
    </Parallel>
  </BehaviorTree>
  <BehaviorTree ID="Leaf">
    <Step node="{node}">
      <Sequence>
        <ScriptCondition name="Pre" code="pre == '' || pre == 'met'"/>
        <EndsAfter name="No earlier than" firsts="{ends_after}"><Sleep name="Call" msec="100000"/></EndsAfter>
        <AlwaysSuccess name="Post"/>
      </Sequence>
    </Step>
  </BehaviorTree>
</root>)";

    BT::Tree tree(BT::BehaviorTreeFactory &factory)
    {
        factory.registerNodeType<bt_nodes::Step>("Step");
        factory.registerNodeType<bt_nodes::After>("After");
        factory.registerNodeType<bt_nodes::EndsAfter>("EndsAfter");
        return factory.createTreeFromText(TREE);
    }
}

TEST(TreeView, ALeafsTemplateIsToldOnceWithThePortEachNodeLivesBy)
{
    BT::BehaviorTreeFactory factory;
    const auto shapes = bt_run::leafShapes(tree(factory));
    EXPECT_EQ(shapes, nlohmann::json::parse(R"({"Leaf": {"name": "Step", "type": "Step", "kind": "decorator", "children": [
        {"name": "Sequence", "type": "Sequence", "kind": "control", "children": [
            {"name": "Pre", "type": "ScriptCondition", "kind": "condition", "of": "pre"},
            {"name": "No earlier than", "type": "EndsAfter", "kind": "decorator", "of": "ends_after",
             "children": [{"name": "Call", "type": "Sleep", "kind": "action"}]},
            {"name": "Post", "type": "AlwaysSuccess", "kind": "action"}]}]}})"));
}

TEST(TreeView, TheTemplatesNodesSayWhichPortTheyLiveBy)
{
    bt_nodes::NodeContext context;
    BT::BehaviorTreeFactory factory;
    bt_nodes::registerNodes(factory, context);
    std::function<void(const nlohmann::json &, std::map<std::string, std::string> &)> collect =
        [&](const nlohmann::json &node, std::map<std::string, std::string> &out)
    {
        if (node.contains("of"))
            out[node["name"]] = node["of"];
        for (const auto &child : node.value("children", nlohmann::json::array()))
            collect(child, out);
    };
    std::map<std::string, std::string> leaf{{"Pre awaited", "pre_awaited"}, {"Pre", "pre"}, {"Start", "start"}, {"Invariant", "invariant"},
                                            {"No earlier than", "ends_after"}, {"Planned outcome", "planned"}, {"Post", "post"}}, found;
    collect(bt_run::leafShapes(factory.createTree("Leaf")).at("Leaf"), found);
    EXPECT_EQ(found, leaf);
    found.clear();
    collect(bt_run::leafShapes(factory.createTree("OccupyLeaf")).at("OccupyLeaf"), found);
    leaf.insert({{"Something waits", "approach"}, {"Free, or with a unit", "approach"}});
    EXPECT_EQ(found, leaf);
}

TEST(TreeView, AnOpenLeafSaysHowEachOfItsNodesStandsAndABranchNotTakenIsNamed)
{
    BT::BehaviorTreeFactory factory;
    auto running = tree(factory);
    EXPECT_TRUE(bt_run::openLeaves(running).empty());
    EXPECT_TRUE(bt_run::skippedBranches(running).empty());
    running.tickExactlyOnce();
    // Step, Sequence, Pre, No earlier than, Call, Post
    EXPECT_EQ(bt_run::openLeaves(running), (std::map<std::string, std::string>{{"00 Moving", "RRSRRI"}}));
    EXPECT_EQ(bt_run::skippedBranches(running), std::set<std::size_t>{2});
    running.haltTree();
    EXPECT_TRUE(bt_run::openLeaves(running).empty());
}
