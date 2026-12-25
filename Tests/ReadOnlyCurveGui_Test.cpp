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

#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include <QColor>
#include <QPointF>
#include <QString>
#include <QUndoStack>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/ViewIdx.h"

#include "Gui/CurveEditorUndoRedo.h"
#include "Gui/CurveGui.h"
#include "Gui/CurveWidget.h"
#include "Gui/CurveWidgetPrivate.h"

NATRON_NAMESPACE_ENTER

class CurveWidgetTestAccess {
public:
    // An unshown widget never gets resizeGL(), which normally does this.
    static void setScreenSize(CurveWidget& widget,
                              double width,
                              double height)
    {
        widget._imp->zoomCtx.setScreenSize(width, height);
    }

    static const SelectedKeys& selectedKeys(const CurveWidget& widget)
    {
        return widget.getSelectedKeyFrames();
    }

    static void selectAllWithBox(CurveWidget& widget)
    {
        const ZoomContext& zoom = widget._imp->zoomCtx;

        widget._imp->_dragStartPoint = QPointF(0., 0.);
        widget._imp->refreshSelectionRectangle(zoom.screenWidth(), zoom.screenHeight());
    }

    static void selectKey(CurveWidget& widget,
                          const KeyPtr& key)
    {
        widget._imp->insertSelectedKeyFrameConditionnaly(key);
    }

    static bool hitsKeyAt(CurveWidget& widget,
                          double x,
                          double y)
    {
        const QPoint pos = widget.toWidgetCoordinates(x, y).toPoint();
        CurveGuiPtr curve;
        KeyFrame key, prev, next;
        bool hasPrev, hasNext;

        return widget._imp->isNearbyKeyFrame(pos, &curve, &key, &hasPrev, &prev, &hasNext, &next);
    }

    static bool hitsCurveAt(CurveWidget& widget,
                            double x,
                            double y)
    {
        const QPoint pos = widget.toWidgetCoordinates(x, y).toPoint();

        return widget._imp->isNearbyCurve(pos) != widget._imp->_curves.end();
    }

    static void addKey(CurveWidget& widget,
                       const CurveGuiPtr& curve,
                       double x,
                       double y)
    {
        widget.addKey(curve, x, y);
    }

    static bool isDraggingKeys(const CurveWidget& widget)
    {
        return widget._imp->_state == eEventStateDraggingKeys;
    }
};

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

