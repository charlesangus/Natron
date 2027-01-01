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

#include "ViewerGL.h"
#include "ViewerGLPrivate.h"

#include <algorithm> // min, max
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring> // for std::memcpy, std::memset, std::strcmp, std::strchr
#include <iterator>
#include <limits>
#include <stdexcept>

#include "Global/GLIncludes.h" //!<must be included before QGlWidget because of gl.h and glew.h

#include <QApplication> // qApp
#include <QMenu>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QWindow>
#include <QtConcurrentRun>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QKeyEvent>
#include <QMouseEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QTreeWidget>
#include <QTabBar>

#include <QOpenGLShaderProgram>

#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Lut.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGuiI.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Color/ColorWarp/ColorWarp.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/OfxOverlayInteract.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RotoLatencyProbe.h"
#include "Engine/Settings.h"
#include "Engine/Texture.h"
#include "Engine/Timer.h" // for gettimeofday
#include "Engine/Transform.h"
#include "Engine/Utils.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h" // kShortcutGroupViewer ...
#include "Gui/ColorSpaceView.h"
#include "Gui/CurveWidget.h"
#include "Gui/FloatPaneTrace.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // isMouseShortcut
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h" // buttonDownIsLeft...
#include "Gui/Histogram.h"
#include "Gui/InfoViewerWidget.h"
#include "Gui/KnobGuiParametric.h"
#include "Gui/Menu.h"
#include "Gui/MonitorProfileManager.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/Shaders.h"
#include "Gui/StaleCueLook.h"
#include "Gui/TabWidget.h"
#include "Gui/ViewerTab.h"
#include "Gui/ViewerZoomLadder.h"

#include <QOpenGLContext>
#include <QRegularExpression>


#define USER_ROI_BORDER_TICK_SIZE 15.f
#define USER_ROI_CROSS_RADIUS 15.f
#define USER_ROI_SELECTION_POINT_SIZE 8.f
#define USER_ROI_CLICK_TOLERANCE 8.f

#define PERSISTENT_MESSAGE_LEFT_OFFSET_PIXELS 20
#define PERSISTENT_MESSAGE_LINE_SPACING_PIXELS 10

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif
#ifndef M_PI_2
#define M_PI_2      1.57079632679489661923132169163975144   /* pi/2           */
#endif
#ifndef M_PI_4
#define M_PI_4      0.785398163397448309615660845819875721  /* pi/4           */
#endif

#ifndef M_LN2
#define M_LN2       0.693147180559945309417232121458176568  /* loge(2)        */
#endif


/*This class is the the core of the viewer : what displays images, overlays, etc...
   Everything related to OpenGL will (almost always) be in this class */

NATRON_NAMESPACE_ENTER

// The colour space inset: 40% of the viewer's width within [240, 640] logical pixels, 4:3 unless
// that is taller than 60% of the viewer, inset from the corner by a margin.
static QRect
colorSpaceInsetRect(int viewerWidth,
                    int viewerHeight,
                    ColorWarpViewCornerEnum corner)
{
    const int margin = 10;
    const int width = std::max(1, std::min(viewerWidth - 2 * margin, std::clamp((int)std::lround(viewerWidth * 0.4), 240, 640)));
    const int height = std::max(1, std::min((int)std::lround(width * 0.75), (int)std::lround(viewerHeight * 0.6)));
    const bool left = (corner == eColorWarpViewCornerTopLeft) || (corner == eColorWarpViewCornerBottomLeft);
    const bool top = (corner == eColorWarpViewCornerTopLeft) || (corner == eColorWarpViewCornerTopRight);

    return QRect(left ? margin : (viewerWidth - margin - width), top ? margin : (viewerHeight - margin - height), width, height);
}

static bool
resolvePickOutput(const Gui* gui,
                  bool alternate)
{
    const bool knobPicking = gui->hasPickers();

    return alternate ? knobPicking : !knobPicking;
}

ViewerGL::ViewerGL(ViewerTab* parent,
                   const QOpenGLWidget* shareWidget)
    : QOpenGLWidget(parent)
    , _imp()
{
    // Made in the body so that _imp reads null, not uninitialized, while the Implementation
    // constructor's widgets parented to this send it events.
    _imp.reset(new Implementation(this, parent));
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    //setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);


    populateMenu();

    QObject::connect( appPTR, SIGNAL(checkerboardSettingsChanged()), this, SLOT(onCheckerboardSettingsChanged()) );
    QObject::connect(MonitorProfileManager::instance(), &MonitorProfileManager::monitorProfileChanged, this, [this](const QString& screenName) {
        if (screenName == _imp->monitorScreenName) {
            applyMonitorProfile();
        }
    });

#ifdef NATRON_HAVE_GPU
    _imp->handoff.reset(new ViewerHandoff(appPTR->getGpuContext()));
#endif
}

ViewerGL::~ViewerGL()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
#ifdef NATRON_HAVE_GPU
    QObject::disconnect(_imp->handoffContextConnection);
    if (_imp->handoff && context()) {
        makeCurrent();
    }
    _imp->handoff.reset();
#endif
}

QSize
ViewerGL::sizeHint() const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    return _imp->sizeH;
}

const QFont &
ViewerGL::textFont() const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    return *_imp->_textFont;
}

/**
 *@returns Returns true if the viewer is displaying something.
 **/
bool
ViewerGL::displayingImage() const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    return _imp->displayTextures[0].isVisible || _imp->displayTextures[1].isVisible;
}

void
ViewerGL::resizeGL(int w,
                   int h)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( (h == 0) || (w == 0) ) { // prevent division by 0
        return;
    }
    glCheckError();
    glViewport (0, 0, w, h);
    double zoomWidth = w;
    double zoomHeight = h;

    assert( zoomWidth == width() && zoomHeight == height() ); // if this crashes here, then the viewport size has to be stored to compute glShadow
    bool zoomSinceLastFit;
    double oldWidth, oldHeight;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        oldWidth = _imp->zoomCtx.screenWidth();
        oldHeight = _imp->zoomCtx.screenHeight();
        _imp->zoomCtx.setScreenSize(zoomWidth, zoomHeight, /*alignTop=*/ true, /*alignRight=*/ false);
        // An estimate for events before the next paint; paintGL replaces it with the viewport Qt set.
        _imp->zoomCtx.setDevicePixelGrid(static_cast<int>(w * devicePixelRatio()), static_cast<int>(h * devicePixelRatio()));
        zoomSinceLastFit = _imp->zoomOrPannedSinceLastFit;
    }
    glCheckError();
#ifdef NATRON_HAVE_GPU
    prepareHandoffAhead();
#endif
    cancelShaderLightsDrag();
    _imp->ms = eMouseStateUndefined;
    assert(_imp->viewerTab);
    ViewerInstance* viewer = _imp->viewerTab->getInternalNode();
    assert(viewer);

    bool isLoadingProject = _imp->viewerTab->getGui() &&
                            _imp->viewerTab->getGui()->getApp()->getProject()->isLoadingProject();

    if (!zoomSinceLastFit && !isLoadingProject) {
        fitImageToFormat();
    }
    if ( viewer->getUiContext() && !isLoadingProject  &&
         ( ( oldWidth != zoomWidth) || ( oldHeight != zoomHeight) ) ) {
        viewer->renderCurrentFrame(true);

        if ( !_imp->persistentMessages.empty() ) {
            updatePersistentMessage();
        } else {
            update();
        }
    }
}

/**
 * @brief Used to setup the blending mode to draw the first texture: the texture is
 * composited as premultiplied over whatever was drawn before it.
 **/
class BlendSetter
{
    bool didBlend;

public:
    BlendSetter(bool blend)
        : didBlend(blend)
    {
        if (didBlend) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
    }

    ~BlendSetter()
    {
        if (didBlend) {
            glDisable(GL_BLEND);
        }
    }
};

static void
fillStaleCueRect(double x0,
                 double y0,
                 double x1,
                 double y1)
{
    glVertex2d(x0, y0);
    glVertex2d(x1, y0);
    glVertex2d(x1, y1);
    glVertex2d(x0, y1);
}

static void
fillStaleCueFrame(double left,
                  double right,
                  double bottom,
                  double top,
                  double bx,
                  double by)
{
    glBegin(GL_QUADS);
    fillStaleCueRect(left, bottom, right, bottom + by);
    fillStaleCueRect(left, top - by, right, top);
    fillStaleCueRect(left, bottom + by, left + bx, top - by);
    fillStaleCueRect(right - bx, bottom + by, right, top - by);
    glEnd();
}

// Sizes are in screen pixels: pixel is one widget pixel in zoom coordinates, per axis, so the
// dot stays round whatever the pixel aspect ratio.
static void
drawStaleCue(StaleCueStyleEnum style,
             const QPointF& pixel,
             double left,
             double right,
             double bottom,
             double top)
{
    GLProtectAttrib a(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    const double px = pixel.x();
    const double py = pixel.y();
    switch (style) {
    case eStaleCueStyleSubtleOutline:
        glColor4d(StaleCueLook::kRed, StaleCueLook::kGreen, StaleCueLook::kBlue, StaleCueLook::kOutlineAlpha);
        fillStaleCueFrame(left, right, bottom, top, StaleCueLook::kOutlineWidth * px, StaleCueLook::kOutlineWidth * py);
        break;
    case eStaleCueStyleCornerDot: {
        const double radius = StaleCueLook::kDotRadius;
        const double inset = StaleCueLook::kDotInset;
        const double cx = right - (inset + radius) * px;
        const double cy = top - (inset + radius) * py;
        const int segments = 32;
        glColor4d(StaleCueLook::kRed, StaleCueLook::kGreen, StaleCueLook::kBlue, StaleCueLook::kDotAlpha);
        glBegin(GL_TRIANGLE_FAN);
        glVertex2d(cx, cy);
        for (int i = 0; i <= segments; ++i) {
            const double t = 2. * M_PI * i / segments;
            glVertex2d(cx + radius * px * std::cos(t), cy + radius * py * std::sin(t));
        }
        glEnd();
        break;
    }
    case eStaleCueStyleOff:
        break;
    }
}

void
ViewerGL::paintGL()
{
    NodeCreationStageLog::Scope creationStage("viewerPaint");
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // Qt swaps the buffers after paintGL returns: the span's end is the last host step of a frame.
    const utilityProfile::Span timed("viewer_paint");

    //if app is closing, just return
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }
    glCheckError();
    _imp->paintStartMs = OverlayDrawProbe::instance() ? OverlayDrawProbe::nowMs() : -1.;

#ifdef NATRON_HAVE_GPU
    if (_imp->handoff) {
        _imp->handoff->maintain();
        prepareHandoffAhead();
    }
#endif

    {
        double screenPixelRatio = getScreenPixelRatio();
        if (screenPixelRatio != _imp->_screenPixelRatio) {
            _imp->_screenPixelRatio = screenPixelRatio;
            _imp->_textFont.reset(new QFont(appFont, appFontSize * screenPixelRatio));
            if (!_imp->persistentMessages.empty()) {
                // The wrapped rows and the toggle's hit rect were measured with the old font. Rebuilt
                // after this paint, since the rebuild walks the node graph and schedules a repaint.
                QTimer::singleShot(0, this, [this]() { updatePersistentMessage(); });
            }
        }
    }
    assert(_imp->_textFont);

    GLint viewport[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_VIEWPORT, viewport);
    double zoomLeft, zoomRight, zoomBottom, zoomTop;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        assert(0 < _imp->zoomCtx.factor() && _imp->zoomCtx.factor() <= 1024);
        _imp->zoomCtx.setDevicePixelGrid(viewport[2], viewport[3]);
        zoomLeft = _imp->zoomCtx.left();
        zoomRight = _imp->zoomCtx.right();
        zoomBottom = _imp->zoomCtx.bottom();
        zoomTop = _imp->zoomCtx.top();
    }
    if ( (zoomLeft == zoomRight) || (zoomTop == zoomBottom) ) {
        clearColorBuffer( _imp->clearColor.redF(), _imp->clearColor.greenF(), _imp->clearColor.blueF(), _imp->clearColor.alphaF() );
        glCheckError();

        return;
    }

    {
        //GLProtectAttrib a(GL_TRANSFORM_BIT); // GL_MODELVIEW is active by default

        // Note: the OFX spec says that the GL_MODELVIEW should be the identity matrix
        // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#ImageEffectOverlays
        // However,
        // - Nuke uses a different matrix (RoD.width is the width of the RoD of the displayed image)
        // - Nuke transforms the interacts using the modelview if there are Transform nodes between the viewer and the interact.

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(zoomLeft, zoomRight, zoomBottom, zoomTop, -1, 1);
        _imp->glShadow.setX( (zoomRight - zoomLeft) / width() );
        _imp->glShadow.setY( (zoomTop - zoomBottom) / height() );
        //glScalef(RoD.width, RoD.width, 1.0); // for compatibility with Nuke
        //glTranslatef(1, 1, 0);     // for compatibility with Nuke
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        //glTranslatef(-1, -1, 0);        // for compatibility with Nuke
        //glScalef(1/RoD.width, 1./RoD.width, 1.0); // for compatibility with Nuke

        glCheckError();


        // don't even bind the shader on 8-bits gamma-compressed textures
        ViewerCompositingOperatorEnum compOperator = _imp->viewerTab->getCompositingOperator();

        ///Determine whether we need to draw each texture or not
        int activeInputs[2];
        ViewerInstance* internalViewer = _imp->viewerTab->getInternalNode();
        if (!internalViewer) {
            return;
        }
        internalViewer->getActiveInputs(activeInputs[0], activeInputs[1]);
        bool drawTexture[2];
        drawTexture[0] = _imp->displayTextures[0].isVisible;
        drawTexture[1] = _imp->displayTextures[1].isVisible && compOperator != eViewerCompositingOperatorNone;
        if ( (activeInputs[0] == activeInputs[1]) &&
             (compOperator != eViewerCompositingOperatorWipeMinus) &&
             (compOperator != eViewerCompositingOperatorStackMinus) ) {
            drawTexture[1] = false;
        }

        double wipeMix;
        {
            QMutexLocker l(&_imp->wipeControlsMutex);
            wipeMix = _imp->mixAmount;
        }
        GLuint savedTexture;
        bool stack = (compOperator == eViewerCompositingOperatorStackUnder ||
                      compOperator == eViewerCompositingOperatorStackOver ||
                      compOperator == eViewerCompositingOperatorStackMinus ||
                      compOperator == eViewerCompositingOperatorStackOnionSkin ||
                      false);

        glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&savedTexture);
        {
            GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT);

            clearColorBuffer( _imp->clearColor.redF(), _imp->clearColor.greenF(), _imp->clearColor.blueF(), _imp->clearColor.alphaF() );
            glCheckErrorIgnoreOSXBug();

            glEnable (GL_TEXTURE_2D);
            glColor4d(1., 1., 1., 1.);
            glBlendColor(1, 1, 1, wipeMix);

            bool checkerboard = _imp->viewerTab->isCheckerboardEnabled();
            if (checkerboard) {
                // draw checkerboard texture, but only on the left side if in wipe mode
                RectD canonicalFormat = _imp->displayTextures[0].format;
                if (compOperator == eViewerCompositingOperatorNone) {
                    _imp->drawCheckerboardTexture(canonicalFormat);
                } else if ( operatorIsWipe(compOperator) ) {
                    QPolygonF polygonPoints;
                    Implementation::WipePolygonEnum t = _imp->getWipePolygon(canonicalFormat,
                                                                             false,
                                                                             &polygonPoints);
                    if (t == Implementation::eWipePolygonFull) {
                        _imp->drawCheckerboardTexture(canonicalFormat);
                    } else if (t == Implementation::eWipePolygonPartial) {
                        _imp->drawCheckerboardTexture(polygonPoints);
                    }
                }
            }

            // Without a checkerboard the left side of the wipe is drawn without blending, so
            // an image is visible even where its alpha is zero.
            switch (compOperator) {
            case eViewerCompositingOperatorNone: {
                if (drawTexture[0]) {
                    BlendSetter b(checkerboard);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, eDrawPolygonModeWhole, true);
                }
                break;
            }
            case eViewerCompositingOperatorWipeUnder:
            case eViewerCompositingOperatorStackUnder: {
                if (drawTexture[0] && !stack) {
                    BlendSetter b(checkerboard);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, eDrawPolygonModeWipeLeft, true);
                }
                if (drawTexture[0]) {
                    BlendSetter b(true);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                }
                if (drawTexture[1]) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
                    _imp->drawRenderingVAO(_imp->displayTextures[1].mipmapLevel, 1, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                    glDisable(GL_BLEND);
                }

                break;
            }
            case eViewerCompositingOperatorWipeOver:
            case eViewerCompositingOperatorStackOver: {
                if (drawTexture[0] && !stack) {
                    BlendSetter b(checkerboard);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, eDrawPolygonModeWipeLeft, true);
                }
                if (drawTexture[1]) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
                    _imp->drawRenderingVAO(_imp->displayTextures[1].mipmapLevel, 1, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                    glDisable(GL_BLEND);
                }
                if (drawTexture[0]) {
                    BlendSetter b(true);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                }

                break;
            }
            case eViewerCompositingOperatorWipeMinus:
            case eViewerCompositingOperatorStackMinus: {
                if (drawTexture[0] && !stack) {
                    BlendSetter b(checkerboard);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, eDrawPolygonModeWipeLeft, true);
                }
                if (drawTexture[0]) {
                    BlendSetter b(true);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                }
                if (drawTexture[1]) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE);
                    glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
                    _imp->drawRenderingVAO(_imp->displayTextures[1].mipmapLevel, 1, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                    glDisable(GL_BLEND);
                }
                break;
            }
            case eViewerCompositingOperatorWipeOnionSkin:
            case eViewerCompositingOperatorStackOnionSkin: {
                if (drawTexture[0] && !stack) {
                    BlendSetter b(checkerboard);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, eDrawPolygonModeWipeLeft, true);
                }
                if (drawTexture[0]) {
                    BlendSetter b(true);
                    _imp->drawRenderingVAO(_imp->displayTextures[0].mipmapLevel, 0, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                }
                if (drawTexture[1]) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE);
                    //glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
                    _imp->drawRenderingVAO(_imp->displayTextures[1].mipmapLevel, 1, stack ? eDrawPolygonModeWhole : eDrawPolygonModeWipeRight, false);
                    glDisable(GL_BLEND);
                }
                break;
            }
            } // switch

            for (std::size_t i = 0; i < _imp->partialUpdateTextures.size(); ++i) {
                const TextureRect &r = _imp->partialUpdateTextures[i].texture->getTextureRect();
                RectI texRect(r.x1, r.y1, r.x2, r.y2);
                const double par = r.par;
                const RectD canonicalTexRect = texRect.toCanonical_noClipping(_imp->partialUpdateTextures[i].mipmapLevel, par);

                glActiveTexture(GL_TEXTURE0);
                glBindTexture( GL_TEXTURE_2D, _imp->partialUpdateTextures[i].texture->getTexID() );
                glBegin(GL_POLYGON);
                glTexCoord2d(0, 0); glVertex2d(canonicalTexRect.x1, canonicalTexRect.y1);
                glTexCoord2d(0, 1); glVertex2d(canonicalTexRect.x1, canonicalTexRect.y2);
                glTexCoord2d(1, 1); glVertex2d(canonicalTexRect.x2, canonicalTexRect.y2);
                glTexCoord2d(1, 0); glVertex2d(canonicalTexRect.x2, canonicalTexRect.y1);
                glEnd();
                glBindTexture(GL_TEXTURE_2D, 0);

                glCheckError();
            }
        } // GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT);

        ///Unbind render textures for overlays
        glBindTexture(GL_TEXTURE_2D, savedTexture);

        glCheckError();
        if (_imp->overlay) {
            drawOverlay(getCurrentMipmapLevel());
        } else {
            const QFont& f = font();
            QFontMetrics fm(f);
            QPointF pos;
            {
                QMutexLocker k(&_imp->zoomCtxMutex);
                pos = _imp->zoomCtx.toZoomCoordinates( 10, height() - fm.height() );
            }
            renderText(pos.x(), pos.y(), tr("Overlays off"), QColor(200, 0, 0), f);
        }

        {
            const QString& counter = _imp->refinementOverlay[0].isEmpty() ? _imp->refinementOverlay[1] : _imp->refinementOverlay[0];
            QRect counterRect;
            QRect bannerRect;
            const QFont& f = *_imp->_textFont;
            QFontMetrics fm(f);
            const double ratio = _imp->_screenPixelRatio;
            const int bannerHeight = _imp->displayPersistentMessage ? (int)std::ceil(persistentMessageBannerHeight()) : 0;
            if (bannerHeight > 0) {
                bannerRect = QRect(0, 0, persistentMessageBannerWidth(), bannerHeight);
            }
            if (!counter.isEmpty()) {
                const int padding = 4;
                const int textWidth = (int)std::ceil(fm.horizontalAdvance(counter) / ratio);
                const int textHeight = (int)std::ceil(fm.height() / ratio);
                counterRect = QRect(10 - padding, bannerHeight + 2, textWidth + 2 * padding, textHeight + 2 * padding);
                QPointF topLeft, bottomRight, pos;
                {
                    QMutexLocker k(&_imp->zoomCtxMutex);
                    topLeft = _imp->zoomCtx.toZoomCoordinates(counterRect.left(), counterRect.top());
                    bottomRight = _imp->zoomCtx.toZoomCoordinates(counterRect.right() + 1, counterRect.bottom() + 1);
                    pos = _imp->zoomCtx.toZoomCoordinates(10, counterRect.top() + padding + (int)std::ceil(fm.ascent() / ratio));
                }
                {
                    // The backing keeps the text legible over bright images.
                    GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT);
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    glColor4f(0., 0., 0., 0.6);
                    glBegin(GL_POLYGON);
                    glVertex2f(topLeft.x(), topLeft.y());
                    glVertex2f(topLeft.x(), bottomRight.y());
                    glVertex2f(bottomRight.x(), bottomRight.y());
                    glVertex2f(bottomRight.x(), topLeft.y());
                    glEnd();
                }
                renderText(pos.x(), pos.y(), counter, _imp->textRenderingColor, f);
            }
            if (property("natronRefinementOverlayRect").toRect() != counterRect) {
                setProperty("natronRefinementOverlayRect", counterRect);
            }
            if (property("natronPersistentMessageRect").toRect() != bannerRect) {
                setProperty("natronPersistentMessageRect", bannerRect);
            }
        }

        if (_imp->ms == eMouseStateSelecting) {
            _imp->drawSelectionRectangle();
        }
        if (_imp->staleCueVisible) {
            drawStaleCue(_imp->staleCueStyle, _imp->glShadow, zoomLeft, zoomRight, zoomBottom, zoomTop);
        }
        refreshColorSpaceInset();
        if (_imp->colorSpaceViewActive) {
            _imp->colorSpaceView->paint(_imp->clearColor, *_imp->_textFont, _imp->textRenderer);
        }
        glCheckErrorAssert();
    } // GLProtectAttrib a(GL_TRANSFORM_BIT);

    if (RotoLatencyProbe* probe = RotoLatencyProbe::instance()) {
        probe->noteFramePainted();
    }
} // paintGL

QVariantList
ViewerGL::canonicalToWidget() const
{
    const QPointF origin = toWidgetCoordinates(QPointF(0., 0.));
    const QPointF unit = toWidgetCoordinates(QPointF(1., 1.));

    return QVariantList { origin.x(), origin.y(), unit.x() - origin.x(), unit.y() - origin.y() };
}

QVariantList
ViewerGL::surfaceOverlayAnchors() const
{
    QVariantList anchors;
    for (const auto& entry : _imp->overlaySurfaceMappers) {
        if (!entry.second.shown) {
            continue;
        }
        for (const auto& anchor : entry.second.shown->viewAnchors) {
            anchors.push_back(QVariantList { anchor.first.x, anchor.first.y, anchor.second.x, anchor.second.y });
        }
    }

    return anchors;
}

void
ViewerGL::clearColorBuffer(double r,
                           double g,
                           double b,
                           double a )
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );
    glCheckError();
    {
        GLProtectAttrib att(GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT);

        glClearColor(r, g, b, a);
        glClear(GL_COLOR_BUFFER_BIT);
    } // GLProtectAttrib a(GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT);
    glCheckErrorIgnoreOSXBug();
}

void
ViewerGL::setStaleCue(StaleCueStyleEnum style,
                      bool visible)
{
    if ((_imp->staleCueStyle == style) && (_imp->staleCueVisible == visible)) {
        return;
    }
    _imp->staleCueStyle = style;
    _imp->staleCueVisible = visible;
    update();
}

bool
ViewerGL::isStaleCueVisible() const
{
    return _imp->staleCueVisible;
}

void
ViewerGL::noteStaleTransition()
{
    ++_imp->staleTransitions;
}

int
ViewerGL::staleTransitionCount() const
{
    return _imp->staleTransitions;
}

bool
ViewerGL::isViewerImageStale() const
{
    ViewerInstance* viewer = getInternalNode();

    return viewer && viewer->isStale();
}

void
ViewerGL::toggleOverlays()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->overlay = !_imp->overlay;
    update();
}

void
ViewerGL::toggleWipe()
{
    ViewerTab* tab = getViewerTab();
    ViewerCompositingOperatorEnum newOp = eViewerCompositingOperatorNone;

    if (tab->getCompositingOperator() == eViewerCompositingOperatorNone) {
        newOp = tab->getCompositingOperatorPrevious();
        if (newOp == eViewerCompositingOperatorNone) {
            newOp = eViewerCompositingOperatorWipeUnder;
        }
    }
    tab->editViewerKnobs(tr("Toggle Wipe"), [tab, newOp]() {
        tab->setCompositingOperator(newOp);
    });
}

void
ViewerGL::centerWipe()
{
    QPoint pos = mapFromGlobal( QCursor::pos() );
    int x = pos.x();
    int y = pos.y();

    QPointF zoomPos = toZoomCoordinates( QPointF(x, y) );
    double mixAmount, angle;
    {
        QMutexLocker l(&_imp->wipeControlsMutex);
        mixAmount = _imp->mixAmount;
        angle = _imp->wipeAngle;
    }

    _imp->viewerTab->commitWipeControls(zoomPos, mixAmount, angle);
}

namespace {
const int kOverlayNoteDurationMs = 8000;
}

