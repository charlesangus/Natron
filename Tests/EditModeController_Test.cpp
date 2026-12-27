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

#include "Global/Macros.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QRect>
#include <QScreen>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/ColorWheelMath.h"
#include "Engine/EditModeKind.h"
#include "Engine/EditModeRuler.h"
#include "Engine/EditModeStroke.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Transform/Transform.h"

#include "Gui/ClickableLabel.h"
#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeController.h"
#include "Gui/EditModeRulerWidget.h"
#include "Gui/KnobGuiBool.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/TransformGroupEditModeTarget.h"
#include "Gui/ValueKnobEditModeTarget.h"
#include "Gui/ValueModeDiscWidget.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_ENTER

class EditModeControllerTestAccess {
public:
    static std::unique_ptr<EditModeController> make()
    {
        return std::unique_ptr<EditModeController>(new EditModeController(nullptr));
    }

    static bool handHeld(const EditModeController& mode)
    {
        return mode._cursors.isHandHeld();
    }

    static ColorTrackballPointerHud& pointerHud(EditModeController& mode)
    {
        return *mode.ensurePointerHud();
    }

    static bool warpNearScreenEdge(EditModeController& mode,
                                   const QPoint& globalPos)
    {
        return mode.warpNearScreenEdge(QPointF(globalPos));
    }

    static QPoint pointerPos(const EditModeController& mode)
    {
        return mode._pointerPos;
    }

    static void pressAt(EditModeController& mode,
                        const QPoint& globalPos)
    {
        mode._lastPos = QPointF(globalPos);
        mode._pointerPos = globalPos;
        mode._strokeStartPos = globalPos;
        mode.beginStroke();
    }

    static void moveTo(EditModeController& mode,
                       const QPoint& globalPos,
                       bool spontaneous)
    {
        mode.moveStroke(QPointF(globalPos), Qt::NoModifier, spontaneous);
    }

    static void key(EditModeController& mode,
                    int key,
                    bool press,
                    Qt::KeyboardModifiers modifiers)
    {
        QKeyEvent e(press ? QEvent::KeyPress : QEvent::KeyRelease, key, modifiers);

        if (press) {
            mode.handleKeyPress(&e);
        } else {
            mode.handleKeyRelease(&e);
        }
    }

    static ColorTrackballReveal* reveal(EditModeController& mode)
    {
        return mode._reveal.data();
    }
};

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

namespace {
const double kAP1Weights[3] = { 0.2722287168, 0.6740817658, 0.0536895174 };
const double kAP1ToXYZ[9] = {
    0.6624541811, 0.1340042065, 0.1561876870,
    0.2722287168, 0.6740817658, 0.0536895174,
    -0.0055746495, 0.0040607335, 1.0103391003
};

LumaBasis
acescg()
{
    return LumaBasis(kAP1Weights, kAP1ToXYZ);
}

KnobColorValue
rgba(double r,
     double g,
     double b,
     double a)
{
    KnobColorValue v;

    v.rgb[0] = r;
    v.rgb[1] = g;
    v.rgb[2] = b;
    v.a = a;
    v.hasAlpha = true;

    return v;
}

ColorKnobInfo
knobInfo(bool enabled,
         bool visible)
{
    ColorKnobInfo info;

    info.scriptName = "colour";
    info.enabled = enabled;
    info.visible = visible;

    return info;
}

void
expectSameValue(const KnobColorValue& expected,
                const KnobColorValue& actual,
                double tolerance)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected.rgb[i], actual.rgb[i], tolerance) << "channel " << i;
    }
    EXPECT_NEAR(expected.a, actual.a, tolerance) << "alpha";
}
} // namespace

TEST(EditModeControllerKeys, ModeKeysPickTheMode)
{
    ColorEditModeKeyAction c = classifyColorEditModeKey(Qt::Key_C, Qt::NoModifier, false);
    ColorEditModeKeyAction s = classifyColorEditModeKey(Qt::Key_S, Qt::NoModifier, false);
    ColorEditModeKeyAction t = classifyColorEditModeKey(Qt::Key_T, Qt::NoModifier, true);
    ColorEditModeKeyAction v = classifyColorEditModeKey(Qt::Key_V, Qt::ShiftModifier, false);

    EXPECT_EQ(eColorEditModeKeySetMode, c.action);
    EXPECT_EQ(eColorEditModeC, c.mode);
    EXPECT_EQ(eColorEditModeKeySetMode, s.action);
    EXPECT_EQ(eColorEditModeS, s.mode);
    EXPECT_EQ(eColorEditModeKeySetMode, t.action);
    EXPECT_EQ(eColorEditModeT, t.mode);
    EXPECT_EQ(eColorEditModeKeySetMode, v.action);
    EXPECT_EQ(eColorEditModeV, v.mode);
}

TEST(EditModeControllerKeys, DroppedAndForeignKeysAreSwallowed)
{
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_H, Qt::NoModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_S, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_C, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_G, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_Down, Qt::NoModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_Delete, Qt::NoModifier, false).action);
}

TEST(EditModeControllerKeys, ShortcutOverrideClaimsBareSWhileEngaged)
{
    QList<QKeySequence> passThrough;

    passThrough.push_back(QKeySequence(Qt::CTRL | Qt::Key_E));

    // Bare S is Project Settings' own shortcut; the mode must claim it instead of letting it
    // through, the same as it claims every other key that is not named in passThrough.
    EXPECT_TRUE(colorEditModeShortcutOverrideAccepted(Qt::Key_S, Qt::NoModifier, passThrough));
    EXPECT_TRUE(colorEditModeShortcutOverrideAccepted(Qt::Key_C, Qt::NoModifier, passThrough));
    EXPECT_FALSE(colorEditModeShortcutOverrideAccepted(Qt::Key_E, Qt::ControlModifier, passThrough));
}

TEST(EditModeControllerKeys, EscapeAndEnterAccept)
{
    EXPECT_EQ(eColorEditModeKeyAccept, classifyColorEditModeKey(Qt::Key_Escape, Qt::NoModifier, false).action);
    EXPECT_EQ(eColorEditModeKeyAccept, classifyColorEditModeKey(Qt::Key_Return, Qt::NoModifier, true).action);
    EXPECT_EQ(eColorEditModeKeyAccept, classifyColorEditModeKey(Qt::Key_Enter, Qt::KeypadModifier, false).action);
}

