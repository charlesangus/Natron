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

#include "CurveGui.h"

#include <cmath>
#include <algorithm> // min, max
#include <limits>
#include <stdexcept>

#include <QThread>
#include <QObject>
#include <QCoreApplication>
#include <QDebug>

#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/Knob.h"
#include "Engine/KnobDriver.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/RotoContext.h" // Bezier
#include "Engine/Settings.h"
#include "Engine/Utils.h"
#include "Engine/ViewIdx.h"

#include "Gui/CurveNetCurveGui.h"
#include "Gui/CurveWidget.h"
#include "Gui/CurveWidgetPrivate.h"
#include "Gui/KnobGui.h"
#include "Gui/ThemedIcon.h"

#include <QOpenGLContext>

NATRON_NAMESPACE_ENTER

CurveGui::CurveGui(CurveWidget* curveWidget,
                   CurvePtr curve,
                   const QString& name,
                   const QColor& color,
                   int thickness)
    : _internalCurve(curve)
    , _curveWidget(curveWidget)
    , _name(name)
    , _color(color)
    , _thickness(thickness)
    , _visible(false)
    , _shownUnselected(false)
    , _selected(false)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
}

CurveGui::~CurveGui()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
}

void
CurveGui::nextPointForSegment(const double x, // < in curve coordinates
                              const KeyFrameSet & keys,
                              const bool isPeriodic,
                              const double parametricXMin,
                              const double parametricXMax,
                              KeyFrameSet::const_iterator* lastUpperIt,
                              double* x2WidgetCoords,
                              KeyFrame* x1Key,
                              bool* isx1Key)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( !keys.empty() );

    *isx1Key = false;

    // If non periodic and out of curve range, draw straight lines from widget border to
    // the keyframe on the side
    if (!isPeriodic && x < keys.begin()->getTime()) {
        *x2WidgetCoords = _curveWidget->toWidgetCoordinates(keys.begin()->getTime(), 0).x();
        *x1Key = *keys.begin();
        *isx1Key = true;
        return;
    } else if (!isPeriodic && x >= keys.rbegin()->getTime()) {
        *x2WidgetCoords = _curveWidget->width() - 1;
        return;
    }



    // We're between 2 keyframes or the curve is periodic, get the upper and lower keyframes widget coordinates

    // Points to the first keyframe with a greater time (in widget coords) than x1
    KeyFrameSet::const_iterator upperIt = keys.end();;

    // If periodic, bring back x in the period range (in widget coordinates)
    double xClamped = x;
    double period = parametricXMax - parametricXMin;

    {
        //KeyFrameSet::const_iterator start = keys.begin();
        const double xMin = parametricXMin;// + start->getTime();
        const double xMax = parametricXMax;// + start->getTime();
        if ((x < xMin || x > xMax) && isPeriodic) {
            xClamped = std::fmod(x - xMin, period) + parametricXMin;
            if (xClamped < xMin) {
                xClamped += period;
            }
            assert(xClamped >= xMin && xClamped <= xMax);
        }
    }
    {

        KeyFrameSet::const_iterator itKeys = keys.begin();

        if ( *lastUpperIt != keys.end() ) {
            // If we already have called this function before, start from the previously
            // computed iterator to avoid n square complexity
            itKeys = *lastUpperIt;
        } else {
            // Otherwise start from the beginning
            itKeys = keys.begin();
        }

        for (; itKeys != keys.end(); ++itKeys) {
            if (itKeys->getTime() > xClamped) {
                upperIt = itKeys;
                *lastUpperIt = upperIt;
                break;
            }
        }
    }

    double tprev, vprev, vprevDerivRight, tnext, vnext, vnextDerivLeft;
    KeyframeTypeEnum prevInterp, nextInterp;
    double prevWeightRight, nextWeightLeft;
    if (upperIt == keys.end()) {
        // We are in a periodic curve: we are in-between the last keyframe and the parametric xMax
        // If the curve is non periodic, it should have been handled in the 2 cases above: we only draw a straightline
        // from the widget border to the first/last keyframe
        assert(isPeriodic);
        KeyFrameSet::const_iterator start = keys.begin();
        KeyFrameSet::const_reverse_iterator last = keys.rbegin();
        tprev = last->getTime();
        vprev = last->getValue();
        vprevDerivRight = last->getRightDerivative();
        tnext = std::fmod(last->getTime() - start->getTime(), period) + tprev;
        //xClamped += period;
        vnext = start->getValue();
        vnextDerivLeft = start->getLeftDerivative();
        prevInterp = last->getInterpolation();
        prevWeightRight = last->getRightWeight();
        nextInterp = start->getInterpolation();
        nextWeightLeft = start->getLeftWeight();

    } else if (upperIt == keys.begin()) {
        // We are in a periodic curve: we are in-between the parametric xMin and the first keyframe
        // If the curve is non periodic, it should have been handled in the 2 cases above: we only draw a straightline
        // from the widget border to the first/last keyframe
        assert(isPeriodic);
        KeyFrameSet::const_reverse_iterator last = keys.rbegin();
        tprev = last->getTime();
        //xClamped -= period;
        vprev = last->getValue();
        vprevDerivRight = last->getRightDerivative();
        tnext = std::fmod(last->getTime() - upperIt->getTime(), period) + tprev;
        vnext = upperIt->getValue();
        vnextDerivLeft = upperIt->getLeftDerivative();
        prevInterp = last->getInterpolation();
        prevWeightRight = last->getRightWeight();
        nextInterp = upperIt->getInterpolation();
        nextWeightLeft = upperIt->getLeftWeight();

    } else {
        // in-between 2 keyframes
        KeyFrameSet::const_iterator prev = upperIt;
        --prev;
        tprev = prev->getTime();
        vprev = prev->getValue();
        vprevDerivRight = prev->getRightDerivative();
        tnext = upperIt->getTime();
        vnext = upperIt->getValue();
        vnextDerivLeft = upperIt->getLeftDerivative();
        prevInterp = prev->getInterpolation();
        prevWeightRight = prev->getRightWeight();
        nextInterp = upperIt->getInterpolation();
        nextWeightLeft = upperIt->getLeftWeight();
    }
    double normalizeTimeRange = tnext - tprev;
    if (normalizeTimeRange == 0) {
        // Only 1 keyframe, draw a horizontal line
        *x2WidgetCoords = _curveWidget->width() - 1;
        return;
    }
    assert(normalizeTimeRange > 0.);

    double delta_x;
    if (Interpolation::isWeightedSegment(prevInterp, nextInterp, prevWeightRight, nextWeightLeft)) {
        // The Hermite curvature estimate below does not describe a Bezier in (time, value), whose
        // curvature can concentrate near a long handle, so sample it every 2 pixels instead.
        delta_x = 2.;
    } else {
        double t = (xClamped - tprev) / normalizeTimeRange;
        double P3 = vnext;
        double P0 = vprev;
        // Hermite coefficients P0' and P3' are for t normalized in [0,1]
        double P3pl = vnextDerivLeft / normalizeTimeRange; // normalize for t \in [0,1]
        double P0pr = vprevDerivRight / normalizeTimeRange; // normalize for t \in [0,1]
        double secondDer = 6. * (1. - t) * (P3 - P3pl / 3. - P0 - 2. * P0pr / 3.) + 6. * t * (P0 - P3 + 2 * P3pl / 3. + P0pr / 3.);

        double secondDerWidgetCoord = _curveWidget->toWidgetCoordinates(0, secondDer).y();
        double normalizedSecondDerWidgetCoord = std::abs(secondDerWidgetCoord / normalizeTimeRange);

        // compute delta_x so that the y difference between the derivative and the curve is at most
        // 1 pixel (use the second order Taylor expansion of the function)
        delta_x = std::max(2. / std::max(std::sqrt(normalizedSecondDerWidgetCoord), 0.1), 1.);
    }

    // The x widget coordinate of the next keyframe
    double tNextWidgetCoords = _curveWidget->toWidgetCoordinates(tnext, 0).x();

    // The widget coordinate of the x passed in parameter but clamped to the curve period
    double xClampedWidgetCoords = _curveWidget->toWidgetCoordinates(xClamped, 0).x();

    // The real x passed in parameter in widget coordinates
    double xWidgetCoords = _curveWidget->toWidgetCoordinates(x, 0).x();

    double x2ClampedWidgetCoords = xClampedWidgetCoords + delta_x;

    double deltaXtoNext = (tNextWidgetCoords - xClampedWidgetCoords);
    // If nearby next key, clamp to it
    if (x2ClampedWidgetCoords > tNextWidgetCoords && deltaXtoNext > 1e-6) {
        // x2 is the position of the next keyframe with the period removed
        *x2WidgetCoords = xWidgetCoords + deltaXtoNext;
        x1Key->setValue(vnext);
        x1Key->setTime(x + (tnext - xClamped));
        *isx1Key = true;
    } else {
        // just add the delta to the x widget coord
        *x2WidgetCoords = xWidgetCoords + delta_x;
    }

} // nextPointForSegment