void
ViewerGL::drawOverlay(unsigned int mipmapLevel)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );

    glCheckError();

    double screenPixelRatio = getScreenPixelRatio();

    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_LINE_BIT | GL_CURRENT_BIT | GL_ENABLE_BIT);

        glDisable(GL_BLEND);
        glLineWidth(1. * screenPixelRatio);

        int activeInputs[2];
        getInternalNode()->getActiveInputs(activeInputs[0], activeInputs[1]);
        for (int i = 0; i < 2; ++i) {

            if ( (i == 1) && (_imp->viewerTab->getCompositingOperator() == eViewerCompositingOperatorNone) ) {
                break;
            }
            RectD canonicalFormat = getCanonicalFormat(i);

            // Draw format
            {
                assert(_imp->_textFont);
                renderText(canonicalFormat.right(), canonicalFormat.bottom(), _imp->currentViewerInfo_resolutionOverlay[i], _imp->textRenderingColor, *_imp->_textFont);


                QPoint topRight( canonicalFormat.right(), canonicalFormat.top() );
                QPoint topLeft( canonicalFormat.left(), canonicalFormat.top() );
                QPoint btmLeft( canonicalFormat.left(), canonicalFormat.bottom() );
                QPoint btmRight( canonicalFormat.right(), canonicalFormat.bottom() );

                glLineWidth(1. * screenPixelRatio);
                glBegin(GL_LINES);

                glColor4f( _imp->displayWindowOverlayColor.redF(),
                          _imp->displayWindowOverlayColor.greenF(),
                          _imp->displayWindowOverlayColor.blueF(),
                          _imp->displayWindowOverlayColor.alphaF() );
                glVertex3f(btmRight.x(), btmRight.y(), 1);
                glVertex3f(btmLeft.x(), btmLeft.y(), 1);

                glVertex3f(btmLeft.x(), btmLeft.y(), 1);
                glVertex3f(topLeft.x(), topLeft.y(), 1);

                glVertex3f(topLeft.x(), topLeft.y(), 1);
                glVertex3f(topRight.x(), topRight.y(), 1);

                glVertex3f(topRight.x(), topRight.y(), 1);
                glVertex3f(btmRight.x(), btmRight.y(), 1);
                
                glEnd();
                glCheckErrorIgnoreOSXBug();
            }

            if ( !_imp->displayTextures[i].isVisible || (activeInputs[i] == -1) ) {
                continue;
            }
            RectD dataW = getRoD(i);


            if (dataW != canonicalFormat) {
                assert(_imp->_textFont);
                renderText(dataW.right(), dataW.top(),
                           _imp->currentViewerInfo_topRightBBOXoverlay[i], _imp->rodOverlayColor, *_imp->_textFont);
                renderText(dataW.left(), dataW.bottom(),
                           _imp->currentViewerInfo_btmLeftBBOXoverlay[i], _imp->rodOverlayColor, *_imp->_textFont);
                glCheckError();

                QPointF topRight2( dataW.right(), dataW.top() );
                QPointF topLeft2( dataW.left(), dataW.top() );
                QPointF btmLeft2( dataW.left(), dataW.bottom() );
                QPointF btmRight2( dataW.right(), dataW.bottom() );
                glLineStipple(2, 0xAAAA);
                glEnable(GL_LINE_STIPPLE);
                glLineWidth(1. * screenPixelRatio);
                glBegin(GL_LINES);
                glColor4f( _imp->rodOverlayColor.redF(),
                           _imp->rodOverlayColor.greenF(),
                           _imp->rodOverlayColor.blueF(),
                           _imp->rodOverlayColor.alphaF() );
                glVertex3f(btmRight2.x(), btmRight2.y(), 1);
                glVertex3f(btmLeft2.x(), btmLeft2.y(), 1);

                glVertex3f(btmLeft2.x(), btmLeft2.y(), 1);
                glVertex3f(topLeft2.x(), topLeft2.y(), 1);

                glVertex3f(topLeft2.x(), topLeft2.y(), 1);
                glVertex3f(topRight2.x(), topRight2.y(), 1);

                glVertex3f(topRight2.x(), topRight2.y(), 1);
                glVertex3f(btmRight2.x(), btmRight2.y(), 1);
                glEnd();
                glDisable(GL_LINE_STIPPLE);
                glCheckErrorIgnoreOSXBug();
            }
        }

        bool userRoIEnabled;
        {
            QMutexLocker l(&_imp->userRoIMutex);
            userRoIEnabled = _imp->userRoIEnabled;
        }
        if (userRoIEnabled) {
            drawUserRoI(screenPixelRatio);
        }

        ViewerCompositingOperatorEnum compOperator = _imp->viewerTab->getCompositingOperator();
        if ( operatorIsWipe(compOperator) ) {
            drawWipeControl(screenPixelRatio);
        }

        glCheckError();
        {
            NodesList overlayNodes;
            _imp->viewerTab->getGui()->getNodesEntitledForOverlayImages(overlayNodes);
            // Reversed like the overlays, so that the first panel's images are on top.
            overlayNodes.reverse();
            _imp->overlayImageRenderer.draw(overlayNodes, getCurrentlyDisplayedTime(), getCurrentView());
        }
        glCheckError();
        glColor4f(1., 1., 1., 1.);

        /*
           Draw the overlays corresponding to the image displayed on the viewer, not the current timeline's time
         */
        double time = getCurrentlyDisplayedTime();
        _imp->overlayRenderersDrawn.clear();
        _imp->overlayMappersDrawn.clear();
        _imp->overlaySurfaceMappersDrawn.clear();
        _imp->overlayTexturesDrawn.clear();
        _imp->overlayMappingPending = false;
        _imp->overlayMapMs = -1.;
        _imp->overlayMapIncomplete = false;
        OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
        double drawStartMs = 0.;
        if (drawProbe) {
            // Finishing the GL queue on both sides charges the pass with the GPU work it queued,
            // not just the time to issue it.
            glFinish();
            drawProbe->beginGpuPass(QOpenGLContext::currentContext());
            drawStartMs = OverlayDrawProbe::nowMs();
        }
        _imp->viewerTab->drawOverlays( time, RenderScale::fromMipmapLevel(mipmapLevel) );
        closeOpenDrawListBatch();
        releaseUndrawnOverlayRenderers();
        if (drawProbe) {
            drawProbe->endGpuPass();
            const double finishStartMs = OverlayDrawProbe::nowMs();
            glFinish();
            const double endMs = OverlayDrawProbe::nowMs();
            drawProbe->notePass(drawStartMs, endMs, _imp->overlayMapMs, _imp->overlayMapIncomplete, _imp->paintStartMs, endMs - finishStartMs);
        }
        if (_imp->overlayMappingPending) {
            const QFont& f = font();
            QFontMetrics fm(f);
            QPointF pos;
            {
                QMutexLocker k(&_imp->zoomCtxMutex);
                pos = _imp->zoomCtx.toZoomCoordinates(10, height() - 2 * fm.height());
            }
            renderText(pos.x(), pos.y(), tr("Overlay mapping pending"), QColor(200, 200, 0), f);
        }
        if (!_imp->overlayNote.isEmpty()) {
            if (_imp->overlayNoteTimer.isValid() && (_imp->overlayNoteTimer.elapsed() < kOverlayNoteDurationMs)) {
                const QFont& f = font();
                QFontMetrics fm(f);
                QPointF pos;
                {
                    QMutexLocker k(&_imp->zoomCtxMutex);
                    pos = _imp->zoomCtx.toZoomCoordinates(10, height() - 3 * fm.height());
                }
                renderText(pos.x(), pos.y(), _imp->overlayNote, QColor(200, 200, 200), f);
            } else {
                _imp->overlayNote.clear();
            }
        }

        glCheckErrorIgnoreOSXBug();

        if (_imp->pickerState == ePickerStateRectangle) {
                drawPickerRectangle(screenPixelRatio);
        } else if (_imp->pickerState == ePickerStatePoint) {
                drawPickerPixel(screenPixelRatio);
        }
    } // GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_LINE_BIT | GL_CURRENT_BIT | GL_ENABLE_BIT);
    glCheckError();

    if (_imp->displayPersistentMessage) {
        drawPersistentMessage();
    }
} // drawOverlay

void
ViewerGL::drawUserRoI(double screenPixelRatio)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_ENABLE_BIT);

        glDisable(GL_BLEND);

        glColor4f(0.9, 0.9, 0.9, 1.);

        double zoomScreenPixelWidth, zoomScreenPixelHeight;
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
            zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
        }
        RectD userRoI;
        {
            QMutexLocker l(&_imp->userRoIMutex);
            if ( (_imp->ms == eMouseStateBuildingUserRoI) ||
                 _imp->buildUserRoIOnNextPress ) {
                userRoI = _imp->draggedUserRoI;
            } else {
                userRoI = _imp->userRoI;
            }
        }

        if (_imp->buildUserRoIOnNextPress) {
            glLineStipple(2, 0xAAAA);
            glEnable(GL_LINE_STIPPLE);
        }

        ///base rect
        glLineWidth(1. * screenPixelRatio);
        glBegin(GL_LINE_LOOP);
        glVertex2f(userRoI.x1, userRoI.y1); //bottom left
        glVertex2f(userRoI.x1, userRoI.y2); //top left
        glVertex2f(userRoI.x2, userRoI.y2); //top right
        glVertex2f(userRoI.x2, userRoI.y1); //bottom right
        glEnd();

        glLineWidth(1. * screenPixelRatio);
        glBegin(GL_LINES);
        ///border ticks
        double borderTickWidth = USER_ROI_BORDER_TICK_SIZE * zoomScreenPixelWidth;
        double borderTickHeight = USER_ROI_BORDER_TICK_SIZE * zoomScreenPixelHeight;
        glVertex2f(userRoI.x1, (userRoI.y1 + userRoI.y2) / 2);
        glVertex2f(userRoI.x1 - borderTickWidth, (userRoI.y1 + userRoI.y2) / 2);

        glVertex2f(userRoI.x2, (userRoI.y1 + userRoI.y2) / 2);
        glVertex2f(userRoI.x2 + borderTickWidth, (userRoI.y1 + userRoI.y2) / 2);

        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, userRoI.y2 );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, userRoI.y2 + borderTickHeight );

        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, userRoI.y1 );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, userRoI.y1 - borderTickHeight );

        ///middle cross
        double crossWidth = USER_ROI_CROSS_RADIUS * zoomScreenPixelWidth;
        double crossHeight = USER_ROI_CROSS_RADIUS * zoomScreenPixelHeight;
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, (userRoI.y1 + userRoI.y2) / 2 - crossHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2, (userRoI.y1 + userRoI.y2) / 2 + crossHeight );

        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2  - crossWidth, (userRoI.y1 + userRoI.y2) / 2 );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2  + crossWidth, (userRoI.y1 + userRoI.y2) / 2 );
        glEnd();


        ///draw handles hint for the user
        glBegin(GL_QUADS);

        double rectHalfWidth = (USER_ROI_SELECTION_POINT_SIZE * zoomScreenPixelWidth) / 2.;
        double rectHalfHeight = (USER_ROI_SELECTION_POINT_SIZE * zoomScreenPixelWidth) / 2.;
        //left
        glVertex2f(userRoI.x1 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight);
        glVertex2f(userRoI.x1 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight);
        glVertex2f(userRoI.x1 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight);
        glVertex2f(userRoI.x1 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight);

        //top
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, userRoI.y2 - rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, userRoI.y2 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, userRoI.y2 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, userRoI.y2 - rectHalfHeight );

        //right
        glVertex2f(userRoI.x2 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight);
        glVertex2f(userRoI.x2 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight);

        //bottom
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, userRoI.y1 - rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, userRoI.y1 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, userRoI.y1 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, userRoI.y1 - rectHalfHeight );

        //middle
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 - rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 + rectHalfHeight );
        glVertex2f( (userRoI.x1 +  userRoI.x2) / 2 + rectHalfWidth, (userRoI.y1 + userRoI.y2) / 2 - rectHalfHeight );


        //top left
        glVertex2f(userRoI.x1 - rectHalfWidth, userRoI.y2 - rectHalfHeight);
        glVertex2f(userRoI.x1 - rectHalfWidth, userRoI.y2 + rectHalfHeight);
        glVertex2f(userRoI.x1 + rectHalfWidth, userRoI.y2 + rectHalfHeight);
        glVertex2f(userRoI.x1 + rectHalfWidth, userRoI.y2 - rectHalfHeight);

        //top right
        glVertex2f(userRoI.x2 - rectHalfWidth, userRoI.y2 - rectHalfHeight);
        glVertex2f(userRoI.x2 - rectHalfWidth, userRoI.y2 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, userRoI.y2 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, userRoI.y2 - rectHalfHeight);

        //bottom right
        glVertex2f(userRoI.x2 - rectHalfWidth, userRoI.y1 - rectHalfHeight);
        glVertex2f(userRoI.x2 - rectHalfWidth, userRoI.y1 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, userRoI.y1 + rectHalfHeight);
        glVertex2f(userRoI.x2 + rectHalfWidth, userRoI.y1 - rectHalfHeight);


        //bottom left
        glVertex2f(userRoI.x1 - rectHalfWidth, userRoI.y1 - rectHalfHeight);
        glVertex2f(userRoI.x1 - rectHalfWidth, userRoI.y1 + rectHalfHeight);
        glVertex2f(userRoI.x1 + rectHalfWidth, userRoI.y1 + rectHalfHeight);
        glVertex2f(userRoI.x1 + rectHalfWidth, userRoI.y1 - rectHalfHeight);

        glEnd();

        if (_imp->buildUserRoIOnNextPress) {
            glDisable(GL_LINE_STIPPLE);
        }
    } // GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_ENABLE_BIT);
} // drawUserRoI

void
ViewerGL::drawWipeControl(double screenPixelRatio)
{
    double wipeAngle;
    QPointF wipeCenter;
    double mixAmount;
    {
        QMutexLocker l(&_imp->wipeControlsMutex);
        wipeAngle = _imp->wipeAngle;
        wipeCenter = _imp->wipeCenter;
        mixAmount = _imp->mixAmount;
    }
    double alphaMix1, alphaMix0, alphaCurMix;

    alphaMix1 = wipeAngle + M_PI_4 / 2;
    alphaMix0 = wipeAngle + 3. * M_PI_4 / 2;
    alphaCurMix = mixAmount * (alphaMix1 - alphaMix0) + alphaMix0;
    QPointF mix0Pos, mixPos, mix1Pos;
    double mixX, mixY, rotateW, rotateH, rotateOffsetX, rotateOffsetY;
    double zoomScreenPixelWidth, zoomScreenPixelHeight;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
        zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
    }

    mixX = WIPE_MIX_HANDLE_LENGTH * zoomScreenPixelWidth;
    mixY = WIPE_MIX_HANDLE_LENGTH * zoomScreenPixelHeight;
    rotateW = WIPE_ROTATE_HANDLE_LENGTH * zoomScreenPixelWidth;
    rotateH = WIPE_ROTATE_HANDLE_LENGTH * zoomScreenPixelHeight;
    rotateOffsetX = WIPE_ROTATE_OFFSET * zoomScreenPixelWidth;
    rotateOffsetY = WIPE_ROTATE_OFFSET * zoomScreenPixelHeight;


    mixPos.setX(wipeCenter.x() + std::cos(alphaCurMix) * mixX);
    mixPos.setY(wipeCenter.y() + std::sin(alphaCurMix) * mixY);
    mix0Pos.setX(wipeCenter.x() + std::cos(alphaMix0) * mixX);
    mix0Pos.setY(wipeCenter.y() + std::sin(alphaMix0) * mixY);
    mix1Pos.setX(wipeCenter.x() + std::cos(alphaMix1) * mixX);
    mix1Pos.setY(wipeCenter.y() + std::sin(alphaMix1) * mixY);

    QPointF oppositeAxisBottom, oppositeAxisTop, rotateAxisLeft, rotateAxisRight;
    rotateAxisRight.setX( wipeCenter.x() + std::cos(wipeAngle) * (rotateW - rotateOffsetX) );
    rotateAxisRight.setY( wipeCenter.y() + std::sin(wipeAngle) * (rotateH - rotateOffsetY) );
    rotateAxisLeft.setX(wipeCenter.x() - std::cos(wipeAngle) * rotateOffsetX);
    rotateAxisLeft.setY( wipeCenter.y() - (std::sin(wipeAngle) * rotateOffsetY) );

    oppositeAxisTop.setX( wipeCenter.x() + std::cos(wipeAngle + M_PI_2) * (rotateW / 2.) );
    oppositeAxisTop.setY( wipeCenter.y() + std::sin(wipeAngle + M_PI_2) * (rotateH / 2.) );
    oppositeAxisBottom.setX( wipeCenter.x() - std::cos(wipeAngle + M_PI_2) * (rotateW / 2.) );
    oppositeAxisBottom.setY( wipeCenter.y() - std::sin(wipeAngle + M_PI_2) * (rotateH / 2.) );

    {
        GLProtectAttrib a(GL_ENABLE_BIT | GL_LINE_BIT | GL_CURRENT_BIT | GL_HINT_BIT | GL_TRANSFORM_BIT | GL_COLOR_BUFFER_BIT);
        //GLProtectMatrix p(GL_PROJECTION); // useless (we do two glTranslate in opposite directions)

        // Draw everything twice
        // l = 0: shadow
        // l = 1: drawing
        double baseColor[3];
        for (int l = 0; l < 2; ++l) {
            // shadow (uses GL_PROJECTION)
            glMatrixMode(GL_PROJECTION);
            int direction = (l == 0) ? 1 : -1;
            // translate (1,-1) pixels
            glTranslated(direction * _imp->glShadow.x(), -direction * _imp->glShadow.x(), 0);
            glMatrixMode(GL_MODELVIEW); // Modelview should be used on Nuke

            if (l == 0) {
                // Draw a shadow for the cross hair
                baseColor[0] = baseColor[1] = baseColor[2] = 0.;
            } else {
                baseColor[0] = baseColor[1] = baseColor[2] = 0.8;
            }

            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glEnable(GL_LINE_SMOOTH);
            glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
            glLineWidth(1.5 * screenPixelRatio);
            glBegin(GL_LINES);
            if ( (_imp->hs == eHoverStateWipeRotateHandle) || (_imp->ms == eMouseStateRotatingWipeHandle) ) {
                glColor4f(0., 1. * l, 0., 1.);
            }
            glColor4f(baseColor[0], baseColor[1], baseColor[2], 1.);
            glVertex2d( rotateAxisLeft.x(), rotateAxisLeft.y() );
            glVertex2d( rotateAxisRight.x(), rotateAxisRight.y() );
            glVertex2d( oppositeAxisBottom.x(), oppositeAxisBottom.y() );
            glVertex2d( oppositeAxisTop.x(), oppositeAxisTop.y() );
            glVertex2d( wipeCenter.x(), wipeCenter.y() );
            glVertex2d( mixPos.x(), mixPos.y() );
            glEnd();

            ///if hovering the rotate handle or dragging it show a small bended arrow
            if ( (_imp->hs == eHoverStateWipeRotateHandle) || (_imp->ms == eMouseStateRotatingWipeHandle) ) {
                GLProtectMatrix p(GL_MODELVIEW);

                glColor4f(0., 1. * l, 0., 1.);
                double arrowCenterX = WIPE_ROTATE_HANDLE_LENGTH * zoomScreenPixelWidth / 2;
                ///draw an arrow slightly bended. This is an arc of circle of radius 5 in X, and 10 in Y.
                OfxPointD arrowRadius;
                arrowRadius.x = 5. * zoomScreenPixelWidth;
                arrowRadius.y = 10. * zoomScreenPixelHeight;

                glTranslatef(wipeCenter.x(), wipeCenter.y(), 0.);
                glRotatef(wipeAngle * 180.0 / M_PI, 0, 0, 1);
                //  center the oval at x_center, y_center
                glTranslatef (arrowCenterX, 0., 0);
                //  draw the oval using line segments
                glLineWidth(1. * screenPixelRatio);
                glBegin (GL_LINE_STRIP);
                glVertex2f (0, arrowRadius.y);
                glVertex2f (arrowRadius.x, 0.);
                glVertex2f (0, -arrowRadius.y);
                glEnd ();

                glLineWidth(1. * screenPixelRatio);
                glBegin(GL_LINES);
                ///draw the top head
                glVertex2f(0., arrowRadius.y);
                glVertex2f(0., arrowRadius.y -  arrowRadius.x );

                glVertex2f(0., arrowRadius.y);
                glVertex2f(4. * zoomScreenPixelWidth, arrowRadius.y - 3. * zoomScreenPixelHeight); // 5^2 = 3^2+4^2

                ///draw the bottom head
                glVertex2f(0., -arrowRadius.y);
                glVertex2f(0., -arrowRadius.y + 5. * zoomScreenPixelHeight);

                glVertex2f(0., -arrowRadius.y);
                glVertex2f(4. * zoomScreenPixelWidth, -arrowRadius.y + 3. * zoomScreenPixelHeight); // 5^2 = 3^2+4^2

                glEnd();

                glColor4f(baseColor[0], baseColor[1], baseColor[2], 1.);
            }

            glEnable(GL_POINT_SMOOTH);
            glPointSize(5. * screenPixelRatio);
            glBegin(GL_POINTS);
            glVertex2d( wipeCenter.x(), wipeCenter.y() );
            if ( ( (_imp->hs == eHoverStateWipeMix) &&
                   (_imp->ms != eMouseStateRotatingWipeHandle) )
                 || (_imp->ms == eMouseStateDraggingWipeMixHandle) ) {
                glColor4f(0., 1. * l, 0., 1.);
            }
            glVertex2d( mixPos.x(), mixPos.y() );
            glEnd();
            glPointSize(1. * screenPixelRatio);

            _imp->drawArcOfCircle(wipeCenter, mixX, mixY, wipeAngle + M_PI_4 / 2, wipeAngle + 3. * M_PI_4 / 2);
        }
    } // GLProtectAttrib a(GL_ENABLE_BIT | GL_LINE_BIT | GL_CURRENT_BIT | GL_HINT_BIT | GL_TRANSFORM_BIT | GL_COLOR_BUFFER_BIT);
} // drawWipeControl

void
ViewerGL::drawPickerRectangle(double screenPixelRatio)
{
    {
        GLProtectAttrib a(GL_CURRENT_BIT);

        glColor3f(0.9, 0.7, 0.);
        QPointF topLeft = _imp->pickerRect.topLeft();
        QPointF btmRight = _imp->pickerRect.bottomRight();
        ///base rect
        glLineWidth(1.5 * screenPixelRatio);
        glBegin(GL_LINE_LOOP);
        glVertex2f( topLeft.x(), btmRight.y() ); //bottom left
        glVertex2f( topLeft.x(), topLeft.y() ); //top left
        glVertex2f( btmRight.x(), topLeft.y() ); //top right
        glVertex2f( btmRight.x(), btmRight.y() ); //bottom right
        glEnd();
    } // GLProtectAttrib a(GL_CURRENT_BIT);
}

void
ViewerGL::drawPickerPixel(double screenPixelRatio)
{
    {
        GLProtectAttrib a(GL_CURRENT_BIT | GL_ENABLE_BIT | GL_POINT_BIT | GL_COLOR_BUFFER_BIT);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_POINT_SMOOTH);
        double zoomFactor;
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            zoomFactor = _imp->zoomCtx.factor();
        }

        QPointF pos = _imp->lastPickerPos;
        unsigned int mipmapLevel = getInternalNode()->getMipmapLevel();

        if (mipmapLevel != 0) {
            pos *= (1 << mipmapLevel);
        }
        glColor3f(0.9, 0.7, 0.);
        glPointSize(zoomFactor * screenPixelRatio);
        glBegin(GL_POINTS);
        glVertex2d( pos.x(), pos.y() );
        glEnd();
    } // GLProtectAttrib a(GL_CURRENT_BIT | GL_ENABLE_BIT | GL_POINT_BIT | GL_COLOR_BUFFER_BIT);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

static QStringList
explode(const QString& str)
{
    QRegularExpression rx( QString::fromUtf8("(\\ |\\-|\\.|\\/|\\t|\\n)") ); //RegEx for ' ' '/' '.' '-' '\t' '\n'
    QStringList ret;
    int startIndex = 0;

    while (true) {
        int index = str.indexOf(rx, startIndex);

        if (index == -1) {
            ret.push_back( str.mid(startIndex) );

            return ret;
        }

        QString word = str.mid(startIndex, index - startIndex);
        const QChar& nextChar = str[index];

        // Dashes and the likes should stick to the word occurring before it. Whitespace doesn't have to.
        if ( nextChar.isSpace() ) {
            ret.push_back(word);
            ret.push_back(nextChar);
        } else {
            ret.push_back(word + nextChar);
        }

        startIndex = index + 1;
    }

    return ret;
}

static QStringList
wordWrap(const QFontMetrics& fm,
         const QString& str,
         int width)
{
    QStringList words = explode(str);
    int curLineLength = 0;
    QStringList stringL;
    QString curString;

    for (int i = 0; i < words.size(); ++i) {
        QString word = words[i];
        int wordPixels = fm.horizontalAdvance(word);

        // If adding the new word to the current line would be too long,
        // then put it on a new line (and split it up if it's too long).
        if (curLineLength + wordPixels > width) {
            // Only move down to a new line if we have text on the current line.
            // Avoids situation where wrapped whitespace causes emptylines in text.
            if (curLineLength > 0) {
                if ( !curString.isEmpty() ) {
                    stringL.push_back(curString);
                    curString.clear();
                }
                //tmp.append('\n');
                curLineLength = 0;
            }

            // If the current word is too long to fit on a line even on it's own then
            // split the word up.
            while (wordPixels > width) {
                curString.clear();
                curString.append( word.mid(0, width - 1) );
                word = word.mid(width - 1);

                if ( !curString.isEmpty() ) {
                    stringL.push_back(curString);
                    curString.clear();
                }
                wordPixels = fm.horizontalAdvance(word);
                //tmp.append('\n');
            }

            // Remove leading whitespace from the word so the new line starts flush to the left.
            word = word.trimmed();
        }
        curString.append(word);
        curLineLength += wordPixels;
    }
    if ( !curString.isEmpty() ) {
        stringL.push_back(curString);
    }

    return stringL;
} // wordWrap

NATRON_NAMESPACE_ANONYMOUS_EXIT

double
ViewerGL::persistentMessageBannerHeight() const
{
    const QFontMetrics fm(*_imp->_textFont);

    return _imp->persistentMessages.size() * (fm.height() / _imp->_screenPixelRatio + PERSISTENT_MESSAGE_LINE_SPACING_PIXELS);
}

int
ViewerGL::persistentMessageBannerWidth() const
{
    if (_imp->persistentMessagesCollapsed && _imp->persistentMessageCollapsedWidth > 0) {
        return std::min(_imp->persistentMessageCollapsedWidth, width());
    }

    return width();
}

void
ViewerGL::drawPersistentMessage()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );

    assert(_imp->_textFont);
    int offset = PERSISTENT_MESSAGE_LINE_SPACING_PIXELS;
    double fmHeightZoomCoord;
    QPointF topLeft, bottomRight, offsetZoomCoord;
    {
        QFontMetrics fm( *_imp->_textFont );
        double fmHeight = fm.height() / _imp->_screenPixelRatio;
        QMutexLocker l(&_imp->zoomCtxMutex);
        topLeft = _imp->zoomCtx.toZoomCoordinates(0, 0);
        bottomRight = _imp->zoomCtx.toZoomCoordinates(persistentMessageBannerWidth(), persistentMessageBannerHeight());
        offsetZoomCoord = _imp->zoomCtx.toZoomCoordinates(PERSISTENT_MESSAGE_LEFT_OFFSET_PIXELS, offset);
        fmHeightZoomCoord = topLeft.y() - _imp->zoomCtx.toZoomCoordinates( 0, fmHeight ).y();
    }
    offsetZoomCoord.ry() = topLeft.y() - offsetZoomCoord.y();
    QPointF textPos(offsetZoomCoord.x(),  topLeft.y() - (offsetZoomCoord.y() / 2.) - fmHeightZoomCoord);

    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT);

        glDisable(GL_BLEND);

        const bool isError = _imp->persistentMessageType == 1;
        // Light text is unreadable on the yellow strip.
        const QColor messageColor = isError ? _imp->textRenderingColor : QColor(20, 20, 20);
        if (isError) {
            glColor4f(0.5, 0., 0., 1.);
        } else {
            glColor4f(0.65, 0.65, 0., 1.);
        }
        glBegin(GL_POLYGON);
        glVertex2f( topLeft.x(), topLeft.y() ); //top left
        glVertex2f( topLeft.x(), bottomRight.y() ); //bottom left
        glVertex2f( bottomRight.x(), bottomRight.y() ); //bottom right
        glVertex2f( bottomRight.x(), topLeft.y() ); //top right
        glEnd();


        for (int j = 0; j < _imp->persistentMessages.size(); ++j) {
            assert(_imp->_textFont);
            renderText(textPos.x(), textPos.y(), _imp->persistentMessages.at(j), messageColor, *_imp->_textFont);
            textPos.setY( textPos.y() - ( fmHeightZoomCoord + offsetZoomCoord.y() ) ); /*metrics.height() * 2 * zoomScreenPixelHeight*/
        }
        glCheckError();
    } // GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT);
} // drawPersistentMessage

void
ViewerGL::initializeGL()
{
    FloatPaneTrace::Scope trace("ViewerGL-initializeGL");
    // How many contexts the widget was initialised in: a dock or split that recreates it adds one.
    setProperty("natronGlInitCount", property("natronGlInitCount").toInt() + 1);
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    appPTR->initializeOpenGLFunctionsOnce();
    makeCurrent();
    if ( !appPTR->isOpenGLLoaded() ) {
        throw std::runtime_error("OpenGL was not loaded");
    }
    _imp->initializeGL();

#ifdef NATRON_HAVE_GPU
    QOpenGLContext* glContext = QOpenGLContext::currentContext();
    if (_imp->handoff && glContext) {
        _imp->handoff->create([glContext](const char* name) -> void* {
            return reinterpret_cast<void*>(glContext->getProcAddress(name));
        });
        QObject::disconnect(_imp->handoffContextConnection);
        _imp->handoffContextConnection = QObject::connect(glContext, &QOpenGLContext::aboutToBeDestroyed, this, [this]() {
            // Left current: the slots after this one need the dying context current (see GLContextLoss).
            if (_imp->handoff) {
                makeCurrent();
                _imp->handoff->release();
            }
        });
        prepareHandoffAhead();
    }
#endif

    // A visible input received its frame before this context existed (a lost context, or an upload
    // skipped for want of one), so the new, empty textures need it again.
    if (_imp->displayTextures[0].isVisible || _imp->displayTextures[1].isVisible) {
        QMetaObject::invokeMethod(this, [this]() {
            ViewerInstance* node = getInternalNode();
            if (node) {
                node->renderCurrentFrame(true);
            } }, Qt::QueuedConnection);
    }
}

GLuint
ViewerGL::getPboID(int index)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );

    if ( index >= (int)_imp->pboIds.size() ) {
        GLuint handle;
        glGenBuffers(1, &handle);
        _imp->pboIds.push_back(handle);

        return handle;
    } else {
        return _imp->pboIds[index];
    }
}

ViewerInstance*
ViewerGL::getInternalViewerNode() const
{
    return getInternalNode();
}

/**
 *@returns Returns the current zoom factor that is applied to the display.
 **/
double
ViewerGL::getZoomFactor() const
{
    // MT-SAFE
    QMutexLocker l(&_imp->zoomCtxMutex);

    return _imp->zoomCtx.factor();
}

///imageRoD is in PIXEL COORDINATES
RectI
ViewerGL::getImageRectangleDisplayed(const RectI & imageRoDPixel, // in pixel coordinates
                                     const double par,
                                     unsigned int mipmapLevel)
{
    // MT-SAFE
    RectD visibleArea;
    RectI ret;
    if (getViewerTab()->isFullFrameProcessingEnabled()) {
        ret = imageRoDPixel;
    } else {
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            QPointF topLeft =  _imp->zoomCtx.toZoomCoordinates(0, 0);
            visibleArea.x1 =  topLeft.x();
            visibleArea.y2 =  topLeft.y();
            QPointF bottomRight = _imp->zoomCtx.toZoomCoordinates(width() - 1, height() - 1);
            visibleArea.x2 = bottomRight.x();
            visibleArea.y1 = bottomRight.y();
        }

        if (mipmapLevel != 0) {
            // for the viewer, we need the smallest enclosing rectangle at the mipmap level, in order to avoid black borders
            ret = visibleArea.toPixelEnclosing(mipmapLevel, par);
        } else {
            ret.x1 = std::floor(visibleArea.x1 / par);
            ret.x2 = std::ceil(visibleArea.x2 / par);
            ret.y1 = std::floor(visibleArea.y1);
            ret.y2 = std::ceil(visibleArea.y2);
        }

        /// Clip the roi to the image's Region of Definition or return an empty rectangle if they don't intersect.
        ret = ret.intersect(imageRoDPixel);
    }

    ///to clip against the user roi however clip it against the mipmaplevel of the zoomFactor+proxy

    // The knobs, not the drawn RoI: a knob edit renders before the drawn RoI follows it.
    if (isUserRegionOfInterestEnabled()) {
        const RectD userRoI = getUserRegionOfInterest();
        // A zero-width RoI off the pixel grid would enclose a one-pixel strip.
        if (userRoI.isNull()) {
            return RectI();
        }
        ///If the user roi is enabled, we want to render the smallest enclosing rectangle in order to avoid black borders.
        const RectI userRoIpixel = userRoI.toPixelEnclosing(mipmapLevel, par);

        ///If the user roi doesn't intersect the actually visible portion on the viewer, return an empty rectangle.
        ret = ret.intersect(userRoIpixel);
    }

    return ret;
} // ViewerGL::getImageRectangleDisplayed

