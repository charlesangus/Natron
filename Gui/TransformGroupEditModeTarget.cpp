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

#include "TransformGroupEditModeTarget.h"

#include <algorithm>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Settings.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobGuiContainerI.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
groupText(const char* text)
{
    return QCoreApplication::translate("TransformGroupEditModeTarget", text);
}

KnobGuiPtr
guiFor(KnobGuiContainerI* container,
       const KnobDoublePtr& knob)
{
    return (container && knob) ? container->getKnobGui(knob) : KnobGuiPtr();
}

EditModeKindEnum
kindOf(EditModeGroupMemberEnum member)
{
    switch (member) {
    case eEditModeGroupMemberTranslate:
    case eEditModeGroupMemberCenter:
        return eEditModeKindTranslate;
    case eEditModeGroupMemberRotate:
        return eEditModeKindRotate;
    case eEditModeGroupMemberScale:
        return eEditModeKindScale;
    case eEditModeGroupMemberSkew:
        return eEditModeKindSkew;
    }

    return eEditModeKindTranslate;
}

} // namespace

TransformGroupEditModeTarget::TransformGroupEditModeTarget(KnobGuiContainerI* container,
                                                           const TransformInteractKnobs& knobs,
                                                           EditModeGroupMemberEnum member,
                                                           const KnobI* entryKnob)
    : ValueEditModeTargetBase()
    , _translate(guiFor(container, knobs.translate))
    , _rotate(guiFor(container, knobs.rotate))
    , _scale(guiFor(container, knobs.scale))
    , _skewX(guiFor(container, knobs.skewX))
    , _skewY(guiFor(container, knobs.skewY))
    , _center(guiFor(container, knobs.center))
    , _member(member)
    , _skewOnY(knobs.skewY && (entryKnob == knobs.skewY.get()))
    , _lock(kEditModeLockAll)
    , _pinnedPart(-1)
{
}

TransformGroupEditModeTarget::~TransformGroupEditModeTarget()
{
}

bool
TransformGroupEditModeTarget::memberOf(const TransformInteractKnobs& knobs,
                                       const KnobI* knob,
                                       EditModeGroupMemberEnum* member)
{
    if (!knob) {
        return false;
    }
    if (knob == knobs.translate.get()) {
        *member = eEditModeGroupMemberTranslate;
    } else if (knob == knobs.rotate.get()) {
        *member = eEditModeGroupMemberRotate;
    } else if (knob == knobs.scale.get()) {
        *member = eEditModeGroupMemberScale;
    } else if ((knob == knobs.skewX.get()) || (knob == knobs.skewY.get())) {
        *member = eEditModeGroupMemberSkew;
    } else if (knob == knobs.center.get()) {
        *member = eEditModeGroupMemberCenter;
    } else {
        return false;
    }

    return true;
}

std::vector<KnobGuiPtr>
TransformGroupEditModeTarget::memberKnobGuis(EditModeGroupMemberEnum member) const
{
    std::vector<KnobGuiPtr> result;
    KnobGuiPtr knobGui;

    switch (member) {
    case eEditModeGroupMemberTranslate:
        knobGui = _translate.lock();
        break;
    case eEditModeGroupMemberRotate:
        knobGui = _rotate.lock();
        break;
    case eEditModeGroupMemberScale:
        knobGui = _scale.lock();
        break;
    case eEditModeGroupMemberCenter:
        knobGui = _center.lock();
        break;
    case eEditModeGroupMemberSkew: {
        KnobGuiPtr x = _skewX.lock();
        KnobGuiPtr y = _skewY.lock();

        if (x) {
            result.push_back(x);
        }
        if (y) {
            result.push_back(y);
        }

        return result;
    }
    }
    if (knobGui) {
        result.push_back(knobGui);
    }

    return result;
}

bool
TransformGroupEditModeTarget::hasMember(EditModeGroupMemberEnum member) const
{
    const std::vector<KnobGuiPtr> knobGuis = memberKnobGuis(member);

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        if (!knobGuis[i]->isSecretRecursive() && hasEditModeWritableDimension(knobGuis[i]->getKnob())) {
            return true;
        }
    }

    return false;
}

KnobGui*
TransformGroupEditModeTarget::getKnobGui() const
{
    if ((_member == eEditModeGroupMemberSkew) && _skewOnY) {
        if (KnobGuiPtr y = _skewY.lock()) {
            return y.get();
        }
    }

    const std::vector<KnobGuiPtr> knobGuis = memberKnobGuis(_member);

    return knobGuis.empty() ? 0 : knobGuis.front().get();
}

