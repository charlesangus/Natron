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

#ifndef Serialization_Ops_OpsPrivate_h
#define Serialization_Ops_OpsPrivate_h

#include "Global/Macros.h"

#include <list>
#include <map>
#include <string>

#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {
namespace OpsDetail {

    /**
     * @brief A copy of node that shares no child with it.
     **/
    NodeSerializationPtr deepCopyNode(const NodeSerialization& node);

    void stripInputsRecursive(NodeSerialization* node);

    struct IndexedNode {
        NodeSerializationPtr node;
        // Null at the project's top level.
        NodeSerializationPtr parent;
    };

    typedef std::map<std::string, IndexedNode> NodeIdIndex;

    /**
     * @brief Adds nodes and everything below them to index by ID. Nodes without an ID are left out.
     * Returns false when an ID is already in the index or appears twice.
     **/
    bool indexNodes(const std::list<NodeSerializationPtr>& nodes, const NodeSerializationPtr& parent, NodeIdIndex* index);

    std::list<NodeSerializationPtr>& siblingsOf(std::list<NodeSerializationPtr>& topLevel, const NodeSerializationPtr& parent);

    /**
     * @brief An input's source: its ID when it has one, its script name otherwise.
     **/
    struct InputRef {
        std::string sourceId;
        std::string sourceName;

        bool operator==(const InputRef&) const = default;
    };

    typedef std::map<std::string, InputRef> NodeInputRefs;
    typedef std::map<NodeSerialization*, NodeInputRefs> InputRefs;

    /**
     * @brief The inputs of every node below topLevel, each source name looked up among the node's
     * siblings first, then in the enclosing groups: a multi-instance child repeats its parent's
     * inputs, which name the parent's siblings.
     **/
    void resolveInputs(const std::list<NodeSerializationPtr>& topLevel, InputRefs* refs);

    /**
     * @brief The project's RFV group among its saved user pages, or null when none was saved.
     **/
    GroupKnobSerialization* findProjectVariablesGroup(ProjectSerialization* project);

    /**
     * @brief The project's RFV group among its saved user pages, added first on the saved Variables
     * page, or on a new one, when none was saved.
     **/
    GroupKnobSerialization* getOrCreateProjectVariablesGroup(ProjectSerialization* project);

    /**
     * @brief Removes the Variables page while it holds only its empty RFV group, as a save does.
     **/
    void dropEmptyProjectVariablesPage(ProjectSerialization* project);

    /**
     * @brief The project's variables, in their group's order.
     **/
    std::list<KnobSerialization> projectVariables(const ProjectSerialization& project);

    /**
     * @brief userPages without the RFV group and its variables, which SetProjectDataOp owns and a
     * project SetUserKnobsOp neither replaces nor reads. The Variables page stays while it holds
     * other knobs, and is left out otherwise, so a project holding only variables has the pages
     * of one holding none.
     **/
    std::list<GroupKnobSerialization> projectUserPagesWithoutVariablesGroup(const std::list<GroupKnobSerialization>& userPages);

} // namespace OpsDetail
} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_Ops_OpsPrivate_h