TEST(EditModeControllerKeys, CtrlUpDownSwitchKnob)
{
    EXPECT_EQ(eColorEditModeKeyPreviousKnob, classifyColorEditModeKey(Qt::Key_Up, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeyNextKnob, classifyColorEditModeKey(Qt::Key_Down, Qt::ControlModifier | Qt::KeypadModifier, true).action);
}

TEST(EditModeControllerKeys, UndoAndRedoOnlyBetweenStrokes)
{
    EXPECT_EQ(eColorEditModeKeyUndo, classifyColorEditModeKey(Qt::Key_Z, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeyRedo, classifyColorEditModeKey(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier, false).action);
    EXPECT_EQ(eColorEditModeKeyRedo, classifyColorEditModeKey(Qt::Key_Y, Qt::ControlModifier, false).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_Z, Qt::ControlModifier, true).action);
    EXPECT_EQ(eColorEditModeKeySwallow, classifyColorEditModeKey(Qt::Key_Z, Qt::NoModifier, false).action);
}

TEST(EditModeControllerKeys, ModifierKeysReportTheirOwnState)
{
    EXPECT_EQ(Qt::KeyboardModifiers(Qt::ControlModifier), colorEditModeModifiersAfterKey(Qt::Key_Control, true, Qt::NoModifier));
    EXPECT_EQ(Qt::KeyboardModifiers(Qt::ShiftModifier), colorEditModeModifiersAfterKey(Qt::Key_Control, false, Qt::ControlModifier | Qt::ShiftModifier));
    EXPECT_EQ(Qt::KeyboardModifiers(Qt::ShiftModifier), colorEditModeModifiersAfterKey(Qt::Key_C, true, Qt::ShiftModifier));
}

TEST(EditModeControllerKnobs, StepsSkipIllegalKnobsAndStopAtTheEnds)
{
    std::vector<ColorKnobInfo> knobs;

    knobs.push_back(knobInfo(true, true));
    knobs.push_back(knobInfo(false, true));
    knobs.push_back(knobInfo(true, false));
    knobs.push_back(knobInfo(true, true));

    EXPECT_EQ(3, stepColorKnobIndex(knobs, 0, 1));
    EXPECT_EQ(0, stepColorKnobIndex(knobs, 3, -1));
    EXPECT_EQ(-1, stepColorKnobIndex(knobs, 3, 1));
    EXPECT_EQ(-1, stepColorKnobIndex(knobs, 0, -1));
}

TEST(EditModeControllerKnobs, WheelStepsOncePerNotch)
{
    int accumulator = 0;

    EXPECT_EQ(1, takeColorEditModeWheelNotches(&accumulator, 120));
    EXPECT_EQ(0, takeColorEditModeWheelNotches(&accumulator, 60));
    EXPECT_EQ(1, takeColorEditModeWheelNotches(&accumulator, 60));
    EXPECT_EQ(0, takeColorEditModeWheelNotches(&accumulator, 100));
    EXPECT_EQ(-1, takeColorEditModeWheelNotches(&accumulator, -120));
    EXPECT_EQ(-2, takeColorEditModeWheelNotches(&accumulator, -240));
}

TEST(EditModeControllerStroke, ValueOnHundredPixelsDoublesGainAndAlpha)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke right;
    ColorEditModeStroke up;

    right.begin(rgba(1, 1, 1, 1), 0.0);
    right.addMove(100.0, 0.0, 1.0);
    up.begin(rgba(1, 1, 1, 1), 0.0);
    up.addMove(0.0, -100.0, 1.0);

    ChromaEditResult r = right.evaluate(eColorEditModeV, eColorKnobRoleGain, basis, rates);
    ChromaEditResult u = up.evaluate(eColorEditModeV, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(r.valid);
    ASSERT_TRUE(u.valid);
    expectSameValue(rgba(2, 2, 2, 2), r.value, 1e-12);
    expectSameValue(rgba(2, 2, 2, 2), u.value, 1e-12);
}

TEST(EditModeControllerStroke, ManySmallMovesLandWhereOneBigMoveDoes)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke small;
    ColorEditModeStroke big;

    small.begin(rgba(1.2, 1.0, 0.8, 1.0), 0.0);
    big.begin(rgba(1.2, 1.0, 0.8, 1.0), 0.0);
    for (int i = 0; i < 100; ++i) {
        small.addMove(1.0, -0.5, 1.0);
    }
    big.addMove(100.0, -50.0, 1.0);

    ChromaEditResult s = small.evaluate(eColorEditModeC, eColorKnobRoleGain, basis, rates);
    ChromaEditResult b = big.evaluate(eColorEditModeC, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(s.valid);
    ASSERT_TRUE(b.valid);
    expectSameValue(b.value, s.value, 1e-12);
}

TEST(EditModeControllerStroke, DraggingBackReturnsToTheStart)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    KnobColorValue start = rgba(1.1, 1.0, 0.9, 1.0);
    ColorEditModeStroke stroke;

    stroke.begin(start, 0.0);
    stroke.addMove(50.0, 20.0, 1.0);
    stroke.addMove(-50.0, -20.0, 1.0);

    const ColorEditModeEnum modes[] = { eColorEditModeC, eColorEditModeS, eColorEditModeT, eColorEditModeV };

    for (std::size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); ++m) {
        ChromaEditResult r = stroke.evaluate(modes[m], eColorKnobRoleGain, basis, rates);

        ASSERT_TRUE(r.valid) << "mode " << m;
        expectSameValue(start, r.value, 1e-9);
    }
}

TEST(EditModeControllerStroke, GearAppliesFromTheNextMoveOnly)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke geared;
    ColorEditModeStroke plain;

    geared.begin(rgba(1, 1, 1, 1), 0.0);
    geared.addMove(10.0, 0.0, 1.0);
    geared.addMove(10.0, 0.0, gear(true, false));
    plain.begin(rgba(1, 1, 1, 1), 0.0);
    plain.addMove(11.0, 0.0, 1.0);

    EXPECT_NEAR(11.0, geared.getTotalDx(), 1e-12);

    ChromaEditResult g = geared.evaluate(eColorEditModeV, eColorKnobRoleGain, basis, rates);
    ChromaEditResult p = plain.evaluate(eColorEditModeV, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(g.valid);
    expectSameValue(p.value, g.value, 1e-12);
}

TEST(EditModeControllerStroke, ChromaModesKeepLuma)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    KnobColorValue start = rgba(1.1, 1.0, 0.9, 1.0);
    const double Y = luma(basis, start.rgb);
    const ColorEditModeEnum modes[] = { eColorEditModeC, eColorEditModeS, eColorEditModeT };

    for (std::size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); ++m) {
        ColorEditModeStroke stroke;

        stroke.begin(start, 0.0);
        stroke.addMove(40.0, -30.0, 1.0);

        ChromaEditResult r = stroke.evaluate(modes[m], eColorKnobRoleGain, basis, rates);

        ASSERT_TRUE(r.valid) << "mode " << m;
        EXPECT_NEAR(Y, luma(basis, r.value.rgb), 1e-12 * Y) << "mode " << m;
        EXPECT_DOUBLE_EQ(1.0, r.value.a) << "mode " << m;
    }
}

TEST(EditModeControllerStroke, SModeNeutralStartGrowsSaturationAlongTheDraggedHue)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke stroke;

    stroke.begin(rgba(1, 1, 1, 1), 10.0);
    // 60 px of x at 0.5 degree per px turns the remembered hue by 30 degrees; 1000 px up grows
    // saturation by 1000 times the saturation rate.
    stroke.addMove(60.0, -1000.0, 1.0);

    ChromaEditResult r = stroke.evaluate(eColorEditModeS, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(r.valid);

    PlanePoint p = toPlane(eColorKnobRoleGain, basis, r.value);

    ASSERT_TRUE(p.valid);
    EXPECT_NEAR(10.0 + 60.0 * rates.hueDegreesPerPixel, planeHue(p), 1e-6);
    EXPECT_NEAR(1000.0 * rates.satPlanePerPixel, planeSaturation(p), 1e-9);
    EXPECT_NEAR(planeHue(p), stroke.rememberedHueAfter(eColorEditModeS, eColorKnobRoleGain, basis, r.value, rates), 1e-9);
}

TEST(EditModeControllerStroke, CModeDragTranslatesThePlaneLikeTheWheelsOwnTrackball)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke stroke;

    stroke.begin(rgba(1, 1, 1, 1), 0.0);
    stroke.addMove(64.0, 0.0, 1.0);

    ChromaEditResult r = stroke.evaluate(eColorEditModeC, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(r.valid);

    PlanePoint p = toPlane(eColorKnobRoleGain, basis, r.value);

    ASSERT_TRUE(p.valid);
    EXPECT_NEAR(rates.wheelRim, p.x, 1e-9);
    EXPECT_NEAR(0.0, p.y, 1e-9);
    EXPECT_NEAR(1.0, luma(basis, r.value.rgb), 1e-12);
}

TEST(EditModeControllerStroke, RememberedHueAdvancesOnAnSStrokeThatStaysNeutral)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    KnobColorValue neutral = rgba(1, 1, 1, 1);
    ColorEditModeStroke stroke;

    stroke.begin(neutral, 350.0);
    stroke.addMove(40.0, 0.0, 1.0);

    // Only S reads its stroke's hue travel back into the remembered hue: C's translate has no
    // hue axis of its own to lose, and V never touches hue either.
    EXPECT_NEAR(10.0, stroke.rememberedHueAfter(eColorEditModeS, eColorKnobRoleGain, basis, neutral, rates), 1e-9);
    EXPECT_NEAR(350.0, stroke.rememberedHueAfter(eColorEditModeC, eColorKnobRoleGain, basis, neutral, rates), 1e-9);
    EXPECT_NEAR(350.0, stroke.rememberedHueAfter(eColorEditModeV, eColorKnobRoleGain, basis, neutral, rates), 1e-9);
}

