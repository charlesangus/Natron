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

#include "ColorTrackballReveal.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
#include <QRegion>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EditModeRuler.h"

#include "Gui/ColorModeDiscWidget.h"
#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorWheelWidget.h"
#include "Gui/EditModeGearIndicator.h"
#include "Gui/EditModeRulerWidget.h"
#include "Gui/ValueModeDiscWidget.h"

NATRON_NAMESPACE_ENTER

namespace {
// Before DPI scaling.
const double kRevealDiameter = 240.0;

const double kInvSqrt2 = 0.70710678118654752440;

// Gaps before DPI scaling: pills from the outer ring, and the value box and block from what
// is above them.
const double kPillGap = 6.0;
const double kBlockGap = 8.0;
const double kReadoutMinWidth = 180.0;
// The ruler's readout: at least this share of the tape's width, with larger numbers.
const double kRulerReadoutShare = 0.4;
const double kCompactRulerReadoutShare = 0.7;
const double kRulerReadoutFontPx = 20.0;
const double kCompactRulerReadoutFontPx = 15.0;
const double kRulerPillGap = 8.0;
const double kRulerWidth = 440.0;
const double kCompactRulerWidth = 176.0;
const double kReadoutFontPx = 17.0;

QString
revealText(const char* text)
{
    return QCoreApplication::translate("ColorTrackballReveal", text);
}

double
halfRange(const SliderRange& range)
{
    return 0.5 * (range.rangeMax - range.rangeMin);
}

// travel's share of the range's half, the distance from its middle to either end.
double
travelAcross(const SliderRange& range,
             double travel)
{
    double half = halfRange(range);

    return (half > 0.0) ? travel / half : 0.0;
}

PlanePoint
offsetBetween(const PlanePoint& from,
              const PlanePoint& to)
{
    PlanePoint d;

    d.x = to.x - from.x;
    d.y = to.y - from.y;
    d.valid = from.valid && to.valid;
    d.linear = to.linear;

    return d;
}
} // anonymous namespace

QPoint
colorTrackballRevealPosition(const QPoint& centre,
                             const QPoint& discOffset,
                             const QSize& size,
                             const QRect& screen)
{
    QPoint p = centre - discOffset;

    if (screen.isEmpty()) {
        return p;
    }

    const int right = screen.left() + screen.width() - size.width();
    const int bottom = screen.top() + screen.height() - size.height();

    p.setX(std::max(screen.left(), std::min(p.x(), right)));
    p.setY(std::max(screen.top(), std::min(p.y(), bottom)));

    return p;
}

ColorTrackballRevealLabels
colorTrackballRevealDirectionLabels(ColorEditModeEnum mode)
{
    // U+2212 MINUS SIGN, not a hyphen.
    const QString minus = QString(QChar(0x2212));
    ColorTrackballRevealLabels labels;

    switch (mode) {
    case eColorEditModeS:
        labels.right = QString::fromUtf8("+") + revealText("Hue");
        labels.left = minus + revealText("Hue");
        labels.top = QString::fromUtf8("+") + revealText("Sat");
        labels.bottom = minus + revealText("Sat");
        break;
    case eColorEditModeT:
        // Tint is positive toward magenta, and a drag up raises it.
        labels.right = revealText("Warmer");
        labels.left = revealText("Cooler");
        labels.top = revealText("Less green");
        labels.bottom = revealText("Greener");
        break;
    case eColorEditModeV:
        labels.right = labels.top = QString::fromUtf8("+") + revealText("Val");
        labels.left = labels.bottom = minus + revealText("Val");
        break;
    case eColorEditModeC:
        break;
    }

    return labels;
}

QPointF
colorTrackballRevealDiscPuck(ColorEditModeEnum mode,
                             ColorKnobRoleEnum role,
                             double strokeDx,
                             double strokeDy,
                             const TrackballRates& rates)
{
    switch (mode) {
    case eColorEditModeS: {
        SliderRange hue = sliderMapping(eColorSliderKindHue, role, rates);
        SliderRange sat = sliderMapping(eColorSliderKindSat, role, rates);

        return QPointF(travelAcross(hue, strokeDx * rates.hueDegreesPerPixel), travelAcross(sat, -strokeDy * rates.satPlanePerPixel));
    }
    case eColorEditModeT: {
        SliderRange temp = sliderMapping(eColorSliderKindTemp, role, rates);
        SliderRange tint = sliderMapping(eColorSliderKindTint, role, rates);

        return QPointF(travelAcross(temp, strokeDx * tempRatePerPixel(rates, role)), travelAcross(tint, -strokeDy * tintRatePerPixel(rates, role)));
    }
    case eColorEditModeV: {
        SliderRange value = sliderMapping(eColorSliderKindValue, role, rates);
        double s = travelAcross(value, (strokeDx - strokeDy) * valueRatePerPixel(rates, role));

        return QPointF(s * kInvSqrt2, s * kInvSqrt2);
    }
    case eColorEditModeC:
        break;
    }

    return QPointF(0.0, 0.0);
}

