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
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Global/GLIncludes.h" // must precede qopengl.h

#include <QOffscreenSurface>
#include <QOpenGLContext>

#include "Engine/AppManager.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlaySupport.h"
#include "Engine/RectD.h"
#include "Gui/NodeOverlayRenderer.h"

NATRON_NAMESPACE_USING

namespace {

bool
skipWithoutGL(const char* reason)
{
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << reason << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] NodeOverlayRenderer: " << reason
              << "; run with DISPLAY set to an X server with GLX" << std::endl;

    return true;
}

class ScaledViewport
    : public OverlaySupport {
public:
    double scaleX = 1.;
    double scaleY = 1.;

    virtual void swapOpenGLBuffers() OVERRIDE FINAL { }

    virtual void redraw() OVERRIDE FINAL { }

    virtual void getViewportSize(double& width, double& height) const OVERRIDE FINAL
    {
        width = 256.;
        height = 256.;
    }

    virtual void getPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = scaleX;
        yScale = scaleY;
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

    virtual RectD getViewportRect() const OVERRIDE FINAL { return RectD(0., 0., 256., 256.); }

    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL
    {
        x = y = 0.;
    }

    virtual void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual int getWidgetFontHeight() const OVERRIDE FINAL { return 10; }

    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL { return (int)string.size() * 6; }
};

// A closed polyline of n points on a circle, finer than a pixel per segment as a roto curve is.
std::vector<OverlayDrawList::Point>
circle(double cx,
       double cy,
       double radius,
       int n)
{
    std::vector<OverlayDrawList::Point> points;
    for (int i = 0; i < n; ++i) {
        const double a = 2. * 3.14159265358979323846 * i / n;
        points.push_back(OverlayDrawList::Point { cx + radius * std::cos(a), cy + radius * std::sin(a) });
    }

    return points;
}

// The list drawn as the renderer drew it before it joined segments into strips: every primitive's
// segments as independent GL_LINES from client arrays, shadow pass then colour pass.
void
drawAsIndependentLines(const OverlayDrawList& list,
                       double pixelScaleX,
                       double pixelScaleY,
                       double viewportW,
                       double viewportH)
{
    GLdouble projection[16];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    const double shadowX = 2. / (projection[0] * viewportW);
    const double shadowY = 2. / (projection[5] * viewportH);

    glPushAttrib(GL_ENABLE_BIT | GL_LINE_BIT | GL_POINT_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT | GL_HINT_BIT);
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
    glDisable(GL_LINE_STIPPLE);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);

    std::vector<OverlayDrawList::Point> segments, filled;
    std::vector<float> positions, colors;
    for (int pass = 0; pass < 2; ++pass) {
        const bool shadowPass = (pass == 0);
        glMatrixMode(GL_PROJECTION);
        if (shadowPass) {
            glTranslated(shadowX, -shadowY, 0);
        } else {
            glTranslated(-shadowX, shadowY, 0);
        }
        glMatrixMode(GL_MODELVIEW);
        for (std::size_t index : list.drawOrder()) {
            const OverlayDrawList::Primitive& p = list.primitives()[index];
            if (shadowPass && !p.shadow) {
                continue;
            }
            segments.clear();
            filled.clear();
            OverlayDrawList::expandGeometry(p, list, pixelScaleX, pixelScaleY, &segments, &filled);
            if (segments.empty()) {
                continue;
            }
            positions.clear();
            colors.clear();
            for (const OverlayDrawList::Point& v : segments) {
                positions.push_back((float)v.x);
                positions.push_back((float)v.y);
                colors.push_back(shadowPass ? 0.f : p.color.r);
                colors.push_back(shadowPass ? 0.f : p.color.g);
                colors.push_back(shadowPass ? 0.f : p.color.b);
                colors.push_back(p.color.a);
            }
            if (p.smooth) {
                glEnable(GL_LINE_SMOOTH);
            } else {
                glDisable(GL_LINE_SMOOTH);
            }
            glLineWidth(p.width);
            glVertexPointer(2, GL_FLOAT, 0, positions.data());
            glColorPointer(4, GL_FLOAT, 0, colors.data());
            glDrawArrays(GL_LINES, 0, (GLsizei)(positions.size() / 2));
        }
    }

    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopClientAttrib();
    glPopAttrib();
}

