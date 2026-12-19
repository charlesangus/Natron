/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#include "Serialization/Ops/OpsPrivate.h"

#include <algorithm>
#include <set>
#include <vector>

NATRON_NAMESPACE_ENTER
namespace Serialization {
namespace OpsDetail {

    NodeSerializationPtr
    deepCopyNode(const NodeSerialization& node)
    {
        NodeSerializationPtr copy = std::make_shared<NodeSerialization>(node);
        for (NodeSerializationPtr& child : copy->children) {
            child = deepCopyNode(*child);
        }

        return copy;
    }

    void
    stripInputsRecursive(NodeSerialization* node)
    {
        node->inputs.clear();
        for (const NodeSerializationPtr& child : node->children) {
            stripInputsRecursive(child.get());
        }
    }

    bool
    indexNodes(const std::list<NodeSerializationPtr>& nodes,
               const NodeSerializationPtr& parent,
               NodeIdIndex* index)
    {
        bool unique = true;
        for (const NodeSerializationPtr& node : nodes) {
            if (!node->id.empty() && !index->emplace(node->id, IndexedNode { node, parent }).second) {
                unique = false;
            }
            if (!indexNodes(node->children, node, index)) {
                unique = false;
            }
        }

        return unique;
    }

    std::list<NodeSerializationPtr>&
    siblingsOf(std::list<NodeSerializationPtr>& topLevel,
               const NodeSerializationPtr& parent)
    {
        return parent ? parent->children : topLevel;
    }

    namespace {

        void
        resolveInScopes(const std::list<NodeSerializationPtr>& nodes,
                        std::vector<const std::list<NodeSerializationPtr>*>* scopes,
                        InputRefs* refs)
        {
            scopes->push_back(&nodes);
            for (const NodeSerializationPtr& node : nodes) {
                NodeInputRefs& inputs = (*refs)[node.get()];
                for (const std::pair<const std::string, std::string>& input : node->inputs) {
                    InputRef ref { std::string(), input.second };
                    bool found = false;
                    for (auto scope = scopes->rbegin(); !found && (scope != scopes->rend()); ++scope) {
                        for (const NodeSerializationPtr& candidate : **scope) {
                            if (candidate->scriptName == input.second) {
                                ref.sourceId = candidate->id;
                                found = true;
                                break;
                            }
                        }
                    }
                    if (!ref.sourceId.empty()) {
                        ref.sourceName.clear();
                    }
                    inputs[input.first] = ref;
                }
                resolveInScopes(node->children, scopes, refs);
            }
            scopes->pop_back();
        }

    } // namespace

    void
    resolveInputs(const std::list<NodeSerializationPtr>& topLevel,
                  InputRefs* refs)
    {
        std::vector<const std::list<NodeSerializationPtr>*> scopes;
        resolveInScopes(topLevel, &scopes, refs);
    }

    GroupKnobSerialization* findProjectVariablesGroup(ProjectSerialization* project)
    {
        for (GroupKnobSerialization& page : project->userPages) {
            for (GroupKnobChildSerialization& child : page.children) {
                if (child.isGroup && child.group.isRFVGroup) {
                    return &child.group;
                }
            }
        }

        return nullptr;
    }

    GroupKnobSerialization* getOrCreateProjectVariablesGroup(ProjectSerialization* project)
    {
        GroupKnobSerialization* found = findProjectVariablesGroup(project);
        if (found) {
            return found;
        }
        GroupKnobChildSerialization group;
        group.isGroup = true;
        group.group.name = "projectVariables";
        group.group.label = "Project Variables";
        group.group.isOpened = true;
        group.group.isRFVGroup = true;
        // Every project creates the group first on its page, before any knob the user adds there.
        for (GroupKnobSerialization& page : project->userPages) {
            if (page.name == "variables") {
                page.children.push_front(group);

                return &page.children.front().group;
            }
        }
        // The names of the page and group every project creates, which a load refills, saved as
        // a save of a project holding a variable has them.
        GroupKnobSerialization page;
        page.name = "variables";
        page.label = "Variables";
        page.children.push_back(group);
        // The saved pages are in page order, and without a saved order the Variables page comes
        // before every other user page.
        std::list<GroupKnobSerialization>::iterator at = project->userPages.begin();
        const std::list<std::string>& order = project->pagesOrder;
        const std::list<std::string>::const_iterator variablesAt = std::find(order.begin(), order.end(), page.name);
        if (variablesAt != order.end()) {
            const std::set<std::string> before(order.begin(), variablesAt);
            while ((at != project->userPages.end()) && before.count(at->name)) {
                ++at;
            }
        }

        return &project->userPages.insert(at, page)->children.front().group;
    }

    void dropEmptyProjectVariablesPage(ProjectSerialization* project)
    {
        project->userPages.remove_if([](const GroupKnobSerialization& page) {
            if ((page.name != "variables") || (page.children.size() != 1)) {
                return false;
            }
            const GroupKnobChildSerialization& child = page.children.front();

            return child.isGroup && child.group.children.empty() && (child.group.name == "projectVariables");
        });
    }

    std::list<KnobSerialization> projectVariables(const ProjectSerialization& project)
    {
        std::list<KnobSerialization> variables;
        GroupKnobSerialization* group = findProjectVariablesGroup(const_cast<ProjectSerialization*>(&project));
        if (group) {
            for (const GroupKnobChildSerialization& child : group->children) {
                if (!child.isGroup) {
                    variables.push_back(child.knob);
                }
            }
        }

        return variables;
    }

    namespace {

        void dropVariablesGroups(std::list<GroupKnobChildSerialization>* children)
        {
            for (std::list<GroupKnobChildSerialization>::iterator it = children->begin(); it != children->end();) {
                if (it->isGroup && it->group.isRFVGroup) {
                    it = children->erase(it);
                    continue;
                }
                if (it->isGroup) {
                    dropVariablesGroups(&it->group.children);
                }
                ++it;
            }
        }

    } // namespace

    std::list<GroupKnobSerialization> projectUserPagesWithoutVariablesGroup(const std::list<GroupKnobSerialization>& userPages)
    {
        std::list<GroupKnobSerialization> pages = userPages;
        for (GroupKnobSerialization& page : pages) {
            dropVariablesGroups(&page.children);
        }
        pages.remove_if([](const GroupKnobSerialization& page) {
            return (page.name == "variables") && page.children.empty();
        });

        return pages;
    }

} // namespace OpsDetail
} // namespace Serialization
NATRON_NAMESPACE_EXIT