namespace {

const double kWidth = 400.;
const double kHeight = 200.;

// A ramp of samples, one per frame. It reports its samples as keyframes, which the contract does
// not ask for, so that a path that skips it does so because it is read-only and not for want of keys.
class SampledPlot
    : public CurveGui {
public:
    SampledPlot(CurveWidget* widget,
                double firstFrame,
                const std::vector<double>& samples,
                bool reportsKeys)
        : CurveGui(widget, CurvePtr(), QString::fromUtf8("plot"), QColor())
        , _firstFrame(firstFrame)
        , _samples(samples)
        , _reportsKeys(reportsKeys)
        , _interpolationChanges(0)
    {
    }

    virtual bool isEditable() const OVERRIDE FINAL
    {
        return false;
    }

    virtual double evaluate(bool /*useExpr*/,
                            double x) const OVERRIDE FINAL
    {
        const double offset = std::min(std::max(x - _firstFrame, 0.), (double)(_samples.size() - 1));

        return _samples[(std::size_t)offset];
    }

    virtual bool getPlotBounds(RectD* bounds) const OVERRIDE FINAL
    {
        const std::pair<std::vector<double>::const_iterator, std::vector<double>::const_iterator> extent = std::minmax_element(_samples.begin(), _samples.end());

        *bounds = RectD(_firstFrame, *extent.first, _firstFrame + (double)(_samples.size() - 1), *extent.second);

        return true;
    }

    virtual void drawCurve(int /*curveIndex*/,
                           int /*curvesCount*/,
                           double /*screenPixelRatio*/) OVERRIDE FINAL
    {
    }

    virtual KeyFrameSet getKeyFrames() const OVERRIDE FINAL
    {
        KeyFrameSet keys;

        for (std::size_t i = 0; _reportsKeys && i < _samples.size(); ++i) {
            keys.insert(KeyFrame(_firstFrame + (double)i, _samples[i], 0., 0., eKeyframeTypeBroken));
        }

        return keys;
    }

    virtual KeyFrame setKeyFrameInterpolation(KeyframeTypeEnum /*interp*/,
                                              int /*index*/) OVERRIDE FINAL
    {
        ++_interpolationChanges;

        return KeyFrame();
    }

    int interpolationChanges() const
    {
        return _interpolationChanges;
    }

private:
    double _firstFrame;
    std::vector<double> _samples;
    bool _reportsKeys;
    int _interpolationChanges;
};

typedef std::shared_ptr<SampledPlot> SampledPlotPtr;

// Drives a dimension from the first curve of a set, as an exported curve does.
class SampledOverride
    : public KnobValueOverride {
public:
    explicit SampledOverride(const CurveNetSampleSetConstPtr& set)
        : _set(set)
    {
    }

    virtual bool valueAt(double time,
                         double* out) const OVERRIDE FINAL
    {
        *out = _set->curve(0).sample(time);

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        h.appendDouble(_set->curve(0).startFrame());
    }

    virtual bool getSampledCurve(CurveNetSampleSetConstPtr* set,
                                 std::size_t* index) const OVERRIDE FINAL
    {
        *set = _set;
        *index = 0;

        return true;
    }

private:
    CurveNetSampleSetConstPtr _set;
};

class ReadOnlyCurveGui
    : public ::testing::Test {
protected:
    ReadOnlyCurveGui()
        : _parent()
        , _widget(new CurveWidget(nullptr, nullptr, TimeLinePtr(), &_parent))
    {
        CurveWidgetTestAccess::setScreenSize(*_widget, kWidth, kHeight);
    }

    SampledPlotPtr addPlot(double firstFrame,
                           const std::vector<double>& samples,
                           bool reportsKeys)
    {
        SampledPlotPtr plot = std::make_shared<SampledPlot>(_widget, firstFrame, samples, reportsKeys);

        _widget->addCurveAndSetColor(plot);
        plot->setVisible(true);

        return plot;
    }

    // An animated knob's curve with linear keys at frames 0, 10 and 20.
    CurveGuiPtr addKnobCurve()
    {
        AppInstancePtr app = appPTR->getTopLevelInstance();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (!project) {
            return CurveGuiPtr();
        }
        _knob = AppManager::createKnob<KnobDouble>(project.get(), std::string("ReadOnlyCurveGui"), 1, false);
        CurvePtr curve = _knob ? _knob->getCurve(ViewIdx(0), 0) : CurvePtr();
        if (!curve) {
            return CurveGuiPtr();
        }
        curve->addKeyFrame(KeyFrame(0., 0., 0., 0., eKeyframeTypeLinear));
        curve->addKeyFrame(KeyFrame(10., 5., 0., 0., eKeyframeTypeLinear));
        curve->addKeyFrame(KeyFrame(20., 1., 0., 0., eKeyframeTypeLinear));
        CurveGuiPtr curveGui = std::make_shared<KnobCurveGui>(_widget, curve, KnobIPtr(_knob), RotoCurveContextPtr(),
                                                              0, QString::fromUtf8("knob"), QColor());
        _widget->addCurveAndSetColor(curveGui);
        curveGui->setVisible(true);

        return curveGui;
    }

    std::size_t selectedCurvesCount() const
    {
        return CurveWidgetTestAccess::selectedKeys(*_widget).size();
    }

    KnobDoublePtr _knob;
    QWidget _parent;
    CurveWidget* _widget;
};

KeyPtr
keyOf(const CurveGuiPtr& curve,
      double time)
{
    const KeyFrameSet keys = curve->getKeyFrames();
    const KeyFrameSet::const_iterator found = Curve::findWithTime(keys, time);

    if (found == keys.end()) {
        return KeyPtr();
    }

    return std::make_shared<SelectedKey>(curve, *found, false, KeyFrame(), false, KeyFrame());
}

bool
hasKey(const CurveGuiPtr& curve,
       double time,
       double value)
{
    const KeyPtr key = keyOf(curve, time);

    return key && std::abs(key->key.getValue() - value) < 1e-9;
}

// The right and top margins are taken from an extent that already includes the left and bottom ones.
void
expectFramed(const RectD& content,
             const RectD& viewport)
{
    EXPECT_NEAR(content.left() - 0.1 * content.width(), viewport.left(), 1e-6);
    EXPECT_NEAR(content.right() + 0.11 * content.width(), viewport.right(), 1e-6);
    EXPECT_NEAR(content.bottom() - 0.1 * content.height(), viewport.bottom(), 1e-6);
    EXPECT_NEAR(content.top() + 0.11 * content.height(), viewport.top(), 1e-6);
}

} // namespace