std::vector<KnobGui*>
TransformGroupEditModeTarget::getKnobGuis() const
{
    std::vector<KnobGui*> result;
    const KnobGuiWPtr* all[6] = { &_translate, &_rotate, &_scale, &_skewX, &_skewY, &_center };

    for (int i = 0; i < 6; ++i) {
        if (KnobGuiPtr knobGui = all[i]->lock()) {
            result.push_back(knobGui.get());
        }
    }

    return result;
}

std::vector<KnobGuiPtr>
TransformGroupEditModeTarget::getStrokeKnobGuis() const
{
    return memberKnobGuis(_member);
}

EditModeValueStrokeSpec
TransformGroupEditModeTarget::getStrokeSpec() const
{
    EditModeValueStrokeSpec spec;

    spec.kind = kindOf(_member);
    spec.lockDimension = _lock;

    return spec;
}

QString
TransformGroupEditModeTarget::getStrokeLabel() const
{
    return groupText("Global edit");
}

bool
TransformGroupEditModeTarget::handleKey(int key,
                                        Qt::KeyboardModifiers modifiers,
                                        bool strokeActive)
{
    if (modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
        return false;
    }

    // Every member edits two axes except rotate; the lock keys stay meaningful across a switch.
    const EditModeValueKeyAction action = classifyEditModeValueKey(key, true, 2);

    switch (action.action) {
    case eEditModeValueKeyNone:
        return false;
    case eEditModeValueKeyLockAll:
    case eEditModeValueKeyLockDimension: {
        const int lock = (action.action == eEditModeValueKeyLockAll) ? kEditModeLockAll : action.dimension;

        // A broken member edits one dimension at a time, so A links it again to edit them all.
        // Linking mid-stroke would rewrite the dimensions under the stroke's undo step.
        if ((_pinnedPart >= 0) && (lock == kEditModeLockAll)) {
            if (strokeActive || !linkEditModeKnobDimensions(getKnobGui())) {
                return false;
            }
            syncFoldState();

            return true;
        }
        if (lock == _lock) {
            return false;
        }
        _lock = lock;
        if (_pinnedPart >= 0) {
            _pinnedPart = lock;
        }
        restartStrokeTravel();

        return true;
    }
    case eEditModeValueKeySwitchMember: {
        if ((action.member == _member) || !hasMember(action.member)) {
            return false;
        }

        const EditModeGroupMemberEnum member = action.member;

        switchStrokeKnobs([this, member]() {
            _member = member;
            _skewOnY = false;
            if (_pinnedPart >= 0) {
                _pinnedPart = -1;
                _lock = kEditModeLockAll;
            }
            if (isEditModeKnobBroken(getKnobGui())) {
                _pinnedPart = std::max(_lock, 0);
                _lock = _pinnedPart;
            }
        });

        return true;
    }
    }

    return false;
}

bool
TransformGroupEditModeTarget::getEditState(EditModeEditState* state) const
{
    if (_pinnedPart >= 0) {
        return false;
    }
    state->lockDimension = _lock;

    return true;
}

void
TransformGroupEditModeTarget::setEditState(const EditModeEditState& state)
{
    const int lock = state.lockDimension;

    if (_pinnedPart >= 0) {
        return;
    }
    // The lock keys offer x and y on every member, as handleKey() does.
    if ((lock != kEditModeLockAll) && ((lock < 0) || (lock >= 2))) {
        return;
    }
    if (lock == _lock) {
        return;
    }
    _lock = lock;
    restartStrokeTravel();
}

std::vector<KnobGui*>
TransformGroupEditModeTarget::getEditStateKnobGuis() const
{
    const std::vector<KnobGuiPtr> knobGuis = memberKnobGuis(_member);
    std::vector<KnobGui*> result;

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        result.push_back(knobGuis[i].get());
    }

    return result;
}

int
TransformGroupEditModeTarget::getEditModePart() const
{
    return std::max(_pinnedPart, 0);
}

bool
TransformGroupEditModeTarget::pinEditModePart(int part)
{
    if ((part < 0) || (part >= 2) || !isEditModeKnobBroken(getKnobGui()) || !isEditModeKnobPartAvailable(getKnobGui(), part)) {
        return false;
    }
    _pinnedPart = part;
    if (_lock != part) {
        _lock = part;
        restartStrokeTravel();
    }

    return true;
}

