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

#include "ValueKnobEditModeTarget.h"

#include <algorithm>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
#include <QEvent>
#include <QPainter>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EditModeRuler.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Settings.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/DockablePanel.h"
#include "Gui/GuiDefines.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobGuiContainerI.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/ValueModeDiscWidget.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
targetText(const char* text)
{
    return QCoreApplication::translate("ValueKnobEditModeTarget", text);
}

QString
minusSign()
{
    return QString(QChar(0x2212));
}

QString
arrowSign()
{
    return QString(QChar(0x2192));
}

bool
clockwiseRotate()
{
    return !appPTR || !appPTR->getCurrentSettings() || appPTR->getCurrentSettings()->getEditModeRotateClockwise();
}

std::vector<double>
knobIncrements(const KnobIPtr& knob)
{
    std::vector<double> increments;

    if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(knob)) {
        increments = d->getIncrements();
    } else if (KnobIntPtr i = std::dynamic_pointer_cast<KnobInt>(knob)) {
        const std::vector<int>& ints = i->getIncrements();

        increments.assign(ints.begin(), ints.end());
    }
    if (knob) {
        increments.resize(knob->getDimension(), increments.empty() ? 1. : increments.back());
    }

    return increments;
}

NodePtr
nodeOf(const KnobIPtr& knob)
{
    EffectInstance* effect = knob ? dynamic_cast<EffectInstance*>(knob->getHolder()) : 0;

    return effect ? effect->getNode() : NodePtr();
}

QString
formatIncrement(double increment)
{
    return QString::number(increment, 'g', 4);
}

QString
dimensionLabel(const KnobIPtr& knob,
               int dimension)
{
    const QString name = QString::fromStdString(knob->getDimensionName(dimension));

    return (name.size() == 1) ? name.toUpper() : name;
}

} // namespace

/**
 * @brief An accent outline drawn over one knob row while Edit Mode edits it. A child of the
 * row that follows its size and never takes input.
 **/
class EditModeRowHighlight
    : public QWidget {
public:
    explicit EditModeRowHighlight(QWidget* row)
        : QWidget(row)
    {
        setObjectName(QString::fromUtf8("EditModeRowHighlight"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setFocusPolicy(Qt::NoFocus);
        setGeometry(row->rect());
        row->installEventFilter(this);
        raise();
        show();
    }

    virtual bool eventFilter(QObject* watched,
                             QEvent* event) OVERRIDE FINAL
    {
        if ((watched == parentWidget()) && ((event->type() == QEvent::Resize) || (event->type() == QEvent::LayoutRequest))) {
            setGeometry(parentWidget()->rect());
            raise();
        }

        return QWidget::eventFilter(watched, event);
    }

protected:
    virtual void paintEvent(QPaintEvent* /*e*/) OVERRIDE FINAL
    {
        QPainter p(this);
        QPen pen(colorTrackballHudAccent());

        pen.setWidthF(TO_DPIX(1.5));
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);

        const double inset = 0.5 * pen.widthF();

        p.drawRoundedRect(QRectF(rect()).adjusted(inset, inset, -inset, -inset), TO_DPIX(3), TO_DPIX(3));
    }
};

QString
editModeValueTitle(const KnobIPtr& knob)
{
    if (!knob) {
        return QString();
    }

    NodePtr node = nodeOf(knob);
    const QString name = QString::fromUtf8(knob->getName().c_str());

    if (!node) {
        return name;
    }

    return QString::fromUtf8(node->getLabel().c_str()) + QString::fromUtf8(": ") + name;
}

QString
editModeValueRateLine(EditModeKindEnum kind,
                      const KnobIPtr& knob)
{
    const std::vector<double> increments = knobIncrements(knob);
    const QString increment = formatIncrement(increments.empty() ? 1. : increments.front());
    const QString drag = targetText("(drag x %1 X, y %1 Y)").arg(arrowSign());

    switch (kind) {
    case eEditModeKindTranslate:
        return targetText("Translate: 1 image px per px") + QString::fromUtf8("   ") + drag;
    case eEditModeKindRotate:
        return clockwiseRotate() ? targetText("Rotate: 0.25° per px   (up/right = clockwise)") : targetText("Rotate: 0.25° per px   (up/right = counter-clockwise)");
    case eEditModeKindScale:
        return targetText("Scale: 0.5% per px, uniform   (Q/W: X or Y only)");
    case eEditModeKindSize:
        return targetText("Size: %1 per px, uniform   (Q/W: X or Y only)").arg(increment);
    case eEditModeKindSkew:
        return targetText("Skew: x drag %1 Skew X, y drag %1 Skew Y").arg(arrowSign());
    case eEditModeKindGenericSpatial2D: {
        const QString label = knob ? QString::fromUtf8(knob->getLabel().c_str()) : QString();

        return targetText("%1: 1 image px per px").arg(label) + QString::fromUtf8("   ") + drag;
    }
    case eEditModeKindGeneric:
        return targetText("Value: %1 per px   (right/up +, left/down %2)").arg(increment).arg(minusSign());
    case eEditModeKindColor:
    case eEditModeKindIneligible:
        break;
    }

    return QString();
}

ValueEditModeTargetBase::ValueEditModeTargetBase()
    : _rates()
    , _session()
    , _stroke()
    , _highlights()
    , _attached(false)
    , _strokeTurnClockwise(true)
    , _axisLockHeld(false)
{
}

ValueEditModeTargetBase::~ValueEditModeTargetBase()
{
    for (std::size_t i = 0; i < _highlights.size(); ++i) {
        delete _highlights[i].data();
    }
}

DockablePanel*
ValueEditModeTargetBase::getPanel() const
{
    KnobGui* knobGui = getKnobGui();

    return knobGui ? dynamic_cast<DockablePanel*>(knobGui->getContainer()) : 0;
}

void
ValueEditModeTargetBase::refreshHighlight()
{
    for (std::size_t i = 0; i < _highlights.size(); ++i) {
        delete _highlights[i].data();
    }
    _highlights.clear();
    if (!_attached) {
        return;
    }

    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(knobGuis[i].get());
        QWidget* row = value ? value->getEditModeRowWidget() : 0;

        if (row) {
            _highlights.push_back(QPointer<EditModeRowHighlight>(new EditModeRowHighlight(row)));
        }
    }
}

