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

#ifndef Gui_CurveGui_h
#define Gui_CurveGui_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <vector>

#include <QColor> // QColor
#include <QObject> // QObject
#include <QPointF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Curve.h" // Curve

#include "Engine/RectD.h"

#include "Gui/CurveGui.h" // Curves
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A curve drawn in a CurveWidget. It is normally backed by a Curve, whose keyframes the
 * widget edits.
 *
 * A subclass can also be a read-only plot of sampled data with no Curve behind it. It passes a
 * null CurvePtr to the constructor, and must implement:
 *  - isEditable(), returning false. The widget then never selects, moves, adds, pastes or
 *    deletes keys on it, and undo commands skip it. It can still be shown, hidden and selected
 *    as a whole, framed, and exported to ASCII.
 *  - evaluate(), finite and defined for every finite x, including outside the sampled range. It
 *    is called for one x at a time: on a click, to place the name, and per exported line.
 *    useExpr has no meaning for it.
 *  - getPlotBounds(), the extent of the samples, used to frame the plot and to prefill the
 *    export range.
 *  - drawCurve(), since the base class only draws the segments between keyframes. It is called
 *    on every paint for every visible curve, so it should read the samples directly rather than
 *    through evaluate(), and draw no more than a few vertices per pixel column. The current
 *    context is the widget's and its projection is in curve coordinates. It must do nothing
 *    when the curve is not visible, and leave the GL state as it found it.
 *
 * The other virtual functions have defaults that suit a curve with no keyframes.
 **/
class CurveGui
    : public QObject
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:


    CurveGui(CurveWidget *curveWidget,
             CurvePtr  curve,
             const QString & name,
             const QColor & color,
             int thickness = 1);

    virtual ~CurveGui() OVERRIDE;

    const QString & getName() const
    {
        return _name;
    }

    void setName(const QString & name)
    {
        _name = name;
    }

    const QColor & getColor() const
    {
        return _color;
    }

    void setColor(const QColor & color)
    {
        _color = color;
    }

    int getThickness() const
    {
        return _thickness;
    }

    void setThickness(int t)
    {
        _thickness = t;
    }

    bool isVisible() const
    {
        return _visible;
    }

    void setVisibleAndRefresh(bool visible);

    /**
     * @brief same as setVisibleAndRefresh() but doesn't Q_EMIT any signal for a repaint
     **/
    void setVisible(bool visible);

    /**
     * @brief Whether the curve is drawn whatever rows of the editor are selected, the way a viewer
     * shows its input: CurveWidget::showCurvesAndHideOthers() leaves it shown.
     **/
    bool isShownUnselected() const
    {
        return _shownUnselected;
    }

    void setShownUnselected(bool shown)
    {
        _shownUnselected = shown;
    }

    bool isSelected() const
    {
        return _selected;
    }

    void setSelected(bool s)
    {
        _selected = s;
    }

    /**
     * @brief Evaluates the curve and returns the y position corresponding to the given x.
     * The coordinates are those of the curve, not of the widget.
     **/
    virtual double evaluate(bool useExpr, double x) const = 0;

    /**
     * @brief What the curve's own keyframes or expression give at x. It differs from evaluate()
     * only while something else gives the value; drawCurve() joins the keyframes with it.
     **/
    virtual double evaluateOwn(bool useExpr,
                               double x) const
    {
        return evaluate(useExpr, x);
    }

    /**
     * @brief The curve holding the keyframes, or null for a read-only plot.
     **/
    virtual CurvePtr  getInternalCurve() const;

    /**
     * @brief False for a read-only plot, which has no keyframes to select or change.
     **/
    virtual bool isEditable() const
    {
        return true;
    }

    /**
     * @brief The extent of what is plotted, in curve coordinates, for a curve that has no
     * keyframes to compute it from. A flat plot may give a rectangle of zero height.
     * @returns False if there is nothing to frame, leaving bounds untouched.
     **/
    virtual bool getPlotBounds(RectD* bounds) const;

    /**
     * @param curveIndex The position of this curve among the curvesCount visible ones.
     **/
    virtual void drawCurve(int curveIndex, int curvesCount, double screenPixelRatio);

    /**
     * @brief True while the keyframes have no effect, drawCurve() then drawing them and their
     * curve mixed toward the background.
     **/
    virtual bool isKeysDimmed() const
    {
        return false;
    }

    virtual Curve::YRange getCurveYRange() const;
    virtual bool areKeyFramesTimeClampedToIntegers() const;
    virtual bool areKeyFramesValuesClampedToBooleans() const;
    virtual bool areKeyFramesValuesClampedToIntegers() const;
    virtual bool isYComponentMovable() const;
    virtual KeyFrameSet getKeyFrames() const;
    virtual int getKeyFrameIndex(double time) const;
    virtual KeyFrame setKeyFrameInterpolation(KeyframeTypeEnum interp, int index);