// An RGBA8 framebuffer the size of the test viewport, bound while it lives.
class Framebuffer {
public:
    Framebuffer()
    {
        glGenFramebuffers(1, &_framebuffer);
        glGenRenderbuffers(1, &_colour);
        glBindRenderbuffer(GL_RENDERBUFFER, _colour);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 256, 256);
        glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, _colour);
        _complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }

    ~Framebuffer()
    {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteRenderbuffers(1, &_colour);
        glDeleteFramebuffers(1, &_framebuffer);
    }

    bool complete() const
    {
        return _complete;
    }

    static void clear()
    {
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    static std::vector<std::uint8_t> read()
    {
        glFinish();
        std::vector<std::uint8_t> rgba(256 * 256 * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        return rgba;
    }

private:
    GLuint _framebuffer = 0;
    GLuint _colour = 0;
    bool _complete = false;
};

std::size_t
differingPixels(const std::vector<std::uint8_t>& a,
                const std::vector<std::uint8_t>& b)
{
    std::size_t differing = 0;
    for (std::size_t i = 0; (i + 3 < a.size()) && (i + 3 < b.size()); i += 4) {
        if (std::memcmp(&a[i], &b[i], 4) != 0) {
            ++differing;
        }
    }

    return differing;
}

std::size_t
litPixels(const std::vector<std::uint8_t>& rgba)
{
    std::size_t lit = 0;
    for (std::size_t i = 3; i < rgba.size(); i += 4) {
        if (rgba[i] != 0) {
            ++lit;
        }
    }

    return lit;
}

class NodeOverlayRendererTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (!appPTR->isOpenGLLoaded()) {
            _skip = skipWithoutGL("Natron did not load OpenGL");

            return;
        }
        _context.reset(new QOpenGLContext);
        if (!_context->create()) {
            _skip = skipWithoutGL("Qt could not create an OpenGL context");

            return;
        }
        _surface.reset(new QOffscreenSurface);
        _surface->setFormat(_context->format());
        _surface->create();
        if (!_surface->isValid() || !_context->makeCurrent(_surface.get())) {
            _skip = skipWithoutGL("Qt could not make its OpenGL context current");

            return;
        }
        glViewport(0, 0, 256, 256);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0., 256., 0., 256., -1., 1.);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
    }

    void TearDown() override
    {
        if (_context && (QOpenGLContext::currentContext() == _context.get())) {
            _renderer.releaseGLResources();
            _context->doneCurrent();
        }
        _context.reset();
        _surface.reset();
    }

    unsigned long long drawAt(const OverlayDrawList& list,
                              double scaleX,
                              double scaleY)
    {
        _viewport.scaleX = scaleX;
        _viewport.scaleY = scaleY;
        _renderer.draw(list, OverlayDrawState(), &_viewport);

        return _renderer.uploadCount();
    }

    bool _skip = false;
    std::unique_ptr<QOpenGLContext> _context;
    std::unique_ptr<QOffscreenSurface> _surface;
    ScaledViewport _viewport;
    NodeOverlayRenderer _renderer;
};

} // namespace

// 1.0, 1.03 and 1.05 are all within an eighth of an octave of each other, so a coarser zoom key
// would have treated them as one zoom.
TEST_F(NodeOverlayRendererTest, PixelSizedListIsRetessellatedOnAnyScaleChange)
{
    if (_skip) {
        return;
    }
    OverlayDrawList list;
    list.addAnchoredShape(128., 128., OverlayDrawList::AnchoredShape::cross(6.));
    ASSERT_TRUE(OverlayDrawList::dependsOnPixelScale(list.primitives().front()));

    const unsigned long long first = drawAt(list, 1., 1.);
    EXPECT_EQ(1u, first);
    EXPECT_EQ(first, drawAt(list, 1., 1.)) << "redrawing at the same scale uploads again";

    const unsigned long long zoomedX = drawAt(list, 1.03, 1.);
    EXPECT_EQ(first + 1, zoomedX) << "a small horizontal zoom change keeps the old cross size";

    const unsigned long long zoomedBoth = drawAt(list, 1.05, 1.05);
    EXPECT_EQ(zoomedX + 1, zoomedBoth) << "a small zoom change keeps the old cross size";
    EXPECT_EQ(zoomedBoth, drawAt(list, 1.05, 1.05)) << "redrawing at the same scale uploads again";
}