ColorTrackballRevealWheelState
colorTrackballRevealWheelState(ColorKnobRoleEnum role,
                               const LumaBasis& basis,
                               const KnobColorValue& start,
                               const KnobColorValue& live,
                               double strokeDx,
                               double strokeDy,
                               const TrackballRates& rates)
{
    ColorTrackballRevealWheelState state;

    state.anchor = start;
    state.offset = offsetBetween(toPlane(role, basis, start), toPlane(role, basis, live));
    if (!state.offset.valid) {
        state.offset.x = strokeDx * rates.editModePlanePerPixel;
        state.offset.y = -strokeDy * rates.editModePlanePerPixel;
        state.offset.valid = true;
    }

    return state;
}

ColorValueRulerSource
colorValueRulerSource(ColorKnobRoleEnum role,
                      const LumaBasis& basis,
                      const KnobColorValue& start,
                      double strokeDx,
                      double strokeDy,
                      const TrackballRates& rates)
{
    ColorValueRulerSource source;
    const double perPixel = valueRatePerPixel(rates, role);

    source.start = colorValueAxisLuma(role, basis, start);
    source.travel = strokeDx - strokeDy;
    if (isRatioRole(role)) {
        source.spec.kind = eEditModeKindScale;
        source.rates.scaleFractionPerPixel = std::expm1(perPixel * std::log(2.0));
    } else {
        source.spec.kind = eEditModeKindGeneric;
        source.spec.increments.assign(1, perPixel);
    }

    return source;
}

ColorTrackballReveal::ColorTrackballReveal()
    : QWidget(nullptr, colorTrackballFollowCursorWindowFlags())
    , _wheel(nullptr)
    , _disc(nullptr)
    , _valueDisc(nullptr)
    , _ruler(nullptr)
    , _gearArc(nullptr)
    , _showingValue(false)
    , _rulerShown(false)
    , _mode(eColorEditModeC)
    , _role(eColorKnobRoleGain)
    , _basis(kRec709LumaWeights)
    , _pills()
    , _labels()
    , _pillsShown(true)
    , _readout(nullptr)
    , _block(nullptr)
    , _discRect()
{
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);

    const int side = diameter();

    _discRect = QRect(0, 0, side, side);
    _wheel = new ColorWheelWidget(this);
    _disc = new ColorModeDiscWidget(this);
    _valueDisc = new ValueModeDiscWidget(this);
    for (QWidget* w : { static_cast<QWidget*>(_wheel), static_cast<QWidget*>(_disc), static_cast<QWidget*>(_valueDisc) }) {
        w->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        w->setFocusPolicy(Qt::NoFocus);
        w->setGeometry(_discRect);
    }
    _wheel->setPreferredDiameter(side);
    _disc->hide();
    _valueDisc->hide();
    _ruler = new EditModeRulerWidget(this);
    _ruler->hide();
    _gearArc = new EditModeGearArcWidget(this);

    const char* pillNames[4] = { "ColorTrackballRevealPillRight", "ColorTrackballRevealPillLeft", "ColorTrackballRevealPillTop", "ColorTrackballRevealPillBottom" };

    for (int i = 0; i < 4; ++i) {
        _pills[i] = new ColorTrackballPill(this);
        _pills[i]->setObjectName(QString::fromUtf8(pillNames[i]));
        _pills[i]->hide();
    }
    _readout = new ColorTrackballReadoutBox(this);
    _readout->setMinimumBoxWidth(kReadoutMinWidth);
    _readout->hide();
    _block = new ColorTrackballHudBlock(this);
    _block->setValueLineShown(false);
    relayout();
}

ColorTrackballReveal::~ColorTrackballReveal()
{
}