RectI
ViewerGL::getExactImageRectangleDisplayed(int texIndex,
                                          const RectD & rod,
                                          const double par,
                                          unsigned int mipmapLevel)
{
    bool clipToFormat = isClippingImageToFormat();
    const RectD clippedRod = clipToFormat ? rod.intersect(_imp->displayTextures[texIndex].format) : rod;
    const RectI bounds = clippedRod.toPixelEnclosing(mipmapLevel, par);
    return getImageRectangleDisplayed(bounds, par, mipmapLevel);
}

RectI
ViewerGL::getImageRectangleDisplayedRoundedToTileSize(int texIndex,
                                                      const RectD & rod,
                                                      const double par,
                                                      unsigned int mipmapLevel,
                                                      std::vector<RectI>* tiles,
                                                      std::vector<RectI>* tilesRounded,
                                                      int *viewerTileSize,
                                                      RectI* roiNotRounded)
{
    bool clipToProject = isClippingImageToFormat();
    const RectD clippedRod = clipToProject ? rod.intersect(_imp->displayTextures[texIndex].format) : rod;
    const RectI bounds = clippedRod.toPixelEnclosing(mipmapLevel, par);
    const RectI roi = getImageRectangleDisplayed(bounds, par, mipmapLevel);

    ////Texrect is the coordinates of the 4 corners of the texture in the bounds with the current zoom
    ////factor taken into account.
    RectI texRect;
    int tileSize = ipow( 2, appPTR->getCurrentSettings()->getViewerTilesPowerOf2() );
    texRect.x1 = std::floor( ( (double)roi.x1 ) / tileSize ) * (double)tileSize;
    texRect.y1 = std::floor( ( (double)roi.y1 ) / tileSize ) * (double)tileSize;
    texRect.x2 = std::ceil( ( (double)roi.x2 ) / tileSize ) * (double)tileSize;
    texRect.y2 = std::ceil( ( (double)roi.y2 ) / tileSize ) * (double)tileSize;

    // Make sure the bounds of the area to render in the texture lies in the bounds
    if (roiNotRounded) {
        *roiNotRounded = roi;
    }
    if (tilesRounded) {
        for (int y = texRect.y1; y < texRect.y2; y += tileSize) {
            int y2 = std::min(y + tileSize, texRect.y2);
            for (int x = texRect.x1; x < texRect.x2; x += tileSize) {
                tilesRounded->resize(tilesRounded->size() + 1);
                RectI& tile = tilesRounded->back();
                tile.x1 = x;
                tile.x2 = std::min(x + tileSize, texRect.x2);
                tile.y1 = y;
                tile.y2 = y2;

                if (tiles) {
                    tiles->push_back(tile.intersect(bounds)); // tileRectRounded
                }
                assert( texRect.contains(tile) );
            }
        }
    }

    if (viewerTileSize) {
        *viewerTileSize = tileSize;
    }
    return texRect;
}

int
ViewerGL::isExtensionSupported(const char *extension)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    const GLubyte *extensions = NULL;
    const GLubyte *start;
    GLubyte *where, *terminator;
    where = (GLubyte *) std::strchr(extension, ' ');
    if ( where || (*extension == '\0') ) {
        return 0;
    }
    extensions = glGetString(GL_EXTENSIONS);
    start = extensions;
    for (;; ) {
        where = (GLubyte *) strstr( (const char *) start, extension );
        if (!where) {
            break;
        }
        terminator = where + strlen(extension);
        if ( (where == start) || (*(where - 1) == ' ') ) {
            if ( (*terminator == ' ') || (*terminator == '\0') ) {
                return 1;
            }
        }
        start = terminator;
    }

    return 0;
}

void
ViewerGL::initShaderGLSL()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );

    if (!_imp->shaderLoaded) {
        _imp->shaderBlack.reset( new QOpenGLShaderProgram( context() ) );
        if ( !_imp->shaderBlack->addShaderFromSourceCode(QOpenGLShader::Vertex, vertRGB) ) {
            qDebug() << qPrintable( _imp->shaderBlack->log() );
        }
        if ( !_imp->shaderBlack->addShaderFromSourceCode(QOpenGLShader::Fragment, blackFrag) ) {
            qDebug() << qPrintable( _imp->shaderBlack->log() );
        }
        if ( !_imp->shaderBlack->link() ) {
            qDebug() << qPrintable( _imp->shaderBlack->log() );
        }
        _imp->shaderLoaded = true;
    }
}

void
ViewerGL::clearPartialUpdateTextures()
{
    _imp->partialUpdateTextures.clear();
}

bool
ViewerGL::isViewerUIVisible() const
{
    if (!_imp->viewerTab) {
        return false;
    }
    TabWidget* tabWidget = _imp->viewerTab->getParentPane();
    if (!tabWidget) {
        // The tab's, not this widget's: the tab hides this widget while it shows a scene, which
        // the viewer must still evaluate.
        return _imp->viewerTab->isVisible();
    }

    if (tabWidget->currentWidget() != _imp->viewerTab) {
        return false;
    }

    return true;
}

void
ViewerGL::endTransferBufferFromRAMToGPU(int textureIndex,
                                        const TexturePtr& texture,
                                        const ImagePtr& image,
                                        int time,
                                        const RectD& rod,
                                        double par,
                                        ImageBitDepthEnum depth,
                                        unsigned int mipmapLevel,
                                        double gain,
                                        double gamma,
                                        double offset,
                                        bool recenterViewer,
                                        const Point& viewportCenter,
                                        bool isPartialRect)
{
    if (recenterViewer) {
        QMutexLocker k(&_imp->zoomCtxMutex);
        double curCenterX = _imp->zoomCtx.unsnappedLeft() + (_imp->zoomCtx.right() - _imp->zoomCtx.left()) / 2.;
        double curCenterY = _imp->zoomCtx.unsnappedBottom() + (_imp->zoomCtx.top() - _imp->zoomCtx.bottom()) / 2.;
        _imp->zoomCtx.translate(viewportCenter.x - curCenterX, viewportCenter.y - curCenterY);
    }

    if (isPartialRect) {
        TextureInfo info;
        info.texture = std::dynamic_pointer_cast<Texture>(texture);
        info.gain = gain;
        info.gamma = gamma;
        info.offset = offset;
        info.mipmapLevel = mipmapLevel;
        info.time = time;
        info.memoryHeldByLastRenderedImages = 0;
        info.isPartialImage = true;
        info.isVisible = true;
        // Not uploaded when the viewer has no OpenGL context.
        if (info.texture) {
            _imp->partialUpdateTextures.push_back(info);
        }
        // Update time otherwise overlays won't refresh
        _imp->displayTextures[0].time = time;
        _imp->displayTextures[1].time = time;
    } else {
        ViewerInstance* internalNode = getInternalNode();
        _imp->displayTextures[textureIndex].isVisible = true;
        _imp->displayTextures[textureIndex].gain = gain;
        _imp->displayTextures[textureIndex].gamma = gamma;
        _imp->displayTextures[textureIndex].offset = offset;
        _imp->displayTextures[textureIndex].mipmapLevel = mipmapLevel;
        _imp->displayTextures[textureIndex].time = time;
        if (textureIndex == 0) {
            setProperty("natronDisplayedFrame", time);
        }

        if (_imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages > 0) {
            internalNode->unregisterPluginMemory(_imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages);
            _imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages = 0;
        }

#ifdef NATRON_HAVE_GPU
        GpuDeviceImagePtr deviceRoot;
        {
            QMutexLocker k(&_imp->lastRenderedImageMutex);
            deviceRoot.swap(_imp->displayTextures[textureIndex].pendingDeviceRoot);
            if (image || deviceRoot) {
                std::vector<GpuDeviceImagePtr>& deviceTiles = _imp->displayTextures[textureIndex].lastRenderedDeviceTiles;
                for (std::size_t i = 0; i < deviceTiles.size(); ++i) {
                    deviceTiles[i].reset();
                }
                deviceTiles[mipmapLevel] = deviceRoot;
            }
        }
#endif

        if (image) {
            _imp->viewerTab->setImageFormat(textureIndex, image->getComponents(), depth, QString::fromStdString(internalNode->getRawDisplayLabel(textureIndex)));
            {
                QMutexLocker k(&_imp->lastRenderedImageMutex);
                // The other levels hold earlier renders, possibly of an earlier graph, which the
                // picker and the histogram would otherwise fall back to.
                std::vector<ImagePtr>& tiles = _imp->displayTextures[textureIndex].lastRenderedTiles;
                for (std::size_t i = 0; i < tiles.size(); ++i) {
                    tiles[i].reset();
                }
                tiles[mipmapLevel] = image;
                _imp->displayTextures[textureIndex].imageOnDemand = false;
            }
            _imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages = 0;
            _imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages += image->size();

            internalNode->registerPluginMemory(_imp->displayTextures[textureIndex].memoryHeldByLastRenderedImages);
            Q_EMIT imageChanged(textureIndex, true);
#ifdef NATRON_HAVE_GPU
        } else if (deviceRoot) {
            _imp->viewerTab->setImageFormat(textureIndex, deviceRoot->layout().layer, depth);
            {
                QMutexLocker k(&_imp->lastRenderedImageMutex);
                std::vector<ImagePtr>& tiles = _imp->displayTextures[textureIndex].lastRenderedTiles;
                for (std::size_t i = 0; i < tiles.size(); ++i) {
                    tiles[i].reset();
                }
                _imp->displayTextures[textureIndex].imageOnDemand = false;
            }
            Q_EMIT imageChanged(textureIndex, true);
#endif
        } else if (texture) {
            // A frame from the viewer cache whose image the cache no longer holds, or the hand-off never kept:
            // every level still held is an earlier frame's.
            {
                QMutexLocker k(&_imp->lastRenderedImageMutex);
                TextureInfo& info = _imp->displayTextures[textureIndex];
                for (std::size_t i = 0; i < info.lastRenderedTiles.size(); ++i) {
                    info.lastRenderedTiles[i].reset();
#ifdef NATRON_HAVE_GPU
                    info.lastRenderedDeviceTiles[i].reset();
#endif
                }
                info.imageOnDemand = true;
                info.onDemandLayer = internalNode->getActiveLayer();
                info.onDemandRect = texture->getTextureRect();
            }
            Q_EMIT imageChanged(textureIndex, true);
        } else {
            if ( !_imp->displayTextures[textureIndex].lastRenderedTiles[mipmapLevel] ) {
                Q_EMIT imageChanged(textureIndex, false);
            } else {
                Q_EMIT imageChanged(textureIndex, true);
            }
        }
        setRegionOfDefinition(rod, par, textureIndex);
    }

    // A frame served from the cache adds no entry, so this is where an undo back to cached frames
    // reaches the cached line.
    _imp->viewerTab->refreshTimelineCacheLineIfStale();
} // ViewerGL::endTransferBufferFromRAMToGPU

NATRON_NAMESPACE_ANONYMOUS_ENTER

GLTexturePtr
displayTextureOfType(GLTexturePtr* texture,
                     Texture::DataTypeEnum dataType)
{
    if ((*texture)->type() != dataType) {
        int format, internalFormat, glType;
        if (dataType == Texture::eDataTypeFloat) {
            Texture::getRecommendedTexParametersForRGBAFloatTexture(&format, &internalFormat, &glType);
        } else {
            Texture::getRecommendedTexParametersForRGBAByteTexture(&format, &internalFormat, &glType);
        }
        texture->reset(new Texture(GL_TEXTURE_2D, GL_LINEAR, GL_NEAREST, GL_CLAMP_TO_EDGE, dataType, format, internalFormat, glType));
    }

    return *texture;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
ViewerGL::transferBufferFromRAMtoGPU(const unsigned char* ramBuffer,
                                     size_t bytesCount,
                                     const RectI &roiRoundedToTileSize,
                                     const RectI& roi,
                                     const TextureRect & tileRect,
                                     int textureIndex,
                                     bool isPartialRect,
                                     bool isFirstTile,
                                     TexturePtr* texture)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // Between the loss of a context and initializeGL() in the next one there is nothing to upload
    // into; initializeGL() asks for the frame again.
    if (!context() || !_imp->displayTextures[textureIndex].texture) {
        return;
    }
    assert( QOpenGLContext::currentContext() == context() );
    GLenum e = glGetError();
    Q_UNUSED(e);

    GLint currentBoundPBO = 0;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING_ARB, &currentBoundPBO);
    GLenum err = glGetError();
    if ( (err != GL_NO_ERROR) || (currentBoundPBO != 0) ) {
        qDebug() << "(ViewerGL::allocateAndMapPBO): Another PBO is currently mapped, glMap failed.";
    }

    // We use 2 PBOs to make use of asynchronous data uploading
    GLuint pboId = getPboID(_imp->updateViewerPboIndex);

    // The bitdepth of the texture
    ImageBitDepthEnum bd = getBitDepth();
    Texture::DataTypeEnum dataType;
    if (bd == eImageBitDepthByte) {
        dataType = Texture::eDataTypeByte;
    } else {
        //do 32bit fp textures either way, don't bother with half float. We might support it further on.
        dataType = Texture::eDataTypeFloat;
    }
    assert(textureIndex == 0 || textureIndex == 1);

    GLTexturePtr tex;
    TextureRect textureRectangle;
    if (isPartialRect) {
        // For small partial updates overlays, we make new textures
        int format, internalFormat, glType;
        if (dataType == Texture::eDataTypeFloat) {
            Texture::getRecommendedTexParametersForRGBAFloatTexture(&format, &internalFormat, &glType);
        } else {
            Texture::getRecommendedTexParametersForRGBAByteTexture(&format, &internalFormat, &glType);
        }
        tex.reset( new Texture(GL_TEXTURE_2D, GL_LINEAR, GL_NEAREST, GL_CLAMP_TO_EDGE, dataType, format, internalFormat, glType) );
        textureRectangle = tileRect;
    } else {
        // re-use the existing texture if possible
        tex = displayTextureOfType(&_imp->displayTextures[textureIndex].texture, dataType);
        textureRectangle.set(roiRoundedToTileSize);
        _imp->displayTextures[textureIndex].roiNotRoundedToTileSize.set(roi);
        _imp->displayTextures[textureIndex].roiNotRoundedToTileSize.closestPo2 = tileRect.closestPo2;
        _imp->displayTextures[textureIndex].roiNotRoundedToTileSize.par = tileRect.par;
        textureRectangle.par = tileRect.par;
        textureRectangle.closestPo2 = tileRect.closestPo2;
        if (isFirstTile) {
            tex->ensureTextureHasSize(textureRectangle, 0);
        }
    }

    // bind PBO to update texture source
    glBindBufferARB( GL_PIXEL_UNPACK_BUFFER_ARB, pboId );

    // Note that glMapBufferARB() causes sync issue.
    // If GPU is working with this buffer, glMapBufferARB() will wait(stall)
    // until GPU to finish its job. To avoid waiting (idle), you can call
    // first glBufferDataARB() with NULL pointer before glMapBufferARB().
    // If you do that, the previous data in PBO will be discarded and
    // glMapBufferARB() returns a new allocated pointer immediately
    // even if GPU is still working with the previous data.
    glBufferDataARB(GL_PIXEL_UNPACK_BUFFER_ARB, bytesCount, NULL, GL_DYNAMIC_DRAW_ARB);

    // map the buffer object into client's memory
    GLvoid *ret = glMapBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, GL_WRITE_ONLY_ARB);
    glCheckError();
    assert(ret);
    assert(ramBuffer);
    if (ret && ramBuffer) {
        // update data directly on the mapped buffer
        std::memcpy(ret, (void*)ramBuffer, bytesCount);
        GLboolean result = glUnmapBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB); // release the mapped buffer
        assert(result == GL_TRUE);
        Q_UNUSED(result);
    }
    glCheckError();

    // copy pixels from PBO to texture object
    // using glBindTexture followed by glTexSubImage2D.
    // Use offset instead of pointer (last parameter is 0).
    tex->fillOrAllocateTexture(textureRectangle, tileRect, true, 0);

    // restore previously bound PBO
    glBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, currentBoundPBO);
    //glBindTexture(GL_TEXTURE_2D, 0); // why should we bind texture 0?
    glCheckError();

    *texture = tex;

    _imp->updateViewerPboIndex = (_imp->updateViewerPboIndex + 1) % 2;
} // ViewerGL::transferBufferFromRAMtoGPU

#ifdef NATRON_HAVE_GPU
ViewerHandoffRung
ViewerGL::handoffRung() const
{
    return _imp->handoff ? _imp->handoff->rung() : ViewerHandoffRung::Cpu;
}

ViewerHandoffPrepareFn
ViewerGL::handoffPreparer()
{
    if (!_imp->handoff) {
        return OpenGLViewerI::handoffPreparer();
    }

    return _imp->handoff->preparer();
}

void
ViewerGL::prepareHandoffAhead()
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());
    ViewerHandoff* handoff = _imp->handoff.get();
    if (!handoff) {
        return;
    }
    const ImageBitDepthEnum depth = getBitDepth();

    // The format and processor ViewerInstance hands handoffPreparer()'s function for its frames.
    const ViewerHandoffFormat processFormat = (depth == eImageBitDepthFloat) ? ViewerHandoffFormat::Rgba32F : ViewerHandoffFormat::Bgra8;
    std::string key;
    ViewerHandoffProcessorFn processor;
    ViewerInstance* node = getInternalNode();
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    const ProjectColorManagement::DisplayTail::Ptr tail = node ? node->getMonitorTail() : ProjectColorManagement::DisplayTail::Ptr();
    const std::string tailKey = tail ? tail->key().toHex().toStdString() : std::string();
    const bool displayEncoded = node && node->isViewerProcessDisplayEncoded() && node->isViewerProcessApplied(0);
    if ((processFormat == ViewerHandoffFormat::Bgra8) && displayEncoded && !tail) {
        const ProjectColorManagement::DisplayProcessorPtr noOp = ProjectColorManagement::getNoOpDisplayProcessor();
        key = "noop\n" + noOp->cacheID;
        processor = [noOp]() {
            return noOp;
        };
    } else if ((processFormat == ViewerHandoffFormat::Bgra8) && colorManagement) {
        std::string display, view, look;
        node->getResolvedDisplayTransform(&display, &view, &look);
        const std::string working = project->getWorkingColorSpace();
        // Held by the request so that a later config cannot reuse the address the key names while it is the last one.
        const OCIO_NAMESPACE::ConstConfigRcPtr config = colorManagement->getConfig();
        key = std::to_string(reinterpret_cast<std::uintptr_t>(config.get())) + '\n' + (displayEncoded ? std::string("encoded") : working) + '\n' + display + '\n' + view + '\n' + look + '\n' + tailKey;
        processor = [colorManagement, config, working, display, view, look, tail, displayEncoded]() {
            if (displayEncoded) {
                return colorManagement->getDisplayEncodedProcessor(display, view, tail, nullptr);
            }

            return colorManagement->getDisplayProcessor(working, display, view, look, tail, nullptr);
        };
    }
    handoff->precompile(key, processFormat, processor);

    // A displayed rect spans at most the viewport and a pixel of enclosing at each edge, at the mipmap level the zoom
    // picks, and is rounded out to whole tiles at both ends.
    const int tileSize = ipow(2, appPTR->getCurrentSettings()->getViewerTilesPowerOf2());
    const auto span = [tileSize](int pixels) {
        return unsigned(((std::max(pixels, 0) + 2 + tileSize - 1) / tileSize + 1) * tileSize);
    };
    ViewerHandoffFrame largest;
    largest.width = span(width());
    largest.height = span(height());
    largest.format = (depth == eImageBitDepthByte) ? ViewerHandoffFormat::Bgra8 : ViewerHandoffFormat::Rgba32F;
    handoff->reserve(0, largest.bytes());
    // The B ring is only built once a wipe or another compositing operator shows the second input.
    if (getCompositingOperator() != eViewerCompositingOperatorNone) {
        handoff->reserve(1, largest.bytes());
    }
}

ViewerHandoffFrame
ViewerGL::handoffFrameFor(const TextureRect& roiRounded) const
{
    ViewerHandoffFrame frame;
    frame.width = (unsigned)roiRounded.width();
    frame.height = (unsigned)roiRounded.height();
    frame.format = (getBitDepth() == eImageBitDepthByte) ? ViewerHandoffFormat::Bgra8 : ViewerHandoffFormat::Rgba32F;
    frame.x = 0;
    frame.y = 0;

    return frame;
}

ViewerHandoffResult
ViewerGL::transferHandoffFrame(const GpuDeviceImagePtr& root,
                               const TextureRect& roiRounded,
                               const RectI& roi,
                               int textureIndex,
                               const std::function<ViewerHandoffResult(unsigned int glTexture, const ViewerHandoffFrame& frame)>& upload,
                               TexturePtr* texture)
{
    const ViewerHandoffFrame frame = handoffFrameFor(roiRounded);
    const Texture::DataTypeEnum dataType = (frame.format == ViewerHandoffFormat::Bgra8) ? Texture::eDataTypeByte : Texture::eDataTypeFloat;
    TextureInfo& info = _imp->displayTextures[textureIndex];
    GLTexturePtr tex = displayTextureOfType(&info.texture, dataType);
    info.roiNotRoundedToTileSize.set(roi);
    info.roiNotRoundedToTileSize.closestPo2 = roiRounded.closestPo2;
    info.roiNotRoundedToTileSize.par = roiRounded.par;
    tex->ensureTextureHasSize(roiRounded, 0);

    const ViewerHandoffResult result = upload(tex->getTexID(), frame);
    glCheckError();
    if (result) {
        *texture = tex;
        {
            QMutexLocker k(&_imp->lastRenderedImageMutex);
            info.pendingDeviceRoot = root;
        }
        // A device frame does not pass through endTransferBufferFromRAMToGPU(), and one rendered
        // outside the texture cache adds no entry, so an edit reaches the cached line here.
        _imp->viewerTab->refreshTimelineCacheLineIfStale();
    }

    return result;
}

ViewerHandoffResult
ViewerGL::transferDeviceImageToGPU(const GpuDeviceImagePtr& root,
                                   const TextureRect& roiRounded,
                                   const RectI& roi,
                                   int textureIndex,
                                   const ViewerHandoffParams& params,
                                   TexturePtr* texture)
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());
    assert(textureIndex == 0 || textureIndex == 1);

    if (!_imp->handoff) {
        ViewerHandoffResult result;
        result.reason = "rung cpu";

        return result;
    }
    ViewerHandoff& handoff = *_imp->handoff;

    const auto present = [&](unsigned int glTexture, const ViewerHandoffFrame& frame) {
        // present() refuses a frame larger than the slots it already has, so they grow first rather than costing
        // this frame a fallback.
        const std::size_t capacity = handoff.capacity(textureIndex);
        if ((capacity > 0) && (capacity < frame.bytes())) {
            if (ViewerHandoffResult grown = handoff.ensureCapacity(frame.bytes()); !grown) {
                return grown;
            }
        }

        return handoff.present(textureIndex, root, params, glTexture, frame);
    };

    return transferHandoffFrame(root, roiRounded, roi, textureIndex, present, texture);
} // ViewerGL::transferDeviceImageToGPU

ViewerHandoffResult
ViewerGL::stageDeviceImage(const GpuDeviceImagePtr& root,
                           const TextureRect& roiRounded,
                           int textureIndex,
                           const ViewerHandoffParams& params,
                           std::uint64_t* staged)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());
    assert(textureIndex == 0 || textureIndex == 1);

    if (!_imp->handoff) {
        ViewerHandoffResult result;
        result.reason = "rung cpu";

        return result;
    }

    return _imp->handoff->stage(textureIndex, root, params, handoffFrameFor(roiRounded), staged);
}

bool
ViewerGL::isStagedDeviceImageComputing(int textureIndex,
                                       std::uint64_t staged)
{
    assert(qApp && qApp->thread() == QThread::currentThread());

    return _imp->handoff && _imp->handoff->stagedComputing(textureIndex, staged);
}

ViewerHandoffResult
ViewerGL::transferStagedDeviceImageToGPU(std::uint64_t staged,
                                         const GpuDeviceImagePtr& root,
                                         const TextureRect& roiRounded,
                                         const RectI& roi,
                                         int textureIndex,
                                         TexturePtr* texture)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());
    assert(textureIndex == 0 || textureIndex == 1);

    if (!_imp->handoff) {
        ViewerHandoffResult result;
        result.reason = "rung cpu";

        return result;
    }
    ViewerHandoff& handoff = *_imp->handoff;

    const auto present = [&](unsigned int glTexture, const ViewerHandoffFrame& frame) {
        return handoff.presentStaged(textureIndex, staged, glTexture, frame);
    };

    return transferHandoffFrame(root, roiRounded, roi, textureIndex, present, texture);
}

void
ViewerGL::discardStagedDeviceImage(int textureIndex,
                                   std::uint64_t staged)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    if (_imp->handoff) {
        _imp->handoff->discardStaged(textureIndex, staged);
    }
}

void
ViewerGL::consumeCompletedHandoffReadbacks(const ViewerHandoffClaimFn& claim)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    if (_imp->handoff) {
        _imp->handoff->consumeCompletedReadbacks(claim);
    }
}
#endif // NATRON_HAVE_GPU

void
ViewerGL::clearLastRenderedImage()
{
    assert( qApp && qApp->thread() == QThread::currentThread() );

    ViewerInstance* internalNode = getInternalNode();

    for (int i = 0; i < 2; ++i) {
        for (U32 j = 0; j < _imp->displayTextures[i].lastRenderedTiles.size(); ++j) {
            _imp->displayTextures[i].lastRenderedTiles[j].reset();
        }
        {
            QMutexLocker k(&_imp->lastRenderedImageMutex);
            _imp->displayTextures[i].imageOnDemand = false;
        }
#ifdef NATRON_HAVE_GPU
        {
            QMutexLocker k(&_imp->lastRenderedImageMutex);
            for (U32 j = 0; j < _imp->displayTextures[i].lastRenderedDeviceTiles.size(); ++j) {
                _imp->displayTextures[i].lastRenderedDeviceTiles[j].reset();
            }
        }
#endif
        if (_imp->displayTextures[i].memoryHeldByLastRenderedImages > 0) {
            internalNode->unregisterPluginMemory(_imp->displayTextures[i].memoryHeldByLastRenderedImages);
            _imp->displayTextures[i].memoryHeldByLastRenderedImages = 0;
        }
    }
}

void
ViewerGL::disconnectInputTexture(int textureIndex, bool clearRoD)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert(textureIndex == 0 || textureIndex == 1);
    if (_imp->displayTextures[textureIndex].isVisible) {
        _imp->displayTextures[textureIndex].isVisible = false;
        if (clearRoD) {
            RectI r(0, 0, 0, 0);
            _imp->infoViewer[textureIndex]->setDataWindow(r);
        }
    }
    // A failed or black render uploads nothing, yet the edit behind it can leave the line stale.
    _imp->viewerTab->refreshTimelineCacheLineIfStale();
}

void
ViewerGL::refreshGain()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // Under a Viewer Process with Gain Order Before Process the gain is already in a texture's pixels.
    ViewerInstance* node = getInternalNode();
    if (!node) {
        return;
    }
    for (int i = 0; i < 2; ++i) {
        _imp->displayTextures[i].gain = node->getDisplayGain(i);
    }
}

void
ViewerGL::setGamma(double g)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->displayTextures[0].gamma = g;
    _imp->displayTextures[1].gamma = g;
}

void
ViewerGL::refreshDisplayTransform()
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());
    // A new transform gets a new chance at the shader path; the textures rendered for the 8-bit
    // fallback must then be re-rendered as float.
    if (_imp->shaderFailed.exchange(false)) {
        ViewerInstance* node = getInternalNode();
        if (node) {
            node->renderCurrentFrame(true);
        }
    }
    update();
}