TEST_F(NodeOverlayRendererTest, ListWithoutPixelSizedGeometryKeepsItsBufferAcrossZoom)
{
    if (_skip) {
        return;
    }
    OverlayDrawList list;
    list.addPolyline({ OverlayDrawList::Point { 10., 10. }, OverlayDrawList::Point { 200., 40. }, OverlayDrawList::Point { 120., 220. } }, true);
    list.addPoint(64., 64.);
    for (const OverlayDrawList::Primitive& p : list.primitives()) {
        ASSERT_FALSE(OverlayDrawList::dependsOnPixelScale(p));
    }

    const unsigned long long first = drawAt(list, 1., 1.);
    EXPECT_EQ(1u, first);
    EXPECT_EQ(first, drawAt(list, 1.05, 1.05)) << "a small zoom change uploads a list with no pixel-sized geometry";
    EXPECT_EQ(first, drawAt(list, 4., 4.)) << "a large zoom change uploads a list with no pixel-sized geometry";
}

TEST_F(NodeOverlayRendererTest, CountsVerticesAndDrawCallsOfAKnownList)
{
    if (_skip) {
        return;
    }
    OverlayDrawList list;
    list.addPoint(40., 40.);
    list.addPoint(80., 40.);
    list.addPoint(120., 40.);

    EXPECT_EQ(0u, _renderer.drawnVertices());
    EXPECT_EQ(0u, _renderer.drawCalls());
    drawAt(list, 1., 1.);
    // The three points share one batch, drawn once as the shadow and once in colour.
    EXPECT_EQ(6u, _renderer.drawnVertices());
    EXPECT_EQ(2u, _renderer.drawCalls());
    drawAt(list, 1., 1.);
    EXPECT_EQ(12u, _renderer.drawnVertices());
    EXPECT_EQ(4u, _renderer.drawCalls());
}

// A solid polyline is one strip of its points plus the closing one, not two vertices a segment, and
// neighbouring polylines drawn alike share one call.
TEST_F(NodeOverlayRendererTest, PolylinesAreDrawnAsStripsInOneCall)
{
    if (_skip) {
        return;
    }
    OverlayDrawList list;
    list.addPolyline(circle(80., 128., 40., 100), true);
    list.addPolyline(circle(176., 128., 40., 100), true);

    drawAt(list, 1., 1.);
    EXPECT_EQ(2u * (101u + 101u), _renderer.drawnVertices());
    EXPECT_EQ(2u, _renderer.drawCalls());
}

TEST_F(NodeOverlayRendererTest, LineStripsDrawTheSamePixelsAsIndependentLines)
{
    if (_skip) {
        return;
    }
    Framebuffer framebuffer;
    ASSERT_TRUE(framebuffer.complete());

    OverlayDrawList list;
    list.addPolyline(circle(70., 70., 50.3, 2376), true, OverlayColor::fromRGBA(0.8f, 0.3f, 0.3f, 1.f));
    OverlayDrawList::PrimitiveRef dashed = list.addPolyline(circle(70.4, 70.2, 50.3, 2376), true, OverlayColor::fromRGBA(0.3f, 0.8f, 0.3f, 1.f));
    dashed->dashOn = 2.;
    dashed->dashOff = 2.;
    dashed->shadow = false;
    list.addPolyline({ OverlayDrawList::Point { 140.25, 20.5 }, OverlayDrawList::Point { 230.75, 60.25 }, OverlayDrawList::Point { 160.5, 120.75 } }, false, OverlayColor::fromRGBA(0.9f, 0.9f, 0.2f, 0.7f), 3.f);
    OverlayDrawList::PrimitiveRef aliased = list.addPolyline(circle(190., 190., 35.7, 400), true, OverlayColor::fromRGBA(0.2f, 0.6f, 1.f, 1.f), 1.f);
    aliased->smooth = false;
    list.addLines({ OverlayDrawList::Point { 20., 200. }, OverlayDrawList::Point { 120., 240. }, OverlayDrawList::Point { 120., 240. }, OverlayDrawList::Point { 30., 150. } }, OverlayColor::fromRGBA(1.f, 1.f, 1.f, 0.5f));
    list.addAnchoredShape(200., 60., OverlayDrawList::AnchoredShape::circle(9.), OverlayColor::fromRGBA(1.f, 0.5f, 0.f, 1.f));

    Framebuffer::clear();
    drawAsIndependentLines(list, 1., 1., 256., 256.);
    const std::vector<std::uint8_t> expected = Framebuffer::read();

    Framebuffer::clear();
    drawAt(list, 1., 1.);
    const std::vector<std::uint8_t> drawn = Framebuffer::read();

    EXPECT_GT(litPixels(expected), 1000u) << "the reference drew too little to compare";
    EXPECT_EQ(0u, differingPixels(expected, drawn));
}