void
ValueEditModeTargetBase::attach()
{
    _attached = true;

    KnobGui* knobGui = getKnobGui();

    if (!knobGui) {
        refreshHighlight();

        return;
    }
    revealKnobInPanel(getPanel(), knobGui->getKnob());
    const std::vector<KnobGuiPtr> strokeKnobGuis = getStrokeKnobGuis();
    for (std::size_t i = 0; i < strokeKnobGuis.size(); ++i) {
        if (strokeKnobGuis[i]) {
            strokeKnobGuis[i]->ensureRowBuilt();
        }
    }
    refreshHighlight();
    touchEditModeKnob(knobGui);

    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(knobGui);

    scrollWidgetIntoView(value ? value->getEditModeRowWidget() : 0);
}

void
ValueEditModeTargetBase::detach()
{
    _attached = false;
    refreshHighlight();
}

EditModeValueStrokeSpec
ValueEditModeTargetBase::fullSpec() const
{
    EditModeValueStrokeSpec spec = getStrokeSpec();
    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();

    spec.increments.clear();
    spec.isInt = false;
    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobIPtr knob = knobGuis[i] ? knobGuis[i]->getKnob() : KnobIPtr();
        const std::vector<double> increments = knobIncrements(knob);

        spec.increments.insert(spec.increments.end(), increments.begin(), increments.end());
        if (std::dynamic_pointer_cast<KnobInt>(knob)) {
            spec.isInt = true;
        }
        if (const KnobValueRoleHolder* role = dynamic_cast<const KnobValueRoleHolder*>(knob.get())) {
            spec.clockwisePositive = spec.clockwisePositive || role->isValueRoleClockwise();
        }
    }
    spec.turnClockwise = _session.isActive() ? _strokeTurnClockwise : clockwiseRotate();

    return spec;
}

