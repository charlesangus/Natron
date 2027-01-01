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

#include "ViewerInputLocks.h"

#include <cmath>

#include <QRegularExpression>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const double kLockGrey = 0x11 / 255.;

bool
isLockGrey(const Node& node)
{
    double r, g, b;
    node.getUserColor(&r, &g, &b);

    return node.hasUserColor() && (std::abs(r - kLockGrey) < 1e-3) && (std::abs(g - kLockGrey) < 1e-3) && (std::abs(b - kLockGrey) < 1e-3);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

ViewerInputLocksI*
viewerInputLocksOf(const NodePtr& node)
{
    return node ? dynamic_cast<ViewerInputLocksI*>(node->getEffectInstance().get()) : nullptr;
}

const ViewerInputLocksI*
viewerInputLocksOf(const EffectInstance* effect)
{
    return dynamic_cast<const ViewerInputLocksI*>(effect);
}

NodePtr
resolveLockedInput(ViewerInputLocksI& locks,
                   const Node& viewer,
                   int slot)
{
    const std::string name = locks.getLockedInput(slot);
    if (name.empty()) {
        return NodePtr();
    }
    const NodeCollectionPtr collection = viewer.getGroup();
    const NodePtr locked = collection ? collection->getNodeByName(name) : NodePtr();
    if (!locked || !locked->isActivated() || !locked->canOthersConnectToThisNode()) {
        locks.setLockedInput(slot, std::string());

        return NodePtr();
    }

    return locked;
}

QString
viewerLockLines(const ViewerInputLocksI& locks)
{
    QString lines;
    const int count = locks.getLockableInputCount();

    for (int i = 0; i < count; ++i) {
        const std::string name = locks.getLockedInput(i);
        if (name.empty()) {
            continue;
        }
        if (!lines.isEmpty()) {
            lines += QLatin1Char('\n');
        }
        lines += QString::fromUtf8("Locked input %1 to %2").arg(i + 1).arg(QString::fromUtf8(name.c_str()));
    }

    return lines;
}

// The label is rich text: once edited in the panel its lines sit inside a font tag, possibly
// ahead of a custom-data tag, so the viewer's lines have to go inside those too.
QString
withViewerLabelLines(QString label,
                     const QString& lines,
                     bool withViewing)
{
    const QString viewerLine = QString::fromUtf8(withViewing ? "(?:Locked input \\d+ to |Viewing: )[^\\n<]*" : "Locked input \\d+ to [^\\n<]*");
    const QString fontStart = QString::fromUtf8("<font[^>]*>");

    label.remove(QRegularExpression(QString::fromUtf8("\\n") + viewerLine));
    label.replace(QRegularExpression(QString::fromUtf8("(^|") + fontStart + QString::fromUtf8(")") + viewerLine + QString::fromUtf8("\\n?")),
                  QString::fromUtf8("\\1"));
    if (lines.isEmpty()) {
        return label;
    }

    int insertAt = label.indexOf(QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START));
    if (insertAt == -1) {
        insertAt = label.lastIndexOf(QString::fromUtf8(kFontEndTag));
    }
    if (insertAt == -1) {
        insertAt = label.size();
    }
    const QString before = label.left(insertAt);
    const bool startsContent = before.isEmpty() || before.contains(QRegularExpression(fontStart + QString::fromUtf8("$")));
    label.insert(insertAt, (startsContent ? QString() : QString::fromUtf8("\n")) + lines);

    return label;
}

void
ViewerLockColour::update(Node& node,
                         bool locked)
{
    if (locked) {
        if (!_applied) {
            _colourBefore = node.hasUserColor();
            if (_colourBefore) {
                node.getUserColor(&_saved[0], &_saved[1], &_saved[2]);
            }
            node.setColor(kLockGrey, kLockGrey, kLockGrey);
            _applied = true;
        }
    } else if (_applied) {
        _applied = false;
        // A colour other than the grey set on lock was chosen by the user meanwhile.
        if (isLockGrey(node)) {
            if (_colourBefore) {
                node.setColor(_saved[0], _saved[1], _saved[2]);
            } else {
                node.resetColor();
            }
        }
    }
}

bool
ViewerLockColour::getColourToSave(const Node& node,
                                  bool* hasColour,
                                  double* rgb) const
{
    if (!_applied || !isLockGrey(node)) {
        return false;
    }
    *hasColour = _colourBefore;
    for (int i = 0; i < 3; ++i) {
        rgb[i] = _saved[i];
    }

    return true;
}

NATRON_NAMESPACE_EXIT