TEST(EditModeControllerStroke, AxisLockHoldsACStrokeToItsLongerAxis)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke stroke;

    stroke.begin(rgba(1, 1, 1, 1), 0.0);
    stroke.addMove(64.0, -20.0, 1.0);
    stroke.setAxisLock(true);
    EXPECT_NEAR(64.0, stroke.getTotalDx(), 1e-12);
    EXPECT_NEAR(0.0, stroke.getTotalDy(), 1e-12);
    stroke.addMove(0.0, -500.0, 1.0);

    ChromaEditResult r = stroke.evaluate(eColorEditModeC, eColorKnobRoleGain, basis, rates);

    ASSERT_TRUE(r.valid);

    PlanePoint p = toPlane(eColorKnobRoleGain, basis, r.value);

    ASSERT_TRUE(p.valid);
    EXPECT_NEAR(rates.wheelRim, p.x, 1e-9);
    EXPECT_NEAR(0.0, p.y, 1e-9);

    stroke.setAxisLock(false);
    stroke.addMove(0.0, -10.0, 1.0);
    EXPECT_NEAR(10.0, -stroke.getTotalDy(), 1e-12);
}

TEST(EditModeControllerStroke, AxisLockAfterAGearChangePicksTheAxisByPointerTravel)
{
    ColorEditModeStroke stroke;

    stroke.begin(rgba(1, 1, 1, 1), 0.0);
    stroke.addMove(100.0, 0.0, 0.1);
    stroke.addMove(0.0, -20.0, 1.0);
    stroke.setAxisLock(true);
    EXPECT_NEAR(10.0, stroke.getTotalDx(), 1e-12);
    EXPECT_NEAR(0.0, stroke.getTotalDy(), 1e-12);
}

TEST(EditModeControllerStroke, OffsetCStrokeStepsStayWithinTheGearsPerPixelStep)
{
    TrackballRates rates;
    const LumaBasis bases[2] = { acescg(), LumaBasis(kRec709LumaWeights) };
    // Zero, a small offset, and offsets whose 0.18 pivot is dim or nearly out of gamut, where the
    // projective plane is close to its horizon.
    const KnobColorValue starts[5] = {
        rgba(0, 0, 0, 0), rgba(0.01, -0.005, 0.002, 0), rgba(-0.19, -0.19, 0.17, 0), rgba(-0.198, -0.189, 0.049, 0), rgba(-0.17, -0.17, -0.17, 0)
    };
    const double gears[3] = { gear(false, false), gear(true, false), gear(true, true) };
    // The linear plane moves a channel by at most about 1.2 per plane unit in ACEScg and 1.7 in
    // the weights-only stand-in plane.
    const double kChannelPerPlaneUnit = 2.0;

    for (const LumaBasis& basis : bases) {
        for (const KnobColorValue& start : starts) {
            for (double g : gears) {
                const double bound = kChannelPerPlaneUnit * g * rates.editModePlanePerPixel;

                for (int a = 0; a < 16; ++a) {
                    const double theta = a * 3.14159265358979323846 / 8.0;
                    const double ux = std::cos(theta);
                    const double uy = std::sin(theta);
                    ColorEditModeStroke stroke;
                    KnobColorValue previous = start;

                    stroke.begin(start, 0.0);
                    for (int r = 1; r <= 60; ++r) {
                        stroke.addMove(ux, uy, g);

                        ChromaEditResult result = stroke.evaluate(eColorEditModeC, eColorKnobRoleOffset, basis, rates);

                        ASSERT_TRUE(result.valid) << "angle " << a << " radius " << r;
                        for (int c = 0; c < 3; ++c) {
                            EXPECT_LE(std::fabs(result.value.rgb[c] - previous.rgb[c]), bound) << "gear " << g << " angle " << a << " radius " << r << " channel " << c;
                        }
                        EXPECT_NEAR(luma(basis, start.rgb), luma(basis, result.value.rgb), 1e-12);
                        previous = result.value;
                    }
                }
            }
        }
    }
}

TEST(EditModeControllerNames, ModeKeyNames)
{
    EXPECT_EQ(std::string("C"), colorEditModeKeyName(eColorEditModeC).toStdString());
    EXPECT_EQ(std::string("S"), colorEditModeKeyName(eColorEditModeS).toStdString());
    EXPECT_EQ(std::string("T"), colorEditModeKeyName(eColorEditModeT).toStdString());
    EXPECT_EQ(std::string("V"), colorEditModeKeyName(eColorEditModeV).toStdString());
    EXPECT_TRUE(EditModeController::instanceFor(nullptr) == nullptr);
}

TEST(EditModeControllerStroke, LongPowerValueStrokeParksAtTheGammaCap)
{
    TrackballRates rates;
    LumaBasis basis = acescg();
    ColorEditModeStroke stroke;
    double previous = 1.0;

    stroke.begin(rgba(1, 1, 1, 1), 0.0);
    for (int i = 0; i < 100; ++i) {
        stroke.addMove(10.0, 0.0, 1.0);

        ChromaEditResult r = stroke.evaluate(eColorEditModeV, eColorKnobRolePower, basis, rates);

        ASSERT_TRUE(r.valid);
        EXPECT_GE(r.value.rgb[0], previous - 1e-12) << "move " << i;
        EXPECT_LE(r.value.rgb[0], kPowerGammaMax + 1e-12) << "move " << i;
        previous = r.value.rgb[0];
    }
    EXPECT_NEAR(kPowerGammaMax, previous, 1e-9);
}

namespace {
int
overrideCursorDepth()
{
    // Pops everything to count it, then puts the same shapes back in the same order.
    std::vector<Qt::CursorShape> shapes;

    while (QGuiApplication::overrideCursor()) {
        shapes.push_back(QGuiApplication::overrideCursor()->shape());
        QGuiApplication::restoreOverrideCursor();
    }
    for (std::size_t i = shapes.size(); i > 0; --i) {
        QGuiApplication::setOverrideCursor(QCursor(shapes[i - 1]));
    }

    return (int)shapes.size();
}

const Settings::EditModeFeedbackEnum kCrosshairReveal = Settings::eEditModeFeedbackCrosshairReveal;
const Settings::EditModeFeedbackEnum kWidgetCursor = Settings::eEditModeFeedbackWidgetCursor;
const Settings::EditModeFeedbackEnum kCrosshairOnly = Settings::eEditModeFeedbackCrosshairOnly;

Qt::CursorShape
topCursor()
{
    return QGuiApplication::overrideCursor() ? QGuiApplication::overrideCursor()->shape() : Qt::ArrowCursor;
}

// What the controller asks of its cursors with the switch's feedback at one moment.
void
syncCursors(ColorEditModeCursors& cursors,
            const ColorEditModeFeedbackSwitch& sw,
            bool engaged,
            bool strokeActive)
{
    ColorEditModeFeedbackState state = colorEditModeFeedbackState(sw.getFeedback(), engaged, strokeActive);

    cursors.sync(state.crosshair, state.blankCursor);
}

} // namespace

TEST(EditModeControllerFeedback, OnlyTheCrosshairFeedbacksShowTheCrosshair)
{
    EXPECT_TRUE(colorEditModeFeedbackShowsCrosshair(kCrosshairReveal));
    EXPECT_TRUE(colorEditModeFeedbackShowsCrosshair(kCrosshairOnly));
    EXPECT_FALSE(colorEditModeFeedbackShowsCrosshair(kWidgetCursor));
}

TEST(EditModeControllerFeedback, ASwitchToCrosshairOnlyMidStrokeAppliesAtOnce)
{
    for (Settings::EditModeFeedbackEnum from : { kCrosshairReveal, kWidgetCursor }) {
        ColorEditModeFeedbackSwitch sw;

        sw.offer(from, false);
        ASSERT_TRUE(colorEditModeFeedbackState(sw.getFeedback(), true, true).graphicShown);
        EXPECT_TRUE(sw.offer(kCrosshairOnly, true));
        EXPECT_EQ(kCrosshairOnly, sw.getFeedback());
        EXPECT_FALSE(colorEditModeFeedbackState(sw.getFeedback(), true, true).graphicShown);
        EXPECT_FALSE(sw.strokeEnded());
        EXPECT_EQ(kCrosshairOnly, sw.getFeedback());
    }
}