Curve::YRange
CurveGui::getCurveYRange() const
{
    CurvePtr curve = getInternalCurve();

    if (!curve) {
        return Curve::YRange(-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity());
    }

    return curve->getCurveYRange();
}

CurvePtr
CurveGui::getInternalCurve() const
{
    return _internalCurve;
}

bool
CurveGui::getPlotBounds(RectD* /*bounds*/) const
{
    return false;
}

QPointF
CurveGui::toCurveCoordinates(double widgetX,
                             double widgetY) const
{
    return _curveWidget->toZoomCoordinates(widgetX, widgetY);
}

QPointF
CurveGui::toWidgetCoordinates(double x,
                              double y) const
{
    return _curveWidget->toWidgetCoordinates(x, y);
}

RectD
CurveGui::getVisibleRect() const
{
    const QPointF btmLeft = _curveWidget->toZoomCoordinates(0, _curveWidget->height() - 1);
    const QPointF topRight = _curveWidget->toZoomCoordinates(_curveWidget->width() - 1, 0);

    return RectD(btmLeft.x(), btmLeft.y(), topRight.x(), topRight.y());
}

QColor
CurveGui::getDrawColor() const
{
    return _selected ? _curveWidget->getSelectedCurveColor() : _color;
}

void
CurveGui::drawName(int curveIndex,
                   int curvesCount) const
{
    const RectD visible = getVisibleRect();
    const double interval = visible.width() / (double)curvesCount;
    const double textX = _curveWidget->toZoomCoordinates(15, 0).x() + interval * (double)curveIndex;
    double textY;

    try {
        textY = evaluate(_internalCurve && !_internalCurve->isAnimated(), textX);
    } catch (...) {
        textY = evaluate(true, textX);
    }

    if ((textX >= visible.left()) && (textX <= visible.right()) && (textY >= visible.bottom()) && (textY <= visible.top())) {
        _curveWidget->renderText(textX, textY, _name, _color, _curveWidget->getFont());
    }
}