TEST_F(ReadOnlyCurveGui, EditPathsIgnoreIt)
{
    const std::vector<double> samples = { 0., 1., 2., 3., 4. };
    SampledPlotPtr plot = addPlot(0., samples, true);
    const KeyPtr key = keyOf(plot, 2.);
    ASSERT_TRUE(key != nullptr);
    _widget->centerOn(-1., 5., -1., 5.);

    _widget->selectAllKeyFrames();
    EXPECT_EQ(0u, selectedCurvesCount());
    CurveWidgetTestAccess::selectAllWithBox(*_widget);
    EXPECT_EQ(0u, selectedCurvesCount());
    CurveWidgetTestAccess::selectKey(*_widget, key);
    EXPECT_EQ(0u, selectedCurvesCount());
    SelectedKeys plotKeys;
    plotKeys[plot].push_back(key);
    _widget->setSelectedKeys(plotKeys);
    EXPECT_EQ(0u, selectedCurvesCount());

    // The plot can be clicked as a whole, but not one of its samples.
    EXPECT_TRUE(CurveWidgetTestAccess::hitsCurveAt(*_widget, 2.5, 2.));
    EXPECT_FALSE(CurveWidgetTestAccess::hitsKeyAt(*_widget, 2., 2.));

    CurveWidgetTestAccess::addKey(*_widget, plot, 2.5, 2.);
    EXPECT_TRUE(plot->isSelected());
    EXPECT_FALSE(CurveWidgetTestAccess::isDraggingKeys(*_widget));
    EXPECT_EQ(0u, selectedCurvesCount());

    _widget->pasteKeyFramesFromClipBoardToSelectedCurve();
    _widget->deleteSelectedKeyFrames();

    const std::vector<KeyFrame> frames(1, key->key);
    std::map<CurveGuiPtr, std::vector<KeyFrame>> toRemove;
    toRemove[plot] = frames;
    std::map<CurveGuiPtr, std::vector<MoveKeysCommand::KeyToMove>> toMove;
    toMove[plot].push_back(MoveKeysCommand::KeyToMove { key, false, false });
    const std::list<KeyInterpolationChange> interpolation(1, KeyInterpolationChange(eKeyframeTypeBroken, eKeyframeTypeLinear, key));

    QUndoStack undoStack;
    undoStack.push(new AddKeysCommand(_widget, plot, frames));
    undoStack.push(new SetKeysCommand(_widget, plot, frames));
    undoStack.push(new RemoveKeysCommand(_widget, toRemove));
    undoStack.push(new MoveKeysCommand(_widget, toMove, 1., 1., true));
    undoStack.push(new SetKeysInterpolationCommand(_widget, interpolation));
    undoStack.push(new MoveTangentCommand(_widget, MoveTangentCommand::eSelectedTangentRight, key, -1., -1., true, false));
    undoStack.push(new MoveTangentCommand(_widget, MoveTangentCommand::eSelectedTangentRight, key, 1.));
    undoStack.push(new JoinTangentsCommand(_widget, plotKeys));
    undoStack.push(new TransformKeysCommand(_widget, plotKeys, 0., 0., 1., 1., 2., 2., true));
    while (undoStack.canUndo()) {
        undoStack.undo();
    }

    EXPECT_EQ(0, plot->interpolationChanges());
    EXPECT_EQ(0u, selectedCurvesCount());
    EXPECT_EQ(2., key->key.getTime());
    EXPECT_EQ(2., key->key.getValue());
    EXPECT_EQ(eKeyframeTypeBroken, key->key.getInterpolation());
}

