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

#include "EditModePieMenu.h"

#include <algorithm>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"

#include "Gui/KnobGui.h"
#include "Gui/KnobGuiColor.h"

NATRON_NAMESPACE_ENTER

namespace {
QColor
swatchColour(const EditModePieEntry& entry)
{
    if ((entry.type != eEditModePieEntryKnob) || (entry.editKind != eEditModeKindColor)) {
        return QColor();
    }

    KnobGuiPtr knobGui = entry.knob.lock();
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
    KnobColorPtr color = std::dynamic_pointer_cast<KnobColor>(knob);

    if (!color) {
        return QColor();
    }

    const int dims = color->getDimension();
    float rgb[3];

    rgb[0] = (float)color->getValue(0);
    rgb[1] = (dims >= 3) ? (float)color->getValue(1) : rgb[0];
    rgb[2] = (dims >= 3) ? (float)color->getValue(2) : rgb[0];

    // The same conversion the knob's own swatch and adjust panel draw with.
    if (KnobGuiColor* colorGui = dynamic_cast<KnobGuiColor*>(knobGui.get())) {
        const ColorAdjustPanel::DisplayConverter converter = colorGui->getDisplayConverter();

        if (converter) {
            converter(rgb, 1);
        }
    }

    return QColor::fromRgbF(std::min(1.f, std::max(0.f, rgb[0])), std::min(1.f, std::max(0.f, rgb[1])), std::min(1.f, std::max(0.f, rgb[2])));
}
} // namespace

EditModePieMenu::EditModePieMenu(QWidget* parent)
    : HotboxMenu(parent)
    , _root()
    , _byId()
{
    setObjectName(QString::fromUtf8("EditModePieMenu"));
}

EditModePieMenu::~EditModePieMenu()
{
}

HotboxMenu::Entry
EditModePieMenu::toMenuEntry(const EditModePieEntry& entry,
                             const KnobGui* current,
                             int currentPart)
{
    HotboxMenu::Entry item;

    item.label = entry.label;
    item.swatch = swatchColour(entry);
    item.marked = current && entry.holds(current, currentPart);
    item.id = (int)_byId.size();
    _byId.push_back(&entry);
    item.children.reserve(entry.children.size());
    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        item.children.push_back(toMenuEntry(entry.children[i], current, currentPart));
    }

    return item;
}

void
EditModePieMenu::open(const EditModePieEntry& root,
                      const QPoint& centre,
                      const KnobGui* current,
                      int currentPart)
{
    _root = root;
    _byId.clear();

    // current is only compared, never followed: the knob may be gone by the time the pie paints.
    const HotboxMenu::Entry menuRoot = toMenuEntry(_root, current, currentPart);

    openMenu(menuRoot, _root.label, centre);
}

const EditModePieEntry*
EditModePieMenu::getPieEntry(int id) const
{
    return ((id >= 0) && (id < (int)_byId.size())) ? _byId[id] : 0;
}

const EditModePieEntry*
EditModePieMenu::getLitPieEntry() const
{
    const HotboxMenu::Entry* lit = getLitEntry();

    return lit ? getPieEntry(lit->id) : 0;
}

NATRON_NAMESPACE_EXIT