static void
drawLineStrip(const std::vector<float>& vertices,
              const QPointF& btmLeft,
              const QPointF& topRight)
{
    glBegin(GL_LINE_STRIP);

    bool prevVisible = true;
    bool prevTooAbove = false;
    bool prevTooBelow = false;
    for (int i = 0; i < (int)vertices.size(); i += 2) {
        const bool isAbove = i > 0 && vertices[i + 1] > topRight.y();
        const bool isBelow = i > 0 && vertices[i + 1] < btmLeft.y();
        const bool vertexVisible = vertices[i] >= btmLeft.x() && vertices[i] <= topRight.x() && !isAbove && !isBelow;
        const bool previousWasVisible = prevVisible;
        const bool previousWasTooAbove = prevTooAbove;
        const bool previousWasTooBelow = prevTooBelow;

        prevVisible = vertexVisible;
        prevTooBelow = isBelow;
        prevTooAbove = isAbove;

        if (!previousWasVisible && !vertexVisible) {
            continue;
        }
        if ( !previousWasVisible && (i >= 2) ) {
            //At least draw the previous point otherwise this will draw a line between the last previous point and this point
            //Draw them 10000 units further so that we're sure we don't see half of a pixel of a line remaining
            if (previousWasTooAbove) {
                glVertex2f(vertices[i - 2], vertices[i - 1] + 100000);
            } else if (previousWasTooBelow) {
                glVertex2f(vertices[i - 2], vertices[i - 1] - 100000);
            }
        }
        glVertex2f(vertices[i], vertices[i + 1]);
    }

    glEnd();
}