TEST(EditModeControllerFeedback, DefaultIsThePreferencesDefault)
{
    ColorEditModeFeedbackSwitch sw;

    EXPECT_EQ(kCrosshairReveal, sw.getFeedback());
}

TEST(EditModeControllerFeedback, AChangeOutsideAStrokeAppliesAtOnce)
{
    ColorEditModeFeedbackSwitch sw;

    EXPECT_TRUE(sw.offer(kWidgetCursor, false));
    EXPECT_EQ(kWidgetCursor, sw.getFeedback());
    EXPECT_FALSE(sw.offer(kWidgetCursor, false));
    EXPECT_FALSE(sw.strokeEnded());
    EXPECT_TRUE(sw.offer(kCrosshairReveal, false));
    EXPECT_EQ(kCrosshairReveal, sw.getFeedback());
}

TEST(EditModeControllerFeedback, AChangeMidStrokeWaitsForTheStrokeToEnd)
{
    ColorEditModeFeedbackSwitch sw;

    EXPECT_FALSE(sw.offer(kWidgetCursor, true));
    EXPECT_EQ(kCrosshairReveal, sw.getFeedback());
    EXPECT_TRUE(sw.strokeEnded());
    EXPECT_EQ(kWidgetCursor, sw.getFeedback());
    EXPECT_FALSE(sw.strokeEnded());

    // A value set and then reverted within one stroke leaves nothing to apply at its end.
    EXPECT_FALSE(sw.offer(kCrosshairReveal, true));
    EXPECT_FALSE(sw.offer(kWidgetCursor, true));
    EXPECT_FALSE(sw.strokeEnded());
    EXPECT_EQ(kWidgetCursor, sw.getFeedback());
}

TEST(EditModeControllerFeedback, AFlipMidStrokeShowsAfterReleaseAndExitLeavesNoCursor)
{
    const int baseline = overrideCursorDepth();

    {
        ColorEditModeFeedbackSwitch sw;
        ColorEditModeCursors cursors;

        // Engage with Crosshair + reveal, press, then flip the preference mid-stroke.
        syncCursors(cursors, sw, true, false);
        EXPECT_EQ(Qt::CrossCursor, topCursor());
        syncCursors(cursors, sw, true, true);
        EXPECT_FALSE(sw.offer(kWidgetCursor, true));
        syncCursors(cursors, sw, true, true);
        EXPECT_EQ(baseline + 2, overrideCursorDepth());
        EXPECT_EQ(Qt::BlankCursor, topCursor());
        EXPECT_TRUE(colorEditModeFeedbackState(sw.getFeedback(), true, true).crosshair);

        // Release: the widget cursor takes over, with no crosshair under it.
        EXPECT_TRUE(sw.strokeEnded());
        syncCursors(cursors, sw, true, false);
        EXPECT_EQ(baseline + 1, overrideCursorDepth());
        EXPECT_EQ(Qt::BlankCursor, topCursor());
        EXPECT_TRUE(colorEditModeFeedbackState(sw.getFeedback(), true, false).graphicFollowsPointer);

        // And back the same way.
        syncCursors(cursors, sw, true, true);
        EXPECT_FALSE(sw.offer(kCrosshairReveal, true));
        EXPECT_FALSE(colorEditModeFeedbackState(sw.getFeedback(), true, true).crosshair);
        EXPECT_TRUE(sw.strokeEnded());
        syncCursors(cursors, sw, true, false);
        EXPECT_EQ(baseline + 1, overrideCursorDepth());
        EXPECT_EQ(Qt::CrossCursor, topCursor());

        // Exit.
        syncCursors(cursors, sw, false, false);
        EXPECT_EQ(baseline, overrideCursorDepth());

        // Exit mid-stroke with each value.
        for (Settings::EditModeFeedbackEnum f : { kCrosshairReveal, kWidgetCursor, kCrosshairOnly }) {
            sw.offer(f, false);
            syncCursors(cursors, sw, true, false);
            syncCursors(cursors, sw, true, true);
            syncCursors(cursors, sw, false, false);
            EXPECT_EQ(baseline, overrideCursorDepth());
        }
    }
    EXPECT_EQ(baseline, overrideCursorDepth());
}

TEST(EditModeControllerFeedback, CrosshairIsPushedOnceAndRestoredOnce)
{
    const int baseline = overrideCursorDepth();

    {
        ColorEditModeOverrideCursor crosshair(Qt::CrossCursor);

        EXPECT_FALSE(crosshair.isHeld());
        crosshair.setHeld(true);
        ASSERT_TRUE(QGuiApplication::overrideCursor() != nullptr);
        EXPECT_EQ(Qt::CrossCursor, QGuiApplication::overrideCursor()->shape());
        EXPECT_EQ(baseline + 1, overrideCursorDepth());

        // Engage while engaged, then exit followed by a leave for a modal widget.
        crosshair.setHeld(true);
        EXPECT_EQ(baseline + 1, overrideCursorDepth());
        crosshair.setHeld(false);
        crosshair.setHeld(false);
        EXPECT_EQ(baseline, overrideCursorDepth());

        // A second engage/exit cycle.
        crosshair.setHeld(true);
        EXPECT_EQ(Qt::CrossCursor, QGuiApplication::overrideCursor()->shape());
        crosshair.setHeld(false);
        EXPECT_EQ(baseline, overrideCursorDepth());

        // Destroyed while held, as when the Gui goes away mid-session.
        crosshair.setHeld(true);
    }
    EXPECT_EQ(baseline, overrideCursorDepth());
}

TEST(EditModeControllerRightClick, ReleaseAndContextMenuAreEatenOnce)
{
    ColorEditModeRightClickTail tail;

    EXPECT_FALSE(tail.isArmed());
    EXPECT_FALSE(tail.consume(QEvent::ContextMenu, Qt::NoButton));
    tail.arm();
    EXPECT_TRUE(tail.isArmed());
    EXPECT_FALSE(tail.consume(QEvent::MouseMove, Qt::NoButton));
    EXPECT_FALSE(tail.consume(QEvent::MouseButtonRelease, Qt::LeftButton));
    EXPECT_TRUE(tail.consume(QEvent::MouseButtonRelease, Qt::RightButton));
    EXPECT_TRUE(tail.isArmed());
    EXPECT_FALSE(tail.consume(QEvent::MouseButtonRelease, Qt::RightButton));
    EXPECT_TRUE(tail.consume(QEvent::ContextMenu, Qt::NoButton));
    EXPECT_FALSE(tail.isArmed());
    EXPECT_FALSE(tail.consume(QEvent::ContextMenu, Qt::NoButton));
}

TEST(EditModeControllerRightClick, MenuMayComeBeforeTheRelease)
{
    ColorEditModeRightClickTail tail;

    tail.arm();
    EXPECT_TRUE(tail.consume(QEvent::ContextMenu, Qt::NoButton));
    EXPECT_TRUE(tail.consume(QEvent::MouseButtonRelease, Qt::RightButton));
    EXPECT_FALSE(tail.isArmed());
}

TEST(EditModeControllerRightClick, AnUnrelatedPressOrKeyEndsTheWait)
{
    ColorEditModeRightClickTail tail;

    tail.arm();
    EXPECT_FALSE(tail.consume(QEvent::MouseButtonPress, Qt::LeftButton));
    EXPECT_FALSE(tail.isArmed());
    EXPECT_FALSE(tail.consume(QEvent::ContextMenu, Qt::NoButton));

    tail.arm();
    EXPECT_FALSE(tail.consume(QEvent::KeyPress, Qt::NoButton));
    EXPECT_FALSE(tail.isArmed());
}