protected:
    // For drawCurve() in subclasses, which have no access to the widget's own versions.

    QPointF toCurveCoordinates(double widgetX, double widgetY) const;
    QPointF toWidgetCoordinates(double x, double y) const;

    /**
     * @brief The part of the curve coordinates shown by the widget.
     **/
    RectD getVisibleRect() const;

    /**
     * @brief The curve's colour, or the selection colour while it is selected.
     **/
    QColor getDrawColor() const;

    /**
     * @brief Draws the curve's name along it, spread out from the names of the other curves.
     **/
    void drawName(int curveIndex, int curvesCount) const;

private:

    void nextPointForSegment(const double x,
                             const KeyFrameSet & keyframes,
                             const bool isPeriodic,
                             const double parametricXMin,
                             const double parametricXMax,
                             KeyFrameSet::const_iterator* lastUpperIt,
                             double* x2,
                             KeyFrame* key,
                             bool* isKey );

protected:

    CurvePtr _internalCurve; ///ptr to the internal curve
    CurveWidget* _curveWidget;

private:

    QString _name; /// the name of the curve
    QColor _color; /// the color that must be used to draw the curve
    int _thickness; /// its thickness
    bool _visible; /// should we draw this curve ?
    bool _shownUnselected;
    bool _selected; /// is this curve selected
};

typedef std::list<CurveGuiPtr> Curves;