void
CurveGui::drawCurve(int curveIndex,
                    int curvesCount,
                    double screenPixelRatio)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if (!_visible) {
        return;
    }

    assert( QOpenGLContext::currentContext() == _curveWidget->context() );

    std::vector<float> vertices, exprVertices;
    double x1 = 0;
    double x2;
    const double widgetWidth = _curveWidget->width();
    KeyFrameSet keyframes;
    BezierCPCurveGui* isBezier = dynamic_cast<BezierCPCurveGui*>(this);
    KnobCurveGui* isKnobCurve = dynamic_cast<KnobCurveGui*>(this);
    bool hasDrawnExpr = false;
    if (isKnobCurve) {
        std::string expr;
        KnobIPtr knob = isKnobCurve->getInternalKnob();
        assert(knob);
        expr = knob->getExpression( isKnobCurve->getDimension() );
        if ( !expr.empty() ) {
            //we have no choice but to evaluate the expression at each time
            for (int i = x1; i < widgetWidth; ++i) {
                double x = _curveWidget->toZoomCoordinates(i, 0).x();;
                double y = knob->getValueAtWithExpression( x, ViewIdx(0), isKnobCurve->getDimension() );
                exprVertices.push_back(x);
                exprVertices.push_back(y);
            }
            hasDrawnExpr = true;
        }
    }
    bool isPeriodic = false;
    std::pair<double,double> parametricRange = std::make_pair(-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity());
    CurvePtr internalCurve = getInternalCurve();
    if (internalCurve) {
        keyframes = internalCurve->getKeyFrames_mt_safe();
        isPeriodic = internalCurve->isCurvePeriodic();
        parametricRange = internalCurve->getXRange();
    }
    if ( !keyframes.empty() ) {
        try {
            bool isX1AKey = false;
            KeyFrame x1Key;
            KeyFrameSet::const_iterator lastUpperIt = keyframes.end();

            while ( x1 < (widgetWidth - 1) ) {
                double x, y;
                if (!isX1AKey) {
                    x = _curveWidget->toZoomCoordinates(x1, 0).x();
                    y = evaluateOwn(false, x);
                } else {
                    x = x1Key.getTime();
                    y = x1Key.getValue();
                }

                vertices.push_back( (float)x );
                vertices.push_back( (float)y );
                nextPointForSegment(x, keyframes, isPeriodic, parametricRange.first, parametricRange.second,  &lastUpperIt, &x2, &x1Key, &isX1AKey);
                x1 = x2;
            }
            //also add the last point
            {
                double x = _curveWidget->toZoomCoordinates(x1, 0).x();
                double y = evaluateOwn(false, x);
                vertices.push_back( (float)x );
                vertices.push_back( (float)y );
            }
        } catch (...) {
        }
    }

    QPointF btmLeft = _curveWidget->toZoomCoordinates(0, _curveWidget->height() - 1);
    QPointF topRight = _curveWidget->toZoomCoordinates(_curveWidget->width() - 1, 0);
    QColor curveColor = getDrawColor();
    QColor keyColor = _color;
    if (isKeysDimmed()) {
        double r, g, b;
        _curveWidget->getBackgroundColour(r, g, b);
        const QColor background = QColor::fromRgbF(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b));
        curveColor = CurveNetCurveGui::dimmedColor(curveColor, background);
        keyColor = CurveNetCurveGui::dimmedColor(keyColor, background);
    }

    {
        GLProtectAttrib a(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);

        if (!isBezier && _selected) {
            ///Draw y min/max axis so the user understands why the curve is clamped
            Curve::YRange curveYRange = getCurveYRange();
            if (curveYRange.min != std::numeric_limits<int>::min() &&
                curveYRange.min != -std::numeric_limits<double>::infinity() &&
                curveYRange.max != std::numeric_limits<int>::max() &&
                curveYRange.max != std::numeric_limits<double>::infinity() ) {
                QColor minMaxColor;
                minMaxColor.setRgbF(0.398979, 0.398979, 0.398979);
                glColor4d(minMaxColor.redF(), minMaxColor.greenF(), minMaxColor.blueF(), 1.);
                glLineWidth(1.5f * screenPixelRatio);
                glBegin(GL_LINES);
                glVertex2d(btmLeft.x(), curveYRange.min);
                glVertex2d(topRight.x(), curveYRange.min);
                glVertex2d(btmLeft.x(), curveYRange.max);
                glVertex2d(topRight.x(), curveYRange.max);
                glEnd();
                glColor4d(1., 1., 1., 1.);

                double xText = _curveWidget->toZoomCoordinates(10, 0).x();

                _curveWidget->renderText( xText, curveYRange.min, tr("min"), minMaxColor, _curveWidget->font() );
                _curveWidget->renderText( xText, curveYRange.max, tr("max"), minMaxColor, _curveWidget->font() );
            }
        }


        glColor4f( curveColor.redF(), curveColor.greenF(), curveColor.blueF(), curveColor.alphaF() );
        glPointSize(_thickness * screenPixelRatio);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);
        glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
        glLineWidth(1.5 * screenPixelRatio);
        glCheckError();
        if (hasDrawnExpr) {
            drawLineStrip(exprVertices, btmLeft, topRight);
            glLineStipple(2, 0xAAAA);
            glEnable(GL_LINE_STIPPLE);
        }
        drawLineStrip(vertices, btmLeft, topRight);
        if (hasDrawnExpr) {
            glDisable(GL_LINE_STIPPLE);
        }

        glCheckErrorIgnoreOSXBug();

        //render the name of the curve
        glColor4f(1.f, 1.f, 1.f, 1.f);
        drawName(curveIndex, curvesCount);
        glColor4f( curveColor.redF(), curveColor.greenF(), curveColor.blueF(), curveColor.alphaF() );

        //draw keyframes
        glEnable(GL_POINT_SMOOTH);

        const SelectedKeys & selectedKeyFrames = _curveWidget->getSelectedKeyFrames();
        SelectedKeys::const_iterator selectedKeyFramesIt;
        SelectedKeys::const_iterator foundCurveSelected = selectedKeyFrames.end();
        for (selectedKeyFramesIt = selectedKeyFrames.begin(); selectedKeyFramesIt != selectedKeyFrames.end(); ++selectedKeyFramesIt) {
            if (selectedKeyFramesIt->first.get() == this) {
                foundCurveSelected = selectedKeyFramesIt;
                break;
            }
        }

        //bool isCurveSelected = foundCurveSelected != selectedKeyFrames.end();

        for (KeyFrameSet::const_iterator k = keyframes.begin(); k != keyframes.end(); ++k) {
            const KeyFrame & key = (*k);

            if ( ( key.getTime() < btmLeft.x() ) || ( key.getTime() > topRight.x() ) || ( key.getValue() < btmLeft.y() ) || ( key.getValue() > topRight.y() ) ) {
                continue;
            }

            glColor4f(keyColor.redF(), keyColor.greenF(), keyColor.blueF(), keyColor.alphaF());

            //if the key is selected change its color to white
            KeyPtr isSelected;
            if ( foundCurveSelected != selectedKeyFrames.end() ) {
                for (std::list<KeyPtr>::const_iterator it2 = foundCurveSelected->second.begin();
                     it2 != foundCurveSelected->second.end(); ++it2) {
                    if ( ( (*it2)->key.getTime() == key.getTime() ) && ( (*it2)->curve.get() == this ) ) {
                        isSelected = *it2;
                        glColor4f(1.f, 1.f, 1.f, 1.f);
                        break;
                    }
                }
            }

            double x = key.getTime();
            double y = key.getValue();
            glPointSize(7.f * screenPixelRatio);
            glBegin(GL_POINTS);
            glVertex2f(x, y);
            glEnd();
            glCheckErrorIgnoreOSXBug();

            if ( !isBezier && isSelected && (key.getInterpolation() != eKeyframeTypeConstant) ) {
                QFontMetrics m( _curveWidget->getFont() );


                //draw the derivatives lines
                if ( (key.getInterpolation() != eKeyframeTypeFree) && (key.getInterpolation() != eKeyframeTypeBroken) ) {
                    glLineStipple(2, 0xAAAA);
                    glEnable(GL_LINE_STIPPLE);
                }
                glLineWidth(1.5f * screenPixelRatio);
                glBegin(GL_LINES);
                glColor4f(1., 0.35, 0.35, 1.);
                glVertex2f( isSelected->leftTan.first, isSelected->leftTan.second );
                glVertex2f(x, y);
                glVertex2f(x, y);
                glVertex2f( isSelected->rightTan.first, isSelected->rightTan.second );
                glEnd();
                if ( (key.getInterpolation() != eKeyframeTypeFree) && (key.getInterpolation() != eKeyframeTypeBroken) ) {
                    glDisable(GL_LINE_STIPPLE);
                }

                bool singleKey = selectedKeyFrames.size() == 1 && selectedKeyFrames.begin()->second.size() == 1;
                if (singleKey) { //if one keyframe, also draw the coordinates
                    double rounding = ipow(10., CURVEWIDGET_DERIVATIVE_ROUND_PRECISION);
                    QString leftDerivStr = QString::fromUtf8("l: %1").arg(std::floor( (key.getLeftDerivative() * rounding) + 0.5 ) / rounding);
                    QString rightDerivStr = QString::fromUtf8("r: %1").arg(std::floor( (key.getRightDerivative() * rounding) + 0.5 ) / rounding);
                    double yLeftWidgetCoord = _curveWidget->toWidgetCoordinates(0, isSelected->leftTan.second).y();
                    yLeftWidgetCoord += (m.height() + 4);

                    double yRightWidgetCoord = _curveWidget->toWidgetCoordinates(0, isSelected->rightTan.second).y();
                    yRightWidgetCoord += (m.height() + 4);

                    glColor4f(1., 1., 1., 1.);
                    glCheckFramebufferError();
                    _curveWidget->renderText(isSelected->leftTan.first, _curveWidget->toZoomCoordinates(0, yLeftWidgetCoord).y(),
                                             leftDerivStr, ThemedIcon::themeTextColor(), _curveWidget->getFont());
                    _curveWidget->renderText(isSelected->rightTan.first, _curveWidget->toZoomCoordinates(0, yRightWidgetCoord).y(),
                                             rightDerivStr, ThemedIcon::themeTextColor(), _curveWidget->getFont());
                }


                if (singleKey) { //if one keyframe, also draw the coordinates
                    QString coordStr = QString::fromUtf8("x: %1, y: %2");
                    coordStr = coordStr.arg(x).arg(y);
                    double yWidgetCoord = _curveWidget->toWidgetCoordinates( 0, key.getValue() ).y();
                    yWidgetCoord += (m.height() + 4);
                    glColor4f(1., 1., 1., 1.);
                    glCheckFramebufferError();
                    _curveWidget->renderText(x, _curveWidget->toZoomCoordinates(0, yWidgetCoord).y(),
                                             coordStr, ThemedIcon::themeTextColor(), _curveWidget->getFont());
                }
                glPointSize(7.f * screenPixelRatio);
                glBegin(GL_POINTS);
                glVertex2f( isSelected->leftTan.first, isSelected->leftTan.second );
                glVertex2f( isSelected->rightTan.first, isSelected->rightTan.second );
                glEnd();
            } // if ( !isBezier && ( isSelected != selectedKeyFrames.end() ) && (key.getInterpolation() != eKeyframeTypeConstant) ) {
        } // for (KeyFrameSet::const_iterator k = keyframes.begin(); k != keyframes.end(); ++k) {
    } // GLProtectAttrib(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);

    glCheckError();
} // drawCurve