void
ViewerGL::mousePressEvent(QMouseEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if (RotoLatencyProbe* probe = RotoLatencyProbe::instance()) {
        probe->noteInputEvent();
    }
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }

    _imp->viewerTab->onMousePressCalledInViewer();

    // Another press ends a held one, then is handled as usual.
    _imp->viewerTab->cancelHeldPenForPress();
    if (_imp->ms == eMouseStateHeldForOverlayMap) {
        _imp->ms = eMouseStateUndefined;
    }
    cancelShaderLightsDrag();

    if (_imp->persistentMessageToggleCapture) {
        // Another button pressed while the toggle's press is held: the capture keeps its release,
        // so a pan or zoom started here would never see one.
        e->accept();

        return;
    }
    _imp->persistentMessageLastPressToggled = handlePersistentMessageTogglePress(e);
    if (_imp->persistentMessageLastPressToggled) {
        return;
    }

    if (isOverColorSpaceInset(e->position())) {
        _imp->colorSpaceViewCapture = true;
        _imp->colorSpaceView->mousePress(e);
        e->accept();

        return;
    }

    _imp->hasMovedSincePress = false;
    _imp->pressureOnRelease = 1.;
    if ( (e->buttons() == Qt::LeftButton) && !(e->modifiers() &  Qt::MetaModifier) ) {
        _imp->pointerTypeOnPress = ePenTypeLMB;
    } else if ( (e->buttons() == Qt::RightButton) || (e->buttons() == Qt::LeftButton  && (e->modifiers() &  Qt::MetaModifier)) ) {
        _imp->pointerTypeOnPress = ePenTypeRMB;
    } else if ( (e->buttons() == Qt::MiddleButton)  || (e->buttons() == Qt::LeftButton  && (e->modifiers() &  Qt::AltModifier)) ) {
        _imp->pointerTypeOnPress = ePenTypeMMB;
    }


    ///Set focus on user click
    setFocus();

    Qt::KeyboardModifiers modifiers = e->modifiers();
    Qt::MouseButton button = e->button();

    if ( buttonDownIsLeft(e) ) {
        NodeGuiIPtr gui_i = _imp->viewerTab->getInternalNode()->getNode()->getNodeGui();
        assert(gui_i);
        NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(gui_i);
        _imp->viewerTab->getGui()->selectNode(gui);
    }

    _imp->oldClick = e->pos();
    _imp->lastMousePosition = e->pos();
    QPointF zoomPos;
    double zoomScreenPixelWidth, zoomScreenPixelHeight; // screen pixel size in zoom coordinates
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        zoomPos = _imp->zoomCtx.toZoomCoordinates( e->position().x(), e->position().y() );
        zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
        zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
    }
    RectD userRoI;
    bool userRoIEnabled;
    {
        QMutexLocker l(&_imp->userRoIMutex);
        userRoI = _imp->userRoI;
        userRoIEnabled = _imp->userRoIEnabled;
    }
    bool overlaysCaught = false;
    bool mustRedraw = false;
    bool hasPickers = _imp->viewerTab->getGui()->hasPickers();

    if (!overlaysCaught &&
        buttonDownIsLeft(e) &&
        _imp->buildUserRoIOnNextPress) {
        _imp->draggedUserRoI.x1 = zoomPos.x();
        _imp->draggedUserRoI.y1 = zoomPos.y();
        _imp->draggedUserRoI.x2 = _imp->draggedUserRoI.x1 + 1;
        _imp->draggedUserRoI.y2 = _imp->draggedUserRoI.y1 + 1;
        _imp->buildUserRoIOnNextPress = false;
        _imp->ms = eMouseStateBuildingUserRoI;
        overlaysCaught = true;
        mustRedraw = true;
    }

    if (_imp->overlay) {
        _imp->viewerTab->notifyOverlaysPenDownModifiers(e->modifiers());
    }

    // Alt + left pans unless an overlay claims the press for one of its own Alt drags.
    const bool altLeftForOverlay = !overlaysCaught && (e->buttons() == Qt::LeftButton) && (buttonMetaAlt(e) == Qt::AltModifier) && !modifierHasControl(e) && _imp->overlay && _imp->viewerTab->overlaysClaimAltPenDown(zoomPos, currentTimeForEvent(e));
    if (!overlaysCaught && !altLeftForOverlay && (buttonDownIsMiddle(e) || (((e)->buttons() == Qt::RightButton) && (buttonMetaAlt(e) == Qt::AltModifier))) && !modifierHasControl(e)) {
        // middle (or Alt + left) or Alt + right = pan
        _imp->ms = eMouseStateDraggingImage;
        overlaysCaught = true;
    }
    if ( !overlaysCaught &&
         ( ( (e->buttons() & Qt::MiddleButton) &&
             ( ( buttonMetaAlt(e) == Qt::AltModifier) || (e->buttons() & Qt::LeftButton) ) ) ||
           ( (e->buttons() & Qt::LeftButton) &&
             ( buttonMetaAlt(e) == (Qt::AltModifier | Qt::MetaModifier) ) ) ) ) {
        // Alt + middle or Left + middle or Crtl + Alt + Left = zoom
        _imp->ms = eMouseStateZoomingImage;
        overlaysCaught = true;
    }


    // process the wipe tool events before the plugin overlays
    if ( !overlaysCaught &&
         _imp->overlay &&
         isWipeHandleVisible() &&
         buttonDownIsLeft(e) &&
         _imp->isNearbyWipeCenter(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        _imp->ms = eMouseStateDraggingWipeCenter;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         _imp->overlay &&
         isWipeHandleVisible() &&
         buttonDownIsLeft(e) &&
         _imp->isNearbyWipeMixHandle(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        _imp->ms = eMouseStateDraggingWipeMixHandle;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         _imp->overlay &&
         isWipeHandleVisible() &&
         buttonDownIsLeft(e) &&
         _imp->isNearbyWipeRotateBar(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        _imp->ms = eMouseStateRotatingWipeHandle;
        overlaysCaught = true;
        mustRedraw = true;
    }

    // process plugin overlays
    if (!overlaysCaught &&
        (_imp->ms == eMouseStateUndefined) &&
        _imp->overlay) {
        bool held = false;
        overlaysCaught = _imp->viewerTab->notifyOverlaysPenDown(RenderScale::fromMipmapLevel(getCurrentMipmapLevel()), _imp->pointerTypeOnPress, e->position(), zoomPos, _imp->pressureOnPress, currentTimeForEvent(e), e->modifiers(), &held);
        if (held) {
            // The press waits for an overlay's pen map; it never falls through to the selection.
            _imp->ms = eMouseStateHeldForOverlayMap;
        } else if (overlaysCaught) {
            mustRedraw = true;
        }
    }
    if (!overlaysCaught && altLeftForOverlay) {
        _imp->ms = eMouseStateDraggingImage;
        overlaysCaught = true;
    }

    if ( !overlaysCaught &&
        isMouseShortcut(kShortcutGroupViewer, kShortcutIDMousePickColor, modifiers, button) &&
        displayingImage() ) {
        // picker with single-point selection
        _imp->pickerState = ePickerStatePoint;
        _imp->pickerReadsOutput = resolvePickOutput(_imp->viewerTab->getGui(), false);
        if (pickColor(e->position().x(), e->position().y(), _imp->pickerReadsOutput)) {
            _imp->ms = eMouseStatePickingColor;
            mustRedraw = true;
            overlaysCaught = true;
        }
        // On the press only: a position pick may start a render, which a drag would repeat per move.
        // A failed colour pick still places lastPickerPos, and a position picker reads its own input.
        _imp->viewerTab->getGui()->setPositionPickersPosition(_imp->lastPickerPos.x(), _imp->lastPickerPos.y());
    }

    if (!overlaysCaught && isMouseShortcut(kShortcutGroupViewer, kShortcutIDMousePickAlternateColor, modifiers, button) && displayingImage()) {
        // picker with single-point selection, on the source the plain shortcut does not read
        _imp->pickerState = ePickerStatePoint;
        _imp->pickerReadsOutput = resolvePickOutput(_imp->viewerTab->getGui(), true);
        if (pickColor(e->position().x(), e->position().y(), _imp->pickerReadsOutput)) {
            _imp->ms = eMouseStatePickingAlternateColor;
            mustRedraw = true;
            overlaysCaught = true;
        }
        _imp->viewerTab->getGui()->setPositionPickersPosition(_imp->lastPickerPos.x(), _imp->lastPickerPos.y());
    }

    const bool rectanglePickDefault = isMouseShortcut(kShortcutGroupViewer, kShortcutIDMouseRectanglePick, modifiers, button);
    const bool rectanglePickAlternate = isMouseShortcut(kShortcutGroupViewer, kShortcutIDMouseRectanglePickAlternate, modifiers, button);
    if (!overlaysCaught && (rectanglePickDefault || rectanglePickAlternate) && displayingImage()) {
        // start picker with rectangle selection (picked color is the average over the rectangle)
        _imp->pickerState = ePickerStateRectangle;
        _imp->pickerReadsOutput = resolvePickOutput(_imp->viewerTab->getGui(), rectanglePickAlternate);
        _imp->pickerRect.setTopLeft(zoomPos);
        _imp->pickerRect.setBottomRight(zoomPos);
        _imp->ms = eMouseStateBuildingPickerRectangle;
        mustRedraw = true;
        overlaysCaught = true;
    }
    if ( !overlaysCaught &&
         (_imp->pickerState != ePickerStateInactive) &&
         buttonDownIsLeft(e) &&
         displayingImage() ) {
        // disable picker if picker is set when clicking
        _imp->pickerState = ePickerStateInactive;
        mustRedraw = true;
        overlaysCaught = true;
    }

    if ( hasPickers && (_imp->pickerState == ePickerStateInactive) ) {
        _imp->viewerTab->getGui()->clearColorPickers();
        unsetCursor();
    }

    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoIBottomEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the bottom edge of the user ROI
        _imp->ms = eMouseStateDraggingRoiBottomEdge;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoILeftEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the left edge of the user ROI
        _imp->ms = eMouseStateDraggingRoiLeftEdge;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled && isNearByUserRoIRightEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the right edge of the user ROI
        _imp->ms = eMouseStateDraggingRoiRightEdge;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoITopEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the top edge of the user ROI
        _imp->ms = eMouseStateDraggingRoiTopEdge;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoI( (userRoI.x1 + userRoI.x2) / 2., (userRoI.y1 + userRoI.y2) / 2.,
                          zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight ) ) {
        // start dragging the midpoint of the user ROI
        _imp->ms = eMouseStateDraggingRoiCross;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoI(userRoI.x1, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the topleft corner of the user ROI
        _imp->ms = eMouseStateDraggingRoiTopLeft;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoI(userRoI.x2, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the topright corner of the user ROI
        _imp->ms = eMouseStateDraggingRoiTopRight;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoI(userRoI.x1, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the bottomleft corner of the user ROI
        _imp->ms = eMouseStateDraggingRoiBottomLeft;
        overlaysCaught = true;
        mustRedraw = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) &&
         userRoIEnabled &&
         isNearByUserRoI(userRoI.x2, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
        // start dragging the bottomright corner of the user ROI
        _imp->ms = eMouseStateDraggingRoiBottomRight;
        overlaysCaught = true;
        mustRedraw = true;
    }

    if ( !overlaysCaught &&
         buttonDownIsRight(e) ) {
        _imp->menu->exec( mapToGlobal( e->pos() ) );
        overlaysCaught = true;
    }
    if (!overlaysCaught && (e->buttons() == Qt::LeftButton) && (e->modifiers() == Qt::NoModifier) && _imp->viewerTab->canDragShaderLights()) {
        _imp->viewerTab->beginShaderLightsDrag();
        _imp->ms = eMouseStateRotatingShaderLights;
        setCursor(QCursor(Qt::SizeAllCursor));
        overlaysCaught = true;
    }
    if ( !overlaysCaught &&
         buttonDownIsLeft(e) ) {
        ///build selection rectangle
        _imp->selectionRectangle.setTopLeft(zoomPos);
        _imp->selectionRectangle.setBottomRight(zoomPos);
        _imp->lastDragStartPos = zoomPos;
        _imp->ms = eMouseStateSelecting;
        if ( !modCASIsControl(e) ) {
            Q_EMIT selectionCleared();
            mustRedraw = true;
        }
        overlaysCaught = true;
    }
    Q_UNUSED(overlaysCaught);

    if (mustRedraw) {
        update();
    }
} // mousePressEvent

void
ViewerGL::mouseReleaseEvent(QMouseEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if ( !_imp->viewerTab->getGui() ) {
        return;
    }

    if (_imp->persistentMessageToggleCapture) {
        if (e->buttons() == Qt::NoButton) {
            _imp->persistentMessageToggleCapture = false;
        }
        updatePersistentMessageToggleCursor(e->position());
        e->accept();

        return;
    }

    if (_imp->colorSpaceViewCapture) {
        if (e->buttons() == Qt::NoButton) {
            _imp->colorSpaceViewCapture = false;
        }
        if (_imp->colorSpaceView) {
            _imp->colorSpaceView->mouseRelease(e);
        }
        e->accept();

        return;
    }

    _imp->pressureOnPress = 1;
    _imp->pointerTypeOnPress = ePenTypeLMB;

    if (_imp->ms == eMouseStateHeldForOverlayMap) {
        QPointF zoomPos;
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            zoomPos = _imp->zoomCtx.toZoomCoordinates(e->position().x(), e->position().y());
        }
        if (_imp->viewerTab->queueHeldPenEvent(true, e->position(), zoomPos, _imp->pressureOnRelease, currentTimeForEvent(e))) {
            // The release ends the held gesture, which is replayed with it or was dropped. Until
            // the replay, hover motions are swallowed so that none reaches the overlays first.
            _imp->hasMovedSincePress = false;
            if (!_imp->viewerTab->hasHeldOverlayPress()) {
                _imp->ms = eMouseStateUndefined;
            }

            return;
        }
        _imp->ms = eMouseStateUndefined;
    }

    if (_imp->ms == eMouseStateBuildingPickerRectangle) {
        updateRectangleColorPicker();
    }

    if (_imp->ms == eMouseStateSelecting) {
        if (_imp->hasMovedSincePress) {
            Q_EMIT selectionRectangleChanged(true);
        }
    } else if (_imp->ms == eMouseStateBuildingUserRoI) {
        QMutexLocker k(&_imp->userRoIMutex);
        _imp->userRoI = _imp->draggedUserRoI;
    }

    bool commitRoI = false;
    bool commitWipe = false;
    switch (_imp->ms) {
    case eMouseStateDraggingRoiLeftEdge:
    case eMouseStateDraggingRoiRightEdge:
    case eMouseStateDraggingRoiTopEdge:
    case eMouseStateDraggingRoiBottomEdge:
    case eMouseStateDraggingRoiTopLeft:
    case eMouseStateDraggingRoiTopRight:
    case eMouseStateDraggingRoiBottomRight:
    case eMouseStateDraggingRoiBottomLeft:
    case eMouseStateDraggingRoiCross:
    case eMouseStateBuildingUserRoI:
        commitRoI = _imp->hasMovedSincePress;
        break;
    case eMouseStateDraggingWipeCenter:
    case eMouseStateDraggingWipeMixHandle:
    case eMouseStateRotatingWipeHandle:
        commitWipe = _imp->hasMovedSincePress;
        break;
    default:
        break;
    }

    cancelShaderLightsDrag();

    _imp->hasMovedSincePress = false;

    // Always redraw if mouse state changes (e.g. from hovering something)
    bool mustRedraw = (_imp->ms != eMouseStateUndefined);
    _imp->ms = eMouseStateUndefined;
    QPointF zoomPos;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        zoomPos = _imp->zoomCtx.toZoomCoordinates( e->position().x(), e->position().y() );
    }
    if ( _imp->viewerTab->notifyOverlaysPenUp(RenderScale::fromMipmapLevel(getCurrentMipmapLevel()), e->position(), zoomPos, currentTimeForEvent(e), _imp->pressureOnRelease) ) {
        mustRedraw = true;
    }
    if (mustRedraw) {
        update();
    }

    // The knobs' edit renders, so only a drag that changed nothing is left to render here.
    if (commitRoI) {
        RectD roi;
        {
            QMutexLocker k(&_imp->userRoIMutex);
            roi = _imp->userRoI;
        }
        _imp->renderOnPenUp = false;
        _imp->viewerTab->commitUserRoI(roi);
    }
    if (commitWipe) {
        QPointF center;
        double mixAmount, angle;
        {
            QMutexLocker l(&_imp->wipeControlsMutex);
            center = _imp->wipeCenter;
            mixAmount = _imp->mixAmount;
            angle = _imp->wipeAngle;
        }
        _imp->viewerTab->commitWipeControls(center, mixAmount, angle);
    }
    if (_imp->renderOnPenUp) {
        _imp->renderOnPenUp = false;
        getInternalNode()->renderCurrentFrame(true);
    }
} // ViewerGL::mouseReleaseEvent

void
ViewerGL::mouseMoveEvent(QMouseEvent* e)
{
    if (RotoLatencyProbe* probe = RotoLatencyProbe::instance()) {
        probe->noteInputEvent();
    }
    if (_imp->persistentMessageToggleCapture) {
        e->accept();

        return;
    }
    if (_imp->colorSpaceViewCapture && _imp->colorSpaceView) {
        _imp->colorSpaceView->mouseMove(e);
        e->accept();

        return;
    }
    // Rounded as e->pos() is on the press, so that a move measures its travel from the same pixel.
    const QPoint pos = e->position().toPoint();
    if (!penMotionInternal(pos.x(), pos.y(), /*pressure=*/1., currentTimeForEvent(e), e)) {
        QOpenGLWidget::mouseMoveEvent(e);
    }
    // After the viewer's own hover handling, which sets cursors of its own on every move.
    if (e->buttons() == Qt::NoButton) {
        updatePersistentMessageToggleCursor(e->position());
    }
} // mouseMoveEvent

void
ViewerGL::tabletEvent(QTabletEvent* e)
{
    if (RotoLatencyProbe* probe = RotoLatencyProbe::instance()) {
        probe->noteInputEvent();
    }
    if (_imp->colorSpaceViewCapture || isOverColorSpaceInset(e->position())) {
        // Ignored, the event comes back as a mouse event, which the colour space view handles.
        e->ignore();

        return;
    }
    if (_imp->persistentMessageToggleCapture || (((e->type() == QEvent::TabletPress) || (e->buttons() == Qt::NoButton)) && isOverPersistentMessageToggle(e->position()))) {
        // Ignored, the event comes back as a mouse event, which toggles the banner.
        e->ignore();

        return;
    }
    if (e->type() == QEvent::TabletPress) {
        _imp->persistentMessageLastPressToggled = false;
    }
    qreal pressure = e->pressure();
    if (pressure <= 0.) {
        // Some tablets seem to return pressure between -0.5 and 0.5
        // This is probably a Qt bug, see https://github.com/MrKepzie/Natron/issues/1697
        pressure += 1.;
    }
    switch ( e->type() ) {
    case QEvent::TabletPress: {
        switch ( e->pointerType() ) {
        case QPointingDevice::PointerType::Cursor:
            _imp->pointerTypeOnPress  = ePenTypeCursor;
            break;
        case QPointingDevice::PointerType::Eraser:
            _imp->pointerTypeOnPress  = ePenTypeEraser;
            break;
        case QPointingDevice::PointerType::Pen:
        default:
            _imp->pointerTypeOnPress  = ePenTypePen;
            break;
        }
        _imp->pressureOnPress = pressure;
        QOpenGLWidget::tabletEvent(e);
        break;
    }
    case QEvent::TabletRelease: {
        _imp->pressureOnRelease = pressure;
        QOpenGLWidget::tabletEvent(e);
        break;
    }
    case QEvent::TabletMove: {
        const QPoint pos = e->position().toPoint();
        if (!penMotionInternal(pos.x(), pos.y(), pressure, currentTimeForEvent(e), e)) {
            QOpenGLWidget::tabletEvent(e);
        } else {
            e->accept();
        }
        break;
    }
    default:
        break;
    }
}

bool
ViewerGL::penMotionInternal(int x,
                            int y,
                            double pressure,
                            double timestamp,
                            QInputEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    ///The app is closing don't do anything
    Gui* gui = _imp->viewerTab->getGui();
    if ( !gui || !getInternalNode() ) {
        return false;
    }

    _imp->hasMovedSincePress = true;

    QPointF zoomPos;

    // if the picker was deselected, this fixes the picer State
    // (see issue #133 https://github.com/MrKepzie/Natron/issues/133 )
    // Edited: commented-out we need the picker state to be active even if there are no color pickers active because parametric
    // parameters may use it
    //if ( !gui->hasPickers() ) {
    //    _imp->pickerState = ePickerStateInactive;
    //}

    QPointF texelPos;
    double zoomScreenPixelWidth, zoomScreenPixelHeight; // screen pixel size in zoom coordinates
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        zoomPos = _imp->zoomCtx.toZoomCoordinates(x, y);
        texelPos = _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(x, y);
        zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
        zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
    }

    updateInfoWidgetColorPicker(texelPos, QPoint(x, y));
    if ( _imp->viewerTab->isViewersSynchroEnabled() ) {
        const std::list<ViewerTab*>& allViewers = gui->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = allViewers.begin(); it != allViewers.end(); ++it) {
            if ( (*it)->getViewer() != this ) {
                (*it)->getViewer()->updateInfoWidgetColorPicker(texelPos, QPoint(x, y));
            }
        }
    }

    if (_imp->ms == eMouseStateHeldForOverlayMap) {
        // While a press waits for its overlay's pen map, its motions are queued behind it, and
        // after its release hover motions are swallowed. Once the gesture was replayed or
        // dropped, they go to the overlays as usual.
        if (_imp->viewerTab->queueHeldPenEvent(false, QPointF(x, y), zoomPos, pressure, timestamp)) {
            _imp->lastMousePosition = QPoint(x, y);

            return true;
        }
        _imp->ms = eMouseStateUndefined;
    }

    //update the cursor if it is hovering an overlay and we're not dragging the image
    bool userRoIEnabled;
    RectD userRoI;
    {
        QMutexLocker l(&_imp->userRoIMutex);
        userRoI = _imp->userRoI;
        userRoIEnabled = _imp->userRoIEnabled;
    }
    bool mustRedraw = false;
    bool wasHovering = _imp->hs != eHoverStateNothing;
    bool cursorSet = false;
    if ( (_imp->ms != eMouseStateDraggingImage) && _imp->overlay ) {
        _imp->hs = eHoverStateNothing;
        if ( isWipeHandleVisible() && _imp->isNearbyWipeCenter(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
            setCursor( QCursor(Qt::SizeAllCursor) );
            cursorSet = true;
        } else if ( isWipeHandleVisible() && _imp->isNearbyWipeMixHandle(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
            _imp->hs = eHoverStateWipeMix;
            mustRedraw = true;
        } else if ( isWipeHandleVisible() && _imp->isNearbyWipeRotateBar(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
            _imp->hs = eHoverStateWipeRotateHandle;
            mustRedraw = true;
        } else if (userRoIEnabled) {
            if ( isNearByUserRoIBottomEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight)
                 || isNearByUserRoITopEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight)
                 || ( _imp->ms == eMouseStateDraggingRoiBottomEdge)
                 || ( _imp->ms == eMouseStateDraggingRoiTopEdge) ) {
                setCursor( QCursor(Qt::SizeVerCursor) );
                cursorSet = true;
            } else if ( isNearByUserRoILeftEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight)
                        || isNearByUserRoIRightEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight)
                        || ( _imp->ms == eMouseStateDraggingRoiLeftEdge)
                        || ( _imp->ms == eMouseStateDraggingRoiRightEdge) ) {
                setCursor( QCursor(Qt::SizeHorCursor) );
                cursorSet = true;
            } else if ( isNearByUserRoI( (userRoI.x1 + userRoI.x2) / 2, (userRoI.y1 + userRoI.y2) / 2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight )
                        || ( _imp->ms == eMouseStateDraggingRoiCross) ) {
                setCursor( QCursor(Qt::SizeAllCursor) );
                cursorSet = true;
            } else if ( isNearByUserRoI(userRoI.x2, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                        isNearByUserRoI(userRoI.x1, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                        ( _imp->ms == eMouseStateDraggingRoiBottomRight) ||
                        ( _imp->ms == eMouseStateDraggingRoiTopLeft) ) {
                setCursor( QCursor(Qt::SizeFDiagCursor) );
                cursorSet = true;
            } else if ( isNearByUserRoI(userRoI.x1, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                        isNearByUserRoI(userRoI.x2, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                        ( _imp->ms == eMouseStateDraggingRoiBottomLeft) ||
                        ( _imp->ms == eMouseStateDraggingRoiTopRight) ) {
                setCursor( QCursor(Qt::SizeBDiagCursor) );
                cursorSet = true;
            }
        }
    }

    if ( (_imp->hs == eHoverStateNothing) && wasHovering ) {
        mustRedraw = true;
    }

    QPoint newClick(x, y);
    QPoint oldClick = _imp->oldClick;
    QPointF newClick_opengl, oldClick_opengl, oldPosition_opengl;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        newClick_opengl = _imp->zoomCtx.toZoomCoordinates( newClick.x(), newClick.y() );
        oldClick_opengl = _imp->zoomCtx.toZoomCoordinates( oldClick.x(), oldClick.y() );
        oldPosition_opengl = _imp->zoomCtx.toZoomCoordinates( _imp->lastMousePosition.x(), _imp->lastMousePosition.y() );
    }
    double dx = ( oldClick_opengl.x() - newClick_opengl.x() );
    double dy = ( oldClick_opengl.y() - newClick_opengl.y() );
    double dxSinceLastMove = ( oldPosition_opengl.x() - newClick_opengl.x() );
    double dySinceLastMove = ( oldPosition_opengl.y() - newClick_opengl.y() );
    bool overlaysCaughtByPlugin = false;
    switch (_imp->ms) {
    case eMouseStateDraggingImage: {
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            _imp->zoomCtx.translate(dx, dy);
            _imp->zoomOrPannedSinceLastFit = true;
        }
        _imp->oldClick = newClick;

        if ( _imp->viewerTab->isViewersSynchroEnabled() ) {
            _imp->viewerTab->synchronizeOtherViewersProjection();
        }

        checkIfViewPortRoIValidOrRender();

        //  else {
        mustRedraw = true;
        // }
        // no need to update the color picker or mouse posn: they should be unchanged
        break;
    }
    case eMouseStateZoomingImage: {
        double zoomFactor;
        int delta = 2 * ( ( x - _imp->lastMousePosition.x() ) - ( y - _imp->lastMousePosition.y() ) );
        double scaleFactor = std::pow(NATRON_WHEEL_ZOOM_PER_DELTA, delta); // no need to use ipow() here, because the result is not cast to int
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            _imp->zoomCtx.zoom(oldClick_opengl.x(), oldClick_opengl.y(), scaleFactor);
            zoomFactor = _imp->zoomCtx.factor();
        }
        _imp->zoomOrPannedSinceLastFit = true;
        int zoomValue = (int)(100 * zoomFactor);
        if (zoomValue == 0) {
            zoomValue = 1;     // sometimes, floor(100*0.01) makes 0
        }
        assert(zoomValue > 0);
        Q_EMIT zoomChanged(zoomValue);

        if ( _imp->viewerTab->isViewersSynchroEnabled() ) {
            _imp->viewerTab->synchronizeOtherViewersProjection();
        }

        //_imp->oldClick = newClick; // don't update oldClick! this is the zoom center
        _imp->viewerTab->getInternalNode()->renderCurrentFrame(true);

        //  else {
        mustRedraw = true;
        // }
        // no need to update the color picker or mouse posn: they should be unchanged
        break;
    }
    case eMouseStateDraggingRoiBottomEdge: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.y1 - dySinceLastMove) < _imp->userRoI.y2 ) {
            _imp->userRoI.y1 -= dySinceLastMove;
            l.unlock();
            if ( displayingImage() ) {
                _imp->renderOnPenUp = true;
            }
            mustRedraw = true;
        }
        break;
    }
    case eMouseStateDraggingRoiLeftEdge: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.x1 - dxSinceLastMove) < _imp->userRoI.x2 ) {
            _imp->userRoI.x1 -= dxSinceLastMove;
            l.unlock();
            if ( displayingImage() ) {
                _imp->renderOnPenUp = true;
            }
            mustRedraw = true;
        }
        break;
    }
    case eMouseStateDraggingRoiRightEdge: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.x2 - dxSinceLastMove) > _imp->userRoI.x1 ) {
            _imp->userRoI.x2 -= dxSinceLastMove;
            l.unlock();
            if ( displayingImage() ) {
                _imp->renderOnPenUp = true;
            }
            mustRedraw = true;
        }
        break;
    }
    case eMouseStateDraggingRoiTopEdge: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.y2 - dySinceLastMove) > _imp->userRoI.y1 ) {
            _imp->userRoI.y2 -= dySinceLastMove;
            l.unlock();
            if ( displayingImage() ) {
                _imp->renderOnPenUp = true;
            }
            mustRedraw = true;
        }
        break;
    }
    case eMouseStateDraggingRoiCross: {
        {
            QMutexLocker l(&_imp->userRoIMutex);
            _imp->userRoI.translate(-dxSinceLastMove, -dySinceLastMove);
        }
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingRoiTopLeft: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.y2 - dySinceLastMove) > _imp->userRoI.y1 ) {
            _imp->userRoI.y2 -= dySinceLastMove;
        }
        if ( (_imp->userRoI.x1 - dxSinceLastMove) < _imp->userRoI.x2 ) {
            _imp->userRoI.x1 -= dxSinceLastMove;
        }
        l.unlock();
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingRoiTopRight: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.y2 - dySinceLastMove) > _imp->userRoI.y1 ) {
            _imp->userRoI.y2 -= dySinceLastMove;
        }
        if ( (_imp->userRoI.x2 - dxSinceLastMove) > _imp->userRoI.x1 ) {
            _imp->userRoI.x2 -= dxSinceLastMove;
        }
        l.unlock();
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingRoiBottomRight: {
        QMutexLocker l(&_imp->userRoIMutex);
        if ( (_imp->userRoI.x2 - dxSinceLastMove) > _imp->userRoI.x1 ) {
            _imp->userRoI.x2 -= dxSinceLastMove;
        }
        if ( (_imp->userRoI.y1 - dySinceLastMove) < _imp->userRoI.y2 ) {
            _imp->userRoI.y1 -= dySinceLastMove;
        }
        l.unlock();
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingRoiBottomLeft: {
        if ( (_imp->userRoI.y1 - dySinceLastMove) < _imp->userRoI.y2 ) {
            _imp->userRoI.y1 -= dySinceLastMove;
        }
        if ( (_imp->userRoI.x1 - dxSinceLastMove) < _imp->userRoI.x2 ) {
            _imp->userRoI.x1 -= dxSinceLastMove;
        }
        _imp->userRoIMutex.unlock();
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateBuildingUserRoI: {
        if ( (_imp->draggedUserRoI.x2 - dxSinceLastMove) > _imp->draggedUserRoI.x1 ) {
            _imp->draggedUserRoI.x2 -= dxSinceLastMove;
        }
        if ( (_imp->draggedUserRoI.y1 - dySinceLastMove) < _imp->draggedUserRoI.y2 ) {
            _imp->draggedUserRoI.y1 -= dySinceLastMove;
        }
        if ( displayingImage() ) {
            _imp->renderOnPenUp = true;
        }
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingWipeCenter: {
        QMutexLocker l(&_imp->wipeControlsMutex);
        _imp->wipeCenter.rx() -= dxSinceLastMove;
        _imp->wipeCenter.ry() -= dySinceLastMove;
        mustRedraw = true;
        break;
    }
    case eMouseStateDraggingWipeMixHandle: {
        QMutexLocker l(&_imp->wipeControlsMutex);
        double angle = std::atan2( zoomPos.y() - _imp->wipeCenter.y(), zoomPos.x() - _imp->wipeCenter.x() );
        double prevAngle = std::atan2( oldPosition_opengl.y() - _imp->wipeCenter.y(),
                                       oldPosition_opengl.x() - _imp->wipeCenter.x() );
        _imp->mixAmount -= (angle - prevAngle);
        _imp->mixAmount = std::max( 0., std::min(_imp->mixAmount, 1.) );
        mustRedraw = true;
        break;
    }
    case eMouseStateRotatingWipeHandle: {
        QMutexLocker l(&_imp->wipeControlsMutex);
        double angle = std::atan2( zoomPos.y() - _imp->wipeCenter.y(), zoomPos.x() - _imp->wipeCenter.x() );
        _imp->wipeAngle = angle;
        double closestPI2 = M_PI_2 * std::floor(_imp->wipeAngle / M_PI_2 + 0.5);
        if (std::fabs(_imp->wipeAngle - closestPI2) < 0.1) {
            // snap to closest multiple of PI / 2.
            _imp->wipeAngle = closestPI2;
        }

        mustRedraw = true;
        break;
    }
    case eMouseStatePickingColor:
    case eMouseStatePickingAlternateColor: {
        pickColor(newClick.x(), newClick.y(), _imp->pickerReadsOutput);
        mustRedraw = true;
        break;
    }
    case eMouseStateBuildingPickerRectangle: {
        QPointF btmRight = _imp->pickerRect.bottomRight();
        btmRight.rx() -= dxSinceLastMove;
        btmRight.ry() -= dySinceLastMove;
        _imp->pickerRect.setBottomRight(btmRight);
        mustRedraw = true;
        break;
    }
    case eMouseStateRotatingShaderLights: {
        // A move with the left button up means the release went elsewhere.
        const QSinglePointEvent* pointer = dynamic_cast<const QSinglePointEvent*>(e);
        if (pointer && !(pointer->buttons() & Qt::LeftButton)) {
            cancelShaderLightsDrag();
            break;
        }
        _imp->viewerTab->dragShaderLights(x - oldClick.x(), y - oldClick.y());
        cursorSet = true;
        break;
    }
    case eMouseStateSelecting: {
        _imp->refreshSelectionRectangle(zoomPos);
        mustRedraw = true;
        Q_EMIT selectionRectangleChanged(false);
    }; break;
    default: {
        QPointF localPos(x, y);
        if ( _imp->overlay &&
             _imp->viewerTab->notifyOverlaysPenMotion(RenderScale::fromMipmapLevel(getCurrentMipmapLevel()), localPos, zoomPos, pressure, timestamp)) {
            mustRedraw = true;
            overlaysCaughtByPlugin = true;
        }
        break;
    }
    } // switch

    if (mustRedraw) {
        update();
    }
    _imp->lastMousePosition = newClick;
    if (!cursorSet) {
        if ( _imp->viewerTab->getGui()->hasPickers() ) {
            setCursor( appPTR->getColorPickerCursor() );
            _imp->setColorPickerCursor = true;
        } else if (!overlaysCaughtByPlugin && _imp->setColorPickerCursor) {
            unsetCursor();
            _imp->setColorPickerCursor = false;
        }
    }

    return true;
} // ViewerGL::penMotionInternal

void
ViewerGL::mouseDoubleClickEvent(QMouseEvent* e)
{
    // Qt sends the second press of a double click here: it ends a held press like any press.
    _imp->viewerTab->cancelHeldPenForPress();
    if (_imp->ms == eMouseStateHeldForOverlayMap) {
        _imp->ms = eMouseStateUndefined;
    }
    cancelShaderLightsDrag();
    if (_imp->persistentMessageToggleCapture) {
        e->accept();

        return;
    }
    if (_imp->persistentMessageLastPressToggled) {
        // The first press already toggled, which may have moved the hit rect away from the pointer;
        // the second press belongs to the same click on the banner and toggles nothing more.
        _imp->persistentMessageLastPressToggled = false;
        _imp->persistentMessageToggleCapture = true;
        e->accept();

        return;
    }
    if (handlePersistentMessageTogglePress(e)) {
        return;
    }
    if (isOverColorSpaceInset(e->position())) {
        e->accept();

        return;
    }
    QPointF pos_opengl;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        pos_opengl = _imp->zoomCtx.toZoomCoordinates( e->position().x(), e->position().y() );
    }
    if ( _imp->viewerTab->notifyOverlaysPenDoubleClick(RenderScale::fromMipmapLevel(getCurrentMipmapLevel()), e->position(), pos_opengl) ) {
        update();
    } else if ((e->button() == Qt::LeftButton) && (e->modifiers() == Qt::NoModifier) && _imp->viewerTab->canDragShaderLights()) {
        _imp->viewerTab->resetShaderLights();
        // The base handler would pass this on as a press, which would open a new lights drag.
        e->accept();

        return;
    }
    QOpenGLWidget::mouseDoubleClickEvent(e);
}