void
ValueEditModeTargetBase::fillHudValues(ColorTrackballHudState* state,
                                       const std::vector<QString>& knobNames) const
{
    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();
    std::vector<KnobIPtr> knobs;
    int totalSlots = 0;

    for (std::size_t k = 0; k < knobGuis.size(); ++k) {
        knobs.push_back(knobGuis[k] ? knobGuis[k]->getKnob() : KnobIPtr());
        totalSlots += knobs.back() ? knobs.back()->getDimension() : 0;
    }

    const int lock = getStrokeSpec().lockDimension;
    const bool locked = (lock != kEditModeLockAll) && (lock >= 0) && (lock < totalSlots);
    std::vector<double> live;

    if (_session.isActive()) {
        live = _session.getCurrentValues();
        if ((int)live.size() != totalSlots) {
            live.clear();
        }
    }

    int slot = 0;

    for (std::size_t k = 0; k < knobs.size(); ++k) {
        const KnobIPtr& knob = knobs[k];

        if (!knob) {
            continue;
        }

        const int dims = knob->getDimension();
        KnobDoublePtr asDouble = std::dynamic_pointer_cast<KnobDouble>(knob);
        KnobIntPtr asInt = std::dynamic_pointer_cast<KnobInt>(knob);

        if (!asDouble && !asInt) {
            slot += dims;
            continue;
        }

        const KnobGuiValue* valueGui = dynamic_cast<const KnobGuiValue*>(knobGuis[k].get());
        const bool folded = (dims > 1) && valueGui && !valueGui->getAllDimensionsVisible();
        const bool ownsLock = locked && (lock >= slot) && (lock < slot + dims);
        auto textAt = [&](int d) {
            const double v = !live.empty() ? live[slot + d] : (asDouble ? asDouble->getValue(d) : (double)asInt->getValue(d));
            int knobDecimals = 2;

            if (asDouble && (d < (int)asDouble->getDecimals().size())) {
                knobDecimals = asDouble->getDecimals()[d];
            }

            return colorTrackballHudFormatValue(v, colorTrackballHudValueDecimals(knobDecimals, !asDouble, state->gear));
        };

        if ((dims == 1) || folded) {
            ColorTrackballHudValue value;

            if ((knobs.size() > 1) && (k < knobNames.size())) {
                value.name = knobNames[k];
            }
            // A folded knob locked to one dimension shows that one, the number the drag moves.
            value.text = textAt(ownsLock ? lock - slot : 0);
            value.dimmed = locked && !ownsLock;
            state->values.push_back(value);
        } else {
            for (int d = 0; d < dims; ++d) {
                ColorTrackballHudValue value;

                value.name = dimensionLabel(knob, d);
                value.text = textAt(d);
                value.dimmed = locked && (slot + d != lock);
                state->values.push_back(value);
            }
        }
        slot += dims;
    }
} // ValueEditModeTargetBase::fillHudValues

bool
ValueEditModeTargetBase::beginStroke()
{
    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();

    _strokeTurnClockwise = clockwiseRotate();
    if (knobGuis.empty() || !_session.begin(knobGuis, getStrokeLabel())) {
        return false;
    }
    touchEditModeKnob(knobGuis.front().get());
    _stroke.begin(_session.getStartValues());

    return true;
}

void
ValueEditModeTargetBase::moveStroke(double dx,
                                    double dy,
                                    double gearFactor)
{
    if (!_session.isActive()) {
        return;
    }

    const EditModeValueStrokeSpec spec = fullSpec();

    syncStrokeAxisLock(spec);
    _stroke.addMove(dx, dy, gearFactor);
    _session.move(_stroke.evaluate(spec, _rates));
}

void
ValueEditModeTargetBase::setStrokeAxisLock(bool engaged)
{
    _axisLockHeld = engaged;
    if (!_session.isActive()) {
        return;
    }

    const EditModeValueStrokeSpec spec = fullSpec();

    syncStrokeAxisLock(spec);
    _session.move(_stroke.evaluate(spec, _rates));
}

void
ValueEditModeTargetBase::syncStrokeAxisLock(const EditModeValueStrokeSpec& spec)
{
    _stroke.setAxisLock(_axisLockHeld && editModeStrokeUsesBothAxes(spec, (int)_stroke.getStart().size()));
}

void
ValueEditModeTargetBase::endStroke()
{
    _session.end(getStrokeLabel());
}

void
ValueEditModeTargetBase::abandonStroke()
{
    _session.abandon();
}

void
ValueEditModeTargetBase::restartStrokeTravel()
{
    if (_session.isActive()) {
        _stroke.begin(_session.getCurrentValues());
    }
}

void
ValueEditModeTargetBase::switchStrokeKnobs(const std::function<void()>& change)
{
    const bool wasStroking = _session.isActive();
    const QString label = getStrokeLabel();

    change();
    if (wasStroking) {
        const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();

        // The physical stroke stays one undo step: the session keeps what the knobs switched
        // away from have been given, and travel carries on from the new knobs' latest values.
        if (!knobGuis.empty() && _session.switchKnobs(knobGuis)) {
            touchEditModeKnob(knobGuis.front().get());
            _stroke.begin(_session.getCurrentValues());
        } else {
            _session.end(label);
        }
    }
    refreshHighlight();
}