void
CurveGui::setVisible(bool visible)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    _visible = visible;
}

void
CurveGui::setVisibleAndRefresh(bool visible)
{
    setVisible(visible);
    _curveWidget->update();
}

bool
CurveGui::areKeyFramesTimeClampedToIntegers() const
{
    CurvePtr curve = getInternalCurve();

    return curve && curve->areKeyFramesTimeClampedToIntegers();
}

bool
CurveGui::areKeyFramesValuesClampedToBooleans() const
{
    CurvePtr curve = getInternalCurve();

    return curve && curve->areKeyFramesValuesClampedToBooleans();
}

bool
CurveGui::areKeyFramesValuesClampedToIntegers() const
{
    CurvePtr curve = getInternalCurve();

    return curve && curve->areKeyFramesValuesClampedToIntegers();
}

bool
CurveGui::isYComponentMovable() const
{
    CurvePtr curve = getInternalCurve();

    return curve && curve->isYComponentMovable();
}

KeyFrameSet
CurveGui::getKeyFrames() const
{
    CurvePtr curve = getInternalCurve();

    return curve ? curve->getKeyFrames_mt_safe() : KeyFrameSet();
}

int
CurveGui::getKeyFrameIndex(double /*time*/) const
{
    return -1;
}

KeyFrame
CurveGui::setKeyFrameInterpolation(KeyframeTypeEnum /*interp*/,
                                   int /*index*/)
{
    return KeyFrame();
}