QPointF
ViewerGL::toZoomCoordinates(const QPointF& position) const
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    return _imp->zoomCtx.toZoomCoordinates( position.x(), position.y() );
}

QPointF
ViewerGL::toZoomCoordinatesAtPixelCentre(const QPointF& position) const
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    return _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(position.x(), position.y());
}

QPointF
ViewerGL::toWidgetCoordinates(const QPointF& position) const
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    return _imp->zoomCtx.toWidgetCoordinates( position.x(), position.y() );
}

void
ViewerGL::getTopLeftAndBottomRightInZoomCoords(QPointF* topLeft,
                                               QPointF* bottomRight) const
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    *topLeft = _imp->zoomCtx.toZoomCoordinates(0, 0);
    *bottomRight = _imp->zoomCtx.toZoomCoordinates(_imp->zoomCtx.screenWidth() - 1, _imp->zoomCtx.screenHeight() - 1);
}

// used to update the information bar at the bottom of the viewer (not for the ctrl-click color picker)
void
ViewerGL::updateColorPicker(int textureIndex,
                            int x,
                            int y)
{
    if ( (_imp->pickerState != ePickerStateInactive) || !_imp->viewerTab || !_imp->viewerTab->getGui() || _imp->viewerTab->getGui()->isGUIFrozen() ) {
        return;
    }

    const std::list<Histogram*>& histograms = _imp->viewerTab->getGui()->getHistograms();

    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( !displayingImage() ) {
        for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
            if ( (*it)->getViewerTextureInputDisplayed() == textureIndex ) {
                (*it)->hideViewerCursor();
            }
        }
        if ( _imp->infoViewer[textureIndex]->colorVisible() ) {
            _imp->infoViewer[textureIndex]->hideColorInfo();
        }
        if (textureIndex == 0) {
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
        return;
    }


    QPoint pos;
    bool xInitialized = false;
    bool yInitialized = false;
    if (x != std::numeric_limits<int>::max()) {
        xInitialized = true;
        pos.setX(x);
    }
    if (y != std::numeric_limits<int>::max()) {
        yInitialized = true;
        pos.setY(y);
    }

    QPointF imgPosCanonical;
    if (!xInitialized || !yInitialized) {
        if ( !_imp->viewerTab->isViewersSynchroEnabled() ) {
            pos = mapFromGlobal( QCursor::pos() );
            QMutexLocker l(&_imp->zoomCtxMutex);
            imgPosCanonical = _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(pos.x(), pos.y());
        } else {
            ViewerTab* masterViewer = getViewerTab()->getGui()->getMasterSyncViewer();
            if (masterViewer) {
                pos = masterViewer->getViewer()->mapFromGlobal( QCursor::pos() );
                imgPosCanonical = masterViewer->getViewer()->toZoomCoordinatesAtPixelCentre(pos);
            } else {
                pos = mapFromGlobal( QCursor::pos() );
                QMutexLocker l(&_imp->zoomCtxMutex);
                imgPosCanonical = _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(pos.x(), pos.y());
            }
        }
    } else {
        QMutexLocker l(&_imp->zoomCtxMutex);
        imgPosCanonical = _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(pos.x(), pos.y());
    }

    float r, g, b, a;
    bool picked = false;
    bool fromInput = false;
    RectD formatCanonical = getCanonicalFormat(textureIndex);
    unsigned int mmLevel;
    if (_imp->displaysImageAt(textureIndex, imgPosCanonical.x(), imgPosCanonical.y())) {
        if ( (pos.x() >= 0) && ( pos.x() < width() ) &&
             (pos.y() >= 0) && ( pos.y() < height() ) ) {
            ///if the clip to project format is enabled, make sure it is in the project format too
            bool clipping = isClippingImageToFormat();
            if ( !clipping ||
                 ( ( imgPosCanonical.x() >= formatCanonical.left() ) &&
                   ( imgPosCanonical.x() < formatCanonical.right() ) &&
                   ( imgPosCanonical.y() >= formatCanonical.bottom() ) &&
                   ( imgPosCanonical.y() < formatCanonical.top() ) ) ) {
                //imgPos must be in canonical coordinates
                picked = pickColorAt(imgPosCanonical.x(), imgPosCanonical.y(), textureIndex, resolvePickOutput(_imp->viewerTab->getGui(), false), &r, &g, &b, &a, &mmLevel, &fromInput);
            }
        }
    }
    if (!picked) {
        _imp->infoViewer[textureIndex]->setColorValid(false);
        if (textureIndex == 0) {
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    } else {
        _imp->infoViewer[textureIndex]->setColorApproximated(mmLevel > 0);
        _imp->infoViewer[textureIndex]->setColorValid(true);
        if ( !_imp->infoViewer[textureIndex]->colorVisible() ) {
            _imp->infoViewer[textureIndex]->showColorInfo();
        }
        _imp->infoViewer[textureIndex]->setColorSource(fromInput, !fromInput && bool(getInternalNode()->getPreProcessImage(textureIndex)));
        _imp->infoViewer[textureIndex]->setColor(r, g, b, a);

        if (textureIndex == 0) {
            OfxRGBAColourD interactColor = {r,g,b,a};
            setParametricParamsPickerColor(interactColor, true, true);
        }

        std::vector<double> colorVec(4);
        colorVec[0] = r;
        colorVec[1] = g;
        colorVec[2] = b;
        colorVec[3] = a;
        for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
            if ( (*it)->getViewerTextureInputDisplayed() == textureIndex ) {
                (*it)->setViewerCursor(colorVec);
            }
        }
    }
} // updateColorPicker

void
ViewerGL::setParametricParamsPickerColor(const OfxRGBAColourD& color, bool setColor, bool hasColor)
{
    if (!_imp->viewerTab->getGui()) {
        return;
    }
    const std::list<DockablePanel*>& panels = _imp->viewerTab->getGui()->getVisiblePanels();
    for (std::list<DockablePanel*>::const_iterator it = panels.begin(); it != panels.end(); ++it) {
        NodeSettingsPanel* nodePanel = dynamic_cast<NodeSettingsPanel*>(*it);
        if (!nodePanel) {
            continue;
        }
        NodeGuiPtr node = nodePanel->getNode();
        if (!node) {
            continue;
        }
        node->getNode()->getEffectInstance()->setInteractColourPicker_public(color, setColor, hasColor);
    }
}

bool
ViewerGL::checkIfViewPortRoIValidOrRenderForInput(int texIndex)
{
    // No texture until initializeGL(), which asks for the frame itself.
    if (!_imp->displayTextures[texIndex].texture) {
        return true;
    }

    unsigned int mipmapLevel = std::max(getInternalNode()->getMipmapLevelFromZoomFactor(), getInternalNode()->getMipmapLevel());
    int closestPo2 = 1 << mipmapLevel;
    if (closestPo2 != _imp->displayTextures[texIndex].texture->getTextureRect().closestPo2) {
        return false;
    }
    RectI roiNotRounded;
    RectI roi = getImageRectangleDisplayedRoundedToTileSize(texIndex, _imp->displayTextures[texIndex].rod, _imp->displayTextures[texIndex].texture->getTextureRect().par, mipmapLevel, 0, 0, 0, &roiNotRounded);
    const RectI& currentTexRoi = _imp->displayTextures[texIndex].texture->getTextureRect();
    if (!currentTexRoi.contains(roi)) {
        return false;
    }
    _imp->displayTextures[texIndex].roiNotRoundedToTileSize.set(roiNotRounded);

    return true;
}

void
ViewerGL::checkIfViewPortRoIValidOrRender()
{
    for (int i = 0; i < 2; ++i) {
        if ( !checkIfViewPortRoIValidOrRenderForInput(i) ) {
            if ( !getViewerTab()->getGui()->getApp()->getProject()->isLoadingProject() ) {
                ViewerInstance* viewer = getInternalNode();
                assert(viewer);
                if (viewer) {
                    viewer->getRenderEngine()->abortRenderingAutoRestart();
                    viewer->renderCurrentFrame(true);
                }
            }
            break;
        }
    }
}

void
ViewerGL::wheelEvent(QWheelEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if (!_imp->viewerTab) {
        return QOpenGLWidget::wheelEvent(e);
    }
    if (isOverColorSpaceInset(e->position())) {
        if (!_imp->colorSpaceView->wheel(e)) {
            e->ignore();
        }

        return;
    }

    // delta=120 is a standard wheel mouse click, but mice may be more accurate
    // - Apple Trackpad has an accuracy of delta=2
    // - Apple Magic Mouse has an accuracy of delta=2
    // - Apple Mighty Mouse has an accuracy of delta=28
    // - Logitech Wheel Mouse has an accuracy of delta=120
    // The Qt Unit is 8 deltas per degree.
    // delta/2 gives a reasonable value in pixels (for panning, etc).

    // Overlays get the wheel first, except Control's frame seek; the viewer zooms only when none
    // consumes it.
    if ((e->angleDelta().y() != 0) && !modCASIsControl(e)) {
        const QPointF zoomPos = toZoomCoordinates(e->position());
        if (_imp->viewerTab->notifyOverlaysWheel(RenderScale::fromMipmapLevel(getCurrentMipmapLevel()), e->position(), zoomPos,
                                                 e->angleDelta().y() / 120., e->modifiers())) {
            update();

            return;
        }
    }

    // frame seeking works both with horizontal and vertical wheel + control modifier
    if ( modCASIsControl(e) ) {
        const int delta_max = 28;
        // threshold delta to the range -delta_max..delta_max
        int delta = std::max( -delta_max, std::min(e->angleDelta().y(), delta_max) );

        _imp->wheelDeltaSeekFrame += delta;
        if (_imp->wheelDeltaSeekFrame <= -delta_max) {
            _imp->wheelDeltaSeekFrame += delta_max;
            _imp->viewerTab->nextFrame();
        } else if (_imp->wheelDeltaSeekFrame >= delta_max) {
            _imp->wheelDeltaSeekFrame -= delta_max;
            _imp->viewerTab->previousFrame();
        }

        return;
    }

    if (e->angleDelta().x() != 0) {
        // we only handle vertical motion for zooming
        return QOpenGLWidget::wheelEvent(e);
    }


    Gui* gui = _imp->viewerTab->getGui();
    if (!gui) {
        return QOpenGLWidget::wheelEvent(e);
    }

    NodeGuiIPtr nodeGui_i = _imp->viewerTab->getInternalNode()->getNode()->getNodeGui();
    NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(nodeGui_i);
    gui->selectNode(nodeGui);

    double oldZoomFactor, zoomFactor;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        oldZoomFactor = _imp->zoomCtx.factor();
        // Fit, the menu or the +/- actions moved the zoom since the last wheel step.
        if (std::fabs(oldZoomFactor - _imp->wheelZoomFactor) > 1e-9 * oldZoomFactor) {
            _imp->wheelZoomRaw = oldZoomFactor;
        }
        const ViewerWheelZoom z = wheelZoomSnap(_imp->wheelZoomRaw, std::pow(NATRON_WHEEL_ZOOM_PER_DELTA, e->angleDelta().y()),
                                                _imp->zoomCtx.minFactor(), _imp->zoomCtx.maxFactor());
        _imp->wheelZoomRaw = z.raw;
        if (z.factor != oldZoomFactor) {
            const QPointF zoomCenter = _imp->zoomCtx.toZoomCoordinates(e->position().x(), e->position().y());
            _imp->zoomCtx.zoom(zoomCenter.x(), zoomCenter.y(), z.factor / oldZoomFactor);
            _imp->zoomOrPannedSinceLastFit = true;
        }
        zoomFactor = _imp->zoomCtx.factor();
        _imp->wheelZoomFactor = zoomFactor;
    }
    if (zoomFactor != oldZoomFactor) {
        onZoomStepped(oldZoomFactor, zoomFactor);
    }
}

void
ViewerGL::stepZoomPresets(int steps,
                          const QPointF& pivot)
{
    assert(qApp && qApp->thread() == QThread::currentThread());

    double oldZoomFactor, zoomFactor;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        oldZoomFactor = _imp->zoomCtx.factor();
        const double target = stepZoomPreset(oldZoomFactor, steps, _imp->zoomCtx.minFactor(), _imp->zoomCtx.maxFactor());
        if (target == oldZoomFactor) {
            return;
        }
        const QPointF zoomCenter = _imp->zoomCtx.toZoomCoordinates(pivot.x(), pivot.y());
        _imp->zoomCtx.zoom(zoomCenter.x(), zoomCenter.y(), target / oldZoomFactor);
        zoomFactor = _imp->zoomCtx.factor();
        _imp->zoomOrPannedSinceLastFit = true;
    }
    onZoomStepped(oldZoomFactor, zoomFactor);
}

void
ViewerGL::onZoomStepped(double oldZoomFactor,
                        double zoomFactor)
{
    const unsigned int oldMipmapLevel = oldZoomFactor >= 1 ? 0 : -std::ceil(std::log(oldZoomFactor) / M_LN2);
    const unsigned int newMipmapLevel = zoomFactor >= 1 ? 0 : -std::ceil(std::log(zoomFactor) / M_LN2);
    Q_EMIT zoomChanged(std::max(1, (int)std::lround(100 * zoomFactor)));

    if (_imp->viewerTab && _imp->viewerTab->isViewersSynchroEnabled()) {
        _imp->viewerTab->synchronizeOtherViewersProjection();
    }

    checkIfViewPortRoIValidOrRender();

    ///Clear green cached line so the user doesn't expect to see things in the cache
    ///since we're changing the zoom factor
    if (_imp->viewerTab && oldMipmapLevel != newMipmapLevel) {
        _imp->viewerTab->clearTimelineCacheLine();
    }
    update();
}

void
ViewerGL::zoomSlot(double v)
{
    zoomSlot( (int)( std::floor(v + 0.5) ) );
}

void
ViewerGL::zoomSlot(int v)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    assert(v > 0);
    double newZoomFactor = v / 100.;
    unsigned int oldMipmapLevel, newMipmapLevel;
    //newMipmapLevel = std::log( newZoomFactor >= 1 ? 1 :
    //                           std::pow( 2, -std::ceil(std::log(newZoomFactor) / M_LN2) ) ) / M_LN2;
    newMipmapLevel = newZoomFactor >= 1 ? 0 : -std::ceil(std::log(newZoomFactor) / M_LN2);
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        //oldMipmapLevel = std::log( _imp->zoomCtx.factor() >= 1 ? 1 :
        //                           std::pow( 2, -std::ceil(std::log( _imp->zoomCtx.factor() ) / M_LN2) ) ) / M_LN2;
        oldMipmapLevel = _imp->zoomCtx.factor() >= 1 ? 0 : -std::ceil(std::log( _imp->zoomCtx.factor() ) / M_LN2);
        double scale = newZoomFactor / _imp->zoomCtx.factor();
        double centerX = ( _imp->zoomCtx.left() + _imp->zoomCtx.right() ) / 2.;
        double centerY = ( _imp->zoomCtx.top() + _imp->zoomCtx.bottom() ) / 2.;
        _imp->zoomCtx.zoom(centerX, centerY, scale);
        _imp->zoomOrPannedSinceLastFit = true;
    }
    ///Clear green cached line so the user doesn't expect to see things in the cache
    ///since we're changing the zoom factor
    if (newMipmapLevel != oldMipmapLevel) {
        _imp->viewerTab->clearTimelineCacheLine();
    }

    checkIfViewPortRoIValidOrRender();
    // The projection changed even when the textures still cover the viewport and no render follows.
    update();
}

void
ViewerGL::fitImageToFormat()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // size in Canonical = Zoom coordinates !
    double w, h;
    const RectD& tex0Format = _imp->displayTextures[0].format;
    if (tex0Format.isNull()) {
        return;
    }
    w = tex0Format.width();
    h = tex0Format.height();

    if (w <= 0 || h <= 0) {
        return;
    }

    double old_zoomFactor;
    double zoomFactor;
    unsigned int oldMipmapLevel, newMipmapLevel;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        old_zoomFactor = _imp->zoomCtx.factor();
        //oldMipmapLevel = std::log( old_zoomFactor >= 1 ? 1 :
        //                           std::pow( 2, -std::ceil(std::log(old_zoomFactor) / M_LN2) ) ) / M_LN2;
        oldMipmapLevel = old_zoomFactor >= 1 ? 0 : -std::ceil(std::log(old_zoomFactor) / M_LN2);

        // set the PAR first
        //_imp->zoomCtx.setZoom(0., 0., 1., 1.);
        // leave 4% of margin around
        _imp->zoomCtx.fit(-0.02 * w, 1.02 * w, -0.02 * h, 1.02 * h);
        zoomFactor = _imp->zoomCtx.factor();
    }
    _imp->zoomOrPannedSinceLastFit = false;
    //newMipmapLevel = std::log( zoomFactor >= 1 ? 1 :
    //                           std::pow( 2, -std::ceil(std::log(zoomFactor) / M_LN2) ) ) / M_LN2;
    newMipmapLevel = zoomFactor >= 1 ? 0 : -std::ceil(std::log(zoomFactor) / M_LN2);

    _imp->oldClick = QPoint(); // reset mouse posn

    if (old_zoomFactor != zoomFactor) {
        int zoomFactorInt = zoomFactor  * 100;
        if (zoomFactorInt == 0) {
            zoomFactorInt = 1;
        }
        Q_EMIT zoomChanged(zoomFactorInt);
    }

    if ( _imp->viewerTab->isViewersSynchroEnabled() ) {
        _imp->viewerTab->synchronizeOtherViewersProjection();
    }

    if (newMipmapLevel != oldMipmapLevel) {
        ///Clear green cached line so the user doesn't expect to see things in the cache
        ///since we're changing the zoom factor
        _imp->viewerTab->clearTimelineCacheLine();
    }

    checkIfViewPortRoIValidOrRender();

    update();
} // ViewerGL::fitImageToFormat

/**
 *@brief Turns on the overlays on the viewer.
 **/
void
ViewerGL::turnOnOverlay()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->overlay = true;
}

/**
 *@brief Turns off the overlays on the viewer.
 **/
void
ViewerGL::turnOffOverlay()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->overlay = false;
}

void
ViewerGL::setInfoViewer(InfoViewerWidget* i,
                        int textureIndex )
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->infoViewer[textureIndex] = i;
}

void
ViewerGL::disconnectViewer()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( displayingImage() ) {
        Format f;
        getViewerTab()->getGui()->getApp()->getProject()->getProjectDefaultFormat(&f);
        RectD canonicalFormat = f.toCanonicalFormat();
        for (int i = 0; i < 2; ++i) {
            setRegionOfDefinition(canonicalFormat, f.getPixelAspectRatio(), i);
        }
    }
    //resetWipeControls();
    clearViewer();
    // Failed renders land here rather than in disconnectInputTexture; the line may hold the previous graph's frames.
    _imp->viewerTab->refreshTimelineCacheLineIfStale();
}

/* The dataWindow of the currentFrame(BBOX) in canonical coordinates */
const RectD&
ViewerGL::getRoD(int textureIndex) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    return _imp->displayTextures[textureIndex].rod;
}

/*The displayWindow of the currentFrame(Resolution)
   This is the same for both as we only use the display window as to indicate the project window.*/
RectD
ViewerGL::getCanonicalFormat(int texIndex) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    return _imp->displayTextures[texIndex].format;
}

double
ViewerGL::getPAR(int texIndex) const
{
    return _imp->displayTextures[texIndex].pixelAspectRatio;
}

void
ViewerGL::setRefinementOverlay(int textureIndex,
                               int samples,
                               int targetSamples,
                               bool paused)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(textureIndex == 0 || textureIndex == 1);
    const bool shown = samples >= 0 && targetSamples > 0;
    _imp->refinementSamples[textureIndex] = shown ? samples : -1;
    _imp->refinementTarget[textureIndex] = shown ? targetSamples : -1;
    const QString text = !shown ? QString() : (paused ? tr("%1 / %2 samples (paused)") : tr("%1 / %2 samples")).arg(samples).arg(targetSamples);
    _imp->refinementOverlay[textureIndex] = text;
    setProperty("natronRefinementOverlay", _imp->refinementOverlay[0].isEmpty() ? _imp->refinementOverlay[1] : _imp->refinementOverlay[0]);
}

void
ViewerGL::setRefinementPaused(int textureIndex,
                              bool paused)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(textureIndex == 0 || textureIndex == 1);
    if (_imp->refinementSamples[textureIndex] < 0) {
        return;
    }
    setRefinementOverlay(textureIndex, _imp->refinementSamples[textureIndex], _imp->refinementTarget[textureIndex], paused);
    update();
}

void
ViewerGL::setDisplayedEdgeMode(int textureIndex,
                               EdgeMode mode)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(textureIndex == 0 || textureIndex == 1);
    _imp->displayTextures[textureIndex].edgeMode = mode;
}

void
ViewerGL::setRegionOfDefinition(const RectD & rod,
                                double par,
                                int textureIndex)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }

    const RectI pixelRoD = rod.toPixelEnclosing(0, par);

    _imp->displayTextures[textureIndex].rod = rod;
    if ( _imp->infoViewer[textureIndex] && !_imp->viewerTab->getGui()->isGUIFrozen() ) {
        _imp->infoViewer[textureIndex]->setDataWindow(pixelRoD);
    }

    QString x1, y1, x2, y2;
    x1.setNum(pixelRoD.x1);
    y1.setNum(pixelRoD.y1);
    x2.setNum(pixelRoD.x2);
    y2.setNum(pixelRoD.y2);


    _imp->currentViewerInfo_btmLeftBBOXoverlay[textureIndex] = x1 + QLatin1Char(',') + y1;
    _imp->currentViewerInfo_topRightBBOXoverlay[textureIndex] = x2 + QLatin1Char(',') + y2;
}

void
ViewerGL::setFormat(const std::string& formatName, const RectD& format, double par, int textureIndex)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }
    if (_imp->displayTextures[textureIndex].format != format || _imp->displayTextures[textureIndex].pixelAspectRatio != par) {
        _imp->displayTextures[textureIndex].format = format;
        _imp->displayTextures[textureIndex].pixelAspectRatio = par;
        if (!getZoomOrPannedSinceLastFit() && _imp->zoomCtx.screenWidth() != 0 && _imp->zoomCtx.screenHeight() != 0) {
            fitImageToFormat();
        }
    }

    if (_imp->userRoI.isNull()) {
        _imp->userRoI.x1 = format.width() / 4. + format.x1;
        _imp->userRoI.x2 = format.width() - format.width() / 4. + format.x1;
        _imp->userRoI.y1 = format.height() / 4. + format.y1;
        _imp->userRoI.y2 = format.height() - format.height() / 4. + format.y1;
    }

    _imp->currentViewerInfo_resolutionOverlay[textureIndex] = QString::fromUtf8(formatName.c_str());
}

bool
ViewerGL::isClippingImageToFormat() const
{
    // MT-SAFE
    ViewerInstance* node = _imp->viewerTab->getInternalNode();
    KnobBoolPtr knob = node ? node->getKnobByNameAndType<KnobBool>(kViewerParamClipToFormat) : KnobBoolPtr();

    return knob ? knob->getValue() : true;
}

/*display black in the viewer*/
void
ViewerGL::clearViewer()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->displayTextures[0].isVisible = false;
    _imp->displayTextures[1].isVisible = false;
    update();
}

/*overload of QT enter/leave/resize events*/
void
ViewerGL::focusInEvent(QFocusEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    ///The app is closing don't do anything
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }
    if ( _imp->viewerTab->notifyOverlaysFocusGained(RenderScale::fromMipmapLevel(getCurrentMipmapLevel())) ) {
        update();
    }
    QOpenGLWidget::focusInEvent(e);
}

void
ViewerGL::focusOutEvent(QFocusEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if ( !_imp->viewerTab->getGui() ) {
        return;
    }

    _imp->viewerTab->cancelHeldPenForKey();
    cancelShaderLightsDrag();
    if ( _imp->viewerTab->notifyOverlaysFocusLost(RenderScale::fromMipmapLevel(getCurrentMipmapLevel())) ) {
        update();
    }
    QOpenGLWidget::focusOutEvent(e);
}

void
ViewerGL::enterEvent(QEnterEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->infoViewer[0]->showMouseInfo();
    _imp->infoViewer[1]->showMouseInfo();
    // The enter event of the tab is not repeated when the pointer comes in from one of its own
    // child widgets, so the hover focus has to be claimed here as well.
    _imp->viewerTab->enterEventBase();
    QOpenGLWidget::enterEvent(e);
}