int
ColorTrackballReveal::diameter()
{
    return (int)TO_DPIX(kRevealDiameter);
}

void
ColorTrackballReveal::setKnob(ColorKnobRoleEnum role,
                              const LumaBasis& basis,
                              const DisplayConverter& converter,
                              double rim)
{
    _role = role;
    _basis = basis;
    _wheel->setBasis(basis);
    _wheel->setRole(role);
    _wheel->setRim(rim);
    _wheel->setDisplayConverter(converter);
    _disc->setBasis(basis);
    _disc->setDisplayConverter(converter);
    _disc->forgetHue();
}

void
ColorTrackballReveal::setMode(ColorEditModeEnum mode)
{
    _mode = mode;
    _showingValue = false;
    _valueDisc->hide();
    setRulerShown(mode == eColorEditModeV);
    if (mode == eColorEditModeC) {
        _disc->hide();
        _wheel->show();
    } else if (mode == eColorEditModeV) {
        _disc->hide();
        _wheel->hide();
    } else {
        _disc->setMode(mode);
        _wheel->hide();
        _disc->show();
    }
}

void
ColorTrackballReveal::setValueKind(EditModeKindEnum kind)
{
    _showingValue = true;
    _wheel->hide();
    _disc->hide();
    _valueDisc->setKind(kind);
    _valueDisc->setVisible(!editModeKindUsesRuler(kind));
    setRulerShown(editModeKindUsesRuler(kind));
}

void
ColorTrackballReveal::setRulerShown(bool shown)
{
    if (shown == _rulerShown) {
        return;
    }
    _rulerShown = shown;
    _ruler->setVisible(shown);
    _gearArc->setVisible(!shown);
    _readout->setValueFontPx(shown ? (_ruler->isCompact() ? kCompactRulerReadoutFontPx : kRulerReadoutFontPx) : kReadoutFontPx);
    _readout->setMinimumBoxWidth(shown ? (_ruler->isCompact() ? kCompactRulerWidth * kCompactRulerReadoutShare : kRulerWidth * kRulerReadoutShare) : kReadoutMinWidth);
    applyPillTexts();
    relayout();
}

void
ColorTrackballReveal::setRulerSource(const EditModeValueStrokeSpec& spec,
                                     const EditModeValueRates& rates,
                                     int dimension,
                                     double start,
                                     double travel,
                                     bool strokeActive,
                                     double startMark)
{
    _ruler->setSource(spec, rates, dimension, start, travel, strokeActive, startMark);
}

void
ColorTrackballReveal::setRulerCompact(bool compact)
{
    if (compact == _ruler->isCompact()) {
        return;
    }
    _ruler->setCompact(compact);
    if (_rulerShown) {
        _readout->setValueFontPx(compact ? kCompactRulerReadoutFontPx : kRulerReadoutFontPx);
        _readout->setMinimumBoxWidth(compact ? kCompactRulerWidth * kCompactRulerReadoutShare : kRulerWidth * kRulerReadoutShare);
        applyPillTexts();
        relayout();
    }
}

void
ColorTrackballReveal::setGear(double gear)
{
    _ruler->setGear(gear);
    _gearArc->setGear(gear);
}

void
ColorTrackballReveal::setValueTravel(double dx,
                                     double dy)
{
    _valueDisc->setTravel(dx, dy);
}

bool
ColorTrackballReveal::applyPillTexts()
{
    ColorTrackballRevealLabels labels;

    // A ruler only moves along its tape, so it names the two ends, and its small form has none.
    if (_pillsShown && !(_rulerShown && _ruler->isCompact())) {
        labels = _labels;
        if (_rulerShown) {
            labels.top.clear();
            labels.bottom.clear();
        }
    }

    return colorTrackballSetPillTexts(_pills, labels);
}

void
ColorTrackballReveal::setPillTexts(const ColorTrackballRevealLabels& labels)
{
    _labels = labels;
    if (applyPillTexts()) {
        relayout();
    }
}