namespace {
ColorTrackballHudState
pointerHudState(ColorEditModeEnum mode)
{
    ColorTrackballHudState state;

    state.knobLabel = QString::fromUtf8("Gain");
    state.mode = mode;

    return state;
}

void
waitVisible(const QWidget& w)
{
    QElapsedTimer timer;

    timer.start();
    while (!w.isVisible() && (timer.elapsed() < 2000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

QRect
primaryScreenRect()
{
    QScreen* screen = QGuiApplication::primaryScreen();

    return screen ? screen->geometry() : QRect();
}

QPoint
layoutPointer(const ColorTrackballPointerHud& hud)
{
    return hud.pos() - hud.getLayout().bounds.topLeft();
}

void
syncPointerHud(ColorTrackballPointerHud& hud,
               Settings::EditModeFeedbackEnum feedback,
               bool engaged,
               bool strokeActive,
               ColorEditModeEnum mode,
               const QPoint& pointer)
{
    colorEditModeSyncPointerHud(hud, colorEditModeFeedbackState(feedback, engaged, strokeActive), colorTrackballRevealDirectionLabels(mode), pointerHudState(mode), pointer);
}
} // namespace

TEST(EditModeControllerPointerHud, IsAClickThroughToolWindowNamedForScripts)
{
    ColorTrackballPointerHud hud;
    const Qt::WindowFlags flags = hud.windowFlags();

    EXPECT_TRUE(hud.isWindow());
    EXPECT_TRUE(hud.isHidden());
    EXPECT_EQ(QString::fromUtf8("ColorTrackballHudWindow"), hud.objectName());
    EXPECT_EQ((int)Qt::Tool, (int)(flags & Qt::WindowType_Mask));
    EXPECT_TRUE(flags.testFlag(Qt::FramelessWindowHint));
    EXPECT_TRUE(flags.testFlag(Qt::WindowTransparentForInput));
    EXPECT_TRUE(flags.testFlag(Qt::WindowDoesNotAcceptFocus));
    EXPECT_TRUE(hud.testAttribute(Qt::WA_ShowWithoutActivating));
    EXPECT_TRUE(hud.testAttribute(Qt::WA_TransparentForMouseEvents));
    ASSERT_TRUE(hud.getHudBlock() != nullptr);

    hud.setState(pointerHudState(eColorEditModeT));
    EXPECT_EQ(QString::fromUtf8("Gain"), hud.getHudBlock()->property("trackballHudKnob").toString());
    EXPECT_EQ(QString::fromUtf8("T"), hud.getHudBlock()->property("trackballHudMode").toString());
    EXPECT_EQ(eColorEditModeT, hud.getHudBlock()->litKey());
}

TEST(EditModeControllerPointerHud, CrosshairOnlyShowsFourPillsCentredOnThePointerEngagedAndMidStroke)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    const ColorTrackballRevealLabels labels = colorTrackballRevealDirectionLabels(eColorEditModeS);
    const QString texts[4] = { labels.right, labels.left, labels.top, labels.bottom };

    for (bool stroke : { false, true }) {
        ColorTrackballPointerHud hud;
        const QPoint mid = screen.center();

        syncPointerHud(hud, kCrosshairOnly, true, stroke, eColorEditModeS, mid);
        waitVisible(hud);
        EXPECT_TRUE(hud.isVisible()) << "stroke " << stroke;
        for (int i = 0; i < 4; ++i) {
            EXPECT_TRUE(hud.getPill(i)->isVisible()) << "stroke " << stroke << " pill " << i;
            EXPECT_EQ(texts[i], hud.getPill(i)->text()) << "pill " << i;
            EXPECT_TRUE(hud.mask().contains(hud.getPill(i)->geometry().center())) << "pill " << i;
        }
        EXPECT_TRUE(hud.getHudBlock()->isVisible());
        EXPECT_GT(hud.getHudBlock()->geometry().top(), hud.getPill(3)->geometry().bottom());
        EXPECT_EQ(mid, layoutPointer(hud)) << "stroke " << stroke;

        const QPoint moved = mid + QPoint(37, -23);

        hud.followCursorTo(moved);
        EXPECT_EQ(moved, layoutPointer(hud)) << "stroke " << stroke;
        hud.hide();
    }
}

TEST(EditModeControllerPointerHud, CShowsTheBlockAloneWhereTheFollowingBlockWent)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    ColorTrackballPointerHud hud;
    const QPoint near = screen.topLeft() + QPoint(100, 100);

    syncPointerHud(hud, kCrosshairOnly, true, false, eColorEditModeS, near);
    syncPointerHud(hud, kCrosshairOnly, true, false, eColorEditModeC, near);
    waitVisible(hud);
    EXPECT_TRUE(hud.isVisible());
    for (int i = 0; i < 4; ++i) {
        EXPECT_FALSE(hud.getPill(i)->isVisible()) << "pill " << i;
    }
    EXPECT_EQ(QRect(QPoint(0, 0), hud.size()), hud.getHudBlock()->geometry());
    EXPECT_EQ(colorTrackballHudFollowPosition(near, hud.size(), screen, colorTrackballHudFollowOffset()), hud.pos());
    hud.hide();
}

TEST(EditModeControllerPointerHud, AModeSwitchReplacesThePillTexts)
{
    ColorTrackballPointerHud hud;
    const QPoint mid = primaryScreenRect().center();

    syncPointerHud(hud, kCrosshairOnly, true, false, eColorEditModeS, mid);

    for (ColorEditModeEnum mode : { eColorEditModeT, eColorEditModeV }) {
        syncPointerHud(hud, kCrosshairOnly, true, false, mode, mid);

        const ColorTrackballRevealLabels labels = colorTrackballRevealDirectionLabels(mode);

        EXPECT_EQ(labels.right, hud.getPill(0)->text()) << (int)mode;
        EXPECT_EQ(labels.left, hud.getPill(1)->text()) << (int)mode;
        EXPECT_EQ(labels.top, hud.getPill(2)->text()) << (int)mode;
        EXPECT_EQ(labels.bottom, hud.getPill(3)->text()) << (int)mode;
        EXPECT_EQ(colorEditModeKeyName(mode), hud.getHudBlock()->property("trackballHudMode").toString());
    }
    hud.hide();
}

TEST(EditModeControllerPointerHud, AValueKindShowsItsLabelsAndHidesEmptyOnes)
{
    for (EditModeKindEnum kind : { eEditModeKindTranslate, eEditModeKindRotate, eEditModeKindScale, eEditModeKindSize, eEditModeKindSkew, eEditModeKindGeneric }) {
        ColorTrackballPointerHud hud;
        const ColorTrackballRevealLabels labels = valueModeRevealDirectionLabels(kind);
        const QString texts[4] = { labels.right, labels.left, labels.top, labels.bottom };

        colorEditModeSyncPointerHud(hud, colorEditModeFeedbackState(kCrosshairOnly, true, false), labels, pointerHudState(eColorEditModeC), primaryScreenRect().center());
        waitVisible(hud);
        for (int i = 0; i < 4; ++i) {
            EXPECT_EQ(texts[i], hud.getPill(i)->text()) << (int)kind << " pill " << i;
            EXPECT_EQ(!texts[i].isEmpty(), hud.getPill(i)->isVisible()) << (int)kind << " pill " << i;
        }
        hud.hide();
    }
}

TEST(EditModeControllerPointerHud, NearACornerTheGroupShiftsOnScreen)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    ColorTrackballPointerHud hud;

    for (const QPoint& corner : { screen.topLeft() + QPoint(3, 3), QPoint(screen.left() + screen.width() - 4, screen.top() + screen.height() - 4) }) {
        syncPointerHud(hud, kCrosshairOnly, true, true, eColorEditModeS, corner);
        EXPECT_GE(hud.geometry().left(), screen.left());
        EXPECT_GE(hud.geometry().top(), screen.top());
        EXPECT_LE(hud.geometry().left() + hud.width(), screen.left() + screen.width());
        EXPECT_LE(hud.geometry().top() + hud.height(), screen.top() + screen.height());
        EXPECT_NE(corner, layoutPointer(hud));
    }
    hud.hide();
}

