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
#include <chrono>
#include <iostream>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoPaintInteract.h"

NATRON_NAMESPACE_USING

namespace {

// One screen pixel is one canonical unit. Draws are recorded, not rendered.
class RecordingViewport
    : public OverlaySupport {
public:
    std::vector<const OverlayDrawList*> drawn;

    virtual void swapOpenGLBuffers() OVERRIDE FINAL { }

    virtual void redraw() OVERRIDE FINAL { }

    virtual void getViewportSize(double& width, double& height) const OVERRIDE FINAL
    {
        width = 1000.;
        height = 1000.;
    }

    virtual void getPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = 1.;
        yScale = 1.;
    }

#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE FINAL { return 1.; }
#endif

    virtual void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE FINAL
    {
        r = g = b = 0.;
    }

    virtual void saveOpenGLContext() OVERRIDE FINAL { }

    virtual void restoreOpenGLContext() OVERRIDE FINAL { }

    virtual RectD getViewportRect() const OVERRIDE FINAL { return RectD(0., 0., 1000., 1000.); }

    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL
    {
        x = y = 0.;
    }

    virtual void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void drawOverlayDrawList(const OverlayDrawList& list, const OverlayDrawState& /*state*/) OVERRIDE FINAL { drawn.push_back(&list); }

    virtual int getWidgetFontHeight() const OVERRIDE FINAL { return 10; }

    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL { return (int)string.size() * 6; }
};

} // namespace

// The GUI bench's overlay_warp case without a warp: 500 feathered shapes, every shape and every
// point selected, so each shape draws its own list.
class RotoOverlayDrawSpeedTest
    : public BaseTest {
protected:
    static constexpr int kShapes = 500;
    static constexpr int kColumns = 25;

    void SetUp() OVERRIDE
    {
        const std::chrono::steady_clock::time_point setupStart = std::chrono::steady_clock::now();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);

        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
        _effect = _node->getEffectInstance();
        RotoPaint* roto = dynamic_cast<RotoPaint*>(_effect.get());
        ASSERT_NE(roto, nullptr);
        _ui = roto->getInteract();
        ASSERT_NE(_ui, nullptr);
        _context = _node->getRotoContext();
        ASSERT_NE(_context, nullptr);
        _time = _context->getTimelineCurrentTime();
        buildShapes();
        if (HasFatalFailure()) {
            return;
        }

        // As the interact's select-all does: every shape, then every point of the selected shapes.
        _context->clearSelection(RotoItem::eSelectionReasonOther);
        _ui->selectedItems.clear();
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            _context->select(_shapes[i], RotoItem::eSelectionReasonOverlayInteract);
            _ui->selectedItems.push_back(_shapes[i]);
        }
        _ui->selectedCps.clear();
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            const std::list<BezierCPPtr>& cps = _shapes[i]->getControlPoints();
            const std::list<BezierCPPtr>& fps = _shapes[i]->getFeatherPoints();
            ASSERT_EQ(cps.size(), fps.size());
            std::list<BezierCPPtr>::const_iterator cp = cps.begin();
            for (std::list<BezierCPPtr>::const_iterator fp = fps.begin(); fp != fps.end(); ++fp, ++cp) {
                _ui->selectedCps.push_back(std::make_pair(*cp, *fp));
            }
        }
        _ui->computeSelectedCpsBBOX();
        ASSERT_EQ((std::size_t)kShapes, _ui->selectedItems.size());
        ASSERT_EQ((std::size_t)kShapes * 4, _ui->selectedCps.size());
        _effect->setCurrentViewportForOverlays_public(&_viewport);
        std::cout << "RotoOverlayDrawSpeedTest setup: " << kShapes << " shapes in "
                  << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - setupStart).count()
                  << " ms" << std::endl;
    }

    // One render tree refresh for the whole grid instead of one per shape.
    void buildShapes()
    {
        RotoTreeRefreshScope batch(_context);
        const double size = 30.;
        const double feather = 3.;
        for (int i = 0; i < kShapes; ++i) {
            const double x = 5. + 40. * (i % kColumns);
            const double y = 995. - 40. * (i / kColumns);
            BezierPtr shape = _context->makeSquare(x, y, size, _time);
            ASSERT_NE(shape, nullptr);
            // Corners in makeSquare's order: top left, top right, bottom right, bottom left.
            shape->moveFeatherByIndex(0, _time, -feather, feather);
            shape->moveFeatherByIndex(1, _time, feather, feather);
            shape->moveFeatherByIndex(2, _time, feather, -feather);
            shape->moveFeatherByIndex(3, _time, -feather, -feather);
            _shapes.push_back(shape);
        }
    }

    void TearDown() OVERRIDE
    {
        if (_effect) {
            _effect->setCurrentViewportForOverlays_public(NULL);
        }
        _ui.reset();
        _shapes.clear();
        _context.reset();
        _effect.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Wall time of one redraw of the curves, in ms, followed by the tools as the host draws them,
    // whose wall time goes to toolsMs.
    double timedRedraw(double* toolsMs = nullptr)
    {
        _viewport.drawn.clear();
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        _ui->drawCurvesOverlay(_time);
        const std::chrono::steady_clock::time_point curvesEnd = std::chrono::steady_clock::now();
        const std::size_t curvesLists = _viewport.drawn.size();
        _ui->drawOverlay(_time);
        if (toolsMs) {
            *toolsMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - curvesEnd).count();
        }
        _viewport.drawn.resize(curvesLists);

        return std::chrono::duration<double, std::milli>(curvesEnd - start).count();
    }

    NodePtr _node;
    EffectInstancePtr _effect;
    RotoContextPtr _context;
    RotoPaintInteractPtr _ui;
    std::vector<BezierPtr> _shapes;
    RecordingViewport _viewport;
    double _time = 0.;
};