TEST_F(NodeOverlayRendererTest, ListsDrawnInOnePassShareOneStateSetup)
{
    if (_skip) {
        return;
    }
    const int listCount = 500;
    std::vector<std::unique_ptr<OverlayDrawList>> lists;
    std::vector<std::unique_ptr<NodeOverlayRenderer>> renderers;
    for (int i = 0; i < listCount; ++i) {
        lists.emplace_back(new OverlayDrawList);
        const double x = 8. + (i % 25) * 10.;
        const double y = 8. + (i / 25) * 12.;
        lists.back()->addPolyline({ OverlayDrawList::Point { x, y }, OverlayDrawList::Point { x + 6., y + 2. }, OverlayDrawList::Point { x + 3., y + 8. } }, true);
        lists.back()->addPoint(x, y);
        renderers.emplace_back(new NodeOverlayRenderer);
    }

    const unsigned long long beforePass = NodeOverlayRenderer::stateSetups();
    NodeOverlayRenderer::PassState pass;
    NodeOverlayRenderer::beginPass(&pass, &_viewport);
    for (int i = 0; i < listCount; ++i) {
        renderers[i]->draw(*lists[i], OverlayDrawState(), &_viewport, &pass);
    }
    NodeOverlayRenderer::endPass(&pass);
    EXPECT_EQ(beforePass + 1, NodeOverlayRenderer::stateSetups());

    const unsigned long long beforeLists = NodeOverlayRenderer::stateSetups();
    for (int i = 0; i < listCount; ++i) {
        renderers[i]->draw(*lists[i], OverlayDrawState(), &_viewport);
    }
    EXPECT_EQ(beforeLists + listCount, NodeOverlayRenderer::stateSetups());

    for (const std::unique_ptr<NodeOverlayRenderer>& renderer : renderers) {
        renderer->releaseGLResources();
    }
}