TEST(EditModeControllerPointerHud, CrosshairRevealShowsItBetweenStrokesOnly)
{
    ColorTrackballPointerHud hud;
    const QPoint mid = primaryScreenRect().center();

    syncPointerHud(hud, kCrosshairReveal, true, false, eColorEditModeS, mid);
    waitVisible(hud);
    EXPECT_TRUE(hud.isVisible());
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(hud.getPill(i)->isVisible()) << "pill " << i;
    }

    syncPointerHud(hud, kCrosshairReveal, true, true, eColorEditModeS, mid);
    EXPECT_FALSE(hud.isVisible());

    syncPointerHud(hud, kCrosshairReveal, true, false, eColorEditModeS, mid);
    waitVisible(hud);
    EXPECT_TRUE(hud.isVisible());
    hud.hide();
}

TEST(EditModeControllerPointerHud, WidgetCursorAndExitNeverShowIt)
{
    ColorTrackballPointerHud hud;
    const QPoint mid = primaryScreenRect().center();

    for (bool stroke : { false, true }) {
        syncPointerHud(hud, kWidgetCursor, true, stroke, eColorEditModeS, mid);
        EXPECT_FALSE(hud.isVisible()) << "stroke " << stroke;
    }

    syncPointerHud(hud, kCrosshairOnly, true, false, eColorEditModeS, mid);
    waitVisible(hud);
    ASSERT_TRUE(hud.isVisible());
    for (Settings::EditModeFeedbackEnum f : { kCrosshairReveal, kWidgetCursor, kCrosshairOnly }) {
        syncPointerHud(hud, f, false, false, eColorEditModeS, mid);
        EXPECT_FALSE(hud.isVisible()) << (int)f;
    }
}

TEST(EditModeControllerPointerHud, AnEdgeWarpTakesThePointerWindowToTheScreenCentre)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    std::unique_ptr<EditModeController> mode = EditModeControllerTestAccess::make();
    ColorTrackballPointerHud& hud = EditModeControllerTestAccess::pointerHud(*mode);
    const QPoint centre = screen.center();
    const QPoint inside = centre + QPoint(40, 30);

    syncPointerHud(hud, kCrosshairOnly, true, true, eColorEditModeS, inside);
    waitVisible(hud);
    ASSERT_TRUE(hud.isVisible());

    QCursor::setPos(inside);
    EXPECT_FALSE(EditModeControllerTestAccess::warpNearScreenEdge(*mode, inside));
    EXPECT_EQ(inside, layoutPointer(hud));

    const QPoint edge(screen.left() + screen.width() - 3, centre.y() + 30);

    hud.followCursorTo(edge);
    QCursor::setPos(edge);
    ASSERT_TRUE(EditModeControllerTestAccess::warpNearScreenEdge(*mode, edge));
    EXPECT_EQ(centre, QCursor::pos());
    EXPECT_EQ(centre, EditModeControllerTestAccess::pointerPos(*mode));
    EXPECT_EQ(centre, layoutPointer(hud));
    hud.hide();
}

namespace {

struct WarpStrokeResult {
    bool warped = false;
    bool rulerShown = false;
    double value = 0.;
    EditModeRulerInput input;
    std::vector<double> tickX;
};

class EditModeControllerValueTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);
        ASSERT_TRUE(bool(_blur));
        _size = doubleKnob(_blur, kBlurParamSize);
        ASSERT_TRUE(bool(_size));
        _sizeGui = container().guiFor(_size);
        ASSERT_TRUE(bool(_sizeGui));
    }

    virtual void TearDown() OVERRIDE
    {
        _sizeGui.reset();
        _size.reset();
        _blur.reset();
        EditModeNodeTest::TearDown();
    }

    /**
     * Presses at press, drags to edge and then by afterward. With warp, the drag to edge is a
     * real pointer move that sends the pointer to the screen centre, a stale move queued
     * before the warp follows, then the warp's own move, and afterward is measured from the
     * centre; without, the pointer stays put and afterward is measured from edge.
     **/
    WarpStrokeResult stroke(const QPoint& press,
                            const QPoint& edge,
                            const QPoint& afterward,
                            bool warp)
    {
        WarpStrokeResult r;

        _size->setValue(10., ViewSpec::all(), 0);
        _size->setValue(10., ViewSpec::all(), 1);

        std::unique_ptr<EditModeController> mode = EditModeControllerTestAccess::make();

        if (!mode->engage(makeEditModeTarget(_sizeGui.get()))) {
            return r;
        }
        QCursor::setPos(press);
        EditModeControllerTestAccess::pressAt(*mode, press);
        if (warp) {
            QCursor::setPos(edge);
            EditModeControllerTestAccess::moveTo(*mode, edge, true);
            const QPoint centre = QCursor::pos();

            r.warped = (centre != edge);
            EditModeControllerTestAccess::moveTo(*mode, edge + QPoint(1, 0), true);
            EditModeControllerTestAccess::moveTo(*mode, centre, true);
            EditModeControllerTestAccess::moveTo(*mode, centre + afterward, true);
        } else {
            EditModeControllerTestAccess::moveTo(*mode, edge, false);
            EditModeControllerTestAccess::moveTo(*mode, edge + afterward, false);
        }

        r.value = _size->getValue(0);

        ColorTrackballReveal* reveal = EditModeControllerTestAccess::reveal(*mode);

        if (reveal && reveal->isShowingRuler()) {
            r.rulerShown = true;
            r.input = reveal->getRuler()->getInput();
            for (const EditModeRulerTick& t : reveal->getRuler()->getLayout().ticks) {
                r.tickX.push_back(t.x);
            }
        }
        mode->exit();

        return r;
    }

    NodePtr _blur;
    KnobDoublePtr _size;
    KnobGuiPtr _sizeGui;
};

} // namespace

TEST_F(EditModeControllerValueTest, AnEdgeWarpMidStrokeMovesNeitherTheValueNorTheTape)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    const QPoint press = screen.center() + QPoint(40, 30);
    const QPoint edge(screen.left() + screen.width() - 3, press.y() - 5);
    const QPoint afterward(7, -2);

    const WarpStrokeResult plain = stroke(press, edge, afterward, false);
    const WarpStrokeResult warped = stroke(press, edge, afterward, true);

    ASSERT_TRUE(warped.warped);
    ASSERT_TRUE(plain.rulerShown);
    ASSERT_TRUE(warped.rulerShown);
    EXPECT_NE(10., plain.value);
    EXPECT_DOUBLE_EQ(plain.value, warped.value);
    EXPECT_DOUBLE_EQ(plain.input.start, warped.input.start);
    EXPECT_DOUBLE_EQ(plain.input.current, warped.input.current);
    EXPECT_NEAR(plain.value, warped.input.current, 1e-9);
    ASSERT_EQ(plain.tickX.size(), warped.tickX.size());
    for (std::size_t i = 0; i < plain.tickX.size(); ++i) {
        EXPECT_DOUBLE_EQ(plain.tickX[i], warped.tickX[i]) << i;
    }
}

TEST_F(EditModeControllerValueTest, ABareCtrlPressMidStrokeRegearsTheRulerWithoutAPointerMove)
{
    const QRect screen = primaryScreenRect();

    ASSERT_FALSE(screen.isEmpty());

    _size->setValue(10., ViewSpec::all(), 0);
    _size->setValue(10., ViewSpec::all(), 1);

    std::unique_ptr<EditModeController> mode = EditModeControllerTestAccess::make();

    ASSERT_TRUE(mode->engage(makeEditModeTarget(_sizeGui.get())));

    const QPoint press = screen.center();

    QCursor::setPos(press);
    EditModeControllerTestAccess::pressAt(*mode, press);
    EditModeControllerTestAccess::moveTo(*mode, press + QPoint(10, 0), false);

    ColorTrackballReveal* reveal = EditModeControllerTestAccess::reveal(*mode);

    ASSERT_TRUE(reveal != nullptr);
    ASSERT_TRUE(reveal->isShowingRuler());

    EditModeRulerWidget* ruler = reveal->getRuler();
    const double value = _size->getValue(0);
    const QImage atOne = ruler->grab().toImage();

    EXPECT_EQ(2, ruler->getLitGearSegment());

    EditModeControllerTestAccess::key(*mode, Qt::Key_Control, true, Qt::ControlModifier);
    EXPECT_DOUBLE_EQ(0.1, mode->getGear());
    EXPECT_EQ(1, ruler->getLitGearSegment());
    EXPECT_DOUBLE_EQ(0.1, ruler->getInput().gear);
    EXPECT_DOUBLE_EQ(value, _size->getValue(0));
    EXPECT_NEAR(value, ruler->getInput().current, 1e-9);
    EXPECT_TRUE(ruler->grab().toImage() != atOne);

    EditModeControllerTestAccess::key(*mode, Qt::Key_Control, false, Qt::NoModifier);
    EXPECT_DOUBLE_EQ(1., mode->getGear());
    EXPECT_EQ(2, ruler->getLitGearSegment());
    EXPECT_TRUE(ruler->grab().toImage() == atOne);
    mode->exit();
}