bool
ViewerGL::event(QEvent* e)
{
    // The Implementation constructor parents its context menu to this widget, so a ChildAdded
    // event arrives while _imp is still null.
    if (!_imp) {
        return QOpenGLWidget::event(e);
    }
    const QEvent::Type type = e->type();
    // Space reaches the inset only while the pointer is over it or a drag in it runs, so that it
    // keeps its viewer binding elsewhere; a release always does, to end a hold begun there.
    const bool colorSpaceKeyDown = (type == QEvent::ShortcutOverride) || (type == QEvent::KeyPress);
    const bool colorSpaceViewEvent = (type == QEvent::KeyRelease) || (type == QEvent::FocusOut) || (colorSpaceKeyDown && _imp && isColorSpaceInsetUnderPointer());
    if (colorSpaceViewEvent && _imp && _imp->colorSpaceView && _imp->colorSpaceView->event(e)) {
        return true;
    }
    if (_imp->ms == eMouseStateRotatingShaderLights) {
        const bool escape = ((type == QEvent::ShortcutOverride) || (type == QEvent::KeyPress)) && (static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape);
        // Accepting the override brings the key here as a press instead of to a shortcut.
        if (escape && (type == QEvent::ShortcutOverride)) {
            e->accept();

            return true;
        }
        if (escape) {
            cancelShaderLightsDrag();
            e->accept();

            return true;
        }
        if ((type == QEvent::Hide) || (type == QEvent::WindowDeactivate) || (type == QEvent::WindowBlocked) || (type == QEvent::UngrabMouse)) {
            cancelShaderLightsDrag();
        }
    }
    if ((type == QEvent::ShortcutOverride) && _imp && _imp->viewerTab) {
        // A key taken as a shortcut never reaches keyPressEvent, yet must drop a held press too.
        _imp->viewerTab->cancelHeldPenForKeyEvent(static_cast<QKeyEvent*>(e));
    }
    const bool shortcutOverride = (type == QEvent::ShortcutOverride);
    const bool claimsKey = shortcutOverride && _imp->viewerTab && _imp->viewerTab->claimShortcutOverride(static_cast<QKeyEvent*>(e));
    if (claimsKey) {
        return true;
    }
    // QWidget::event() spends Tab on moving the focus before keyPressEvent() sees it. A Tab an
    // active interact has bound stays with that interact. With the pointer over another panel the
    // key belongs to that panel, so it falls through to the normal routing.
    if (_imp->viewerTab && (shortcutOverride || (type == QEvent::KeyPress)) && _imp->viewerTab->isTabMenuKey(static_cast<QKeyEvent*>(e))
        && _imp->viewerTab->getGui() && (_imp->viewerTab->getGui()->getKeyRoutingPanel() == _imp->viewerTab)
        && (shortcutOverride || !_imp->viewerTab->claimShortcutOverride(static_cast<QKeyEvent*>(e)))) {
        if (type == QEvent::KeyPress) {
            _imp->viewerTab->launchTabMenu();
        }
        e->accept();

        return true;
    }
    const bool handled = QOpenGLWidget::event(e);
    // Hiding the viewer's tab hides this widget too; the colour space view stops fetching for it.
    if (((type == QEvent::Show) || (type == QEvent::Hide)) && _imp && _imp->colorSpaceView) {
        _imp->colorSpaceView->onWidgetVisibilityChanged();
    }
    // A pane dragged out to a floating window or docked back changes the window, without a Show
    // when it stays visible. Reparenting an ancestor reaches this widget only as WindowChangeInternal,
    // and a window made native later only as WinIdChange or ScreenChangeInternal.
    if (((type == QEvent::Show) || (type == QEvent::ParentChange) || (type == QEvent::WindowChangeInternal) || (type == QEvent::WinIdChange)
         || (type == QEvent::ScreenChangeInternal))
        && _imp && isVisible()) {
        followMonitorWindow();
    }

    return handled;
}

void
ViewerGL::followMonitorWindow()
{
    QWindow* handle = window() ? window()->windowHandle() : nullptr;
    if (handle != _imp->monitorWindow.data()) {
        QObject::disconnect(_imp->monitorScreenConnection);
        _imp->monitorWindow = handle;
        if (handle) {
            _imp->monitorScreenConnection = QObject::connect(handle, &QWindow::screenChanged, this, [this](QScreen*) {
                applyMonitorProfile();
            });
        }
    }
    applyMonitorProfile();
}

void
ViewerGL::applyMonitorProfile()
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    QScreen* screen = _imp->monitorWindow ? _imp->monitorWindow->screen() : this->screen();
    const QString name = screen ? screen->name() : QString();
    _imp->monitorScreenName = name;
    const std::uint64_t generation = ++_imp->monitorTailGeneration;
    ViewerInstance* node = getInternalNode();
    const MonitorProfileManager::Resolved& resolved = MonitorProfileManager::instance()->resolved(name);
    const ProjectColorManagement::DisplayTail::Ptr tail = resolved.tail;
    const ProjectColorManagement::DisplayTail::Ptr current = node ? node->getMonitorTail() : ProjectColorManagement::DisplayTail::Ptr();
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (!node || !tail || !colorManagement || (current && (current->key() == tail->key()))) {
        if (node) {
            node->setMonitorTail(tail);
        }
        Q_EMIT monitorProfileChanged();

        return;
    }

    // Building a processor around a monitor cube or an ICC FileTransform takes hundreds of
    // milliseconds, and the first viewer, scene viewport or status refresh to ask for it would do so
    // on this thread. The previous tail stays on screen until the cache holds the new processors.
    std::string display, view, look;
    node->getResolvedDisplayTransform(&display, &view, &look);
    const std::string working = project->getWorkingColorSpace();
    QPointer<ViewerGL> self(this);
    (void)QtConcurrent::run([self, generation, colorManagement, tail, working, display, view, look]() {
        try {
            const ProjectColorManagement::DisplayProcessorPtr linear = colorManagement->getDisplayProcessor(working, display, view, look, tail, nullptr);
            const ProjectColorManagement::DisplayProcessorPtr encoded = colorManagement->getDisplayEncodedProcessor(display, view, tail, nullptr);
            for (const ProjectColorManagement::DisplayProcessorPtr& processor : { linear, encoded }) {
                if (processor && processor->processor) {
                    processor->processor->getDefaultGPUProcessor();
                }
            }
        } catch (const std::exception&) {
            // The viewer builds the processor again when it draws and reports the failure there.
        }
        QMetaObject::invokeMethod(qApp, [self, generation, tail]() {
            if (!self || (self->_imp->monitorTailGeneration != generation)) {
                return;
            }
            ViewerInstance* target = self->getInternalNode();
            if (target) {
                target->setMonitorTail(tail);
            }
            Q_EMIT self->monitorProfileChanged(); }, Qt::QueuedConnection);
    });
}

QString
ViewerGL::getMonitorScreenName() const
{
    return _imp->monitorScreenName;
}

void
ViewerGL::leaveEvent(QEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if (_imp->pickerState == ePickerStateInactive) {
        _imp->infoViewer[0]->hideColorInfo();
        _imp->infoViewer[1]->hideColorInfo();
        setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
    }
    _imp->infoViewer[0]->hideMouseInfo();
    _imp->infoViewer[1]->hideMouseInfo();
    cancelShaderLightsDrag();
    if (!_imp->persistentMessageToggleCapture) {
        updatePersistentMessageToggleCursor(QPointF(-1., -1.));
    }
    QOpenGLWidget::leaveEvent(e);
}

void
ViewerGL::cancelShaderLightsDrag()
{
    if (_imp->ms != eMouseStateRotatingShaderLights) {
        return;
    }
    _imp->ms = eMouseStateUndefined;
    _imp->viewerTab->endShaderLightsDrag();
    unsetCursor();
}

void
ViewerGL::resizeEvent(QResizeEvent* e)
{ // public to hack the protected field
  // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    QOpenGLWidget::resizeEvent(e);
}

ImageBitDepthEnum
ViewerGL::getBitDepth() const
{
    if (_imp->shaderFailed) {
        return eImageBitDepthByte;
    }

    return appPTR->getCurrentSettings()->getViewersBitDepth();
}

void
ViewerGL::populateMenu()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _imp->menu->clear();
    QAction* displayOverlaysAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideOverlays, kShortcutDescActionHideOverlays, _imp->menu);

    displayOverlaysAction->setCheckable(true);
    displayOverlaysAction->setChecked(_imp->overlay);
    QObject::connect( displayOverlaysAction, SIGNAL(triggered()), this, SLOT(toggleOverlays()) );
    QAction* toggleWipe = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDToggleWipe, kShortcutDescToggleWipe, _imp->menu);
    toggleWipe->setCheckable(true);
    toggleWipe->setChecked(getViewerTab()->getCompositingOperator() != eViewerCompositingOperatorNone);
    QObject::connect( toggleWipe, SIGNAL(triggered()), this, SLOT(toggleWipe()) );
    _imp->menu->addAction(toggleWipe);


    QAction* centerWipe = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDCenterWipe, kShortcutDescCenterWipe, _imp->menu);
    QObject::connect( centerWipe, SIGNAL(triggered()), this, SLOT(centerWipe()) );
    _imp->menu->addAction(centerWipe);

    QAction* goToPrevLayer = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDPrevLayer, kShortcutDescPrevLayer, _imp->menu);
    QObject::connect( goToPrevLayer, SIGNAL(triggered()), _imp->viewerTab, SLOT(previousLayer()) );
    _imp->menu->addAction(goToPrevLayer);
    QAction* goToNextLayer = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDNextLayer, kShortcutDescNextLayer, _imp->menu);
    QObject::connect( goToNextLayer, SIGNAL(triggered()), _imp->viewerTab, SLOT(nextLayer()) );
    _imp->menu->addAction(goToNextLayer);

    QAction* switchAB = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDSwitchInputAAndB, kShortcutDescSwitchInputAAndB, _imp->menu);
    QObject::connect( switchAB, SIGNAL(triggered()), _imp->viewerTab, SLOT(switchInputAAndB()) );
    _imp->menu->addAction(switchAB);

    Menu* showHideMenu = new Menu(tr("Show/Hide"), _imp->menu);
    //showHideMenu->setFont(QFont(appFont,appFontSize));
    _imp->menu->addAction( showHideMenu->menuAction() );


    QAction* showHidePlayer, *showHideLeftToolbar, *showHideRightToolbar, *showHideTopToolbar, *showHideInfobar, *showHideTimeline;
    QAction* showAll, *hideAll;

    showHidePlayer = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHidePlayer, kShortcutDescActionHidePlayer,
                                            showHideMenu);

    showHideLeftToolbar = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideLeft, kShortcutDescActionHideLeft,
                                                 showHideMenu);
    showHideRightToolbar = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideRight, kShortcutDescActionHideRight,
                                                  showHideMenu);
    showHideTopToolbar = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideTop, kShortcutDescActionHideTop,
                                                showHideMenu);
    showHideInfobar = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideInfobar, kShortcutDescActionHideInfobar,
                                             showHideMenu);
    showHideTimeline = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideTimeline, kShortcutDescActionHideTimeline,
                                              showHideMenu);


    showAll = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionShowAll, kShortcutDescActionShowAll,
                                     showHideMenu);

    hideAll = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionHideAll, kShortcutDescActionHideAll,
                                     showHideMenu);

    QObject::connect( showHidePlayer, SIGNAL(triggered()), _imp->viewerTab, SLOT(togglePlayerVisibility()) );
    QObject::connect( showHideLeftToolbar, SIGNAL(triggered()), _imp->viewerTab, SLOT(toggleLeftToolbarVisiblity()) );
    QObject::connect( showHideRightToolbar, SIGNAL(triggered()), _imp->viewerTab, SLOT(toggleRightToolbarVisibility()) );
    QObject::connect( showHideTopToolbar, SIGNAL(triggered()), _imp->viewerTab, SLOT(toggleTopToolbarVisibility()) );
    QObject::connect( showHideInfobar, SIGNAL(triggered()), _imp->viewerTab, SLOT(toggleInfobarVisbility()) );
    QObject::connect( showHideTimeline, SIGNAL(triggered()), _imp->viewerTab, SLOT(toggleTimelineVisibility()) );
    QObject::connect( showAll, SIGNAL(triggered()), _imp->viewerTab, SLOT(showAllToolbars()) );
    QObject::connect( hideAll, SIGNAL(triggered()), _imp->viewerTab, SLOT(hideAllToolbars()) );

    showHideMenu->addAction(showHidePlayer);
    showHideMenu->addAction(showHideTimeline);
    showHideMenu->addAction(showHideInfobar);
    showHideMenu->addAction(showHideLeftToolbar);
    showHideMenu->addAction(showHideRightToolbar);
    showHideMenu->addAction(showHideTopToolbar);
    showHideMenu->addActions(_imp->viewerTab->getViewerBarToggleActions());
    showHideMenu->addAction(showAll);
    showHideMenu->addAction(hideAll);

    _imp->menu->addAction(displayOverlaysAction);
} // ViewerGL::populateMenu

bool
ViewerGL::renderText(double x,
                     double y,
                     const std::string &string,
                     double r,
                     double g,
                     double b,
                     int flags)
{
    QColor c;

    c.setRgbF( Image::clamp(r, 0., 1.), Image::clamp(g, 0., 1.), Image::clamp(b, 0., 1.) );
    renderText(x, y, QString::fromUtf8( string.c_str() ), c, font(), flags);

    return true;
}

bool
ViewerGL::renderViewportText(double x,
                             double y,
                             const std::string& string,
                             double r,
                             double g,
                             double b,
                             int flags)
{
    // An off-path overlay is drawn through its path's matrix on the modelview; the viewport's
    // own coordinates are the identity modelview paintGL sets up.
    GLProtectMatrix p(GL_MODELVIEW);
    glLoadIdentity();

    return renderText(x, y, string, r, g, b, flags);
}

void
ViewerGL::drawInViewportSpace(const std::function<void()>& draw)
{
    if (_imp->collectingOverlays) {
        // Viewport space has no place on a surface.
        _imp->collectingViewportSpace = true;
        draw();
        _imp->collectingViewportSpace = false;

        return;
    }
    GLProtectMatrix p(GL_MODELVIEW);
    glLoadIdentity();
    draw();
}

void
ViewerGL::getCursorPositionInOverlay(double& x,
                                     double& y) const
{
    getCursorPosition(x, y);

    // The modelview is the overlay path's matrix on top of the identity paintGL sets up.
    GLdouble m[16];
    glGetDoublev(GL_MODELVIEW_MATRIX, m);
    const Transform::Matrix3x3 path(m[0], m[4], m[12], m[1], m[5], m[13], m[3], m[7], m[15]);
    const double det = Transform::matDeterminant(path);
    if (det == 0.) {
        return;
    }
    const Transform::Matrix3x3 inv = Transform::matInverse(path, det);
    const double w = inv.g * x + inv.h * y + inv.i;
    if (w == 0.) {
        return;
    }
    const double ox = (inv.a * x + inv.b * y + inv.c) / w;
    const double oy = (inv.d * x + inv.e * y + inv.f) / w;
    x = ox;
    y = oy;
}

void
ViewerGL::renderText(double x,
                     double y,
                     const QString &text,
                     const QColor &color,
                     const QFont &font,
                     int flags)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == context() );

    if ( text.isEmpty() ) {
        return;
    }
    double w = (double)width();
    double h = (double)height();
    double bottom;
    double left;
    double top;
    double right;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        bottom = _imp->zoomCtx.bottom();
        left = _imp->zoomCtx.left();
        top =  _imp->zoomCtx.top();
        right = _imp->zoomCtx.right();
    }
    if ( (w <= 0) || (h <= 0) || (right <= left) || (top <= bottom) ) {
        return;
    }
    double scalex = (right - left) / (w * _imp->_screenPixelRatio);
    double scaley = (top - bottom) / (h * _imp->_screenPixelRatio);
    _imp->textRenderer.renderText(x, y, scalex, scaley, text, color, font, flags);
    glCheckError();
}

void
ViewerGL::updatePersistentMessageToWidth(int w)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if ( !_imp->viewerTab || !_imp->viewerTab->getGui() || !_imp->_textFont ) {
        return;
    }

    // Only the nodes feeding what this viewer shows: a message is about the image a node renders,
    // so a node outside the tree, even with its panel open, has nothing to say about this one.
    NodesList nodes;
    ViewerInstance* viewerNode = _imp->viewerTab->getInternalNode();
    if (viewerNode) {
        viewerNode->getUpstreamNodesWithPersistentMessage(&nodes);
    }

    _imp->persistentMessages.clear();
    QStringList allMessages;
    int warningCount = 0;
    int errorCount = 0;
    const std::string processWarning = viewerNode ? viewerNode->getViewerProcessWarning() : std::string();
    if (!processWarning.empty()) {
        allMessages.append(QString::fromStdString(processWarning));
        ++warningCount;
    }
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        QString mess;
        int nType = 0;
        (*it)->getPersistentMessage(&mess, &nType);
        if (mess.isEmpty() || (nType == 0) || allMessages.contains(mess)) {
            continue;
        }
        allMessages.append(mess);
        if (nType == 2) {
            ++warningCount;
        } else {
            ++errorCount;
        }
    }
    _imp->persistentMessageType = allMessages.isEmpty() ? 0 : (errorCount == 0 ? 2 : 1);
    setProperty("natronPersistentMessages", QVariant(allMessages));

    assert(_imp->_textFont);
    QFontMetrics fm(*_imp->_textFont);
    const double ratio = _imp->_screenPixelRatio;
    const int textWidth = (int)(ratio * (w - PERSISTENT_MESSAGE_LEFT_OFFSET_PIXELS));
    const double rowHeight = fm.height() / ratio + PERSISTENT_MESSAGE_LINE_SPACING_PIXELS;
    _imp->persistentMessageToggleRect = QRect();
    _imp->persistentMessageCollapsedWidth = 0;

    if (_imp->persistentMessagesCollapsed && !allMessages.isEmpty()) {
        QStringList counts;
        if (warningCount > 0) {
            counts.push_back(warningCount == 1 ? tr("1 warning") : tr("%1 warnings").arg(warningCount));
        }
        if (errorCount > 0) {
            counts.push_back(errorCount == 1 ? tr("1 error") : tr("%1 errors").arg(errorCount));
        }
        const QString countsText = counts.join(QString::fromUtf8(", "));
        const QString line = QString(QChar(0x25B8)) + QString::fromUtf8(" ") + countsText;
        _imp->persistentMessages.push_back(line);
        _imp->persistentMessageCollapsedWidth = (int)std::ceil(2 * PERSISTENT_MESSAGE_LEFT_OFFSET_PIXELS + fm.horizontalAdvance(line) / ratio);
        _imp->persistentMessageToggleRect = QRect(0, 0, persistentMessageBannerWidth(), (int)std::ceil(rowHeight));
    } else {
        const QString chevron = QString(QChar(0x25BE)) + QString::fromUtf8(" ");
        const int chevronWidth = fm.horizontalAdvance(chevron);
        // Padded: the glyph alone is too small a target.
        const double padding = 6.;
        for (int i = 0; i < allMessages.size(); ++i) {
            // The first message wraps short enough for the chevron to fit before its first row.
            QStringList wordWrapped = wordWrap(fm, allMessages[i], i == 0 ? std::max(1, textWidth - chevronWidth) : textWidth);
            for (int j = 0; j < wordWrapped.size(); ++j) {
                if (_imp->persistentMessages.isEmpty()) {
                    const double chevronRight = PERSISTENT_MESSAGE_LEFT_OFFSET_PIXELS + chevronWidth / ratio;
                    _imp->persistentMessageToggleRect = QRectF(0., 0., chevronRight + padding, rowHeight).toAlignedRect();
                    _imp->persistentMessages.push_back(chevron + wordWrapped[j]);
                } else {
                    _imp->persistentMessages.push_back(wordWrapped[j]);
                }
            }
        }
    }

    _imp->displayPersistentMessage = !_imp->persistentMessages.isEmpty();
    setProperty("natronPersistentMessageLines", QVariant(_imp->persistentMessages));
    if (!_imp->persistentMessageToggleCapture && underMouse()) {
        // The hit rect may have moved or gone from under a pointer that has not moved; leaveEvent
        // already restored the cursor for one that left.
        updatePersistentMessageToggleCursor(QPointF(_imp->lastMousePosition));
    }
    update();
} // ViewerGL::updatePersistentMessageToWidth

void
ViewerGL::setPersistentMessagesCollapsed(bool collapsed)
{
    if (_imp->persistentMessagesCollapsed == collapsed) {
        return;
    }
    _imp->persistentMessagesCollapsed = collapsed;
    updatePersistentMessage();
}

bool
ViewerGL::arePersistentMessagesCollapsed() const
{
    return _imp->persistentMessagesCollapsed;
}

bool
ViewerGL::isOverPersistentMessageToggle(const QPointF& widgetPos) const
{
    if (!_imp->displayPersistentMessage || _imp->persistentMessageToggleRect.isEmpty() || isOverColorSpaceInset(widgetPos)) {
        return false;
    }
    return QRectF(_imp->persistentMessageToggleRect).contains(widgetPos);
}

bool
ViewerGL::handlePersistentMessageTogglePress(QMouseEvent* e)
{
    if ((e->button() != Qt::LeftButton) || (e->buttons() != Qt::LeftButton) || (e->modifiers() & Qt::MetaModifier) || !isOverPersistentMessageToggle(e->position())) {
        return false;
    }
    _imp->persistentMessageToggleCapture = true;
    setPersistentMessagesCollapsed(!_imp->persistentMessagesCollapsed);
    updatePersistentMessageToggleCursor(e->position());
    e->accept();

    return true;
}

void
ViewerGL::updatePersistentMessageToggleCursor(const QPointF& widgetPos)
{
    const bool over = isOverPersistentMessageToggle(widgetPos);
    if (over) {
        if (!_imp->persistentMessageToggleCursorShown) {
            _imp->hadCursorBeforeToggleHover = testAttribute(Qt::WA_SetCursor);
            _imp->cursorBeforeToggleHover = cursor();
        }
        if (cursor().shape() != Qt::PointingHandCursor) {
            setCursor(QCursor(Qt::PointingHandCursor));
        }
    } else if (_imp->persistentMessageToggleCursorShown && (cursor().shape() == Qt::PointingHandCursor)) {
        // Only when the hand is still up: a cursor someone else set since entering wins.
        if (_imp->hadCursorBeforeToggleHover) {
            setCursor(_imp->cursorBeforeToggleHover);
        } else {
            unsetCursor();
        }
    }
    _imp->persistentMessageToggleCursorShown = over;
}

void
ViewerGL::updatePersistentMessage()
{
    updatePersistentMessageToWidth(width() - 20);
}

void
ViewerGL::getProjection(double *zoomLeft,
                        double *zoomBottom,
                        double *zoomFactor,
                        double *zoomAspectRatio) const
{
    // MT-SAFE
    QMutexLocker l(&_imp->zoomCtxMutex);

    *zoomLeft = _imp->zoomCtx.unsnappedLeft();
    *zoomBottom = _imp->zoomCtx.unsnappedBottom();
    *zoomFactor = _imp->zoomCtx.factor();
    *zoomAspectRatio = _imp->zoomCtx.aspectRatio();
}

void
ViewerGL::setProjection(double zoomLeft,
                        double zoomBottom,
                        double zoomFactor,
                        double zoomAspectRatio)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    QMutexLocker l(&_imp->zoomCtxMutex);
    _imp->zoomCtx.setZoom(zoomLeft, zoomBottom, zoomFactor, zoomAspectRatio);
    Q_EMIT zoomChanged(100 * zoomFactor);
}

void
ViewerGL::refreshColorSpaceInset()
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());
    NodePtr shown;
    ColorWarp* colorWarp = nullptr;
    Gui* gui = _imp->viewerTab ? _imp->viewerTab->getGui() : nullptr;
    if (gui && _imp->overlay && !_imp->viewerTab->isShowingScene()) {
        NodesList nodes;
        gui->getNodesEntitledForOverlays(nodes);
        for (const NodePtr& node : nodes) {
            ColorWarp* cw = (node && node->isActivated()) ? dynamic_cast<ColorWarp*>(node->getEffectInstance().get()) : nullptr;
            if (cw && cw->isShowing3DView()) {
                shown = node;
                colorWarp = cw;
                break;
            }
        }
    }
    if (!shown) {
        _imp->colorSpaceViewActive = false;
        _imp->colorSpaceViewCapture = false;
        if (_imp->colorSpaceView) {
            _imp->colorSpaceView->setActive(false);
        }

        return;
    }
    if (!_imp->colorSpaceView) {
        _imp->colorSpaceView.reset(new ColorSpaceView(this, [this]() -> ColorSpaceView::DisplayConverter {
            const ProjectColorManagement::DisplayProcessorPtr processor = _imp->getDisplayProcessor();
            if (!processor || !processor->cpu) {
                return ColorSpaceView::DisplayConverter();
            }

            return [processor](float* rgba, int count) {
                processor->applyForEightBitOutput(rgba, count);
            }; }, [this]() { return getCurrentView(); }));
    }
    _imp->colorSpaceView->setViewportRect(colorSpaceInsetRect(width(), height(), colorWarp->get3DViewCorner()));
    _imp->colorSpaceView->setNode(shown);
    _imp->colorSpaceView->setShowOutput(colorWarp->is3DViewShowingOutput());
    _imp->colorSpaceView->setActive(true);
    _imp->colorSpaceViewActive = true;
}

bool
ViewerGL::isOverColorSpaceInset(const QPointF& widgetPos) const
{
    return _imp->colorSpaceViewActive && _imp->colorSpaceView && _imp->colorSpaceView->contains(widgetPos);
}

bool
ViewerGL::isColorSpaceInsetUnderPointer() const
{
    return _imp->colorSpaceViewCapture || isOverColorSpaceInset(mapFromGlobal(QCursor::pos()));
}

bool
ViewerGL::frameColorSpaceViewUnderPointer()
{
    if (!isOverColorSpaceInset(mapFromGlobal(QCursor::pos()))) {
        return false;
    }
    _imp->colorSpaceView->frameAll();
    update();

    return true;
}

QVariantMap
ViewerGL::colorSpaceViewState() const
{
    return (_imp->colorSpaceViewActive && _imp->colorSpaceView) ? _imp->colorSpaceView->state() : QVariantMap();
}

QVariantMap
ViewerGL::colorSpaceViewProbe(double r,
                              double g,
                              double b) const
{
    return (_imp->colorSpaceViewActive && _imp->colorSpaceView) ? _imp->colorSpaceView->probe(r, g, b) : QVariantMap();
}

QVariantList
ViewerGL::viewProjection() const
{
    double left, bottom, factor, aspect;

    getProjection(&left, &bottom, &factor, &aspect);

    return QVariantList { left, bottom, factor, aspect };
}

RectD
ViewerGL::getViewportRect() const
{
    RectD bbox;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        bbox.x1 = _imp->zoomCtx.left();
        bbox.y1 = _imp->zoomCtx.bottom();
        bbox.x2 = _imp->zoomCtx.right();
        bbox.y2 = _imp->zoomCtx.top();
    }

    return bbox;
}

void
ViewerGL::getCursorPosition(double &x,
                            double &y) const
{
    QPoint p = QCursor::pos();

    p = mapFromGlobal(p);
    QPointF mappedPos = toZoomCoordinates(p);
    x = mappedPos.x();
    y = mappedPos.y();
}

void
ViewerGL::setBuildNewUserRoI(bool b)
{
    _imp->buildUserRoIOnNextPress = b;

    QMutexLocker k(&_imp->userRoIMutex);
    _imp->draggedUserRoI = _imp->userRoI;
}

void
ViewerGL::setUserRoIEnabled(bool b)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    {
        QMutexLocker l(&_imp->userRoIMutex);
        _imp->userRoIEnabled = b;
    }
    if (!b) {
        _imp->buildUserRoIOnNextPress = false;
    }
    update();
}

bool
ViewerGL::isNearByUserRoITopEdge(const RectD & roi,
                                 const QPointF & zoomPos,
                                 double zoomScreenPixelWidth,
                                 double zoomScreenPixelHeight)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    double length = std::min(roi.x2 - roi.x1 - 10, (USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth) * 2);
    RectD r(roi.x1 + length / 2,
            roi.y2 - USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight,
            roi.x2 - length / 2,
            roi.y2 + USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight);

    return r.contains( zoomPos.x(), zoomPos.y() );
}

bool
ViewerGL::isNearByUserRoIRightEdge(const RectD & roi,
                                   const QPointF & zoomPos,
                                   double zoomScreenPixelWidth,
                                   double zoomScreenPixelHeight)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    double length = std::min(roi.y2 - roi.y1 - 10, (USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight) * 2);
    RectD r(roi.x2 - USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth,
            roi.y1 + length / 2,
            roi.x2 + USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth,
            roi.y2 - length / 2);

    return r.contains( zoomPos.x(), zoomPos.y() );
}

bool
ViewerGL::isNearByUserRoILeftEdge(const RectD & roi,
                                  const QPointF & zoomPos,
                                  double zoomScreenPixelWidth,
                                  double zoomScreenPixelHeight)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    double length = std::min(roi.y2 - roi.y1 - 10, (USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight) * 2);
    RectD r(roi.x1 - USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth,
            roi.y1 + length / 2,
            roi.x1 + USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth,
            roi.y2 - length / 2);

    return r.contains( zoomPos.x(), zoomPos.y() );
}

bool
ViewerGL::isNearByUserRoIBottomEdge(const RectD & roi,
                                    const QPointF & zoomPos,
                                    double zoomScreenPixelWidth,
                                    double zoomScreenPixelHeight)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    double length = std::min(roi.x2 - roi.x1 - 10, (USER_ROI_CLICK_TOLERANCE * zoomScreenPixelWidth) * 2);
    RectD r(roi.x1 + length / 2,
            roi.y1 - USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight,
            roi.x2 - length / 2,
            roi.y1 + USER_ROI_CLICK_TOLERANCE * zoomScreenPixelHeight);

    return r.contains( zoomPos.x(), zoomPos.y() );
}

bool
ViewerGL::isNearByUserRoI(double x,
                          double y,
                          const QPointF & zoomPos,
                          double zoomScreenPixelWidth,
                          double zoomScreenPixelHeight)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    RectD r(x - USER_ROI_CROSS_RADIUS * zoomScreenPixelWidth,
            y - USER_ROI_CROSS_RADIUS * zoomScreenPixelHeight,
            x + USER_ROI_CROSS_RADIUS * zoomScreenPixelWidth,
            y + USER_ROI_CROSS_RADIUS * zoomScreenPixelHeight);

    return r.contains( zoomPos.x(), zoomPos.y() );
}