bool
TransformGroupEditModeTarget::syncFoldState()
{
    const bool broken = isEditModeKnobBroken(getKnobGui());

    if (broken == (_pinnedPart >= 0)) {
        return false;
    }
    if (broken) {
        const int kept = std::max(_lock, 0);

        return pinEditModePart(isEditModeKnobPartAvailable(getKnobGui(), kept) ? kept : nextAvailableEditModeKnobPart(getKnobGui(), 0, 1));
    }
    _pinnedPart = -1;
    _lock = kEditModeLockAll;
    restartStrokeTravel();

    return true;
}

void
TransformGroupEditModeTarget::fillHudState(ColorTrackballHudState* state) const
{
    KnobGui* active = getKnobGui();
    KnobIPtr knob = active ? active->getKnob() : KnobIPtr();

    state->knobLabel = editModeValueTitle(knob);

    struct MemberChip {
        const char* key;
        const char* caption;
        EditModeGroupMemberEnum member;
    };
    const MemberChip members[5] = {
        { "Q", QT_TRANSLATE_NOOP("TransformGroupEditModeTarget", "Translate"), eEditModeGroupMemberTranslate },
        { "W", QT_TRANSLATE_NOOP("TransformGroupEditModeTarget", "Rotate"), eEditModeGroupMemberRotate },
        { "E", QT_TRANSLATE_NOOP("TransformGroupEditModeTarget", "Scale"), eEditModeGroupMemberScale },
        { "R", QT_TRANSLATE_NOOP("TransformGroupEditModeTarget", "Skew"), eEditModeGroupMemberSkew },
        { "T", QT_TRANSLATE_NOOP("TransformGroupEditModeTarget", "Center"), eEditModeGroupMemberCenter },
    };
    std::vector<ColorTrackballHudChip> memberRow;

    for (int i = 0; i < 5; ++i) {
        ColorTrackballHudChip chip;

        chip.key = QString::fromUtf8(members[i].key);
        chip.caption = groupText(members[i].caption);
        chip.lit = (members[i].member == _member);
        chip.dimmed = !hasMember(members[i].member);
        memberRow.push_back(chip);
    }
    state->chipRows.push_back(memberRow);

    const bool oneAxis = (_member == eEditModeGroupMemberRotate);
    std::vector<ColorTrackballHudChip> axisRow;
    const char* axisKeys[3] = { "1", "2", "A" };

    for (int i = 0; i < 3; ++i) {
        ColorTrackballHudChip chip;

        chip.key = QString::fromUtf8(axisKeys[i]);
        if (i == 2) {
            chip.caption = (_pinnedPart >= 0) ? groupText("Link") : groupText("Both");
            chip.lit = !oneAxis && (_lock == kEditModeLockAll);
        } else {
            const bool skew = (_member == eEditModeGroupMemberSkew);

            chip.caption = (i == 0) ? (skew ? groupText("Skew X") : groupText("X")) : (skew ? groupText("Skew Y") : groupText("Y"));
            chip.lit = (_lock == i);
        }
        chip.dimmed = oneAxis;
        axisRow.push_back(chip);
    }
    state->chipRows.push_back(axisRow);
    switch (_member) {
    case eEditModeGroupMemberTranslate:
        state->rateLine = groupText("Translate: 1 image px per px");
        break;
    case eEditModeGroupMemberRotate:
        if (!appPTR || !appPTR->getCurrentSettings() || appPTR->getCurrentSettings()->getEditModeRotateClockwise()) {
            state->rateLine = groupText("Rotate: 0.25\u00B0 per px  (up/right = clockwise)");
        } else {
            state->rateLine = groupText("Rotate: 0.25\u00B0 per px  (up/right = counter-clockwise)");
        }
        break;
    case eEditModeGroupMemberScale:
        state->rateLine = groupText("Scale: 0.5% per px, uniform");
        break;
    case eEditModeGroupMemberSkew:
        state->rateLine = groupText("Skew: x drag \u2192 Skew X, y drag \u2192 Skew Y");
        break;
    case eEditModeGroupMemberCenter:
        state->rateLine = groupText("Center: 1 image px per px");
        break;
    }

    std::vector<QString> names;

    names.push_back(groupText("Skew X"));
    names.push_back(groupText("Skew Y"));
    fillHudValues(state, names);
} // TransformGroupEditModeTarget::fillHudState

NATRON_NAMESPACE_EXIT