namespace {

class EditModeControllerMemoryTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _page.reset(new QWidget());
        new QVBoxLayout(_page.get());
        _panel.reset(new EditModeTestContainer(_page.get()));
        _blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);
        _grade = create(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_blur));
        ASSERT_TRUE(bool(_grade));
        ASSERT_TRUE(bool(_transform));
        _mode = EditModeControllerTestAccess::make();
    }

    virtual void TearDown() OVERRIDE
    {
        if (_mode) {
            _mode->exit();
        }
        _mode.reset();
        _guis.clear();
        _panel.reset();
        _page.reset();
        _blur.reset();
        _grade.reset();
        _transform.reset();
        EditModeNodeTest::TearDown();
    }

    // Builds knob's widgets on the page, the way a settings panel lays out one row.
    KnobGui* buildRow(const NodePtr& node,
                      const char* name)
    {
        KnobIPtr knob = node->getKnobByName(name);
        KnobGuiPtr gui;

        if (std::dynamic_pointer_cast<KnobColor>(knob)) {
            gui = std::make_shared<KnobGuiColor>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobDouble>(knob)) {
            gui = std::make_shared<KnobGuiDouble>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobInt>(knob)) {
            gui = std::make_shared<KnobGuiInt>(knob, _panel.get());
        }
        if (!gui) {
            return 0;
        }
        gui->initialize();

        QWidget* label = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);

        fieldLayout->setContentsMargins(0, 0, 0, 0);
        gui->createGUI(field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        _page->layout()->addWidget(field);
        _panel->guis[knob.get()] = gui;
        _guis.push_back(gui);

        return gui.get();
    }

    // Destroys every knob row while keeping the knobs, as closing a settings panel does.
    void dropRows()
    {
        _panel->guis.clear();
        _guis.clear();
    }

    void buildTransformRows()
    {
        const char* names[] = {
            kTransformNodeParamTranslate,
            kTransformNodeParamRotate,
            kTransformNodeParamScale,
            kTransformNodeParamSkewX,
            kTransformNodeParamSkewY,
            kTransformNodeParamCenter,
        };

        for (std::size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
            buildRow(_transform, names[i]);
        }
    }

    KnobGui* rowOf(const NodePtr& node,
                   const char* name) const
    {
        return _panel->getKnobGui(node->getKnobByName(name)).get();
    }

    bool engageOn(KnobGui* knob)
    {
        return _mode->engage(makeEditModeTarget(knob));
    }

    void tap(int key)
    {
        EditModeControllerTestAccess::key(*_mode, key, true, Qt::NoModifier);
        EditModeControllerTestAccess::key(*_mode, key, false, Qt::NoModifier);
    }

    int valueLock() const
    {
        ValueKnobEditModeTarget* target = dynamic_cast<ValueKnobEditModeTarget*>(_mode->getEditModeTarget());

        return target ? target->getLockDimension() : -100;
    }

    int groupLock() const
    {
        TransformGroupEditModeTarget* target = dynamic_cast<TransformGroupEditModeTarget*>(_mode->getEditModeTarget());

        return target ? target->getLockDimension() : -100;
    }

    std::unique_ptr<QWidget> _page;
    std::unique_ptr<EditModeTestContainer> _panel;
    std::vector<KnobGuiPtr> _guis;
    NodePtr _blur;
    NodePtr _grade;
    NodePtr _transform;
    std::unique_ptr<EditModeController> _mode;
};

} // namespace

TEST_F(EditModeControllerMemoryTest, AValueKnobKeepsItsAxisLock)
{
    KnobGui* size = buildRow(_blur, kBlurParamSize);
    KnobGui* gain = buildRow(_grade, kGradeParamGain);

    ASSERT_TRUE(size != 0);
    ASSERT_TRUE(gain != 0);
    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(kEditModeLockAll, valueLock());
    tap(Qt::Key_W);
    EXPECT_EQ(1, valueLock());

    ASSERT_TRUE(engageOn(gain));
    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(1, valueLock());

    _mode->exit();
    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(1, valueLock());

    tap(Qt::Key_A);
    _mode->exit();
    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(kEditModeLockAll, valueLock());
}

TEST_F(EditModeControllerMemoryTest, EachColourComesBackInItsOwnMode)
{
    KnobGui* gain = buildRow(_grade, kGradeParamGain);
    KnobGui* gamma = buildRow(_grade, kGradeParamGamma);

    ASSERT_TRUE(gain != 0);
    ASSERT_TRUE(gamma != 0);
    ASSERT_TRUE(engageOn(gain));
    EXPECT_EQ(eColorEditModeC, _mode->getMode());
    tap(Qt::Key_S);
    EXPECT_EQ(eColorEditModeS, _mode->getMode());

    ASSERT_TRUE(engageOn(gamma));
    tap(Qt::Key_V);
    EXPECT_EQ(eColorEditModeV, _mode->getMode());

    ASSERT_TRUE(engageOn(gain));
    EXPECT_EQ(eColorEditModeS, _mode->getMode());
    ASSERT_TRUE(engageOn(gamma));
    EXPECT_EQ(eColorEditModeV, _mode->getMode());

    _mode->exit();
    ASSERT_TRUE(engageOn(gain));
    EXPECT_EQ(eColorEditModeS, _mode->getMode());

    _mode->setMode(eColorEditModeT);
    ASSERT_TRUE(engageOn(gamma));
    ASSERT_TRUE(engageOn(gain));
    EXPECT_EQ(eColorEditModeT, _mode->getMode());
}

TEST_F(EditModeControllerMemoryTest, AnUnvisitedKnobBehavesAsBefore)
{
    KnobGui* gain = buildRow(_grade, kGradeParamGain);
    KnobGui* gamma = buildRow(_grade, kGradeParamGamma);
    KnobGui* multiply = buildRow(_grade, kGradeParamMultiply);
    KnobGui* size = buildRow(_blur, kBlurParamSize);

    ASSERT_TRUE(gain && gamma && multiply && size);
    ASSERT_TRUE(engageOn(gain));
    tap(Qt::Key_S);

    // An unvisited colour reached by stepping keeps the current mode.
    ASSERT_TRUE(engageOn(gamma));
    EXPECT_EQ(eColorEditModeS, _mode->getMode());

    // A fresh engage on one starts in C.
    _mode->exit();
    ASSERT_TRUE(engageOn(multiply));
    EXPECT_EQ(eColorEditModeC, _mode->getMode());

    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(kEditModeLockAll, valueLock());
}

TEST_F(EditModeControllerMemoryTest, ATransformGroupKeepsAnAxisLockPerMember)
{
    buildTransformRows();

    KnobGui* translate = rowOf(_transform, kTransformNodeParamTranslate);
    KnobGui* rotate = rowOf(_transform, kTransformNodeParamRotate);

    ASSERT_TRUE(translate != 0);
    ASSERT_TRUE(rotate != 0);
    ASSERT_TRUE(engageOn(translate));
    tap(Qt::Key_2);
    EXPECT_EQ(1, groupLock());

    tap(Qt::Key_W);
    ASSERT_EQ(rotate, _mode->getEditModeTarget()->getKnobGui());
    tap(Qt::Key_A);
    EXPECT_EQ(kEditModeLockAll, groupLock());

    tap(Qt::Key_Q);
    ASSERT_EQ(translate, _mode->getEditModeTarget()->getKnobGui());
    EXPECT_EQ(1, groupLock());
    tap(Qt::Key_W);
    EXPECT_EQ(kEditModeLockAll, groupLock());

    _mode->exit();
    ASSERT_TRUE(engageOn(translate));
    EXPECT_EQ(1, groupLock());
    _mode->exit();
    ASSERT_TRUE(engageOn(rotate));
    EXPECT_EQ(kEditModeLockAll, groupLock());
}