bool
ViewerGL::isUserRegionOfInterestEnabled() const
{
    // MT-SAFE. The knob, not the drawn state: a knob edit renders before the drawn state follows it.
    ViewerInstance* node = _imp->viewerTab->getInternalNode();
    KnobBoolPtr knob = node ? node->getKnobByNameAndType<KnobBool>(kViewerParamEnableUserRoI) : KnobBoolPtr();

    return knob && knob->getValue();
}

RectD
ViewerGL::getUserRegionOfInterest() const
{
    // MT-SAFE
    ViewerInstance* node = _imp->viewerTab->getInternalNode();
    KnobDoublePtr bottomLeft = node ? node->getKnobByNameAndType<KnobDouble>(kViewerParamUserRoIBottomLeft) : KnobDoublePtr();
    KnobDoublePtr size = node ? node->getKnobByNameAndType<KnobDouble>(kViewerParamUserRoISize) : KnobDoublePtr();
    if (bottomLeft && size) {
        const double x1 = bottomLeft->getValue(0);
        const double y1 = bottomLeft->getValue(1);

        return RectD(x1, y1, x1 + size->getValue(0), y1 + size->getValue(1));
    }
    QMutexLocker l(&_imp->userRoIMutex);

    return _imp->userRoI;
}

void
ViewerGL::setUserRoI(const RectD & r)
{
    // MT-SAFE
    QMutexLocker l(&_imp->userRoIMutex);
    _imp->userRoI = r;
}

/**
 * @brief Swap the OpenGL buffers.
 **/
void
ViewerGL::swapOpenGLBuffers()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // calls glSwapBuffers in the widget stack as described in https://doc.qt.io/qt-5/qopenglwidget.html#threading
    update();
}

/**
 * @brief Repaint
 **/
void
ViewerGL::redraw()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    update();
}

void
ViewerGL::redrawNow()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    update();
}

/**
 * @brief Returns the width and height of the viewport in window coordinates.
 **/
void
ViewerGL::getViewportSize(double &width,
                          double &height) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    QMutexLocker l(&_imp->zoomCtxMutex);
    width = _imp->zoomCtx.screenWidth();
    height = _imp->zoomCtx.screenHeight();
}

/**
 * @brief Returns the pixel scale of the viewport.
 **/
void
ViewerGL::getPixelScale(double & xScale,
                        double & yScale) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if (_imp->pixelScaleOverridden) {
        xScale = _imp->pixelScaleOverrideX;
        yScale = _imp->pixelScaleOverrideY;

        return;
    }
    QMutexLocker l(&_imp->zoomCtxMutex);
    xScale = _imp->zoomCtx.screenPixelWidth();
    yScale = _imp->zoomCtx.screenPixelHeight();
}

void
ViewerGL::setPixelScaleOverride(double xScale,
                                double yScale)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    _imp->pixelScaleOverridden = true;
    _imp->pixelScaleOverrideX = xScale;
    _imp->pixelScaleOverrideY = yScale;
}

void
ViewerGL::clearPixelScaleOverride()
{
    _imp->pixelScaleOverridden = false;
}

#ifdef OFX_EXTENSIONS_NATRON
double
ViewerGL::getScreenPixelRatio() const
{
    return devicePixelRatio();
}
#endif

namespace {
// Screen pixels per canonical unit of the space the modelview maps into, along the larger axis.
double
overlayPixelsPerUnit(const GLdouble* projection,
                     const GLdouble* m,
                     const GLint* viewport)
{
    const double a00 = projection[0] * m[0] + projection[4] * m[1];
    const double a01 = projection[0] * m[4] + projection[4] * m[5];
    const double a10 = projection[1] * m[0] + projection[5] * m[1];
    const double a11 = projection[1] * m[4] + projection[5] * m[5];
    const double ppuX = 0.5 * viewport[2] * std::hypot(a00, a01);
    const double ppuY = 0.5 * viewport[3] * std::hypot(a10, a11);

    return std::max(ppuX, ppuY);
}

// c = a * b for column-major 4x4 matrices.
void
multiply4(const GLdouble* a,
          const GLdouble* b,
          GLdouble* c)
{
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            double sum = 0.;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[col * 4 + k];
            }
            c[col * 4 + row] = sum;
        }
    }
}

void
matrixToOpenGL(const Transform::Matrix3x3& mat,
               GLdouble* oglMat)
{
    oglMat[0] = mat.a;
    oglMat[4] = mat.b;
    oglMat[8] = 0;
    oglMat[12] = mat.c;
    oglMat[1] = mat.d;
    oglMat[5] = mat.e;
    oglMat[9] = 0;
    oglMat[13] = mat.f;
    oglMat[2] = 0;
    oglMat[6] = 0;
    oglMat[10] = 1;
    oglMat[14] = 0;
    oglMat[3] = mat.g;
    oglMat[7] = mat.h;
    oglMat[11] = 0;
    oglMat[15] = mat.i;
}

void
drawWithProbe(NodeOverlayRenderer& renderer,
              const OverlayDrawList& list,
              const OverlayDrawState& state,
              OverlaySupport* viewport,
              const NodeOverlayRenderer::PassState* pass)
{
    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    if (!drawProbe) {
        renderer.draw(list, state, viewport, pass);

        return;
    }
    const unsigned long long uploadsBefore = renderer.uploadCount();
    const unsigned long long verticesBefore = renderer.drawnVertices();
    const unsigned long long callsBefore = renderer.drawCalls();
    const double startMs = OverlayDrawProbe::nowMs();
    renderer.draw(list, state, viewport, pass);
    drawProbe->noteDrawList(OverlayDrawProbe::nowMs() - startMs, renderer.uploadCount() - uploadsBefore, renderer.drawnVertices() - verticesBefore, renderer.drawCalls() - callsBefore);
}

} // namespace

void
ViewerGL::drawOverlayDrawList(const OverlayDrawList& list,
                              const OverlayDrawState& state)
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());

    if (_imp->collectingOverlays) {
        if (!_imp->collectingViewportSpace) {
            _imp->collectedOverlays.push_back(list);
        }

        return;
    }

    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    const double dispatchStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const double rendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
    double mapUpdateMs = 0.;
    // What the call costs outside the renderer's draw and the mapper's update.
    auto noteDispatch = [&]() {
        if (drawProbe) {
            drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartDispatch, OverlayDrawProbe::nowMs() - dispatchStartMs - (drawProbe->rendererMs() - rendererBeforeMs) - mapUpdateMs);
        }
    };

    const NodeOverlayRenderer::PassState* pass = (_imp->drawListBatchDepth > 0) ? &_imp->drawListPass : nullptr;
    if (_imp->overlaySurfaceMapping.active) {
        mapUpdateMs = drawOverlayDrawListOnSurfaces(list, state);
        noteDispatch();

        return;
    }
    if (!_imp->overlayMapping.active) {
        std::unique_ptr<NodeOverlayRenderer>& renderer = _imp->overlayRenderers[&list];
        if (!renderer) {
            renderer.reset(new NodeOverlayRenderer());
        }
        _imp->overlayRenderersDrawn.insert(&list);
        drawWithProbe(*renderer, list, state, this, pass);
        noteDispatch();

        return;
    }

    ViewerGL::Implementation::OverlayMapperEntry& entry = _imp->overlayMappers[&list];
    entry.node = _imp->overlayMapping.node;
    std::unique_ptr<OverlayDrawListMap::Mapper>& mapper = entry.mapper;
    if (!mapper) {
        mapper.reset(new OverlayDrawListMap::Mapper());
        ViewerGL* viewer = this;
        // Runs on a pool thread; the mapper, which this viewer outlives, disarms it when destroyed.
        mapper->setLandedCallback([viewer]() {
            QMetaObject::invokeMethod(viewer, "update", Qt::QueuedConnection);
        });
    }
    _imp->overlayMappersDrawn.insert(&list);

    const double updateStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const OverlayDrawList& mapped = mapper->update(list, _imp->overlayMapping.request);
    if (drawProbe) {
        drawProbe->noteMapperState("draw_list", mapper->pending(), mapper->complete());
        mapUpdateMs = OverlayDrawProbe::nowMs() - updateStartMs;
        _imp->overlayMapMs = std::max(_imp->overlayMapMs, 0.) + mapUpdateMs;
        _imp->overlayMapIncomplete = _imp->overlayMapIncomplete || !mapper->complete() || mapper->pending();
    }
    if (mapper->pending()) {
        _imp->overlayMappingPending = true;
    }

    std::unique_ptr<NodeOverlayRenderer>& renderer = _imp->overlayRenderers[&mapped];
    if (!renderer) {
        renderer.reset(new NodeOverlayRenderer());
    }
    _imp->overlayRenderersDrawn.insert(&mapped);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadMatrixd(_imp->overlayMapping.modelview);
    drawWithProbe(*renderer, mapped, state, this, pass);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    noteDispatch();
}

void
ViewerGL::beginDrawListBatch()
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());
    if (_imp->drawListBatchDepth++ > 0) {
        return;
    }
    NodeOverlayRenderer::beginPass(&_imp->drawListPass, this);
}

void
ViewerGL::endDrawListBatch()
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(_imp->drawListBatchDepth > 0);
    if (_imp->drawListBatchDepth <= 0) {
        return;
    }
    if (--_imp->drawListBatchDepth > 0) {
        return;
    }
    NodeOverlayRenderer::endPass(&_imp->drawListPass);
}

void
ViewerGL::closeOpenDrawListBatch()
{
    assert(_imp->drawListBatchDepth == 0);
    if (_imp->drawListBatchDepth <= 0) {
        return;
    }
    _imp->drawListBatchDepth = 0;
    NodeOverlayRenderer::endPass(&_imp->drawListPass);
}

void
ViewerGL::setOverlayMapping(const OverlayPointMap::OverlayMapChain& chain,
                            double time,
                            ViewIdx view,
                            const Node* node)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    _imp->overlayMapping.active = true;
    _imp->overlayMapping.node = node;
    OverlayDrawListMap::Mapper::Request& request = _imp->overlayMapping.request;
    request.chain = chain;
    request.chainHash = chain.hash();
    request.time = time;
    request.view = view;
    glGetDoublev(GL_MODELVIEW_MATRIX, _imp->overlayMapping.modelview);
    GLdouble projection[16];
    GLint viewport[4];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetIntegerv(GL_VIEWPORT, viewport);
    request.pixelsPerUnit = overlayPixelsPerUnit(projection, _imp->overlayMapping.modelview, viewport);
    connectOverlayMapChanged(chain);
}

double
ViewerGL::drawOverlayDrawListOnSurfaces(const OverlayDrawList& list,
                                        const OverlayDrawState& state)
{
    ViewerGL::Implementation::OverlaySurfaceMapperEntry& entry = _imp->overlaySurfaceMappers[&list];
    entry.node = _imp->overlaySurfaceMapping.node;
    if (!entry.mapper) {
        entry.mapper.reset(new OverlaySurfaceDraw::Mapper());
        ViewerGL* viewer = this;
        // Runs on a pool thread; the mapper, which this viewer outlives, disarms it when destroyed.
        entry.mapper->setLandedCallback([viewer]() {
            QMetaObject::invokeMethod(viewer, "update", Qt::QueuedConnection);
        });
    }
    _imp->overlaySurfaceMappersDrawn.insert(&list);

    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    const double updateStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const OverlayPointMap::PreparedSurfacePathConstPtr& path = _imp->overlaySurfaceMapping.path;
    OverlaySurfaceDraw::MappedConstPtr mapped = path ? entry.mapper->update(list, path, _imp->overlaySurfaceMapping.step) : entry.mapper->mapped();
    double mapUpdateMs = 0.;
    if (drawProbe) {
        mapUpdateMs = OverlayDrawProbe::nowMs() - updateStartMs;
        _imp->overlayMapMs = std::max(_imp->overlayMapMs, 0.) + mapUpdateMs;
        _imp->overlayMapIncomplete = _imp->overlayMapIncomplete || !path || entry.mapper->pending();
    }
    if (!path || entry.mapper->pending()) {
        _imp->overlayMappingPending = true;
    }
    entry.shown = mapped;
    if (!mapped || mapped->view.empty()) {
        return mapUpdateMs;
    }

    std::unique_ptr<NodeOverlayRenderer>& renderer = _imp->overlayRenderers[&mapped->view];
    if (!renderer) {
        renderer.reset(new NodeOverlayRenderer());
    }
    _imp->overlayRenderersDrawn.insert(&mapped->view);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadMatrixd(_imp->overlaySurfaceMapping.modelview);
    // Only the modelview changes, which an open pass allows.
    const NodeOverlayRenderer::PassState* pass = (_imp->drawListBatchDepth > 0) ? &_imp->drawListPass : nullptr;
    drawWithProbe(*renderer, mapped->view, state, this, pass);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();

    return mapUpdateMs;
}

void
ViewerGL::setOverlaySurfaceMapping(const OverlayPointMap::PreparedSurfacePathConstPtr& path,
                                   const Node* node)
{
    assert(qApp && qApp->thread() == QThread::currentThread());
    // Screen pixels a mapped curve may stray from its true path between samples.
    const double kSampleTolerancePx = 2.;

    _imp->overlaySurfaceMapping.active = true;
    _imp->overlaySurfaceMapping.path = path;
    _imp->overlaySurfaceMapping.node = node;
    glGetDoublev(GL_MODELVIEW_MATRIX, _imp->overlaySurfaceMapping.modelview);
    GLdouble projection[16];
    GLint viewport[4];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetIntegerv(GL_VIEWPORT, viewport);
    _imp->overlaySurfaceMapping.step = OverlaySurfaceDraw::stepFor(overlayPixelsPerUnit(projection, _imp->overlaySurfaceMapping.modelview, viewport), kSampleTolerancePx);
}

void
ViewerGL::beginOverlayCollection()
{
    _imp->collectingOverlays = true;
    _imp->collectingViewportSpace = false;
    _imp->collectedOverlays.clear();
}

std::vector<OverlayDrawList>
ViewerGL::takeCollectedOverlays()
{
    _imp->collectingOverlays = false;
    std::vector<OverlayDrawList> lists;
    lists.swap(_imp->collectedOverlays);

    return lists;
}

void
ViewerGL::connectOverlayMapChanged(const OverlayPointMap::OverlayMapChain& chain)
{
    for (const OverlayPointMap::Leg& leg : chain.legs()) {
        EffectInstancePtr effect = leg.effect.lock();
        NodePtr legNode = effect ? effect->getNode() : NodePtr();
        if (legNode) {
            QObject::connect(legNode.get(), SIGNAL(overlayMapChanged()), this, SLOT(onOverlayMapChanged()), Qt::UniqueConnection);
        }
    }
}

void
ViewerGL::drawOverlayThroughTexture(const OverlayPointMap::OverlayMapChain& chain,
                                    double time,
                                    ViewIdx view,
                                    const Transform::Matrix3x3& matrix,
                                    const NodePtr& node,
                                    const std::function<void()>& drawOverlay)
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());
    assert(QOpenGLContext::currentContext() == context());

    GLdouble oglMatrix[16];
    matrixToOpenGL(matrix, oglMatrix);
    const std::function<void()> drawDirect = [&oglMatrix, &drawOverlay]() {
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glMultMatrixd(oglMatrix);
        drawOverlay();
        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
    };

    GLdouble projection[16], modelview[16];
    GLint viewport[4];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetDoublev(GL_MODELVIEW_MATRIX, modelview);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const int width = viewport[2];
    const int height = viewport[3];

    // The 3x3 of the source-to-clip transform acting on x, y and w, as source points have z = 0.
    GLdouble viewMatrix[16], clip[16];
    multiply4(projection, modelview, viewMatrix);
    multiply4(viewMatrix, oglMatrix, clip);
    const Transform::Matrix3x3 sourceToClip(clip[0], clip[4], clip[12],
                                            clip[1], clip[5], clip[13],
                                            clip[3], clip[7], clip[15]);
    OverlayTextureGrid::GridMapper::Request request;
    request.sourceFromTexel = Transform::Matrix3x3();
    if ((width <= 0) || (height <= 0) || !OverlayTextureGrid::sourceFromTexel(sourceToClip, &request.sourceFromTexel)) {
        drawDirect();

        return;
    }
    connectOverlayMapChanged(chain);

    Implementation::OverlayTextureEntry& entry = _imp->overlayTextures[node.get()];
    _imp->overlayTexturesDrawn.insert(node.get());
    if (!entry.mapper) {
        entry.mapper.reset(new OverlayTextureGrid::GridMapper());
        ViewerGL* viewer = this;
        // Runs on a pool thread; the mapper, which this viewer outlives, disarms it when destroyed.
        entry.mapper->setLandedCallback([viewer]() {
            QMetaObject::invokeMethod(viewer, "update", Qt::QueuedConnection);
        });
    }
    request.chain = chain;
    request.time = time;
    request.view = view;
    request.width = width;
    request.height = height;
    request.pixelsPerUnit = overlayPixelsPerUnit(projection, modelview, viewport);
    const OverlayTextureGrid::GridConstPtr grid = entry.mapper->update(request);
    if (OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance()) {
        drawProbe->noteMapperState("texture", false, entry.mapper->complete());
    }
    if (!entry.mapper->complete()) {
        _imp->overlayMappingPending = true;
    }
    if (!grid || grid->quads.empty()) {
        drawDirect();

        return;
    }

    if ((entry.width != width) || (entry.height != height)) {
        entry.releaseGL();
    }
    if (entry.failed) {
        drawDirect();

        return;
    }
    GLint previousFramebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    if (!entry.framebuffer) {
        GLint previousTexture = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
        glGenTextures(1, &entry.texture);
        glBindTexture(GL_TEXTURE_2D, entry.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, (GLuint)previousTexture);
        glGenFramebuffers(1, &entry.framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, entry.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, entry.texture, 0);
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)previousFramebuffer);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            entry.releaseGL();
            entry.failed = true;
            entry.width = width;
            entry.height = height;
            drawDirect();

            return;
        }
        entry.width = width;
        entry.height = height;
    }

    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_SCISSOR_BIT | GL_VIEWPORT_BIT | GL_CURRENT_BIT | GL_LINE_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, entry.framebuffer);
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClear(GL_COLOR_BUFFER_BIT);
        // Colour comes out premultiplied, as the texture is composited over the viewer below.
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        drawDirect();
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)previousFramebuffer);
    }

    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT | GL_TEXTURE_BIT);
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(modelview);
        glActiveTexture(GL_TEXTURE0);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, entry.texture);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1.f, 1.f, 1.f, 1.f);
        glBegin(GL_QUADS);
        for (const OverlayTextureGrid::Quad& quad : grid->quads) {
            for (int k = 0; k < 4; ++k) {
                glTexCoord2d(quad.texel[k].x, quad.texel[k].y);
                glVertex2d(quad.position[k].x, quad.position[k].y);
            }
        }
        glEnd();
        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
    }

    for (auto it = _imp->overlayApproximationNoted.begin(); it != _imp->overlayApproximationNoted.end();) {
        it = it->expired() ? _imp->overlayApproximationNoted.erase(it) : std::next(it);
    }
    if (_imp->overlayApproximationNoted.insert(node).second) {
        const QString label = QString::fromStdString(node->getLabel_mt_safe());
        _imp->overlayNote = tr("The overlay of %1 is approximated through the warp").arg(label);
        _imp->overlayNoteTimer.start();
        QTimer::singleShot(kOverlayNoteDurationMs + 100, this, [this]() { update(); });
    }
}

void
ViewerGL::clearOverlayMapping()
{
    _imp->overlayMapping.active = false;
    _imp->overlayMapping.request = OverlayDrawListMap::Mapper::Request();
    _imp->overlayMapping.node = nullptr;
    _imp->overlaySurfaceMapping.active = false;
    _imp->overlaySurfaceMapping.path.reset();
    _imp->overlaySurfaceMapping.node = nullptr;
}

bool
ViewerGL::isOverlayMappingPending() const
{
    return _imp->overlayMappingPending;
}

void
ViewerGL::onOverlayMapChanged()
{
    for (auto& entry : _imp->overlayMappers) {
        entry.second.mapper->invalidatePending();
    }
    for (auto& entry : _imp->overlayTextures) {
        entry.second.mapper->invalidatePending();
    }
    for (auto& entry : _imp->overlaySurfaceMappers) {
        entry.second.mapper->invalidatePending();
    }
    update();
}

bool
ViewerGL::nearestMappedOverlayAnchor(const Node* node,
                                     double x,
                                     double y,
                                     double radiusPx,
                                     double* sourceX,
                                     double* sourceY) const
{
    double pixelX = 1., pixelY = 1.;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        pixelX = _imp->zoomCtx.screenPixelWidth();
        pixelY = _imp->zoomCtx.screenPixelHeight();
    }
    bool found = false;
    double radius = radiusPx;
    for (const auto& entry : _imp->overlayMappers) {
        OverlayDrawList::Point source;
        if ((entry.second.node == node) && entry.second.mapper->nearestAnchor(x, y, pixelX, pixelY, &radius, &source)) {
            *sourceX = source.x;
            *sourceY = source.y;
            found = true;
        }
    }
    for (const auto& entry : _imp->overlaySurfaceMappers) {
        if ((entry.second.node != node) || !entry.second.shown || !(pixelX > 0.) || !(pixelY > 0.)) {
            continue;
        }
        for (const auto& anchor : entry.second.shown->viewAnchors) {
            const double d = std::hypot((anchor.first.x - x) / pixelX, (anchor.first.y - y) / pixelY);
            if (d <= radius) {
                radius = d;
                *sourceX = anchor.second.x;
                *sourceY = anchor.second.y;
                found = true;
            }
        }
    }

    return found;
}

void
ViewerGL::releaseUndrawnOverlayRenderers()
{
    for (auto it = _imp->overlayRenderers.begin(); it != _imp->overlayRenderers.end();) {
        if (_imp->overlayRenderersDrawn.count(it->first)) {
            ++it;
            continue;
        }
        _imp->overlayUploadsReleased += it->second->uploadCount();
        it->second->releaseGLResources();
        it = _imp->overlayRenderers.erase(it);
    }
    for (auto it = _imp->overlayMappers.begin(); it != _imp->overlayMappers.end();) {
        if (_imp->overlayMappersDrawn.count(it->first)) {
            ++it;
        } else {
            it = _imp->overlayMappers.erase(it);
        }
    }
    for (auto it = _imp->overlaySurfaceMappers.begin(); it != _imp->overlaySurfaceMappers.end();) {
        if (_imp->overlaySurfaceMappersDrawn.count(it->first)) {
            ++it;
        } else {
            it = _imp->overlaySurfaceMappers.erase(it);
        }
    }
    for (auto it = _imp->overlayTextures.begin(); it != _imp->overlayTextures.end();) {
        if (_imp->overlayTexturesDrawn.count(it->first)) {
            ++it;
        } else {
            it->second.releaseGL();
            it = _imp->overlayTextures.erase(it);
        }
    }
    _imp->overlayRenderersDrawn.clear();
    _imp->overlayMappersDrawn.clear();
    _imp->overlaySurfaceMappersDrawn.clear();
    _imp->overlayTexturesDrawn.clear();
}

qulonglong
ViewerGL::overlayUploadCount() const
{
    unsigned long long count = _imp->overlayUploadsReleased;
    for (const auto& entry : _imp->overlayRenderers) {
        count += entry.second->uploadCount();
    }

    return count;
}

/**
 * @brief Returns the colour of the background (i.e: clear color) of the viewport.
 **/
void
ViewerGL::getBackgroundColour(double &r,
                              double &g,
                              double &b) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    r = _imp->clearColor.redF();
    g = _imp->clearColor.greenF();
    b = _imp->clearColor.blueF();
}

/**
 * @brief Returns the font height, i.e: the height of the highest letter for this font
 **/
int
ViewerGL::getWidgetFontHeight() const
{
    return fontMetrics().height();
}

/**
 * @brief Returns for a string the estimated pixel size it would take on the widget
 **/
int
ViewerGL::getStringWidthForCurrentFont(const std::string& string) const
{
    return fontMetrics().horizontalAdvance( QString::fromUtf8( string.c_str() ) );
}

void
ViewerGL::makeOpenGLcontextCurrent()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    makeCurrent();
}

void
ViewerGL::removeGUI()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( _imp->viewerTab && _imp->viewerTab->getGui() ) {
        _imp->viewerTab->discardInternalNodePointer();
        _imp->viewerTab->getGui()->removeViewerTab(_imp->viewerTab, true, true);
    }
}

ViewIdx
ViewerGL::getCurrentView() const
{
    // MT-SAFE

    ///protected in viewerTab (which is const)
    return _imp->viewerTab->getCurrentView();
}

ViewerInstance*
ViewerGL::getInternalNode() const
{
    return _imp->viewerTab->getInternalNode();
}

ViewerTab*
ViewerGL::getViewerTab() const
{
    return _imp->viewerTab;
}

bool
ViewerGL::pickColorInternal(double x,
                            double y,
                            bool pickOutput)
{
    float r, g, b, a;
    QPointF imgPos;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        imgPos = _imp->zoomCtx.toZoomCoordinatesAtPixelCentre(x, y);
    }

    _imp->lastPickerPos = imgPos;
    bool ret = false;
    for (int i = 0; i < 2; ++i) {
        // imgPos must be in canonical coordinates
        unsigned int mmLevel;
        bool fromInput = false;
        bool picked = pickColorAt(imgPos.x(), imgPos.y(), i, pickOutput, &r, &g, &b, &a, &mmLevel, &fromInput);
        if (picked) {
            if (i == 0) {
                _imp->viewerTab->getGui()->setColorPickersColor(r, g, b, a);
            }
            _imp->infoViewer[i]->setColorApproximated(mmLevel > 0);
            _imp->infoViewer[i]->setColorValid(true);
            if ( !_imp->infoViewer[i]->colorVisible() ) {
                _imp->infoViewer[i]->showColorInfo();
            }
            _imp->infoViewer[i]->setColorSource(fromInput, !fromInput && bool(getInternalNode()->getPreProcessImage(i)));
            _imp->infoViewer[i]->setColor(r, g, b, a);
            ret = true;
            {
                OfxRGBAColourD interactColor = {r,g,b,a};
                setParametricParamsPickerColor(interactColor, true, true);
            }
        } else {
            _imp->infoViewer[i]->setColorValid(false);
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    }

    return ret;
}

// used for the ctrl-click color picker (not the information bar at the bottom of the viewer)
bool
ViewerGL::pickColor(double x,
                    double y,
                    bool pickOutput)
{
    bool isSync = _imp->viewerTab->isViewersSynchroEnabled();

    if (isSync) {
        bool res = false;
        const std::list<ViewerTab*>& allViewers = _imp->viewerTab->getGui()->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = allViewers.begin(); it != allViewers.end(); ++it) {
            bool ret = (*it)->getViewer()->pickColorInternal(x, y, pickOutput);
            if ( (*it)->getViewer() == this ) {
                res = ret;
            }
        }

        return res;
    } else {
        return pickColorInternal(x, y, pickOutput);
    }
}

void
ViewerGL::updateInfoWidgetColorPicker(const QPointF & imgPos,
                                      const QPoint & widgetPos)
{
    NodePtr rotoPaintNode;
    RotoStrokeItemPtr curStroke;
    bool isDrawing;

    _imp->viewerTab->getGui()->getApp()->getActiveRotoDrawingStroke(&rotoPaintNode, &curStroke, &isDrawing);

    if (!isDrawing) {
        for (int i = 0; i < 2; ++i) {
            RectD canonicalDispW = getCanonicalFormat(i);
            updateInfoWidgetColorPickerInternal(imgPos, widgetPos, width(), height(), canonicalDispW, i);
        }
    }
}

void
ViewerGL::updateInfoWidgetColorPickerInternal(const QPointF& imgPos,
                                              const QPoint& widgetPos,
                                              int width,
                                              int height,
                                              const RectD& dispW, // in canonical coordinates
                                              int texIndex)
{
    if ( !_imp->viewerTab || !_imp->viewerTab->getGui() || _imp->viewerTab->getGui()->isGUIFrozen() ) {
        return;
    }

    const std::list<Histogram*>& histograms = _imp->viewerTab->getGui()->getHistograms();

    if (_imp->displayTextures[texIndex].isVisible && _imp->displaysImageAt(texIndex, imgPos.x(), imgPos.y()) && (widgetPos.x() >= 0) && (widgetPos.x() < width) && (widgetPos.y() >= 0) && (widgetPos.y() < height)) {
        ///if the clip to project format is enabled, make sure it is in the project format too
        if ( isClippingImageToFormat() &&
             ( ( imgPos.x() < dispW.left() ) ||
               ( imgPos.x() >= dispW.right() ) ||
               ( imgPos.y() < dispW.bottom() ) ||
               ( imgPos.y() >= dispW.top() ) ) ) {
                 if ( _imp->infoViewer[texIndex]->colorVisible() && _imp->pickerState == ePickerStateInactive) {
                     _imp->infoViewer[texIndex]->hideColorInfo();
                 }
                 for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
                     if ( (*it)->getViewerTextureInputDisplayed() == texIndex ) {
                         (*it)->hideViewerCursor();
                     }
                 }
                 if (texIndex == 0 && _imp->pickerState == ePickerStateInactive) {
                     setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
                 }
             } else {
                 if (_imp->pickerState == ePickerStateInactive) {
                     //if ( !_imp->viewerTab->getInternalNode()->getRenderEngine()->hasThreadsWorking() ) {
                     updateColorPicker( texIndex, widgetPos.x(), widgetPos.y() );
                     // }
                 } else if ( ( _imp->pickerState == ePickerStatePoint) || ( _imp->pickerState == ePickerStateRectangle) ) {
                     if ( !_imp->infoViewer[texIndex]->colorVisible() ) {
                         _imp->infoViewer[texIndex]->showColorInfo();
                     }
                 } else {
                     ///unkwn state
                     assert(false);
                 }
                 // Show the picker on parametric params without updating the color value
                 if (texIndex == 0) {
                     setParametricParamsPickerColor(OfxRGBAColourD(), false, true);
                 }
             }
    } else {
        if ( _imp->infoViewer[texIndex]->colorVisible() && _imp->pickerState == ePickerStateInactive) {
            _imp->infoViewer[texIndex]->hideColorInfo();
        }
        for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
            if ( (*it)->getViewerTextureInputDisplayed() == texIndex ) {
                (*it)->hideViewerCursor();
            }
        }
        if (texIndex == 0 && _imp->pickerState == ePickerStateInactive) {
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    }

    double par = _imp->displayTextures[texIndex].pixelAspectRatio;
    QPoint imgPosPixel;
    imgPosPixel.rx() = std::floor(imgPos.x() / par);
    imgPosPixel.ry() = std::floor( imgPos.y() );
    _imp->infoViewer[texIndex]->setMousePos(imgPosPixel);
    //if ( !_imp->infoViewer[texIndex]->mouseVisible() ) { // done in enterEvent
    //    _imp->infoViewer[texIndex]->showMouseInfo();
    //}
} // ViewerGL::updateInfoWidgetColorPickerInternal