KnobCurveGui::KnobCurveGui(CurveWidget* curveWidget,
                           CurvePtr curve,
                           const KnobGuiPtr& knob,
                           int dimension,
                           const QString& name,
                           const QColor& color,
                           int thickness)
    : CurveGui(curveWidget, curve, name, color, thickness)
    , _internalKnob(knob ? knob->getKnob() : KnobIPtr())
    , _knob(knob)
    , _dimension(dimension)
{
    // even when there is only one keyframe, there may be tangents!
    if (curve->getKeyFramesCount() > 0) {
        setVisible(true);
    }

    if (knob) {
        QObject::connect( knob.get(), SIGNAL(keyFrameSet()), this, SLOT(onKnobInternalCurveChanged()) );
        QObject::connect( knob.get(), SIGNAL(keyFrameRemoved()), this, SLOT(onKnobInternalCurveChanged()) );
        QObject::connect( knob.get(), SIGNAL(keyInterpolationChanged()), this, SLOT(onKnobInterpolationChanged()) );
        QObject::connect( knob.get(), SIGNAL(keyInterpolationChanged()), this, SLOT(onKnobInterpolationChanged()) );
        QObject::connect( knob.get(), SIGNAL(refreshCurveEditor()), this, SLOT(onKnobInternalCurveChanged()) );
    }
}

KnobCurveGui::KnobCurveGui(CurveWidget* curveWidget,
                           CurvePtr curve,
                           const KnobIPtr& knob,
                           const RotoCurveContextPtr& roto,
                           int dimension,
                           const QString& name,
                           const QColor& color,
                           int thickness)
    : CurveGui(curveWidget, curve, name, color, thickness)
    , _roto(roto)
    , _internalKnob(knob)
    , _knob()
    , _dimension(dimension)
{
    // even when there is only one keyframe, there may be tangents!
    if (curve->getKeyFramesCount() > 0) {
        setVisible(true);
    }
}

KnobCurveGui::~KnobCurveGui()
{
}

void
KnobCurveGui::onKnobInternalCurveChanged()
{
    _curveWidget->updateSelectionAfterCurveChange(this);
    _curveWidget->update();
}

void
KnobCurveGui::onKnobInterpolationChanged()
{
    _curveWidget->updateSelectionAfterCurveChange(this);
    _curveWidget->update();
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// What a driven dimension reads at time, as the knob gives it to its readers.
bool
drivenValueAt(const KnobIPtr& knob,
              int dimension,
              double time,
              double* value)
{
    if (!KnobGui::isDimensionDriven(knob, dimension)) {
        return false;
    }
    if (Knob<double>* const isDouble = dynamic_cast<Knob<double>*>(knob.get())) {
        *value = isDouble->getValueAtTime(time, dimension);
    } else if (Knob<int>* const isInt = dynamic_cast<Knob<int>*>(knob.get())) {
        *value = isInt->getValueAtTime(time, dimension);
    } else if (Knob<bool>* const isBool = dynamic_cast<Knob<bool>*>(knob.get())) {
        *value = isBool->getValueAtTime(time, dimension) ? 1. : 0.;
    } else {
        return false;
    }

    return true;
}

// The curve that drives a dimension, when it comes from a set of sampled curves.
const CurveNetSampleSet::SampledCurve*
drivingCurve(const KnobIPtr& knob,
             int dimension,
             CurveNetSampleSetConstPtr* set)
{
    const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(knob.get());
    const KnobValueOverridePtr valueOverride = helper ? helper->getValueOverride(dimension) : KnobValueOverridePtr();
    std::size_t index = 0;
    if (!valueOverride || !valueOverride->getSampledCurve(set, &index) || !*set || (index >= (*set)->curveCount())) {
        return nullptr;
    }

    return &(*set)->curve(index);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
KnobCurveGui::isDriven() const
{
    return KnobGui::isDimensionDriven(getInternalKnob(), _dimension);
}

bool
KnobCurveGui::isLockedByDriver() const
{
    return KnobGui::isDimensionLockedByDriver(getInternalKnob(), _dimension);
}

void
KnobCurveGui::drawCurve(int curveIndex,
                        int curvesCount,
                        double screenPixelRatio)
{
    CurveGui::drawCurve(curveIndex, curvesCount, screenPixelRatio);
    if (!isVisible()) {
        return;
    }
    CurveNetSampleSetConstPtr set;
    const CurveNetSampleSet::SampledCurve* const sampled = drivingCurve(getInternalKnob(), _dimension, &set);
    if (!sampled) {
        return;
    }
    const double width = _curveWidget->width();
    const double height = _curveWidget->height();
    const QPointF topLeft = toCurveCoordinates(0., 0.);
    const QPointF bottomRight = toCurveCoordinates(width, height);
    CurveNetPlotView view;
    view.left = topLeft.x();
    view.right = bottomRight.x();
    view.bottom = bottomRight.y();
    view.top = topLeft.y();
    view.columns = static_cast<int>(std::lround(width * screenPixelRatio));
    view.rows = static_cast<int>(std::lround(height * screenPixelRatio));
    view.pixelRatio = screenPixelRatio;
    if ((view.columns <= 0) || (view.rows <= 0)) {
        return;
    }

    CurveNetPlotGeometry geometry;
    buildCurveNetPlot(*sampled, view, &geometry);
    double r, g, b;
    appPTR->getCurrentSettings()->getDrivenColor(&r, &g, &b);
    QColor color = QColor::fromRgbF(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b));
    if (isSelected()) {
        color = color.lighter(130);
    }
    CurveNetCurveGui::drawGeometry(geometry, view, color);
}

bool
KnobCurveGui::getPlotBounds(RectD* bounds) const
{
    CurveNetSampleSetConstPtr set;
    const CurveNetSampleSet::SampledCurve* const sampled = drivingCurve(getInternalKnob(), _dimension, &set);
    return sampled && curveNetPlotBounds(*sampled, _curveWidget, bounds);
}

double
KnobCurveGui::evaluate(bool useExpr,
                       double x) const
{
    double driven;
    if (drivenValueAt(getInternalKnob(), _dimension, x, &driven)) {
        return driven;
    }

    return evaluateOwn(useExpr, x);
}

double
KnobCurveGui::evaluateOwn(bool useExpr,
                          double x) const
{
    KnobIPtr knob = getInternalKnob();
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>( knob.get() );
    if (isParametric) {
        return isParametric->getParametricCurve(_dimension)->getValueAt(x, false);
    } else if (useExpr) {
        return knob->getValueAtWithExpression(x, ViewIdx(0), _dimension);
    } else {
        assert(_internalCurve);

        return _internalCurve->getValueAt(x, false);
    }
}

CurvePtr
KnobCurveGui::getInternalCurve() const
{
    KnobIPtr knob = getInternalKnob();
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>( knob.get() );

    if (!knob || !isParametric) {
        return CurveGui::getInternalCurve();
    }

    return isParametric->getParametricCurve(_dimension);
}

KnobIPtr
KnobCurveGui::getInternalKnob() const
{
    return _internalKnob.lock();
}

int
KnobCurveGui::getKeyFrameIndex(double time) const
{
    return getInternalCurve()->keyFrameIndex(time);
}

KeyFrame
KnobCurveGui::setKeyFrameInterpolation(KeyframeTypeEnum interp,
                                       int index)
{
    return getInternalCurve()->setKeyFrameInterpolation(interp, index);
}

DriverCurveGui::DriverCurveGui(CurveWidget* curveWidget,
                               const KnobIPtr& knob,
                               int dimension,
                               bool end,
                               const QString& name,
                               const QColor& color,
                               int thickness)
    : CurveGui(curveWidget, std::make_shared<Curve>(), name, color, thickness)
    , _knob(knob)
    , _dimension(dimension)
    , _end(end)
    , _committing(false)
{
    syncFromDriver();
    KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
    if (handler) {
        QObject::connect(handler.get(), SIGNAL(driverChanged(int)), this, SLOT(syncFromDriver()));
    }
}

DriverCurveGui::~DriverCurveGui()
{
}

const Curve*
DriverCurveGui::rangeCurve(int dimension) const
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(getInternalKnob().get());
    KnobDriverPtr driver = helper ? helper->getDriver(dimension) : KnobDriverPtr();

    if (!driver) {
        return NULL;
    }

    return _end ? driver->getEndCurve() : driver->getStartCurve();
}