TEST_F(ReadOnlyCurveGui, CenterOnUsesPlotBounds)
{
    SampledPlotPtr plot = addPlot(1001., { -2., 0., 3., 8. }, false);
    const std::vector<CurveGuiPtr> plotOnly(1, plot);

    _widget->centerOn(plotOnly, false);
    expectFramed(RectD(1001., -2., 1004., 8.), _widget->getViewportRect());

    _widget->centerOn(0., 1., 0., 1.);
    _widget->centerOn(plotOnly, true);
    expectFramed(RectD(1001., -2., 1004., 8.), _widget->getViewportRect());

    // A constant plot has no height to fill the view with, but is still brought into view.
    SampledPlotPtr flat = addPlot(10., { 7., 7., 7. }, false);
    _widget->centerOn(std::vector<CurveGuiPtr>(1, flat), false);
    expectFramed(RectD(10., 6.5, 12., 7.5), _widget->getViewportRect());

    CurveGuiPtr knobCurve = addKnobCurve();
    ASSERT_TRUE(knobCurve != nullptr);
    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(0., 0., 20., 5.), _widget->getViewportRect());
    _widget->centerOn({ knobCurve, flat }, false);
    expectFramed(RectD(0., 0., 20., 7.), _widget->getViewportRect());
}

TEST_F(ReadOnlyCurveGui, CenterOnDrivenCurveFitsTheDrivenPlotAndKeys)
{
    CurveGuiPtr knobCurve = addKnobCurve();
    ASSERT_TRUE(knobCurve != nullptr);
    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
    CurveNetDescription description;
    description.name = "driver";
    description.startFrame = 4.;
    description.samples = { -600., 0., 600., 0., -300. };
    std::string error;
    ASSERT_TRUE(set->addCurve(std::move(description), &error));
    ASSERT_TRUE(_knob->setValueOverride(0, std::make_shared<const SampledOverride>(set)));

    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(0., -600., 20., 600.), _widget->getViewportRect());

    _widget->frameAll();
    expectFramed(RectD(0., -600., 20., 600.), _widget->getViewportRect());

    ASSERT_TRUE(_knob->setValueOverride(0, KnobValueOverridePtr()));
    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(0., 0., 20., 5.), _widget->getViewportRect());
}

TEST_F(ReadOnlyCurveGui, CenterOnLeavesTheOriginOutOfKeysAwayFromIt)
{
    CurveGuiPtr knobCurve = addKnobCurve();
    ASSERT_TRUE(knobCurve != nullptr);
    CurvePtr curve = knobCurve->getInternalCurve();
    ASSERT_TRUE(curve != nullptr);
    curve->clearKeyFrames();
    curve->addKeyFrame(KeyFrame(1., 10., 0., 0., eKeyframeTypeLinear));
    curve->addKeyFrame(KeyFrame(25., -10., 0., 0., eKeyframeTypeLinear));

    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(1., -10., 25., 10.), _widget->getViewportRect());

    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
    CurveNetDescription description;
    description.name = "driver";
    description.startFrame = 1.;
    description.samples.assign(25, 300.);
    description.samples.front() = -600.;
    description.samples[19] = 600.;
    std::string error;
    ASSERT_TRUE(set->addCurve(std::move(description), &error));
    ASSERT_TRUE(_knob->setValueOverride(0, std::make_shared<const SampledOverride>(set)));

    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(1., -600., 25., 600.), _widget->getViewportRect());
    _widget->frameAll();
    expectFramed(RectD(1., -600., 25., 600.), _widget->getViewportRect());

    ASSERT_TRUE(_knob->setValueOverride(0, KnobValueOverridePtr()));
    curve->clearKeyFrames();
    curve->addKeyFrame(KeyFrame(12., 4., 0., 0., eKeyframeTypeLinear));
    _widget->centerOn({ knobCurve }, false);
    expectFramed(RectD(11.5, 3.5, 12.5, 4.5), _widget->getViewportRect());
}