void
ViewerGL::updateRectangleColorPicker()
{
    bool isSync = _imp->viewerTab->isViewersSynchroEnabled();

    if (isSync) {
        const std::list<ViewerTab*>& allViewers = _imp->viewerTab->getGui()->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = allViewers.begin(); it != allViewers.end(); ++it) {
            (*it)->getViewer()->updateRectangleColorPickerInternal(_imp->pickerReadsOutput);
        }
    } else {
        updateRectangleColorPickerInternal(_imp->pickerReadsOutput);
    }
}

void
ViewerGL::updateRectangleColorPickerInternal(bool pickOutput)
{
    float r, g, b, a;
    QPointF topLeft = _imp->pickerRect.topLeft();
    QPointF btmRight = _imp->pickerRect.bottomRight();
    RectD rect;

    rect.set_left( std::min( topLeft.x(), btmRight.x() ) );
    rect.set_right( std::max( topLeft.x(), btmRight.x() ) );
    rect.set_bottom( std::min( topLeft.y(), btmRight.y() ) );
    rect.set_top( std::max( topLeft.y(), btmRight.y() ) );
    for (int i = 0; i < 2; ++i) {
        unsigned int mm;
        bool fromInput = false;
        bool picked = pickColorAtRect(rect, i, pickOutput, &r, &g, &b, &a, &mm, &fromInput);
        if (picked) {
            if (i == 0) {
                _imp->viewerTab->getGui()->setColorPickersColor(r, g, b, a);
            }
            _imp->infoViewer[i]->setColorValid(true);
            if ( !_imp->infoViewer[i]->colorVisible() ) {
                _imp->infoViewer[i]->showColorInfo();
            }
            _imp->infoViewer[i]->setColorApproximated(mm > 0);
            _imp->infoViewer[i]->setColorSource(fromInput, !fromInput && bool(getInternalNode()->getPreProcessImage(i)));
            _imp->infoViewer[i]->setColor(r, g, b, a);

            OfxRGBAColourD c = {r,g,b,a};
            setParametricParamsPickerColor(c, true, true);
        } else {
            _imp->infoViewer[i]->setColorValid(false);
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    }
}

void
ViewerGL::setWipeControls(const QPointF& center,
                          double mixAmount,
                          double angle)
{
    {
        QMutexLocker l(&_imp->wipeControlsMutex);
        _imp->wipeCenter = center;
        _imp->mixAmount = mixAmount;
        _imp->wipeAngle = angle;
    }
    update();
}

bool
ViewerGL::isWipeHandleVisible() const
{
    return _imp->viewerTab->getCompositingOperator() != eViewerCompositingOperatorNone;
}

void
ViewerGL::fitImageToFormatUnlessNavigated()
{
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        if (_imp->zoomOrPannedSinceLastFit || (_imp->zoomCtx.screenWidth() == 0) || (_imp->zoomCtx.screenHeight() == 0)) {
            return;
        }
    }
    fitImageToFormat();
}

void
ViewerGL::setZoomOrPannedSinceLastFit(bool enabled)
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    _imp->zoomOrPannedSinceLastFit = enabled;
}

bool
ViewerGL::getZoomOrPannedSinceLastFit() const
{
    QMutexLocker l(&_imp->zoomCtxMutex);

    return _imp->zoomOrPannedSinceLastFit;
}

ViewerCompositingOperatorEnum
ViewerGL::getCompositingOperator() const
{
    return _imp->viewerTab->getCompositingOperator();
}

void
ViewerGL::setCompositingOperator(ViewerCompositingOperatorEnum op)
{
    _imp->viewerTab->setCompositingOperator(op);
}

void
ViewerGL::getTextureColorAt(int x,
                            int y,
                            double* r,
                            double *g,
                            double *b,
                            double *a)
{
    assert( QThread::currentThread() == qApp->thread() );
    makeCurrent();

    *r = 0;
    *g = 0;
    *b = 0;
    *a = 0;

    Texture::DataTypeEnum type;
    if (_imp->displayTextures[0].texture) {
        type = _imp->displayTextures[0].texture->type();
    } else if (_imp->displayTextures[1].texture) {
        type = _imp->displayTextures[1].texture->type();
    } else {
        return;
    }

    QPointF pos;
    {
        QMutexLocker k(&_imp->zoomCtxMutex);
        pos = _imp->zoomCtx.toWidgetCoordinates(x, y);
    }

    if (type == Texture::eDataTypeByte) {
        U32 pixel;
        glReadBuffer(GL_FRONT);
        glReadPixels(pos.x(), height() - pos.y(), 1, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, &pixel);
        U8 red = 0, green = 0, blue = 0, alpha = 0;
        blue |= pixel;
        green |= (pixel >> 8);
        red |= (pixel >> 16);
        alpha |= (pixel >> 24);
        *r = (double)red * (1. / 255);
        *g = (double)green * (1. / 255);
        *b = (double)blue * (1. / 255);
        *a = (double)alpha * (1. / 255);
        glCheckError();
    } else if (type == Texture::eDataTypeFloat) {
        GLfloat pixel[4];
        glReadPixels(pos.x(), height() - pos.y(), 1, 1, GL_RGBA, GL_FLOAT, pixel);
        *r = (double)pixel[0];
        *g = (double)pixel[1];
        *b = (double)pixel[2];
        *a = (double)pixel[3];
        glCheckError();
    }
}

void
ViewerGL::getSelectionRectangle(double &left,
                                double &right,
                                double &bottom,
                                double &top) const
{
    QPointF topLeft = _imp->selectionRectangle.topLeft();
    QPointF btmRight = _imp->selectionRectangle.bottomRight();

    left = std::min( topLeft.x(), btmRight.x() );
    right = std::max( topLeft.x(), btmRight.x() );
    bottom = std::min( topLeft.y(), btmRight.y() );
    top = std::max( topLeft.y(), btmRight.y() );
}

TimeLinePtr
ViewerGL::getTimeline() const
{
    return _imp->viewerTab->getTimeLine();
}

void
ViewerGL::onCheckerboardSettingsChanged()
{
    // Without a context initializeGL() reads the settings when it creates the texture.
    if (context() && _imp->checkerboardTextureID) {
        makeCurrent();
        _imp->initializeCheckerboardTexture(false);
    }
    update();
}

// used by the RAII class OGLContextSaver
void
ViewerGL::saveOpenGLContext()
{
    assert( QThread::currentThread() == qApp->thread() );

    glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&_imp->savedTexture);
    //glGetIntegerv(GL_ACTIVE_TEXTURE, (GLint*)&_imp->activeTexture);
    glCheckAttribStack();
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glCheckClientAttribStack();
    glPushClientAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION);
    glCheckProjectionStack();
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);
    glCheckModelviewStack();
    glPushMatrix();

    // set defaults to work around OFX plugin bugs
    glEnable(GL_BLEND); // or TuttleHistogramKeyer doesn't work - maybe other OFX plugins rely on this
    //glEnable(GL_TEXTURE_2D);					//Activate texturing
    //glActiveTexture (GL_TEXTURE0);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // or TuttleHistogramKeyer doesn't work - maybe other OFX plugins rely on this
    //glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); // GL_MODULATE is the default, set it
}

// used by the RAII class OGLContextSaver
void
ViewerGL::restoreOpenGLContext()
{
    assert( QThread::currentThread() == qApp->thread() );

    glBindTexture(GL_TEXTURE_2D, _imp->savedTexture);
    //glActiveTexture(_imp->activeTexture);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
}

void
ViewerGL::clearLastRenderedTexture()
{
    {
        QMutexLocker l(&_imp->lastRenderedImageMutex);
        U64 toUnRegister = 0;
        for (int i = 0; i < 2; ++i) {
            for (U32 j = 0; j < _imp->displayTextures[i].lastRenderedTiles.size(); ++j) {
                _imp->displayTextures[i].lastRenderedTiles[j].reset();
            }
            _imp->displayTextures[i].imageOnDemand = false;
#ifdef NATRON_HAVE_GPU
            for (U32 j = 0; j < _imp->displayTextures[i].lastRenderedDeviceTiles.size(); ++j) {
                _imp->displayTextures[i].lastRenderedDeviceTiles[j].reset();
            }
#endif
            toUnRegister += _imp->displayTextures[i].memoryHeldByLastRenderedImages;
        }
        if (toUnRegister > 0) {
            getInternalNode()->unregisterPluginMemory(toUnRegister);
        }
    }
}

#ifndef NATRON_HAVE_GPU
class ViewerHandoff;
#endif

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The RAM image of a level, downloading the device root it was drawn from the first time it is asked for. The
// hand-off keeps the root pinned until the device has read it, which a frame just presented may not have. A level
// whose download fails reads as empty, and keeps its root for the next request to try again. lastRenderedImageMutex
// must be held.
ImagePtr
lastRenderedTileAt(TextureInfo& info,
                   unsigned int level,
                   ViewerInstance* internalNode,
                   ViewerHandoff* handoff,
                   bool* failedDownload)
{
    ImagePtr image = info.lastRenderedTiles[level];
#ifdef NATRON_HAVE_GPU
    if (!image && info.lastRenderedDeviceTiles[level]) {
        const GpuDeviceImagePtr& root = info.lastRenderedDeviceTiles[level];
        image = root->downloadToRam();
        if (!image && handoff) {
            handoff->unpinRoots();
            image = root->downloadToRam();
        }
        if (image) {
            info.lastRenderedDeviceTiles[level].reset();
            info.lastRenderedTiles[level] = image;
            info.memoryHeldByLastRenderedImages += image->size();
            internalNode->registerPluginMemory(image->size());
        } else if (failedDownload) {
            *failedDownload = true;
        }
    }
#else
    Q_UNUSED(internalNode);
    Q_UNUSED(handoff);
    Q_UNUSED(failedDownload);
#endif

    return image;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

ImagePtr
ViewerGL::getLastRenderedImage(int textureIndex) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if ( !getInternalNode()->getNode()->isActivated() ) {
        return ImagePtr();
    }
    renderLastImageOnDemand(textureIndex);
#ifdef NATRON_HAVE_GPU
    ViewerHandoff* handoff = _imp->handoff.get();
#else
    ViewerHandoff* handoff = NULL;
#endif
    QMutexLocker l(&_imp->lastRenderedImageMutex);
    TextureInfo& info = _imp->displayTextures[textureIndex];
    for (U32 i = 0; i < info.lastRenderedTiles.size(); ++i) {
        ImagePtr mipmap = lastRenderedTileAt(info, i, getInternalNode(), handoff, NULL);
        if (mipmap) {
            return mipmap;
        }
    }

    return ImagePtr();
}

ImagePtr
ViewerGL::getPickedImage(int textureIndex,
                         unsigned int mipmapLevel) const
{
    ViewerInstance* node = getInternalNode();
    const ImagePtr preProcess = node ? node->getPreProcessImage(textureIndex) : ImagePtr();
    if (preProcess) {
        return preProcess;
    }

    return getLastRenderedImageByMipmapLevel(textureIndex, mipmapLevel);
}

ImagePtr
ViewerGL::getLastRenderedImageByMipmapLevel(int textureIndex,
                                            unsigned int mipmapLevel) const
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if ( !getInternalNode()->getNode()->isActivated() ) {
        return ImagePtr();
    }
    renderLastImageOnDemand(textureIndex);

#ifdef NATRON_HAVE_GPU
    ViewerHandoff* handoff = _imp->handoff.get();
#else
    ViewerHandoff* handoff = NULL;
#endif
    QMutexLocker l(&_imp->lastRenderedImageMutex);
    TextureInfo& info = _imp->displayTextures[textureIndex];
    assert(info.lastRenderedTiles.size() > mipmapLevel);

    ViewerInstance* internalNode = getInternalNode();
    bool failedDownload = false;
    ImagePtr mipmap = lastRenderedTileAt(info, mipmapLevel, internalNode, handoff, &failedDownload);
    if (mipmap) {
        return mipmap;
    }
    // Another level would hold an earlier frame than the one on screen.
    if (failedDownload) {
        return ImagePtr();
    }

    //Find an image at higher scale
    if (mipmapLevel > 0) {
        for (int i = (int)mipmapLevel - 1; i >= 0; --i) {
            mipmap = lastRenderedTileAt(info, i, internalNode, handoff, NULL);
            if (mipmap) {
                return mipmap;
            }
        }
    }

    //Find an image at lower scale
    for (U32 i = mipmapLevel + 1; i < info.lastRenderedTiles.size(); ++i) {
        mipmap = lastRenderedTileAt(info, i, internalNode, handoff, NULL);
        if (mipmap) {
            return mipmap;
        }
    }

    return ImagePtr();
}

#ifndef M_LN2
#define M_LN2       0.693147180559945309417232121458176568  /* loge(2)        */
#endif
unsigned int
ViewerGL::getMipmapLevelCombinedToZoomFactor() const
{
    if (!getInternalNode()) {
        return 0;
    }
    unsigned int mmLvl = getInternalNode()->getMipmapLevel();
    double factor = getZoomFactor();

    if (factor > 1) {
        factor = 1;
    }
    mmLvl = std::max( (double)mmLvl, -std::ceil(std::log(factor) / M_LN2) );

    return mmLvl;
}

unsigned int
ViewerGL::getCurrentMipmapLevel() const
{
    return getMipmapLevelCombinedToZoomFactor();
}

template <typename PIX, int maxValue>
static bool
getColorAtInternal(const ImagePtr& image,
                   int x,
                   int y, // in pixel coordinates
                   float* r,
                   float* g,
                   float* b,
                   float* a)
{
    if ( image->getBounds().contains(x, y) ) {
        Image::ReadAccess racc( image.get() );
        const PIX* pix = (const PIX*)racc.pixelAt(x, y);

        if (!pix) {
            return false;
        }

        int nComps = image->getComponents().getNumComponents();
        if (nComps >= 4) {
            *r = pix[0] * (1.f / maxValue);
            *g = pix[1] * (1.f / maxValue);
            *b = pix[2] * (1.f / maxValue);
            *a = pix[3] * (1.f / maxValue);
        } else if (nComps == 3) {
            *r = pix[0] * (1.f / maxValue);
            *g = pix[1] * (1.f / maxValue);
            *b = pix[2] * (1.f / maxValue);
            *a = 1.;
        } else if (nComps == 2) {
            *r = pix[0] * (1.f / maxValue);
            *g = pix[1] * (1.f / maxValue);
            *b = 1.;
            *a = 1.;
        } else {
            *r = *g = *b = *a = pix[0] * (1.f / maxValue);
        }

        return true;
    }


    return false;
} // getColorAtInternal

bool
ViewerGL::getColorAt(double x,
                     double y, // x and y in canonical coordinates
                     int textureIndex,
                     float* r,
                     float* g,
                     float* b,
                     float* a,
                     unsigned int* imgMmlevel) // output values
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert(r && g && b && a);
    assert(textureIndex == 0 || textureIndex == 1);


    unsigned int mipmapLevel = (unsigned int)getMipmapLevelCombinedToZoomFactor();
    ImagePtr image = getPickedImage(textureIndex, mipmapLevel);

    if (!image) {
        return false;
    }

    ImageBitDepthEnum depth = image->getBitDepth();

    const double par = image->getPixelAspectRatio();
    double scale = 1. / ( 1 << image->getMipmapLevel() );

    ///Convert to pixel coords
    int xPixel = std::floor(x  * scale / par);
    int yPixel = std::floor(y * scale);
    RectI stretchBounds;
    if (_imp->getStretchPixelBounds(textureIndex, image->getMipmapLevel(), par, &stretchBounds)) {
        xPixel = std::min(std::max(xPixel, stretchBounds.x1), stretchBounds.x2 - 1);
        yPixel = std::min(std::max(yPixel, stretchBounds.y1), stretchBounds.y2 - 1);
    }
    bool gotval;
    switch (depth) {
    case eImageBitDepthByte:
        gotval = getColorAtInternal<unsigned char, 255>(image, xPixel, yPixel, r, g, b, a);
        break;
    case eImageBitDepthShort:
        gotval = getColorAtInternal<unsigned short, 65535>(image, xPixel, yPixel, r, g, b, a);
        break;
    case eImageBitDepthFloat:
        gotval = getColorAtInternal<float, 1>(image, xPixel, yPixel, r, g, b, a);
        break;
    default:
        gotval = false;
        break;
    }
    *imgMmlevel = image->getMipmapLevel();

    return gotval;
} // getColorAt

bool
ViewerGL::getColorAtRect(const RectD& rect, // rectangle in canonical coordinates
                         int textureIndex,
                         float* r,
                         float* g,
                         float* b,
                         float* a,
                         unsigned int* imgMm)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert(r && g && b && a);
    assert(textureIndex == 0 || textureIndex == 1);

    unsigned int mipmapLevel = (unsigned int)getMipmapLevelCombinedToZoomFactor();
    ImagePtr image = getPickedImage(textureIndex, mipmapLevel);

    if (!image) {
        return false;
    }

    mipmapLevel = image->getMipmapLevel();
    *imgMm = mipmapLevel;

    // Same mapping as getColorAt(), applied to each edge (floor, not enclosing).
    const double par = image->getPixelAspectRatio();
    const double scale = 1. / (1 << mipmapLevel);
    RectI rectPixel;
    rectPixel.x1 = (int)std::floor(rect.left() * scale / par);
    rectPixel.y1 = (int)std::floor(rect.bottom() * scale);
    rectPixel.x2 = (int)std::floor(rect.right() * scale / par);
    rectPixel.y2 = (int)std::floor(rect.top() * scale);
    assert( rect.bottom() <= rect.top() && rect.left() <= rect.right() );
    assert( rectPixel.y1 <= rectPixel.y2 && rectPixel.x1 <= rectPixel.x2 );
    // A sub-pixel rect still samples the pixel under it, like the point pick.
    if (rectPixel.x2 <= rectPixel.x1) {
        rectPixel.x2 = rectPixel.x1 + 1;
    }
    if (rectPixel.y2 <= rectPixel.y1) {
        rectPixel.y2 = rectPixel.y1 + 1;
    }
    double rSum = 0.;
    double gSum = 0.;
    double bSum = 0.;
    double aSum = 0.;

    ImageBitDepthEnum depth = image->getBitDepth();

    RectI stretchBounds;
    const bool stretch = _imp->getStretchPixelBounds(textureIndex, mipmapLevel, par, &stretchBounds);

    unsigned long area = 0;
    for (int y = rectPixel.bottom(); y < rectPixel.top(); ++y) {
        const int yPixel = stretch ? std::min(std::max(y, stretchBounds.y1), stretchBounds.y2 - 1) : y;
        for (int x = rectPixel.x1; x < rectPixel.x2; ++x) {
            const int xPixel = stretch ? std::min(std::max(x, stretchBounds.x1), stretchBounds.x2 - 1) : x;
            float rPix, gPix, bPix, aPix;
            bool gotval = false;
            switch (depth) {
            case eImageBitDepthByte:
                gotval = getColorAtInternal<unsigned char, 255>(image, xPixel, yPixel, &rPix, &gPix, &bPix, &aPix);
                break;
            case eImageBitDepthShort:
                gotval = getColorAtInternal<unsigned short, 65535>(image, xPixel, yPixel, &rPix, &gPix, &bPix, &aPix);
                break;
            case eImageBitDepthHalf:
                break;
            case eImageBitDepthFloat:
                gotval = getColorAtInternal<float, 1>(image, xPixel, yPixel, &rPix, &gPix, &bPix, &aPix);
                break;
            case eImageBitDepthNone:
                break;
            }
            if (gotval) {
                rSum += rPix;
                gSum += gPix;
                bSum += bPix;
                aSum += aPix;
                ++area;
            }
        }
    }

    if (area > 0) {
        *r = rSum / area;
        *g = gSum / area;
        *b = bSum / area;
        *a = aSum / area;

        return true;
    }

    return false;
} // getColorAtRect

NodePtr
ViewerGL::getViewedNode(int textureIndex,
                        double time) const
{
    ViewerInstance* viewer = getInternalNode();
    int activeInputs[2];

    viewer->getActiveInputs(activeInputs[0], activeInputs[1]);
    EffectInstancePtr viewed = viewer->getInput(activeInputs[textureIndex]);
    if (viewed) {
        viewed = viewed->getNearestNonDisabled(time);
    }

    return viewed ? viewed->getNode() : NodePtr();
}

void
ViewerGL::renderLastImageOnDemand(int textureIndex) const
{
    assert(qApp && qApp->thread() == QThread::currentThread());

    unsigned int level;
    SequenceTime time;
    ImageLayerDesc layer;
    RectI rect;
    {
        QMutexLocker l(&_imp->lastRenderedImageMutex);
        const TextureInfo& info = _imp->displayTextures[textureIndex];
        if (!info.imageOnDemand) {
            return;
        }
        level = info.mipmapLevel;
        time = info.time;
        layer = info.onDemandLayer;
        rect = info.onDemandRect;
    }

    const ImagePtr image = renderNodeImage(getViewedNode(textureIndex, time), time, getCurrentView(), level, rect, layer, NULL);

    QMutexLocker l(&_imp->lastRenderedImageMutex);
    TextureInfo& info = _imp->displayTextures[textureIndex];
    // A newer frame may have reached the texture while the image rendered.
    if (!info.imageOnDemand || (info.mipmapLevel != level) || (info.time != time)) {
        return;
    }
    // A failed render is not retried: the histogram asks again on every redraw.
    info.imageOnDemand = false;
    if (image) {
        info.lastRenderedTiles[level] = image;
        info.memoryHeldByLastRenderedImages += image->size();
        getInternalNode()->registerPluginMemory(image->size());
    }
}

bool
ViewerGL::getDisplayedLevelAndLayer(int textureIndex,
                                    unsigned int mipmapLevel,
                                    unsigned int* displayedLevel,
                                    ImageLayerDesc* layer) const
{
    {
        QMutexLocker l(&_imp->lastRenderedImageMutex);
        const TextureInfo& info = _imp->displayTextures[textureIndex];
        if (info.imageOnDemand) {
            *displayedLevel = info.mipmapLevel;
            *layer = info.onDemandLayer;

            return true;
        }
    }
    const ImagePtr displayed = getLastRenderedImageByMipmapLevel(textureIndex, mipmapLevel);
    if (!displayed) {
        return false;
    }
    *displayedLevel = displayed->getMipmapLevel();
    *layer = displayed->getComponents();

    return true;
}

NodePtr
ViewerGL::getViewedNodeInput(int textureIndex,
                             double time) const
{
    NodePtr viewedNode = getViewedNode(textureIndex, time);
    if (!viewedNode) {
        return NodePtr();
    }
    EffectInstancePtr viewed = viewedNode->getEffectInstance();
    if (!viewed) {
        return NodePtr();
    }
    NodePtr input = viewed->getNode()->getPreferredInputNode();
    if (!input || !input->getEffectInstance()) {
        return NodePtr();
    }
    EffectInstancePtr effectiveInput = input->getEffectInstance()->getNearestNonDisabled(time);

    return effectiveInput ? effectiveInput->getNode() : NodePtr();
}

bool
ViewerGL::getInputColorAtCanonicalRect(int textureIndex,
                                       unsigned int mm,
                                       const ImageLayerDesc& layer,
                                       const RectD& canonicalRect,
                                       float* r,
                                       float* g,
                                       float* b,
                                       float* a)
{
    double time;
    {
        QMutexLocker l(&_imp->lastRenderedImageMutex);
        time = _imp->displayTextures[textureIndex].time;
    }
    NodePtr input = getViewedNodeInput(textureIndex, time);
    if (!input) {
        return false;
    }

    // The input is read as the viewer requests it, which is what the viewed node is given there.
    const RenderContextPtr displayContext = getInternalNode()->getInputDisplayContext(input->getEffectInstance());
    // The viewed node may change the pixel aspect ratio, so its input's own ratio at the
    // displayed frame, not the displayed image's, places canonicalRect in the input's pixels.
    NodeMetadataConstPtr inputMetadata;
    {
        ActionContextScope displayed(bool(displayContext), displayContext);
        inputMetadata = input->getEffectInstance()->getMetadata(time, getCurrentView());
    }
    double par = inputMetadata ? inputMetadata->getPixelAspectRatio(-1) : 1.;
    if (par <= 0.) {
        par = 1.;
    }
    RectI pixelRect(int(std::floor(canonicalRect.left() / par)) >> mm,
                    int(std::floor(canonicalRect.bottom())) >> mm,
                    int(std::floor(canonicalRect.right() / par)) >> mm,
                    int(std::floor(canonicalRect.top())) >> mm);
    if (pixelRect.x2 <= pixelRect.x1) {
        pixelRect.x2 = pixelRect.x1 + 1;
    }
    if (pixelRect.y2 <= pixelRect.y1) {
        pixelRect.y2 = pixelRect.y1 + 1;
    }

    float rgba[4];
    if (!sampleNodeColor(input, time, getCurrentView(), mm, pixelRect, layer, rgba, AbortableRenderInfoPtr(), displayContext)) {
        return false;
    }

    // getColorAtInternal() spreads a single channel over RGBA and fills a two-channel image's B
    // and A with 1, so the input and the output of the same layer must be filled alike to compare.
    const std::vector<std::string>& channels = layer.getChannels();
    if (channels.size() == 1) {
        const float value = (channels[0] == "A") ? rgba[3] : rgba[0];
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = value;
    } else if (channels.size() == 2) {
        rgba[2] = 1.f;
        rgba[3] = 1.f;
    }
    *r = rgba[0];
    *g = rgba[1];
    *b = rgba[2];
    *a = rgba[3];

    return true;
}

bool
ViewerGL::pickColorAt(double x,
                      double y, // x and y in canonical coordinates
                      int textureIndex,
                      bool pickOutput,
                      float* r,
                      float* g,
                      float* b,
                      float* a,
                      unsigned int* mipmapLevel,
                      bool* fromInput)
{
    if (!pickOutput) {
        unsigned int displayedLevel;
        ImageLayerDesc layer;
        if (getDisplayedLevelAndLayer(textureIndex, getMipmapLevelCombinedToZoomFactor(), &displayedLevel, &layer)) {
            if (getInputColorAtCanonicalRect(textureIndex, displayedLevel, layer, RectD(x, y, x, y), r, g, b, a)) {
                *mipmapLevel = displayedLevel;
                *fromInput = true;

                return true;
            }
        }
    }
    *fromInput = false;

    return getColorAt(x, y, textureIndex, r, g, b, a, mipmapLevel);
}

bool
ViewerGL::pickColorAtRect(const RectD& rect, // rectangle in canonical coordinates
                          int textureIndex,
                          bool pickOutput,
                          float* r,
                          float* g,
                          float* b,
                          float* a,
                          unsigned int* mipmapLevel,
                          bool* fromInput)
{
    if (!pickOutput) {
        unsigned int displayedLevel;
        ImageLayerDesc layer;
        if (getDisplayedLevelAndLayer(textureIndex, getMipmapLevelCombinedToZoomFactor(), &displayedLevel, &layer)) {
            if (getInputColorAtCanonicalRect(textureIndex, displayedLevel, layer, rect, r, g, b, a)) {
                *mipmapLevel = displayedLevel;
                *fromInput = true;

                return true;
            }
        }
    }
    *fromInput = false;

    return getColorAtRect(rect, textureIndex, r, g, b, a, mipmapLevel);
}

bool
ViewerGL::getDisplayedTextureTime(int textureIndex,
                                  int* time) const
{
    assert(textureIndex == 0 || textureIndex == 1);
    QMutexLocker k(&_imp->lastRenderedImageMutex);

    if (!_imp->displayTextures[textureIndex].isVisible) {
        return false;
    }
    *time = _imp->displayTextures[textureIndex].time;

    return true;
}

int
ViewerGL::getCurrentlyDisplayedTime() const
{
    QMutexLocker k(&_imp->lastRenderedImageMutex);

    if (_imp->displayTextures[0].isVisible) {
        return _imp->displayTextures[0].time;
    } else {
        return _imp->viewerTab->getTimeLine()->currentFrame();
    }
}

void
ViewerGL::getViewerFrameRange(int* first,
                              int* last) const
{
    _imp->viewerTab->getTimelineBounds(first, last);
}

double
ViewerGL::currentTimeForEvent(QInputEvent* e)
{
    // timestamp() is usually in milliseconds
    if ( e->timestamp() ) {
        return (double)e->timestamp() / 1000000;
    }

    // Qt 4 has no event timestamp, use gettimeofday (defined in Timer.cpp for windows)
    struct timeval now;
    gettimeofday(&now, 0);

    return now.tv_sec + now.tv_usec / 1000000.0;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ViewerGL.cpp"