void
ValueEditModeTargetBase::syncReveal(ColorTrackballReveal* reveal,
                                    bool strokeActive)
{
    if (!reveal) {
        return;
    }

    const bool stroking = strokeActive && _session.isActive();

    const EditModeValueStrokeSpec spec = fullSpec();

    reveal->setValueKind(spec.kind);
    reveal->setPillTexts(directionLabels());
    reveal->setValueTravel(stroking ? _stroke.getTotalDx() : 0., stroking ? _stroke.getTotalDy() : 0.);
    if (!editModeKindUsesRuler(spec.kind)) {
        return;
    }

    std::vector<double> values;
    std::vector<bool> writable;

    for (const KnobGuiPtr& knobGui : getStrokeKnobGuis()) {
        const KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
        const int dims = knob ? knob->getDimension() : 0;
        KnobDoublePtr asDouble = std::dynamic_pointer_cast<KnobDouble>(knob);
        KnobIntPtr asInt = std::dynamic_pointer_cast<KnobInt>(knob);

        for (int d = 0; d < dims; ++d) {
            values.push_back(asDouble ? asDouble->getValue(d) : (asInt ? (double)asInt->getValue(d) : 0.));
            writable.push_back(isEditModeDimensionWritable(knob, d));
        }
    }
    if (stroking && (_stroke.getStart().size() == values.size())) {
        values = _stroke.getStart();
    }

    const int dimension = editModeRulerDimension(spec.lockDimension, writable);
    const double start = ((dimension >= 0) && (dimension < (int)values.size())) ? values[dimension] : 0.;
    // The stroke's travel is already gear-weighted, so the tape moves one pixel per pointer pixel.
    const double travel = stroking ? _stroke.getTotalDx() - _stroke.getTotalDy() : 0.;
    const std::vector<double> strokeStart = stroking ? _session.getStartValues() : std::vector<double>();
    const double mark = ((dimension >= 0) && (dimension < (int)strokeStart.size())) ? strokeStart[dimension] : start;

    reveal->setRulerSource(spec, _rates, std::max(0, dimension), start, travel, stroking, mark);
}

ColorTrackballRevealLabels
ValueEditModeTargetBase::directionLabels() const
{
    return valueModeRevealDirectionLabels(getStrokeKind(), fullSpec().turnClockwise);
}

ValueKnobEditModeTarget::ValueKnobEditModeTarget(const KnobGuiPtr& knobGui)
    : ValueEditModeTargetBase()
    , _knobGui(knobGui)
    , _skewSibling()
    , _siblingFirst(false)
    , _kind(eEditModeKindIneligible)
    , _lock(kEditModeLockAll)
    , _pinnedPart(-1)
{
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();

    _kind = classifyEditModeKind(knob);
    if ((_kind != eEditModeKindSkew) || !knob || (knob->getDimension() != 1)) {
        return;
    }

    // skewX finds skewY and the other way round, so a lone skew knob still drives both axes.
    const std::string name = knob->getName();

    if (name.empty() || ((name.back() != 'X') && (name.back() != 'Y'))) {
        return;
    }

    std::string siblingName = name;

    siblingName.back() = (name.back() == 'X') ? 'Y' : 'X';

    KnobHolder* holder = knob->getHolder();
    KnobIPtr sibling = holder ? holder->getKnobByName(siblingName) : KnobIPtr();
    KnobGuiContainerI* container = knobGui->getContainer();
    KnobGuiPtr siblingGui = (sibling && container && (sibling->getDimension() == 1)) ? container->getKnobGui(sibling) : KnobGuiPtr();

    if (siblingGui && (classifyEditModeKind(sibling) == eEditModeKindSkew)) {
        _skewSibling = siblingGui;
        _siblingFirst = (name.back() == 'Y');
    }
}

ValueKnobEditModeTarget::~ValueKnobEditModeTarget()
{
}

KnobGui*
ValueKnobEditModeTarget::getKnobGui() const
{
    return _knobGui.lock().get();
}

std::vector<KnobGui*>
ValueKnobEditModeTarget::getKnobGuis() const
{
    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();
    std::vector<KnobGui*> result;

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        result.push_back(knobGuis[i].get());
    }

    return result;
}

std::vector<KnobGuiPtr>
ValueKnobEditModeTarget::getStrokeKnobGuis() const
{
    std::vector<KnobGuiPtr> result;
    KnobGuiPtr knobGui = _knobGui.lock();
    KnobGuiPtr sibling = _skewSibling.lock();

    if (!knobGui) {
        return result;
    }
    if (sibling && _siblingFirst) {
        result.push_back(sibling);
    }
    result.push_back(knobGui);
    if (sibling && !_siblingFirst) {
        result.push_back(sibling);
    }

    return result;
}