bool
DriverCurveGui::sameKeys(const Curve* a,
                         const Curve* b)
{
    if (!a || !b) {
        return a == b;
    }
    const KeyFrameSet ka = a->getKeyFrames_mt_safe();
    const KeyFrameSet kb = b->getKeyFrames_mt_safe();
    if (ka.size() != kb.size()) {
        return false;
    }

    return std::equal(ka.begin(), ka.end(), kb.begin());
}

std::vector<int>
DriverCurveGui::sharedDimensions() const
{
    std::vector<int> dims;
    KnobHelper* helper = dynamic_cast<KnobHelper*>(getInternalKnob().get());

    if (!helper) {
        return dims;
    }
    const Curve* first = NULL;
    for (int i = 0; i < helper->getDimension(); ++i) {
        if (!helper->getDriver(i)) {
            continue;
        }
        const Curve* curve = rangeCurve(i);
        if (dims.empty()) {
            first = curve;
        } else if (!sameKeys(first, curve)) {
            return std::vector<int>();
        }
        dims.push_back(i);
    }

    return dims;
}

std::vector<int>
DriverCurveGui::getEditedDimensions() const
{
    if (_dimension < 0) {
        return sharedDimensions();
    }
    std::vector<int> dims;
    KnobHelper* helper = dynamic_cast<KnobHelper*>(getInternalKnob().get());
    if (helper && (_dimension < helper->getDimension()) && helper->getDriver(_dimension)) {
        dims.push_back(_dimension);
    }

    return dims;
}

bool
DriverCurveGui::isShown() const
{
    if (_internalCurve->getKeyFramesCount() == 0) {
        return false;
    }

    return (_dimension < 0) || sharedDimensions().empty();
}

void
DriverCurveGui::syncFromDriver()
{
    if (_committing) {
        return;
    }
    const std::vector<int> dims = getEditedDimensions();
    const Curve* source = dims.empty() ? NULL : rangeCurve(dims.front());
    if (source) {
        _internalCurve->clone(*source);
    } else {
        _internalCurve->clearKeyFrames();
    }
    if (_curveWidget) {
        _curveWidget->update();
    }
}

void
DriverCurveGui::commit()
{
    KnobIPtr knob = getInternalKnob();
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());

    if (!helper) {
        return;
    }
    const std::vector<int> dims = getEditedDimensions();
    const Curve curve(*_internalCurve);
    const double time = knob->getCurrentTime();
    _committing = true;
    for (std::size_t i = 0; i < dims.size(); ++i) {
        KnobDriverPtr driver = helper->getDriver(dims[i]);
        if (driver) {
            helper->setDriver(dims[i], driver->withRangeCurve(_end, curve, time));
        }
    }
    _committing = false;
    syncFromDriver();
}

