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

#ifndef Engine_ViewerInputLocks_h
#define Engine_ViewerInputLocks_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QString>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A viewer node whose numbered inputs can be locked: input key N, slot N - 1, then pipes
 * the node it is locked to, a node of the viewer's group named by its script name, whatever is
 * selected. The image Viewer and the Curve Viewer both are.
 **/
class ViewerInputLocksI {
public:
    virtual ~ViewerInputLocksI() { }

    /**
     * @brief How many slots can be locked.
     **/
    virtual int getLockableInputCount() const = 0;

    /**
     * @brief The script name of the node slot is locked to, empty if it is not locked.
     **/
    virtual std::string getLockedInput(int slot) const = 0;

    /**
     * @brief Also keeps the viewer's label and colour in step with its locks. Main thread only.
     **/
    virtual void setLockedInput(int slot, const std::string& nodeName) = 0;

    /**
     * @brief Brings the node's label lines and colour in line with the locks. Main thread only.
     **/
    virtual void refreshLockDecoration() = 0;

    /**
     * @brief While the lock colour is on the node, the colour the node has apart from it: returns
     * true with *hasColour false when it has none. Returns false, leaving the outputs alone, when
     * the node's colour is not the lock colour. Saving writes this so the lock grey is never
     * stored as the node's own colour.
     **/
    virtual bool getColourToSave(bool* hasColour, double* rgb) const = 0;

    /**
     * @brief The index among the node's inputs that slot pipes, showing it first if the viewer
     * hides some of its inputs; -1 when there is none. Main thread.
     **/
    virtual int revealLockableInput(int slot) = 0;
};

/**
 * @brief The input locks of node's effect, null when it has none.
 **/
ViewerInputLocksI* viewerInputLocksOf(const NodePtr& node);
const ViewerInputLocksI* viewerInputLocksOf(const EffectInstance* effect);

/**
 * @brief The node slot of viewer, whose locks are locks, is locked to. A lock to a node that is
 * gone, deactivated or cannot be connected to is cleared, and null returned. Main thread.
 **/
NodePtr resolveLockedInput(ViewerInputLocksI& locks, const Node& viewer, int slot);

/**
 * @brief The lines locks shows on its node's label, one "Locked input N to X" per locked slot.
 **/
QString viewerLockLines(const ViewerInputLocksI& locks);

/**
 * @brief label with the lines a viewer writes there, its lock lines and, when withViewing is set,
 * its "Viewing:" line, replaced by lines, which go after what the user wrote.
 **/
QString withViewerLabelLines(QString label, const QString& lines, bool withViewing);

/**
 * @brief The grey a viewer node takes while one of its inputs is locked, and the colour it had
 * before, to give back once none is.
 **/
class ViewerLockColour {
public:
    /**
     * @brief Puts the lock grey on node, or takes it off, as locked says.
     **/
    void update(Node& node, bool locked);

    /**
     * @brief ViewerInputLocksI::getColourToSave() for node.
     **/
    bool getColourToSave(const Node& node, bool* hasColour, double* rgb) const;

private:
    bool _applied = false;
    bool _colourBefore = false;
    double _saved[3] = { 0., 0., 0. };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_ViewerInputLocks_h
