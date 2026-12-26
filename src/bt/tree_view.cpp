#include "bt/tree_view.h"

#include <behaviortree_cpp/control_node.h>
#include <behaviortree_cpp/decorator_node.h>

#include <regex>
#include <vector>

namespace bt_run
{
    namespace
    {
        std::vector<const BT::TreeNode *> childrenOf(const BT::TreeNode &node)
        {
            if (const auto *control = dynamic_cast<const BT::ControlNode *>(&node))
                return {control->children().begin(), control->children().end()};
            if (const auto *decorator = dynamic_cast<const BT::DecoratorNode *>(&node); decorator && decorator->child())
                return {decorator->child()};
            return {};
        }

        std::string kind(const BT::TreeNode &node)
        {
            switch (node.type())
            {
            case BT::NodeType::CONTROL:
                return "control";
            case BT::NodeType::CONDITION:
                return "condition";
            case BT::NodeType::ACTION:
                return "action";
            default:
                return "decorator";
            }
        }

        /// The leaf's port a node reads what it does from: "{pre}" of a query, or the first name of a script that asks
        /// whether it is empty ("approach != ''").
        std::string livesBy(const BT::TreeNode &node)
        {
            static const std::regex KEY(R"(^\{(\w+)\}$)"), ASKED(R"(^(\w+) [!=]= ''.*)");
            std::smatch found;
            for (const char *port : {"query", "update", "firsts", "code"})
                if (const auto it = node.config().input_ports.find(port); it != node.config().input_ports.end())
                    if (std::regex_match(it->second, found, std::string(port) == "code" ? ASKED : KEY))
                        return found[1];
            return "";
        }

        nlohmann::json shape(const BT::TreeNode &node)
        {
            nlohmann::json out{{"name", node.name()}, {"type", node.registrationName()}, {"kind", kind(node)}};
            if (const auto of = livesBy(node); !of.empty())
                out["of"] = of;
            for (const auto *child : childrenOf(node))
                out["children"].push_back(shape(*child));
            return out;
        }

        void letters(const BT::TreeNode &node, std::string &out)
        {
            switch (node.status())
            {
            case BT::NodeStatus::RUNNING:
                out += 'R';
                break;
            case BT::NodeStatus::SUCCESS:
                out += 'S';
                break;
            case BT::NodeStatus::FAILURE:
                out += 'F';
                break;
            case BT::NodeStatus::SKIPPED:
                out += 'K';
                break;
            default:
                out += 'I';
            }
            for (const auto *child : childrenOf(node))
                letters(*child, out);
        }

        /// The Step a leaf's template begins with; null for any other subtree.
        const BT::TreeNode *stepOf(const BT::Tree::Subtree &subtree)
        {
            return !subtree.nodes.empty() && subtree.nodes.front()->registrationName() == "Step" ? subtree.nodes.front().get() : nullptr;
        }
    }

    nlohmann::json leafShapes(const BT::Tree &tree)
    {
        auto out = nlohmann::json::object();
        for (const auto &subtree : tree.subtrees)
            if (const auto *step = stepOf(*subtree); step && !out.contains(subtree->tree_ID))
                out[subtree->tree_ID] = shape(*step);
        return out;
    }

    std::map<std::string, std::string> openLeaves(const BT::Tree &tree)
    {
        std::map<std::string, std::string> out;
        for (const auto &subtree : tree.subtrees)
            if (const auto *step = stepOf(*subtree); step && step->status() == BT::NodeStatus::RUNNING)
                if (const auto node = step->getInput<std::string>("node"))
                    letters(*step, out[node.value()]);
        return out;
    }

    std::set<std::size_t> skippedBranches(const BT::Tree &tree)
    {
        std::set<std::size_t> out;
        std::size_t index = 0;
        if (tree.subtrees.empty())
            return out;
        for (const auto &owned : tree.subtrees.front()->nodes)
        {
            const BT::TreeNode &node = *owned; // its config is public only so
            if (node.registrationName() != "After")
                continue;
            if (const auto done = node.getInput<std::string>("done"))
                if (const auto flag = node.config().blackboard->getAnyLocked(done.value()); flag && !flag->empty() && flag->cast<std::string>() == "skipped")
                    out.insert(index);
            ++index;
        }
        return out;
    }
}