double
DriverCurveGui::evaluate(bool /*useExpr*/,
                         double x) const
{
    if (_internalCurve->getKeyFramesCount() > 0) {
        return _internalCurve->getValueAt(x, false);
    }
    const std::vector<int> dims = getEditedDimensions();
    KnobHelper* helper = dynamic_cast<KnobHelper*>(getInternalKnob().get());
    KnobDriverPtr driver = (helper && !dims.empty()) ? helper->getDriver(dims.front()) : KnobDriverPtr();
    if (!driver) {
        return 0.;
    }

    return _end ? driver->getEnd() : driver->getStart();
}

int
DriverCurveGui::getKeyFrameIndex(double time) const
{
    return _internalCurve->keyFrameIndex(time);
}

KeyFrame
DriverCurveGui::setKeyFrameInterpolation(KeyframeTypeEnum interp,
                                         int index)
{
    return _internalCurve->setKeyFrameInterpolation(interp, index);
}

BezierCPCurveGui::BezierCPCurveGui(CurveWidget* curveWidget,
                                   const BezierPtr& bezier,
                                   const BezierCPPtr& cp,
                                   int dimension,
                                   const RotoCurveContextPtr& roto,
                                   const QString& name,
                                   const QColor& color,
                                   int thickness)
    : CurveGui(curveWidget, CurvePtr(), name, color, thickness)
    , _bezier(bezier)
    , _cp(cp)
    , _dimension(dimension)
    , _rotoContext(roto)
{
}

BezierPtr
BezierCPCurveGui::getBezier() const
{
    return _bezier.lock();
}

BezierCPPtr
BezierCPCurveGui::getControlPoint() const
{
    return _cp;
}

void
BezierCPCurveGui::setControlPoint(const BezierCPPtr& cp)
{
    _cp = cp;
}

BezierCPCurveGui::~BezierCPCurveGui()
{
}

CurvePtr
BezierCPCurveGui::getInternalCurve() const
{
    if (!_cp) {
        return CurvePtr();
    }

    return _dimension == 0 ? _cp->getXCurve() : _cp->getYCurve();
}

double
BezierCPCurveGui::evaluate(bool /*useExpr*/,
                           double x) const
{
    if (!_cp) {
        return 0.;
    }
    double px = 0., py = 0.;
    _cp->getPositionAtTime(true, x, ViewIdx(0), &px, &py);

    return _dimension == 0 ? px : py;
}

double
BezierCPCurveGui::evaluateOwn(bool /*useExpr*/,
                              double x) const
{
    if (!_cp) {
        return 0.;
    }
    double px = 0., py = 0.;
    _cp->getUnoverriddenPositionAtTime(true, x, &px, &py);

    return _dimension == 0 ? px : py;
}

bool
BezierCPCurveGui::isKeysDimmed() const
{
    const KnobValueOverridePtr valueOverride = _cp ? _cp->getPositionOverride(true, _dimension) : KnobValueOverridePtr();

    return valueOverride && !valueOverride->isAdditive();
}

void
BezierCPCurveGui::drawCurve(int curveIndex,
                            int curvesCount,
                            double screenPixelRatio)
{
    CurveGui::drawCurve(curveIndex, curvesCount, screenPixelRatio);
    if (!isVisible() || !_cp || !_cp->hasPositionOverride(true)) {
        return;
    }
    const int width = _curveWidget->width();
    if (width <= 0) {
        return;
    }
    std::vector<float> vertices;
    vertices.reserve(2 * (width + 1));
    for (int i = 0; i <= width; ++i) {
        const double x = toCurveCoordinates(i, 0).x();
        vertices.push_back((float)x);
        vertices.push_back((float)evaluate(false, x));
    }
    const QPointF btmLeft = toCurveCoordinates(0, _curveWidget->height() - 1);
    const QPointF topRight = toCurveCoordinates(width - 1, 0);
    double r, g, b;
    appPTR->getCurrentSettings()->getDrivenColor(&r, &g, &b);
    QColor color = QColor::fromRgbF(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b));
    if (isSelected()) {
        color = color.lighter(130);
    }
    GLProtectAttrib a(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
    glLineWidth(1.5 * screenPixelRatio);
    glColor4f(color.redF(), color.greenF(), color.blueF(), color.alphaF());
    drawLineStrip(vertices, btmLeft, topRight);
    glCheckError();
}

int
BezierCPCurveGui::getKeyFrameIndex(double time) const
{
    CurvePtr curve = getInternalCurve();

    return curve ? curve->keyFrameIndex(time) : -1;
}

KeyFrame
BezierCPCurveGui::setKeyFrameInterpolation(KeyframeTypeEnum /*interp*/,
                                           int index)
{
    // The interpolation belongs to the shape's keyframe, shared by all its points.
    KeyFrame k;
    CurvePtr curve = getInternalCurve();
    if (curve) {
        bool found = curve->getKeyFrameWithIndex(index, &k);
        Q_UNUSED(found);
    }

    return k;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_CurveGui.cpp"