void
ColorTrackballReveal::setHudState(const ColorTrackballHudState& state)
{
    const QSize blockBefore = _block->size();
    const QSize readoutBefore = _readout->size();
    const bool readoutWasShown = !_readout->isHidden();
    bool changed = false;

    _block->setState(state);
    _readout->setValues(state.values, state.strokeActive);
    _readout->setVisible(!state.values.empty());
    if (_pillsShown != colorTrackballHudShowsPills(state.level)) {
        _pillsShown = !_pillsShown;
        applyPillTexts();
        _ruler->setCaptionsShown(_pillsShown);
        _gearArc->setCaptionsShown(_pillsShown);
        changed = true;
    }
    if (changed || (_block->size() != blockBefore) || (_readout->size() != readoutBefore) || (readoutWasShown == _readout->isHidden())) {
        relayout();
    }
}

void
ColorTrackballReveal::relayout()
{
    if (_rulerShown) {
        relayoutRuler();

        return;
    }

    const QPoint globalDiscCentre = mapToGlobal(getDiscCentre());
    const int side = diameter();
    const double Ro = colorWheelRingOuterRadius(QSize(side, side));
    const double gap = TO_DPIX(kPillGap);
    // Laid out around a disc centred on the origin, then shifted so the window starts at 0, 0.
    const int reach = (int)std::ceil(Ro + gap);
    QRect disc(-side / 2, -side / 2, side, side);
    QSize pillSizes[4];
    QRect pillRects[4];

    for (int i = 0; i < 4; ++i) {
        pillSizes[i] = _pills[i]->sizeHint();
    }
    colorTrackballPlacePills(reach, reach, pillSizes, pillRects);

    _gearArc->setRingRadius(Ro);

    const int arcHalf = (int)std::ceil(Ro) + EditModeGearArcWidget::reach(_gearArc->captionsShown());
    const QRect arc(-arcHalf, 0, 2 * arcHalf, arcHalf);
    const int arcBottom = (int)std::ceil(_gearArc->extentBelowCentre());

    // The gear arc sits under the ring, so the bottom pill moves below it.
    pillRects[ePillBottom].moveTop(std::max(pillRects[ePillBottom].top(), arcBottom + (int)std::ceil(gap)));

    const bool hasPills = !_pills[ePillBottom]->isHidden();
    const bool hasReadout = !_readout->isHidden();
    const int gapBelow = (int)std::ceil(TO_DPIY(kBlockGap));
    const int readoutTop = (hasPills ? pillRects[ePillBottom].bottom() + 1 : arcBottom) + gapBelow;
    const QSize readoutSize = _readout->size();
    const QRect readout(QPoint(-readoutSize.width() / 2, readoutTop), readoutSize);
    const int blockTop = hasReadout ? readout.bottom() + 1 + gapBelow : readoutTop;
    const QSize blockSize = _block->size();
    QRect block(QPoint(-blockSize.width() / 2, blockTop), blockSize);
    QRect bounds = disc.united(block).united(arc);

    if (hasReadout) {
        bounds = bounds.united(readout);
    }

    if (hasPills) {
        for (int i = 0; i < 4; ++i) {
            bounds = bounds.united(pillRects[i]);
        }
    }

    const QPoint shift = -bounds.topLeft();

    _discRect = disc.translated(shift);
    _wheel->setGeometry(_discRect);
    _disc->setGeometry(_discRect);
    _valueDisc->setGeometry(_discRect);
    _gearArc->setGeometry(arc.translated(shift));
    for (int i = 0; i < 4; ++i) {
        _pills[i]->setGeometry(pillRects[i].translated(shift));
    }
    _readout->setGeometry(readout.translated(shift));
    _block->setGeometry(block.translated(shift));
    setFixedSize(bounds.size());

    // The translucent background shows as black without a compositor, so only the shapes are
    // let through.
    QRegion mask(_discRect, QRegion::Ellipse);

    mask = mask.united(_gearArc->paintedRegion().translated(_gearArc->pos()));
    if (hasPills) {
        mask = mask.united(colorTrackballPillsRegion(_pills));
    }
    if (hasReadout) {
        mask = mask.united(colorTrackballRoundedRegion(_readout->geometry(), colorTrackballHudBlockRadius()));
    }
    mask = mask.united(colorTrackballRoundedRegion(_block->geometry(), colorTrackballHudBlockRadius()));
    setMask(mask);

    move(globalDiscCentre - getDiscCentre());
}