TEST_F(ReadOnlyCurveGui, DrivenCurveJoinsItsKeysWithItsOwnValues)
{
    CurveGuiPtr knobCurve = addKnobCurve();
    ASSERT_TRUE(knobCurve != nullptr);
    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
    CurveNetDescription description;
    description.name = "driver";
    description.startFrame = 4.;
    description.samples = { -600., 0., 600., 0., -300. };
    std::string error;
    ASSERT_TRUE(set->addCurve(std::move(description), &error));
    ASSERT_TRUE(_knob->setValueOverride(0, std::make_shared<const SampledOverride>(set)));

    EXPECT_FALSE(knobCurve->isEditable());
    EXPECT_TRUE(knobCurve->isKeysDimmed());
    EXPECT_DOUBLE_EQ(600., knobCurve->evaluate(false, 6.));
    EXPECT_DOUBLE_EQ(3., knobCurve->evaluateOwn(false, 6.));
    EXPECT_DOUBLE_EQ(3., knobCurve->evaluateOwn(true, 6.));
    EXPECT_DOUBLE_EQ(-300., knobCurve->evaluate(false, 8.));
    EXPECT_DOUBLE_EQ(4., knobCurve->evaluateOwn(false, 8.));

    ASSERT_TRUE(_knob->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_TRUE(knobCurve->isEditable());
    EXPECT_FALSE(knobCurve->isKeysDimmed());
    EXPECT_DOUBLE_EQ(3., knobCurve->evaluate(false, 6.));
    EXPECT_DOUBLE_EQ(3., knobCurve->evaluateOwn(false, 6.));
}

TEST_F(ReadOnlyCurveGui, MixedSelectionMovesOnlyEditableKeys)
{
    SampledPlotPtr plot = addPlot(0., { 0., 1., 2., 3. }, true);
    CurveGuiPtr knobCurve = addKnobCurve();
    ASSERT_TRUE(knobCurve != nullptr);
    _widget->centerOn(-1., 21., -1., 6.);

    CurveWidgetTestAccess::selectAllWithBox(*_widget);
    ASSERT_EQ(1u, selectedCurvesCount());
    EXPECT_TRUE(CurveWidgetTestAccess::selectedKeys(*_widget).begin()->first == knobCurve);
    EXPECT_EQ(3u, CurveWidgetTestAccess::selectedKeys(*_widget).begin()->second.size());

    _widget->selectAllKeyFrames();
    ASSERT_EQ(1u, selectedCurvesCount());
    EXPECT_TRUE(_widget->isSelectedKey(knobCurve, 10.));
    EXPECT_FALSE(_widget->isSelectedKey(plot, 1.));

    // A command given both, as if the plot's keys had been selected, still moves the knob's only.
    const KeyPtr plotKey = keyOf(plot, 1.);
    ASSERT_TRUE(plotKey != nullptr);
    std::map<CurveGuiPtr, std::vector<MoveKeysCommand::KeyToMove>> toMove;
    toMove[plot].push_back(MoveKeysCommand::KeyToMove { plotKey, false, false });
    const std::list<KeyPtr> knobKeys = CurveWidgetTestAccess::selectedKeys(*_widget).begin()->second;
    for (std::list<KeyPtr>::const_reverse_iterator it = knobKeys.rbegin(); it != knobKeys.rend(); ++it) {
        toMove[knobCurve].push_back(MoveKeysCommand::KeyToMove { *it, true, true });
    }

    QUndoStack undoStack;
    undoStack.push(new MoveKeysCommand(_widget, toMove, 3., 2., true));
    EXPECT_EQ(3u, knobCurve->getKeyFrames().size());
    EXPECT_TRUE(hasKey(knobCurve, 3., 2.));
    EXPECT_TRUE(hasKey(knobCurve, 13., 7.));
    EXPECT_TRUE(hasKey(knobCurve, 23., 3.));
    EXPECT_EQ(1., plotKey->key.getTime());
    EXPECT_EQ(1., plotKey->key.getValue());
    EXPECT_EQ(1u, selectedCurvesCount());

    undoStack.undo();
    EXPECT_EQ(3u, knobCurve->getKeyFrames().size());
    EXPECT_TRUE(hasKey(knobCurve, 0., 0.));
    EXPECT_TRUE(hasKey(knobCurve, 10., 5.));
    EXPECT_TRUE(hasKey(knobCurve, 20., 1.));
    EXPECT_EQ(1., plotKey->key.getTime());
}