// The bound is 3x the median measured on the CI runner (2.34 ms), rounded up to whole ms: it catches
// a return of the per-shape costs. The first redraw is printed, not bounded.
TEST_F(RotoOverlayDrawSpeedTest, UnchangedRedrawOf500SelectedShapes)
{
    const unsigned long long beforeFirst = _ui->curvesOverlayRebuildCount();
    const double firstMs = timedRedraw();
    EXPECT_LT(beforeFirst, _ui->curvesOverlayRebuildCount());
    EXPECT_LE((std::size_t)kShapes, _viewport.drawn.size());

    const unsigned long long built = _ui->curvesOverlayRebuildCount();
    const unsigned long long boxComputes = _ui->selectedCpsBoxComputeCount();
    std::vector<double> unchanged;
    std::vector<double> unchangedTools;
    for (int i = 0; i < 20; ++i) {
        double toolsMs = 0.;
        unchanged.push_back(timedRedraw(&toolsMs));
        unchangedTools.push_back(toolsMs);
        EXPECT_EQ(built, _ui->curvesOverlayRebuildCount()) << i;
        EXPECT_EQ(boxComputes, _ui->selectedCpsBoxComputeCount()) << i;
    }
    std::sort(unchanged.begin(), unchanged.end());
    std::sort(unchangedTools.begin(), unchangedTools.end());
    const double medianMs = 0.5 * (unchanged[9] + unchanged[10]);
    const double toolsMedianMs = 0.5 * (unchangedTools[9] + unchangedTools[10]);

    std::cout << "RotoOverlayDrawSpeed: shapes " << kShapes << ", lists " << _viewport.drawn.size()
              << ", first redraw " << firstMs << " ms, unchanged redraw median " << medianMs
              << " ms (min " << unchanged.front() << ", max " << unchanged.back() << "), unchanged tools median "
              << toolsMedianMs << " ms" << std::endl;
#ifdef NDEBUG
    const double boundMs = 8.;
#else
    // Looser bound for unoptimised builds with asserts.
    const double boundMs = 20.;
#endif
    EXPECT_LE(medianMs, boundMs);
}