// Lists drawn in a pass inherit the smoothing, widths and arrays the list before left set, which
// must not show in the pixels.
TEST_F(NodeOverlayRendererTest, ListsDrawTheSamePixelsInOnePassAsAlone)
{
    if (_skip) {
        return;
    }
    Framebuffer framebuffer;
    ASSERT_TRUE(framebuffer.complete());

    OverlayDrawList wide;
    wide.addPolyline(circle(110., 120., 60.3, 600), true, OverlayColor::fromRGBA(0.8f, 0.3f, 0.3f, 1.f), 4.f);
    wide.addPoint(110., 120., OverlayColor::fromRGBA(1.f, 1.f, 0.f, 1.f), 9.f)->smooth = true;

    OverlayDrawList aliased;
    OverlayDrawList::PrimitiveRef aliasedLine = aliased.addPolyline(circle(140., 130., 50.7, 300), true, OverlayColor::fromRGBA(0.2f, 0.6f, 1.f, 0.8f), 1.f);
    aliasedLine->smooth = false;
    OverlayDrawList::PrimitiveRef squarePoint = aliased.addPoint(140., 130., OverlayColor::fromRGBA(0.f, 1.f, 1.f, 1.f), 5.f);
    squarePoint->smooth = false;
    aliased.addPolygon({ OverlayDrawList::Point { 120., 100. }, OverlayDrawList::Point { 170., 110. }, OverlayDrawList::Point { 150., 160. } }, OverlayColor::fromRGBA(0.3f, 0.9f, 0.3f, 0.5f));

    OverlayDrawList thin;
    thin.addPolyline({ OverlayDrawList::Point { 30.25, 40.5 }, OverlayDrawList::Point { 220.75, 200.25 }, OverlayDrawList::Point { 60.5, 230.75 } }, false, OverlayColor::fromRGBA(0.9f, 0.9f, 0.9f, 0.7f), 2.f);
    thin.addLines({ OverlayDrawList::Point { 20., 200. }, OverlayDrawList::Point { 200., 20. } }, OverlayColor::fromRGBA(1.f, 0.5f, 0.f, 1.f), 1.f);

    const OverlayDrawList* lists[] = { &wide, &aliased, &thin };
    NodeOverlayRenderer renderers[3];

    Framebuffer::clear();
    for (int i = 0; i < 3; ++i) {
        renderers[i].draw(*lists[i], OverlayDrawState(), &_viewport);
    }
    const std::vector<std::uint8_t> alone = Framebuffer::read();

    Framebuffer::clear();
    NodeOverlayRenderer::PassState pass;
    NodeOverlayRenderer::beginPass(&pass, &_viewport);
    for (int i = 0; i < 3; ++i) {
        renderers[i].draw(*lists[i], OverlayDrawState(), &_viewport, &pass);
    }
    NodeOverlayRenderer::endPass(&pass);
    const std::vector<std::uint8_t> inPass = Framebuffer::read();

    EXPECT_GT(litPixels(alone), 1000u) << "the lists drew too little to compare";
    EXPECT_EQ(0u, differingPixels(alone, inPass));
    EXPECT_TRUE(alone == inPass);

    for (NodeOverlayRenderer& renderer : renderers) {
        renderer.releaseGLResources();
    }
}

TEST(DrawListBatchGate, NestedPairWhileCollectingOpensNothing)
{
    DrawListBatchGate gate;
    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.passOpen());
    EXPECT_FALSE(gate.end());
    EXPECT_FALSE(gate.end());
    EXPECT_EQ(0, gate.depth());
    EXPECT_FALSE(gate.passOpen());
}

TEST(DrawListBatchGate, NestedPairOutsideCollectingOpensAndClosesOnce)
{
    DrawListBatchGate gate;
    EXPECT_TRUE(gate.begin(false));
    EXPECT_FALSE(gate.begin(false));
    EXPECT_TRUE(gate.passOpen());
    EXPECT_EQ(2, gate.depth());
    EXPECT_FALSE(gate.end());
    EXPECT_TRUE(gate.passOpen());
    EXPECT_TRUE(gate.end());
    EXPECT_EQ(0, gate.depth());
    EXPECT_FALSE(gate.passOpen());
    EXPECT_FALSE(gate.end());
    EXPECT_EQ(0, gate.depth());
}

TEST(DrawListBatchGate, PassOpenedBeforeCollectionIsClosedDuringIt)
{
    DrawListBatchGate gate;
    EXPECT_TRUE(gate.begin(false));
    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.end());
    EXPECT_TRUE(gate.passOpen());
    EXPECT_TRUE(gate.end());
    EXPECT_FALSE(gate.passOpen());
}

TEST(DrawListBatchGate, BatchBegunWhileCollectingStaysClosedAfterIt)
{
    DrawListBatchGate gate;
    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.begin(false));
    EXPECT_FALSE(gate.passOpen());
    EXPECT_FALSE(gate.end());
    EXPECT_FALSE(gate.end());
    EXPECT_EQ(0, gate.depth());

    EXPECT_TRUE(gate.begin(false));
    EXPECT_TRUE(gate.end());
}

TEST(DrawListBatchGate, CloseAllClosesOnlyAnOpenedPass)
{
    DrawListBatchGate gate;
    EXPECT_FALSE(gate.closeAll());

    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.begin(true));
    EXPECT_FALSE(gate.closeAll());
    EXPECT_EQ(0, gate.depth());

    EXPECT_TRUE(gate.begin(false));
    EXPECT_FALSE(gate.begin(false));
    EXPECT_TRUE(gate.closeAll());
    EXPECT_EQ(0, gate.depth());
    EXPECT_FALSE(gate.passOpen());
    EXPECT_FALSE(gate.end());
    EXPECT_FALSE(gate.closeAll());
}