TEST_F(EditModeControllerMemoryTest, AClosedAndReopenedPanelStillRemembers)
{
    KnobGui* size = buildRow(_blur, kBlurParamSize);
    KnobGui* gain = buildRow(_grade, kGradeParamGain);

    ASSERT_TRUE(size && gain);
    ASSERT_TRUE(engageOn(size));
    tap(Qt::Key_W);
    ASSERT_TRUE(engageOn(gain));
    tap(Qt::Key_T);
    _mode->exit();

    dropRows();
    size = buildRow(_blur, kBlurParamSize);
    gain = buildRow(_grade, kGradeParamGain);
    ASSERT_TRUE(size && gain);

    ASSERT_TRUE(engageOn(size));
    EXPECT_EQ(1, valueLock());
    ASSERT_TRUE(engageOn(gain));
    EXPECT_EQ(eColorEditModeT, _mode->getMode());
}

namespace {

class EditModeControllerLabelTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _page.reset(new QWidget());
        new QVBoxLayout(_page.get());
        _panel.reset(new EditModeTestContainer(_page.get()));
        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_transform));
        _mode = EditModeControllerTestAccess::make();
    }

    virtual void TearDown() OVERRIDE
    {
        if (_mode) {
            _mode->exit();
        }
        _mode.reset();
        _labels.clear();
        _guis.clear();
        _panel.reset();
        _page.reset();
        _transform.reset();
        EditModeNodeTest::TearDown();
    }

    // Builds a row with a real label; a click on it moves the mode as a settings panel's does.
    KnobGui* buildRow(const char* name)
    {
        KnobIPtr knob = _transform->getKnobByName(name);
        KnobGuiPtr gui;

        if (std::dynamic_pointer_cast<KnobDouble>(knob)) {
            gui = std::make_shared<KnobGuiDouble>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobBool>(knob)) {
            gui = std::make_shared<KnobGuiBool>(knob, _panel.get());
        }
        if (!gui) {
            return 0;
        }
        gui->initialize();

        QWidget* labelContainer = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);
        KnobClickableLabel* label = new KnobClickableLabel(QString::fromUtf8(name), gui, labelContainer);
        EditModeController* mode = _mode.get();
        KnobGui* row = gui.get();

        fieldLayout->setContentsMargins(0, 0, 0, 0);
        QObject::connect(label, &ClickableLabel::clicked, label, [mode, row](bool) {
            mode->moveToLabelKnob(row);
        });
        gui->createGUI(field, labelContainer, label, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        label->resize(80, 20);
        _page->layout()->addWidget(labelContainer);
        _page->layout()->addWidget(field);
        _panel->guis[knob.get()] = gui;
        _guis.push_back(gui);
        _labels[row] = label;
        _fields[row] = field;

        return row;
    }

    static void send(QWidget* widget,
                     QEvent::Type type,
                     Qt::MouseButton button,
                     Qt::MouseButtons buttons)
    {
        const QPointF pos(10., 10.);
        QMouseEvent e(type, pos, widget->mapToGlobal(pos), button, buttons, Qt::NoModifier);

        QApplication::sendEvent(widget, &e);
    }

    static void click(QWidget* widget,
                      Qt::MouseButton button)
    {
        send(widget, QEvent::MouseButtonPress, button, button);
        send(widget, QEvent::MouseButtonRelease, button, Qt::NoButton);
    }

    KnobGui* target() const
    {
        EditModeTarget* t = _mode->getEditModeTarget();

        return t ? t->getKnobGui() : 0;
    }

    std::unique_ptr<QWidget> _page;
    std::unique_ptr<EditModeTestContainer> _panel;
    std::vector<KnobGuiPtr> _guis;
    std::map<KnobGui*, KnobClickableLabel*> _labels;
    std::map<KnobGui*, QWidget*> _fields;
    NodePtr _transform;
    std::unique_ptr<EditModeController> _mode;
};

} // namespace

TEST_F(EditModeControllerLabelTest, AClickOnAnotherLabelMovesTheModeWithNoUndoStep)
{
    KnobGui* translate = buildRow(kTransformNodeParamTranslate);
    KnobGui* rotate = buildRow(kTransformNodeParamRotate);

    ASSERT_TRUE(translate && rotate);
    _page->show();
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(translate)));

    click(_labels[rotate], Qt::LeftButton);
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_FALSE(_mode->isStrokeActive());
    EXPECT_EQ(rotate, target());
    EXPECT_EQ(0, _panel->undoStack.count());
}

TEST_F(EditModeControllerLabelTest, AClickOnAnIneligibleLabelLeavesTheTarget)
{
    KnobGui* translate = buildRow(kTransformNodeParamTranslate);
    KnobGui* invert = buildRow(kTransformNodeParamInvert);

    ASSERT_TRUE(translate && invert);
    _page->show();
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(translate)));

    click(_labels[invert], Qt::LeftButton);
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(translate, target());
    EXPECT_FALSE(_mode->moveToLabelKnob(invert));
    EXPECT_EQ(translate, target());
}

TEST_F(EditModeControllerLabelTest, APressOnAFieldStillStartsAStroke)
{
    KnobGui* translate = buildRow(kTransformNodeParamTranslate);
    KnobGui* rotate = buildRow(kTransformNodeParamRotate);

    ASSERT_TRUE(translate && rotate);
    _page->show();
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(translate)));

    send(_fields[rotate], QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    EXPECT_TRUE(_mode->isStrokeActive());
    send(_fields[rotate], QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(_mode->isStrokeActive());
    EXPECT_EQ(translate, target());
    EXPECT_TRUE(_mode->isEngaged());
}

TEST_F(EditModeControllerLabelTest, ARightClickOnALabelKeepsTheModeAndElsewhereExits)
{
    KnobGui* translate = buildRow(kTransformNodeParamTranslate);
    KnobGui* rotate = buildRow(kTransformNodeParamRotate);

    ASSERT_TRUE(translate && rotate);
    _page->show();
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(translate)));

    click(_labels[rotate], Qt::RightButton);
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(translate, target());

    click(_fields[rotate], Qt::RightButton);
    EXPECT_FALSE(_mode->isEngaged());
}

TEST_F(EditModeControllerLabelTest, OnlyKnobLabelsPassAndShowTheHand)
{
    KnobGui* translate = buildRow(kTransformNodeParamTranslate);

    ASSERT_TRUE(bool(translate));
    _page->show();

    ClickableLabel plain(QString::fromUtf8("fps"), 0);

    EXPECT_TRUE(EditModeController::isPassThroughLabel(_labels[translate]));
    EXPECT_FALSE(EditModeController::isPassThroughLabel(&plain));
    EXPECT_FALSE(EditModeController::isPassThroughLabel(_fields[translate]));
    EXPECT_FALSE(EditModeController::isPassThroughLabel(0));

    ASSERT_TRUE(_mode->engage(makeEditModeTarget(translate)));

    const QPointF pos(10., 10.);
    QEnterEvent enter(pos, pos, _labels[translate]->mapToGlobal(pos));

    QApplication::sendEvent(_labels[translate], &enter);
    EXPECT_TRUE(EditModeControllerTestAccess::handHeld(*_mode));

    QEvent leave(QEvent::Leave);

    QApplication::sendEvent(_labels[translate], &leave);
    EXPECT_FALSE(EditModeControllerTestAccess::handHeld(*_mode));

    QApplication::sendEvent(_labels[translate], &enter);
    EXPECT_TRUE(EditModeControllerTestAccess::handHeld(*_mode));
    _mode->exit();
    EXPECT_FALSE(EditModeControllerTestAccess::handHeld(*_mode));
}
