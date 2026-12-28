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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PyNodeGroup.h"

#include <cassert>
#include <stdexcept>

#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/PyNode.h"
#include "Engine/PyParameter.h" // lockOrRaise
NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

Group::Group()
    : _collection()
{
}

void
Group::init(const NodeCollectionPtr& collection)
{
    _collection = collection;
}

Group::~Group()
{
}

NodeCollectionPtr
Group::getLiveCollection() const
{
    if (isUnsetReference(_collection)) {
        return NodeCollectionPtr();
    }

    return lockOrRaise(_collection, "node");
}

Effect*
Group::getNode(const QString& fullySpecifiedName) const
{
    NodeCollectionPtr collection = getLiveCollection();

    if (!collection) {
        return 0;
    }
    NodePtr node = collection->getNodeByFullySpecifiedName(fullySpecifiedName.toStdString());
    if ( node && node->isActivated() ) {
        return new Effect(node);
    } else {
        return NULL;
    }
}

std::list<Effect*>
Group::getChildren() const
{
    std::list<Effect*> ret;

    NodeCollectionPtr collection = getLiveCollection();

    if (!collection) {
        return ret;
    }

    NodesList nodes = collection->getNodes();

    for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
        // Out-of-project helpers (snapshot readers, tracker internals) are not saved with the
        // project, so scripts must not see them as part of the graph either.
        if ((*it)->isActivated() && (*it)->getParentMultiInstanceName().empty() && (*it)->isPartOfProject()) {
            ret.push_back( new Effect(*it) );
        }
    }

    return ret;
}

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT
