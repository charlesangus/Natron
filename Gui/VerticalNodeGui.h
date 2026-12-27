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

#ifndef NATRON_GUI_VERTICALNODEGUI_H
#define NATRON_GUI_VERTICALNODEGUI_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include <vector>

#include "Engine/EngineFwd.h"

#include "Gui/ConnectorLayout.h"
#include "Gui/GuiFwd.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

class VerticalLayout;
class VerticalConnectorDots;

/**
 * @brief A node drawn as a compact rounded body holding its plug-in icon, with its name and label
 * to the right, inputs entering from above, masks from the right and its output leaving below.
 **/
class VerticalNodeGui
    : public NodeGui {
public:
    explicit VerticalNodeGui(QGraphicsItem* parent = 0);

    virtual ~VerticalNodeGui() OVERRIDE;

    VerticalLayout* getVerticalLayout() const;

    // Names the connector hit under it and marks its dot, until hideConnectorName().
    void showConnectorName(const ConnectorHit& hit);
    void hideConnectorName();

    // Shows, past each unconnected input's connector, its name when the Vertical Input Names
    // preference asks for that, and hides them otherwise.
    void refreshInputNames();

    // The colour the port of input inputNb, or of the output for -1, is filled with at rest: that of
    // the pipe it takes.
    QColor connectorColor(int inputNb) const;

    virtual void onEdgeKindColorChanged() OVERRIDE FINAL;

    // The connector dots at their hovered size, the name, then the name shown for a hovered
    // connector, in scene coordinates; for GUI tests.
    std::vector<DecorationRect> getConnectorSceneRects() const;

private:
    virtual void createGui() OVERRIDE FINAL;

    virtual bool canMakePreview() OVERRIDE FINAL
    {
        return false;
    }

    virtual bool wantsLabelWrap() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool placesNameBesideBody() const OVERRIDE FINAL
    {
        return true;
    }

    virtual int bodyCornerRadius() const OVERRIDE FINAL;

    virtual void getInitialSize(int* w, int* h) const OVERRIDE FINAL;
    virtual void adjustSizeToContent(int* w, int* h, bool adjustToTextSize) OVERRIDE FINAL;
    virtual void resizeExtraContent(int w, int h, bool forceResize) OVERRIDE FINAL;

    virtual QPointF badgeCenter(NodeBadgeEnum badge, const QRectF& bbox) const OVERRIDE FINAL;

    virtual bool packsShownBadges() const OVERRIDE FINAL
    {
        return true;
    }

    // Centres the plug-in icon in the body and fits the preset icon left of it.
    void placeIcons();

    void placeConnectorName();

    NodeGraphSimpleTextItem* inputNameItem(int inputNb);

    // The order badges are placed in, nearest the body first.
    static constexpr NodeBadgeEnum kBadgeOrder[] = {
        eNodeBadgeMessage,
        eNodeBadgeTemplate,
        eNodeBadgeLinkedNode,
        eNodeBadgeExpression,
        eNodeBadgePassThrough,
        eNodeBadgeAvailableViews,
        eNodeBadgeStreamIssues,
        eNodeBadgeMergeConflict,
        eNodeBadgeChangeMarker,
        // Outermost, so that the overlay's device badges, stepping outwards from it, cover no other badge.
        eNodeBadgeForcedFallback,
    };

    VerticalConnectorDots* _dots;
    NodeGraphSimpleTextItem* _connectorName;
    std::vector<NodeGraphSimpleTextItem*> _inputNames;
    ConnectorHit _shownConnector;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VERTICALNODEGUI_H
