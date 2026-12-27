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

#include "LinkGui.h"

#include <QBrush>
#include <QColor>
#include <QObject>
#include <QString>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"

#include "Gui/NodeGraphTextItem.h"

NATRON_NAMESPACE_ENTER

#define LINK_GUI_MISSING_OPACITY 0.45

LinkGui::LinkGui(QGraphicsItem* parent)
    : NodeGui(parent)
    , _missing(false)
{
}

void
LinkGui::createGui()
{
    NodeGui::createGui();

    NodePtr node = getNode();
    if (node) {
        QObject::connect(node.get(), &Node::persistentMessageChanged, this, [this]() {
            refreshMissingLook();
        });
    }
    refreshMissingLook();
}

// A Link raises its persistent warning only when its source is gone and clears it once it is found again.
bool
LinkGui::isSourceMissing() const
{
    NodePtr node = getNode();
    if (!node) {
        return false;
    }
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return !message.isEmpty() && type == eMessageTypeWarning;
}

void
LinkGui::refreshMissingLook()
{
    const bool missing = isSourceMissing();
    if (missing == _missing) {
        return;
    }
    _missing = missing;
    NodeGraphTextItem* nameItem = getNameItem();
    if (nameItem) {
        nameItem->setOpacity(_missing ? LINK_GUI_MISSING_OPACITY : 1.);
    }
    NodeGuiTileGlyph* glyph = getTileGlyphItem();
    if (glyph) {
        glyph->setOpacity(_missing ? LINK_GUI_MISSING_OPACITY : 1.);
    }
    // Repaints the body through applyBrush().
    setCurrentColor(getCurrentColor());
}

NodeShape
LinkGui::buildNodeShape() const
{
    NodePtr node = getNode();

    return NodeShape::link(node && (node->getPluginID() == PLUGINID_NATRON_LOCALLINK));
}

void
LinkGui::applyBrush(const QBrush& brush)
{
    if (!_missing) {
        NodeGui::applyBrush(brush);

        return;
    }
    const int grey = qGray(brush.color().rgb());
    NodeGui::applyBrush(QBrush(QColor(grey, grey, grey)));
}

NATRON_NAMESPACE_EXIT