void
ColorTrackballReveal::relayoutRuler()
{
    const QPoint globalDiscCentre = mapToGlobal(getDiscCentre());
    const QSize tapeSize = _ruler->getTapeRect().size();
    const QSize rulerSize = _ruler->sizeHint();
    // Laid out around a tape centred on the origin, then shifted so the window starts at 0, 0.
    const QRect tape(-tapeSize.width() / 2, -tapeSize.height() / 2, tapeSize.width(), tapeSize.height());
    const QRect ruler(tape.topLeft(), rulerSize);
    const int pillGap = (int)std::lround(TO_DPIX(kRulerPillGap));
    const bool hasPills = !_pills[ePillRight]->isHidden() || !_pills[ePillLeft]->isHidden();
    const QSize rightSize = _pills[ePillRight]->sizeHint();
    const QSize leftSize = _pills[ePillLeft]->sizeHint();
    const QRect rightPill(QPoint(tape.right() + 1 + pillGap, -rightSize.height() / 2), rightSize);
    const QRect leftPill(QPoint(tape.left() - pillGap - leftSize.width(), -leftSize.height() / 2), leftSize);
    const bool hasReadout = !_readout->isHidden();
    const int gapBelow = (int)std::ceil(TO_DPIY(kBlockGap));
    const int readoutTop = ruler.bottom() + 1 + gapBelow;
    const QSize readoutSize = _readout->size();
    const QRect readout(QPoint(-readoutSize.width() / 2, readoutTop), readoutSize);
    const int blockTop = hasReadout ? readout.bottom() + 1 + gapBelow : readoutTop;
    const QSize blockSize = _block->size();
    const QRect block(QPoint(-blockSize.width() / 2, blockTop), blockSize);
    QRect bounds = ruler.united(block);

    if (hasReadout) {
        bounds = bounds.united(readout);
    }
    if (hasPills) {
        bounds = bounds.united(rightPill).united(leftPill);
    }

    const QPoint shift = -bounds.topLeft();

    _discRect = tape.translated(shift);
    _ruler->setGeometry(ruler.translated(shift));
    _pills[ePillRight]->setGeometry(rightPill.translated(shift));
    _pills[ePillLeft]->setGeometry(leftPill.translated(shift));
    _readout->setGeometry(readout.translated(shift));
    _block->setGeometry(block.translated(shift));
    setFixedSize(bounds.size());

    QRegion mask = _ruler->paintedRegion().translated(_ruler->pos());

    if (hasPills) {
        mask = mask.united(colorTrackballPillsRegion(_pills));
    }
    if (hasReadout) {
        mask = mask.united(colorTrackballRoundedRegion(_readout->geometry(), colorTrackballHudBlockRadius()));
    }
    mask = mask.united(colorTrackballRoundedRegion(_block->geometry(), colorTrackballHudBlockRadius()));
    setMask(mask);

    move(globalDiscCentre - getDiscCentre());
} // ColorTrackballReveal::relayoutRuler

QWidget*
ColorTrackballReveal::getModeWidget() const
{
    if (_showingValue) {
        if (_rulerShown) {
            return _ruler;
        }

        return _valueDisc;
    }
    if (_rulerShown) {
        return _ruler;
    }
    if (_mode == eColorEditModeC) {
        return _wheel;
    }

    return _disc;
}

void
ColorTrackballReveal::setStroke(const KnobColorValue& start,
                                const KnobColorValue& live,
                                double strokeDx,
                                double strokeDy,
                                const TrackballRates& rates)
{
    if (_mode == eColorEditModeC) {
        ColorTrackballRevealWheelState state = colorTrackballRevealWheelState(_role, _basis, start, live, strokeDx, strokeDy, rates);

        _wheel->setValue(state.anchor);
        _wheel->setDragOffset(state.offset);

        return;
    }
    if (_mode == eColorEditModeV) {
        const ColorValueRulerSource source = colorValueRulerSource(_role, _basis, start, strokeDx, strokeDy, rates);
        const bool stroking = (strokeDx != 0.0) || (strokeDy != 0.0);

        setRulerSource(source.spec, source.rates, 0, source.start, source.travel, stroking, source.start);

        return;
    }
    _disc->setCentreValue(_role, live);
    _disc->setPuck(colorTrackballRevealDiscPuck(_mode, _role, strokeDx, strokeDy, rates));
}

void
ColorTrackballReveal::centreOn(const QPoint& globalPos)
{
    move(colorTrackballRevealPosition(globalPos, getDiscCentre(), size(), colorTrackballScreenRectAt(globalPos)));
}

NATRON_NAMESPACE_EXIT