int
ValueKnobEditModeTarget::slotCount() const
{
    const std::vector<KnobGuiPtr> knobGuis = getStrokeKnobGuis();
    int count = 0;

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobIPtr knob = knobGuis[i]->getKnob();

        count += knob ? knob->getDimension() : 0;
    }

    return count;
}

EditModeValueStrokeSpec
ValueKnobEditModeTarget::getStrokeSpec() const
{
    EditModeValueStrokeSpec spec;

    spec.kind = _kind;
    spec.lockDimension = _lock;

    return spec;
}

QString
ValueKnobEditModeTarget::getStrokeLabel() const
{
    return targetText("Global edit");
}

bool
ValueKnobEditModeTarget::handleKey(int key,
                                   Qt::KeyboardModifiers modifiers,
                                   bool strokeActive)
{
    if (modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
        return false;
    }

    EditModeValueKeyAction action = classifyEditModeValueKey(key, false, slotCount());
    int lock = _lock;

    switch (action.action) {
    case eEditModeValueKeyLockAll:
        lock = kEditModeLockAll;
        break;
    case eEditModeValueKeyLockDimension:
        lock = action.dimension;
        break;
    case eEditModeValueKeyNone:
    case eEditModeValueKeySwitchMember:
        return false;
    }
    // A broken knob edits one dimension at a time, so A links it again to edit them all. Linking
    // mid-stroke would rewrite the dimensions under the stroke's undo step.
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

bool
ValueKnobEditModeTarget::getEditState(EditModeEditState* state) const
{
    if (_pinnedPart >= 0) {
        return false;
    }
    state->lockDimension = _lock;

    return true;
}

void
ValueKnobEditModeTarget::setEditState(const EditModeEditState& state)
{
    const int lock = state.lockDimension;

    if (_pinnedPart >= 0) {
        return;
    }
    if ((lock != kEditModeLockAll) && ((lock < 0) || (lock >= slotCount()))) {
        return;
    }
    if (lock == _lock) {
        return;
    }
    _lock = lock;
    restartStrokeTravel();
}

std::vector<KnobGui*>
ValueKnobEditModeTarget::getEditStateKnobGuis() const
{
    return getKnobGuis();
}

int
ValueKnobEditModeTarget::getEditModePart() const
{
    return std::max(_pinnedPart, 0);
}

bool
ValueKnobEditModeTarget::pinEditModePart(int part)
{
    if ((part < 0) || (part >= slotCount()) || !isEditModeKnobBroken(getKnobGui()) || !isEditModeKnobPartAvailable(getKnobGui(), part)) {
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
ValueKnobEditModeTarget::syncFoldState()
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
ValueKnobEditModeTarget::fillHudState(ColorTrackballHudState* state) const
{
    KnobGuiPtr knobGui = _knobGui.lock();
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
    const int slots = slotCount();
    const bool skewPair = (_kind == eEditModeKindSkew) && (slots == 2);
    const char* keys[4] = { "Q", "W", "E", "R" };
    const char* axes[4] = { "X", "Y", "Z", "W" };
    std::vector<ColorTrackballHudChip> row;

    state->knobLabel = editModeValueTitle(knob);
    for (int i = 0; i < 4; ++i) {
        ColorTrackballHudChip chip;

        chip.key = QString::fromUtf8(keys[i]);
        if (skewPair) {
            if (i >= 2) {
                continue;
            }
            chip.caption = targetText("Skew %1").arg(QString::fromUtf8(axes[i]));
        } else {
            chip.caption = QString::fromUtf8(axes[i]);
        }
        chip.dimmed = (i >= slots);
        chip.lit = (_lock == i);
        row.push_back(chip);
    }

    ColorTrackballHudChip all;

    all.key = QString::fromUtf8("A");
    all.caption = (_pinnedPart >= 0) ? targetText("Link") : targetText("All");
    all.lit = (_lock == kEditModeLockAll);
    row.push_back(all);
    state->chipRows.push_back(row);
    state->rateLine = editModeValueRateLine(_kind, knob);

    std::vector<QString> names;

    if (skewPair) {
        names.push_back(targetText("Skew X"));
        names.push_back(targetText("Skew Y"));
    }
    fillHudValues(state, names);
}

NATRON_NAMESPACE_EXIT
