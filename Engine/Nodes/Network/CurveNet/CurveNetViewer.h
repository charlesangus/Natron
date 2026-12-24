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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetViewer_h
#define Engine_Nodes_Network_CurveNet_CurveNetViewer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QMetaObject>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/ViewerInputLocks.h"

#define PLUGINID_CURVE_VIEWER "curve_Viewer"
#define kCurveNetViewerParamShownInput "shownInput"

NATRON_NAMESPACE_ENTER

/**
 * @brief Picks what the Curve Editor shows of the curve network that holds it: the curves
 * connected to its shown input, one of up to kInputCount numbered inputs. It reads
 * its inputs only for that, has no output and is never cooked.
 **/
class CurveNetViewer
    : public NetworkNode,
      public ViewerInputLocksI {
public:
    static constexpr int kInputCount = 10;

    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetViewer(NodePtr node);

    virtual ~CurveNetViewer();

    /**
     * @brief The port of input number, from 1 to kInputCount.
     **/
    static std::string inputPortName(int number);

    /**
     * @brief The number of the shown input, from 1 to kInputCount.
     **/
    int getShownInput() const WARN_UNUSED_RETURN;

    /**
     * @brief Shows input number, clamped to the inputs there are. Main thread.
     **/
    void setShownInput(int number);

    /**
     * @brief The node connected to the shown input; null when its port is hidden or nothing is
     * connected. Main thread.
     **/
    NodePtr getShownInputNode() const WARN_UNUSED_RETURN;

    /**
     * @brief The index among the node's inputs of input number's port, showing the port first
     * when it is hidden; -1 when there is no such input. Main thread.
     **/
    int revealInput(int number);

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief True: a viewer's pipes show only while it is selected.
     **/
    virtual bool hidesInputsByDefault() const OVERRIDE FINAL
    {
        return true;
    }

    /**
     * @brief kInputCount: slot N - 1 is input N, whichever port index it has.
     **/
    virtual int getLockableInputCount() const OVERRIDE FINAL;

    virtual std::string getLockedInput(int slot) const OVERRIDE FINAL;

    virtual void setLockedInput(int slot, const std::string& nodeName) OVERRIDE FINAL;

    /**
     * @brief Also writes the "Viewing:" line, naming the shown input's node, ahead of the lock lines.
     **/
    virtual void refreshLockDecoration() OVERRIDE FINAL;

    virtual bool getColourToSave(bool* hasColour, double* rgb) const OVERRIDE FINAL;

    /**
     * @brief revealInput(slot + 1).
     **/
    virtual int revealLockableInput(int slot) OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE;

private:
    void notifyNetwork();

    void watchViewedLabel(const NodePtr& viewed);

    ViewerLockColour _lockColour;
    NodeWPtr _labelWatched;
    QMetaObject::Connection _labelWatch;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetViewerPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetViewer_h