class KnobCurveGui
    : public CurveGui
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:


    KnobCurveGui(CurveWidget *curveWidget,
                 CurvePtr  curve,
                 const KnobGuiPtr& knob,
                 int dimension,
                 const QString & name,
                 const QColor & color,
                 int thickness = 1);

    KnobCurveGui(CurveWidget* curveWidget,
                 CurvePtr curve,
                 const KnobIPtr& knob,
                 const RotoCurveContextPtr& roto,
                 int dimension,
                 const QString& name,
                 const QColor& color,
                 int thickness = 1);

    virtual ~KnobCurveGui();

    virtual CurvePtr  getInternalCurve() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobGuiPtr getKnobGui() const
    {
        return _knob.lock();
    }

    /// For a driven dimension, the value its override gives.
    virtual double evaluate(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual double evaluateOwn(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    RotoCurveContextPtr getRotoContext() const { return _roto; }

    KnobIPtr getInternalKnob() const;

    int getDimension() const
    {
        return _dimension;
    }

    virtual int getKeyFrameIndex(double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KeyFrame setKeyFrameInterpolation(KeyframeTypeEnum interp, int index) OVERRIDE FINAL;

    /// True while a value override gives the dimension (KnobHelper::setValueOverride()).
    bool isDriven() const WARN_UNUSED_RETURN;

    /// True while a replacing override gives the dimension; an additive one adds to the keys.
    bool isLockedByDriver() const WARN_UNUSED_RETURN;

    /// The keyframes of a dimension a replacing override gives have no effect and cannot be edited.
    virtual bool isEditable() const OVERRIDE FINAL
    {
        return !isLockedByDriver();
    }

    virtual bool isKeysDimmed() const OVERRIDE FINAL
    {
        return isLockedByDriver();
    }

    /// Over the knob's own curve, the curve that drives the dimension, in the driven colour.
    virtual void drawCurve(int curveIndex, int curvesCount, double screenPixelRatio) OVERRIDE FINAL;

    virtual bool getPlotBounds(RectD* bounds) const OVERRIDE FINAL;

public Q_SLOTS:

    void onKnobInternalCurveChanged();
    void onKnobInterpolationChanged();

private:
    RotoCurveContextPtr _roto;
    // The engine knob is kept apart from its GUI so that undo commands holding this curve still
    // reach the knob after its panel GUI has been rebuilt.
    KnobIWPtr _internalKnob;
    KnobGuiWPtr _knob; //< ptr to the knob holding this curve
    int _dimension; //< which dimension is this curve representing
};

/**
 * @brief The start or end of a knob's loop drivers as a curve: a working copy of the driver's,
 * kept in step with it. An edit changes the copy, then commit() swaps in drivers made from it.
 * For dimension -1 it stands for every driven dimension, and holds their curve only while they
 * all have the same one.
 **/
class DriverCurveGui
    : public CurveGui {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    DriverCurveGui(CurveWidget* curveWidget,
                   const KnobIPtr& knob,
                   int dimension,
                   bool end,
                   const QString& name,
                   const QColor& color,
                   int thickness = 1);

    virtual ~DriverCurveGui();

    KnobIPtr getInternalKnob() const
    {
        return _knob.lock();
    }

    int getDimension() const
    {
        return _dimension;
    }

    bool isEnd() const
    {
        return _end;
    }

    /**
     * @brief The dimensions whose drivers the curve stands for; empty when it holds no curve.
     **/
    std::vector<int> getEditedDimensions() const;

    /**
     * @brief Whether the editors list the curve: it has keys, and for one dimension of several,
     * the dimensions' curves differ so that the curve for all of them is empty.
     **/
    bool isShown() const;

    /**
     * @brief Gives the edited dimensions drivers whose start (or end) is the working curve.
     **/
    void commit();

    static bool sameKeys(const Curve* a, const Curve* b);

    virtual double evaluate(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getKeyFrameIndex(double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KeyFrame setKeyFrameInterpolation(KeyframeTypeEnum interp, int index) OVERRIDE FINAL;

public Q_SLOTS:

    void syncFromDriver();

private:
    const Curve* rangeCurve(int dimension) const;

    // Every driven dimension, or none when their curves differ.
    std::vector<int> sharedDimensions() const;

    KnobIWPtr _knob;
    int _dimension;
    bool _end;
    bool _committing;
};

/**
 * @brief One coordinate (x for dimension 0, y for 1) of one shape control point over time.
 * Key times follow the shape's keyframes and cannot be moved here; only the values can.
 **/
class BezierCPCurveGui
    : public CurveGui
{
public:
    BezierCPCurveGui(CurveWidget* curveWidget,
                     const BezierPtr& bezier,
                     const BezierCPPtr& cp,
                     int dimension,
                     const RotoCurveContextPtr& roto,
                     const QString& name,
                     const QColor& color,
                     int thickness = 1);

    virtual ~BezierCPCurveGui();

    RotoCurveContextPtr getRotoContext() const { return _rotoContext; }

    BezierPtr getBezier() const;

    BezierCPPtr getControlPoint() const;

    // The shape replaces its control points when it is cloned (undo snapshots), so the
    // editor rebinds the curve to the point at the same index.
    void setControlPoint(const BezierCPPtr& cp);

    int getDimension() const { return _dimension; }

    virtual CurvePtr getInternalCurve() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Where the point is, any curve-network override included.
    virtual double evaluate(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Where the point's own keys put it, so that its curve passes through them.
    virtual double evaluateOwn(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Draws the overridden motion over the point's own curve, in the driven colour.
    virtual void drawCurve(int curveIndex, int curvesCount, double screenPixelRatio) OVERRIDE FINAL;

    /// While an override replaces this axis outright, the keys give nothing.
    virtual bool isKeysDimmed() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool areKeyFramesTimeClampedToIntegers() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }

    virtual bool areKeyFramesValuesClampedToBooleans() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }

    virtual bool areKeyFramesValuesClampedToIntegers() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }

    virtual bool isYComponentMovable() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }

    virtual int getKeyFrameIndex(double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KeyFrame setKeyFrameInterpolation(KeyframeTypeEnum interp, int index) OVERRIDE FINAL;

private:
    BezierWPtr _bezier;
    BezierCPPtr _cp;
    int _dimension;
    RotoCurveContextPtr _rotoContext;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_CurveGui_h
