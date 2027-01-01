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

#include "ViewerGLPrivate.h"

#include <algorithm> // min, max
#include <cassert>
#include <cmath> // sin, cos
#include <cstring> // for std::memcpy
#include <memory> // destroy_at, construct_at
#include <stdexcept>

#include "Global/GLIncludes.h" //!<must be included before QGlWidget because of gl.h and glew.h
#include <QApplication> // qApp

#include <QDateTime>
#include <QDebug>
#include <QOpenGLShaderProgram>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Lut.h" // Color
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/Texture.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ColorSpaceView.h"
#include "Gui/GLContextLoss.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h" // appFont
#include "Gui/Menu.h"
#include "Gui/Shaders.h"
#include "Gui/ViewerTab.h"

#include <QOpenGLContext>

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif
#ifndef M_PI_2
#define M_PI_2      1.57079632679489661923132169163975144   /* pi/2           */
#endif
#ifndef M_PI_4
#define M_PI_4      0.785398163397448309615660845819875721  /* pi/4           */
#endif



NATRON_NAMESPACE_ENTER

/**
 * @brief Deletes the GL objects of a viewer in its current context, which must be current, and returns
 * it to its state before initializeGL(). QOpenGLWidget destroys its context whenever the widget moves to
 * another top-level window and calls initializeGL() again in the new one, so nothing may outlive it.
 **/
template <class ViewerGLImpl>
static void
releaseViewerGLResources(ViewerGLImpl& imp)
{
    imp.releaseShadersRGB();
    if (imp.shaderBlack) {
        imp.shaderBlack->removeAllShaders();
        imp.shaderBlack.reset();
    }
    imp.shaderLoaded = false;
    for (int i = 0; i < 2; ++i) {
        imp.displayTextures[i].texture.reset();
    }
    imp.partialUpdateTextures.clear();

    if (appPTR && appPTR->isOpenGLLoaded()) {
        glCheckError();
        for (std::size_t i = 0; i < imp.pboIds.size(); ++i) {
            glDeleteBuffers(1, &imp.pboIds[i]);
        }
        imp.pboIds.clear();
        imp.updateViewerPboIndex = 0;
        glDeleteBuffers(1, &imp.vboVerticesId);
        glDeleteBuffers(1, &imp.vboTexturesId);
        glDeleteBuffers(1, &imp.iboTriangleStripId);
        imp.vboVerticesId = 0;
        imp.vboTexturesId = 0;
        imp.iboTriangleStripId = 0;
        glDeleteTextures(1, &imp.checkerboardTextureID);
        imp.checkerboardTextureID = 0;
        for (auto& entry : imp.overlayRenderers) {
            imp.overlayUploadsReleased += entry.second->uploadCount();
            entry.second->releaseGLResources();
        }
        for (auto& entry : imp.overlayTextures) {
            entry.second.releaseGL();
        }
        imp.overlayImageRenderer.releaseGLResources();
        if (imp.colorSpaceView) {
            imp.colorSpaceView->releaseGL();
        }
        glCheckError();
    }

    // The glyph atlases are textures of this context: delete them here, and let the next context
    // build its own instead of binding these names.
    imp.overlayRenderers.clear();
    imp.overlayRenderersDrawn.clear();
    imp.overlayTextures.clear();
    imp.overlayTexturesDrawn.clear();
    std::destroy_at(&imp.textRenderer);
    std::construct_at(&imp.textRenderer);
}

/*This class is the the core of the viewer : what displays images, overlays, etc...
   Everything related to OpenGL will (almost always) be in this class */
ViewerGL::Implementation::Implementation(ViewerGL* this_,
                                         ViewerTab* parent)
    : _this(this_)
    , pboIds()
    , vboVerticesId(0)
    , vboTexturesId(0)
    , iboTriangleStripId(0)
    , displayTextures()
    , partialUpdateTextures()
    , shadersRGB()
    , boundShaderRGB(0)
    , shaderBlack()
    , shaderLoaded(false)
    , shaderFailed(false)
    , infoViewer()
    , viewerTab(parent)
    , zoomOrPannedSinceLastFit(false)
    , oldClick()
    , ms(eMouseStateUndefined)
    , hs(eHoverStateNothing)
    , textRenderingColor(200, 200, 200, 255)
    , displayWindowOverlayColor(125, 125, 125, 255)
    , rodOverlayColor(100, 100, 100, 255)
    , _screenPixelRatio(0.)
    , _textFont()
    , overlay(true)
    , updatingTexture(false)
    , clearColor(0, 0, 0, 255)
    , menu(new Menu(_this))
    , persistentMessages()
    , persistentMessageType(0)
    , displayPersistentMessage(false)
    , persistentMessagesCollapsed(appPTR && appPTR->getCurrentSettings() && appPTR->getCurrentSettings()->isViewerMessagesCollapsed())
    , textRenderer()
    , overlayRenderers()
    , overlayRenderersDrawn()
    , overlayUploadsReleased(0)
    , lastMousePosition()
    , lastDragStartPos()
    , hasMovedSincePress(false)
    , setColorPickerCursor(false)
    , currentViewerInfo_btmLeftBBOXoverlay()
    , currentViewerInfo_topRightBBOXoverlay()
    , currentViewerInfo_resolutionOverlay()
    , pickerState(ePickerStateInactive)
    , lastPickerPos()
    , pickerReadsOutput(false)
    , userRoIEnabled(false) // protected by mutex
    , userRoI() // protected by mutex
    , buildUserRoIOnNextPress(false)
    , draggedUserRoI()
    , zoomCtx(0.01, 1024.) // protected by mutex
    , wipeControlsMutex()
    , mixAmount(1.) // protected by mutex
    , wipeAngle(M_PI_2) // protected by mutex
    , wipeCenter()
    , wipeInitialized(false)
    , selectionRectangle()
    , checkerboardTextureID(0)
    , checkerboardTileSize(0)
    , savedTexture(0)
    , prevBoundTexture(0)
    , lastRenderedImageMutex()
    , sizeH()
    , pointerTypeOnPress(ePenTypeLMB)
    , pressureOnPress(1.)
    , pressureOnRelease(1.)
    , wheelDeltaSeekFrame(0)
    , wheelZoomRaw(1.)
    , wheelZoomFactor(0.)
    , isUpdatingTexture(false)
    , renderOnPenUp(false)
    , updateViewerPboIndex(0)
    , colorSpaceView()
    , colorSpaceViewActive(false)
    , colorSpaceViewCapture(false)
{
    infoViewer[0] = 0;
    infoViewer[1] = 0;
    refinementSamples[0] = refinementSamples[1] = -1;
    refinementTarget[0] = refinementTarget[1] = -1;
    refinementPaused[0] = refinementPaused[1] = false;
    refinementStatusPaused[0] = refinementStatusPaused[1] = false;
    refinementMemory[0] = refinementMemory[1] = -1;

    assert( qApp && qApp->thread() == QThread::currentThread() );
    //menu->setFont( QFont(appFont,appFontSize) );

    //        QDesktopWidget* desktop = QApplication::desktop();
    //        QRect r = desktop->screenGeometry();
    //        sizeH = r.size();
    sizeH.setWidth(10000);
    sizeH.setHeight(10000);
}

ViewerGL::Implementation::~Implementation()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    // ~QOpenGLWidget destroys the context once this object is gone.
    GLContextLoss::releaseNow(_this);
}

//static const GLfloat renderingTextureCoordinates[32] = {
//    0 , 1 , //0
//    0 , 1 , //1
//    1 , 1 , //2
//    1 , 1 , //3
//    0 , 1 , //4
//    0 , 1 , //5
//    1 , 1 , //6
//    1 , 1 , //7
//    0 , 0 , //8
//    0 , 0 , //9
//    1 , 0 , //10
//    1 , 0 , //11
//    0 , 0 , //12
//    0 , 0 , //13
//    1 , 0 , //14
//    1 , 0   //15
//};

/*see http://www.learnopengles.com/android-lesson-eight-an-introduction-to-index-buffer-objects-ibos/ */
static const GLubyte triangleStrip[28] = {
    0, 4, 1, 5, 2, 6, 3, 7,
    7, 4,
    4, 8, 5, 9, 6, 10, 7, 11,
    11, 8,
    8, 12, 9, 13, 10, 14, 11, 15
};

/*
   ASCII art of the vertices used to render.
   The actual texture seen on the viewport is the rect (5,9,10,6).
   We draw  3*6 strips
 */

// 0___1___2___3
// |  /|  /|  /|
// | / | / | / |
// |/  |/  |/  |
// 4---5---6----7
// |  /|  /|  /|
// | / | / | / |
// |/  |/  |/  |
// 8---9--10--11
// |  /|  /|  /|
// | / | / | / |
// |/  |/  |/  |
// 12--13--14--15
void
ViewerGL::Implementation::drawRenderingVAO(unsigned int mipmapLevel,
                                           int textureIndex,
                                           ViewerGL::DrawPolygonModeEnum polygonMode,
                                           bool background)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == _this->context() );

    bool useShader = _this->getBitDepth() != eImageBitDepthByte;


    ///the texture rectangle in image coordinates. The values in it are multiples of tile size.
    ///
    const TextureRect &roiRounded = this->displayTextures[textureIndex].texture->getTextureRect();
    const TextureRect& roiNotRounded = this->displayTextures[textureIndex].roiNotRoundedToTileSize;

    ///This is the coordinates in the image being rendered where datas are valid, this is in pixel coordinates
    ///at the time we initialize it but we will convert it later to canonical coordinates. See 1)
    const double par = roiRounded.par;
    const RectD canonicalRoIRoundedToTileSize = roiRounded.toCanonical_noClipping(mipmapLevel, par);
    const RectD canonicalRoINotRounded = roiNotRounded.toCanonical_noClipping(mipmapLevel, par);

    ///the RoD of the image in canonical coords.
    RectD rod = _this->getRoD(textureIndex);

    const bool clipToDisplayWindow = _this->isClippingImageToFormat();
    RectD rectClippedToRoI(canonicalRoIRoundedToTileSize);
    rectClippedToRoI.clipIfOverlaps(rod);


    if (clipToDisplayWindow) {
        rod.clipIfOverlaps(this->displayTextures[textureIndex].format);
        rectClippedToRoI.clipIfOverlaps(this->displayTextures[textureIndex].format);
    }

    


    //if user RoI is enabled, clip the rod to that roi
    bool userRoiEnabled;
    {
        QMutexLocker l(&this->userRoIMutex);
        userRoiEnabled = this->userRoIEnabled;
    }


    ////The texture real size (r.w,r.h) might be slightly bigger than the actual
    ////pixel coordinates bounds r.x1,r.x2 r.y1 r.y2 because we clipped these bounds against the bounds
    ////in the ViewerInstance::renderViewer function. That means we need to draw actually only the part of
    ////the texture that contains the bounds.
    ////Notice that r.w and r.h are scaled to the closest Po2 of the current scaling factor, so we need to scale it up
    ////So it is in the same coordinates as the bounds.
    ///Edit: we no longer divide by the closestPo2 since the viewer now computes images at lower resolution by itself, the drawing
    ///doesn't need to be scaled.

    if (userRoiEnabled) {
        {
            QMutexLocker l(&this->userRoIMutex);
            //if the userRoI isn't intersecting the rod, just don't render anything
            rod.clip(this->userRoI);
            if ( rod.isNull() ) {
                return;
            }
        }
        rectClippedToRoI.clipIfOverlaps(rod);
        //clipTexCoords<RectD>(canonicalTexRect,rectClippedToRoI,texBottom,texTop,texLeft,texRight);
    }

    const double pixelCenterOffset = 0.5;
    // The texture coordinates are held at the centres of the outermost drawn pixels, so whatever is drawn
    // past them repeats those pixels.
    RectD edgePixelCenters(rectClippedToRoI);
    edgePixelCenters.x1 += pixelCenterOffset * par;
    edgePixelCenters.x2 -= pixelCenterOffset * par;
    edgePixelCenters.y1 += pixelCenterOffset;
    edgePixelCenters.y2 -= pixelCenterOffset;

    // Under Stretch the image's edge repeats over the visible area past its RoD, as every node reading it
    // sees it; the RoD and the rendered region stay as they are, so the edge pixels are already in the texture.
    RectD drawnRect(rod);
    if (this->displayTextures[textureIndex].edgeMode == EdgeMode::Stretch) {
        RectD visible;
        {
            QMutexLocker l(&this->zoomCtxMutex);
            visible = RectD(this->zoomCtx.left(), this->zoomCtx.bottom(), this->zoomCtx.right(), this->zoomCtx.top());
        }
        if (clipToDisplayWindow) {
            visible = visible.intersect(this->displayTextures[textureIndex].format);
        }
        if (userRoiEnabled) {
            QMutexLocker l(&this->userRoIMutex);
            visible = visible.intersect(this->userRoI);
        }
        if (!visible.isNull()) {
            drawnRect.merge(visible);
        }
    }

    const bool drawCheckerboard = background && this->viewerTab->isCheckerboardEnabled() && (polygonMode != eDrawPolygonModeWipeRight);

    if (polygonMode != eDrawPolygonModeWhole) {
        /// draw only  the plane defined by the wipe handle
        const bool rightPlane = (polygonMode == eDrawPolygonModeWipeRight);
        QPolygonF drawnPolygon;
        Implementation::WipePolygonEnum polyType = this->getWipePolygon(drawnRect, rightPlane, &drawnPolygon);

        if (polyType == Implementation::eWipePolygonEmpty) {
            ///don't draw anything
            return;
        } else if (polyType == Implementation::eWipePolygonPartial) {
            if (drawCheckerboard) {
                bool isblend = glIsEnabled(GL_BLEND);
                if (isblend) {
                    glDisable(GL_BLEND);
                }
                this->drawCheckerboardTexture(drawnPolygon);
                if (isblend) {
                    glEnable(GL_BLEND);
                }
            }

            this->bindTextureAndActivateShader(textureIndex, useShader);

            // The clamped texture coordinates are affine only within each cell of the grid the edge pixel
            // centres cut drawnRect into, so each cell's part of the wipe plane is drawn on its own.
            const double xs[4] = { drawnRect.x1, edgePixelCenters.x1, edgePixelCenters.x2, drawnRect.x2 };
            const double ys[4] = { drawnRect.y1, edgePixelCenters.y1, edgePixelCenters.y2, drawnRect.y2 };
            for (int j = 0; j < 3; ++j) {
                for (int i = 0; i < 3; ++i) {
                    const RectD cell(xs[i], ys[j], xs[i + 1], ys[j + 1]);
                    if (cell.isNull()) {
                        continue;
                    }
                    QPolygonF cellPolygon;
                    const Implementation::WipePolygonEnum cellType = this->getWipePolygon(cell, rightPlane, &cellPolygon);
                    if (cellType == Implementation::eWipePolygonEmpty) {
                        continue;
                    }
                    if (cellType == Implementation::eWipePolygonFull) {
                        cellPolygon.clear();
                        cellPolygon << QPointF(cell.x1, cell.y1) << QPointF(cell.x2, cell.y1) << QPointF(cell.x2, cell.y2) << QPointF(cell.x1, cell.y2);
                    }
                    glBegin(GL_POLYGON);
                    for (int k = 0; k < cellPolygon.size(); ++k) {
                        const QPointF& vCoord = cellPolygon[k];
                        const double tx = std::min(std::max(vCoord.x(), edgePixelCenters.x1), edgePixelCenters.x2);
                        const double ty = std::min(std::max(vCoord.y(), edgePixelCenters.y1), edgePixelCenters.y2);
                        glTexCoord2d((tx - canonicalRoIRoundedToTileSize.x1) / canonicalRoIRoundedToTileSize.width(),
                                     (ty - canonicalRoIRoundedToTileSize.y1) / canonicalRoIRoundedToTileSize.height());
                        glVertex2d(vCoord.x(), vCoord.y());
                    }
                    glEnd();
                }
            }

            this->unbindTextureAndReleaseShader(useShader);
        } else {
            ///draw the all polygon as usual
            polygonMode = eDrawPolygonModeWhole;
        }
    }

    if (polygonMode == eDrawPolygonModeWhole) {
        // draw vertices at the center of the first and last pixel in the texture, with the same texture coordinates
        rectClippedToRoI = edgePixelCenters;
        ///Vertices are in canonical coords
        GLfloat vertices[32] = {
            (GLfloat)drawnRect.left(), (GLfloat)drawnRect.top(), // 0
            (GLfloat)rectClippedToRoI.x1, (GLfloat)drawnRect.top(), // 1
            (GLfloat)rectClippedToRoI.x2, (GLfloat)drawnRect.top(), // 2
            (GLfloat)drawnRect.right(), (GLfloat)drawnRect.top(), // 3
            (GLfloat)drawnRect.left(), (GLfloat)rectClippedToRoI.y2, // 4
            (GLfloat)rectClippedToRoI.x1, (GLfloat)rectClippedToRoI.y2, // 5
            (GLfloat)rectClippedToRoI.x2, (GLfloat)rectClippedToRoI.y2, // 6
            (GLfloat)drawnRect.right(), (GLfloat)rectClippedToRoI.y2, // 7
            (GLfloat)drawnRect.left(), (GLfloat)rectClippedToRoI.y1, // 8
            (GLfloat)rectClippedToRoI.x1, (GLfloat)rectClippedToRoI.y1, // 9
            (GLfloat)rectClippedToRoI.x2, (GLfloat)rectClippedToRoI.y1, // 10
            (GLfloat)drawnRect.right(), (GLfloat)rectClippedToRoI.y1, // 11
            (GLfloat)drawnRect.left(), (GLfloat)drawnRect.bottom(), // 12
            (GLfloat)rectClippedToRoI.x1, (GLfloat)drawnRect.bottom(), // 13
            (GLfloat)rectClippedToRoI.x2, (GLfloat)drawnRect.bottom(), // 14
            (GLfloat)drawnRect.right(), (GLfloat)drawnRect.bottom() // 15
        };

        //        GLfloat texBottom =  0;
        //        GLfloat texTop =  (GLfloat)(r.y2 - r.y1)  / (GLfloat)(r.h /** r.closestPo2*/);
        //        GLfloat texLeft = 0;
        //        GLfloat texRight = (GLfloat)(r.x2 - r.x1)  / (GLfloat)(r.w /** r.closestPo2*/);
        GLfloat texBottom = (GLfloat)(rectClippedToRoI.y1 - canonicalRoIRoundedToTileSize.y1)  / canonicalRoIRoundedToTileSize.height();
        GLfloat texTop = (GLfloat)(rectClippedToRoI.y2 - canonicalRoIRoundedToTileSize.y1)  / canonicalRoIRoundedToTileSize.height();
        GLfloat texLeft = (GLfloat)(rectClippedToRoI.x1 - canonicalRoIRoundedToTileSize.x1)  / canonicalRoIRoundedToTileSize.width();
        GLfloat texRight = (GLfloat)(rectClippedToRoI.x2 - canonicalRoIRoundedToTileSize.x1)  / canonicalRoIRoundedToTileSize.width();
        GLfloat renderingTextureCoordinates[32] = {
            texLeft, texTop,   //0
            texLeft, texTop,   //1
            texRight, texTop,  //2
            texRight, texTop,   //3
            texLeft, texTop,   //4
            texLeft, texTop,   //5
            texRight, texTop,   //6
            texRight, texTop,   //7
            texLeft, texBottom,   //8
            texLeft, texBottom,   //9
            texRight, texBottom,    //10
            texRight, texBottom,   //11
            texLeft, texBottom,   // 12
            texLeft, texBottom,   //13
            texRight, texBottom,   //14
            texRight, texBottom    //15
        };

        if (drawCheckerboard) {
            bool isblend = glIsEnabled(GL_BLEND);
            if (isblend) {
                glDisable(GL_BLEND);
            }
            this->drawCheckerboardTexture(drawnRect);
            if (isblend) {
                glEnable(GL_BLEND);
            }
        }

        this->bindTextureAndActivateShader(textureIndex, useShader);

        glCheckError();

        glBindBuffer(GL_ARRAY_BUFFER, this->vboVerticesId);
        glBufferSubData(GL_ARRAY_BUFFER, 0, 32 * sizeof(GLfloat), vertices);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, 0);

        glBindBuffer(GL_ARRAY_BUFFER, this->vboTexturesId);
        glBufferSubData(GL_ARRAY_BUFFER, 0, 32 * sizeof(GLfloat), renderingTextureCoordinates);
        glClientActiveTexture(GL_TEXTURE0);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, 0, 0);

        glDisableClientState(GL_COLOR_ARRAY);

        glBindBuffer(GL_ARRAY_BUFFER, 0);

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, this->iboTriangleStripId);
        glDrawElements(GL_TRIANGLE_STRIP, 28, GL_UNSIGNED_BYTE, 0);
        glCheckErrorIgnoreOSXBug();

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDisableClientState(GL_VERTEX_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glCheckError();

        this->unbindTextureAndReleaseShader(useShader);
    }
} // drawRenderingVAO

bool
ViewerGL::Implementation::displaysImageAt(int textureIndex,
                                          double x,
                                          double y) const
{
    const TextureInfo& info = displayTextures[textureIndex];
    const RectD& rod = info.rod;
    if ((x >= rod.x1) && (x < rod.x2) && (y >= rod.y1) && (y < rod.y2)) {
        return true;
    }

    return (info.edgeMode == EdgeMode::Stretch) && !rod.isNull();
}

bool
ViewerGL::Implementation::getStretchPixelBounds(int textureIndex,
                                                unsigned int mipmapLevel,
                                                double par,
                                                RectI* bounds) const
{
    const TextureInfo& info = displayTextures[textureIndex];
    const RectD& rod = info.rod;
    if ((info.edgeMode != EdgeMode::Stretch) || rod.isNull()) {
        return false;
    }
    // The pixels under the centres drawRenderingVAO() holds its texture coordinates at.
    const double scale = 1. / (1 << mipmapLevel);
    const double pixelCenterOffset = 0.5;
    bounds->x1 = (int)std::floor((rod.x1 + pixelCenterOffset * par) * scale / par);
    bounds->x2 = (int)std::floor((rod.x2 - pixelCenterOffset * par) * scale / par) + 1;
    bounds->y1 = (int)std::floor((rod.y1 + pixelCenterOffset) * scale);
    bounds->y2 = (int)std::floor((rod.y2 - pixelCenterOffset) * scale) + 1;
    if (bounds->x2 <= bounds->x1) {
        bounds->x2 = bounds->x1 + 1;
    }
    if (bounds->y2 <= bounds->y1) {
        bounds->y2 = bounds->y1 + 1;
    }

    return true;
}

void
ViewerGL::Implementation::initializeGL()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    _this->makeCurrent();
    GLContextLoss::watch(_this, [this]() {
        releaseViewerGLResources(*this);
    });
    initAndCheckGlExtensions();

    int format, internalFormat, glType;
    Texture::getRecommendedTexParametersForRGBAByteTexture(&format, &internalFormat, &glType);
    displayTextures[0].texture.reset( new Texture(GL_TEXTURE_2D, GL_LINEAR, GL_NEAREST, GL_CLAMP_TO_EDGE, Texture::eDataTypeByte, format, internalFormat, glType) );
    displayTextures[1].texture.reset( new Texture(GL_TEXTURE_2D, GL_LINEAR, GL_NEAREST, GL_CLAMP_TO_EDGE, Texture::eDataTypeByte, format, internalFormat, glType) );


    // glGenVertexArrays(1, &_vaoId);
    glGenBuffers(1, &this->vboVerticesId);
    glGenBuffers(1, &this->vboTexturesId);
    glGenBuffers(1, &this->iboTriangleStripId);

    glBindBuffer(GL_ARRAY_BUFFER, this->vboTexturesId);
    glBufferData(GL_ARRAY_BUFFER, 32 * sizeof(GLfloat), 0, GL_DYNAMIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, this->vboVerticesId);
    glBufferData(GL_ARRAY_BUFFER, 32 * sizeof(GLfloat), 0, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, this->iboTriangleStripId);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 28 * sizeof(GLubyte), triangleStrip, GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glCheckError();

    initializeCheckerboardTexture(true);

    _this->initShaderGLSL();

    glCheckError();
}

bool
ViewerGL::Implementation::initAndCheckGlExtensions()
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    assert( QOpenGLContext::currentContext() == _this->context() );
    assert( QOpenGLShaderProgram::hasOpenGLShaderPrograms( _this->context() ) );

    return true;
}

void
ViewerGL::Implementation::getBaseTextureCoordinates(const RectI & r,
                                                    int closestPo2,
                                                    int texW,
                                                    int texH,
                                                    GLfloat & bottom,
                                                    GLfloat & top,
                                                    GLfloat & left,
                                                    GLfloat & right)
{
    bottom =  0;
    top =  (GLfloat)(r.y2 - r.y1)  / (GLfloat)(texH * closestPo2);
    left = 0;
    right = (GLfloat)(r.x2 - r.x1)  / (GLfloat)(texW * closestPo2);
}

void
ViewerGL::Implementation::getPolygonTextureCoordinates(const QPolygonF & polygonPoints,
                                                       const RectD & texRect,
                                                       QPolygonF & texCoords)
{
    texCoords.resize( polygonPoints.size() );
    for (int i = 0; i < polygonPoints.size(); ++i) {
        const QPointF & polygonPoint = polygonPoints.at(i);
        QPointF texCoord;
        texCoord.setX( (polygonPoint.x() - texRect.x1) / texRect.width() ); // * (right - left));
        texCoord.setY( (polygonPoint.y() - texRect.y1) / texRect.height() ); // * (top - bottom));
        texCoords[i] = texCoord;
    }
}

ViewerGL::Implementation::WipePolygonEnum
ViewerGL::Implementation::getWipePolygon(const RectD & texRectClipped,
                                         bool rightPlane,
                                         QPolygonF * polygonPoints) const
{
    ///Compute a second point on the plane separator line
    ///we don't really care how far it is from the center point, it just has to be on the line
    QPointF center;
    double angle;
    {
        QMutexLocker l(&wipeControlsMutex);
        center = wipeCenter;
        angle = wipeAngle;
    }

    ///extrapolate the line to the maximum size of the RoD so we're sure the line
    ///intersection algorithm works
    double maxSize = std::max(texRectClipped.x2 - texRectClipped.x1, texRectClipped.y2 - texRectClipped.y1) * 10000.;
    double xmax, ymax;

    xmax = std::cos(angle + M_PI_2) * maxSize;
    ymax = std::sin(angle + M_PI_2) * maxSize;


    // first, compute whether the whole rectangle is on one side of the wipe
    const QPointF firstPoint ( center.x() + (rightPlane ? xmax : -xmax), center.y() + (rightPlane ? ymax : -ymax) );
    const QPointF secondPoint( center.x() + (rightPlane ? -xmax : xmax), center.y() + (rightPlane ? -ymax : ymax) );
    double crossProd11  = ( ( secondPoint.x() - center.x() ) * ( texRectClipped.y1 - center.y() )
                            - ( secondPoint.y() - center.y() ) * ( texRectClipped.x1 - center.x() ) );
    double crossProd12  = ( ( secondPoint.x() - center.x() ) * ( texRectClipped.y2 - center.y() )
                            - ( secondPoint.y() - center.y() ) * ( texRectClipped.x1 - center.x() ) );
    double crossProd21  = ( ( secondPoint.x() - center.x() ) * ( texRectClipped.y1 - center.y() )
                            - ( secondPoint.y() - center.y() ) * ( texRectClipped.x2 - center.x() ) );
    double crossProd22  = ( ( secondPoint.x() - center.x() ) * ( texRectClipped.y2 - center.y() )
                            - ( secondPoint.y() - center.y() ) * ( texRectClipped.x2 - center.x() ) );

    polygonPoints->clear();

    // if all cross products have the same sign, the rectangle is on one side
    if ( (crossProd11 >= 0) && (crossProd12 >= 0) && (crossProd21 >= 0) && (crossProd22 >= 0) ) {
        return ViewerGL::Implementation::eWipePolygonFull;
    }
    if ( (crossProd11 <= 0) && (crossProd12 <= 0) && (crossProd21 <= 0) && (crossProd22 <= 0) ) {
        return ViewerGL::Implementation::eWipePolygonEmpty;
    }

    // now go through all four corners:
    // - if the cross product is positive, the corner must be inserted
    // - if the cross-product changes sign then the intersection must be inserted
    const QLineF inter(firstPoint, secondPoint);
    if (crossProd11 >= 0) {
        *polygonPoints << QPointF(texRectClipped.x1, texRectClipped.y1);
    }
    if (crossProd11 * crossProd21 < 0) {
        QLineF e(texRectClipped.x1, texRectClipped.y1, texRectClipped.x2, texRectClipped.y1);
        QPointF p;
        QLineF::IntersectionType t = inter.intersects(e, &p);

        if (t == QLineF::BoundedIntersection) {
            *polygonPoints << p;
        }
    }
    if (crossProd21 >= 0) {
        *polygonPoints << QPointF(texRectClipped.x2, texRectClipped.y1);
    }
    if (crossProd21 * crossProd22 < 0) {
        QLineF e(texRectClipped.x2, texRectClipped.y1, texRectClipped.x2, texRectClipped.y2);
        QPointF p;
        QLineF::IntersectionType t = inter.intersects(e, &p);
        if (t == QLineF::BoundedIntersection) {
            *polygonPoints << p;
        }
    }
    if (crossProd22 >= 0) {
        *polygonPoints << QPointF(texRectClipped.x2, texRectClipped.y2);
    }
    if (crossProd22 * crossProd12 < 0) {
        QLineF e(texRectClipped.x2, texRectClipped.y2, texRectClipped.x1, texRectClipped.y2);
        QPointF p;
        QLineF::IntersectionType t = inter.intersects(e, &p);
        if (t == QLineF::BoundedIntersection) {
            *polygonPoints << p;
        }
    }
    if (crossProd12 >= 0) {
        *polygonPoints << QPointF(texRectClipped.x1, texRectClipped.y2);
    }
    if (crossProd12 * crossProd11 < 0) {
        QLineF e(texRectClipped.x1, texRectClipped.y2, texRectClipped.x1, texRectClipped.y1);
        QPointF p;
        QLineF::IntersectionType t = inter.intersects(e, &p);
        if (t == QLineF::BoundedIntersection) {
            *polygonPoints << p;
        }
    }

    return ViewerGL::Implementation::eWipePolygonPartial;
} // getWipePolygon

void
ViewerGL::Implementation::drawArcOfCircle(const QPointF & center,
                                          double radiusX,
                                          double radiusY,
                                          double startAngle,
                                          double endAngle)
{
    double alpha = startAngle;
    double x, y;

    {
        GLProtectAttrib a(GL_CURRENT_BIT);

        if ( (hs == eHoverStateWipeMix) || (ms == eMouseStateDraggingWipeMixHandle) ) {
            glColor3f(0, 1, 0);
        }
        glBegin(GL_POINTS);
        while (alpha <= endAngle) {
            x = center.x()  + radiusX * std::cos(alpha);
            y = center.y()  + radiusY * std::sin(alpha);
            glVertex2d(x, y);
            alpha += 0.01;
        }
        glEnd();
    } // GLProtectAttrib a(GL_CURRENT_BIT);
}

void
ViewerGL::Implementation::bindTextureAndActivateShader(int i,
                                                       bool useShader)
{
    assert(displayTextures[i].texture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&prevBoundTexture);
    glBindTexture( GL_TEXTURE_2D, displayTextures[i].texture->getTexID() );
    // debug (so the OpenGL debugger can make a breakpoint here)
    //GLfloat d;
    //glReadPixels(0, 0, 1, 1, GL_RED, GL_FLOAT, &d);
    if (useShader) {
        if (!activateShaderRGB(i)) {
            glUseProgram(0);
        }
    }
    glCheckError();
}

void
ViewerGL::Implementation::unbindTextureAndReleaseShader(bool useShader)
{
    if (useShader) {
        const ViewerRGBShader& shader = shadersRGB[boundShaderRGB];
        if (shader.program) {
            shader.program->release();
        }
        for (std::size_t i = 0; i < shader.ocioTextures.size(); ++i) {
            glActiveTexture((GLenum)(GL_TEXTURE1 + i));
            glBindTexture(shader.ocioTextures[i].target, 0);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    glCheckError();
    glBindTexture(GL_TEXTURE_2D, prevBoundTexture);
}

void
ViewerGL::Implementation::drawSelectionRectangle()
{
    double screenPixelRatio = _this->getScreenPixelRatio();
    {
        GLProtectAttrib a(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);
        glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);

        glColor4f(0.5, 0.8, 1., 0.4);
        QPointF btmRight = selectionRectangle.bottomRight();
        QPointF topLeft = selectionRectangle.topLeft();

        glBegin(GL_POLYGON);
        glVertex2f( topLeft.x(), btmRight.y() );
        glVertex2f( topLeft.x(), topLeft.y() );
        glVertex2f( btmRight.x(), topLeft.y() );
        glVertex2f( btmRight.x(), btmRight.y() );
        glEnd();


        glLineWidth(1.5 * screenPixelRatio);
        glBegin(GL_LINE_LOOP);
        glVertex2f( topLeft.x(), btmRight.y() );
        glVertex2f( topLeft.x(), topLeft.y() );
        glVertex2f( btmRight.x(), topLeft.y() );
        glVertex2f( btmRight.x(), btmRight.y() );
        glEnd();

        glCheckError();
    } // GLProtectAttrib a(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);
}

void
ViewerGL::Implementation::drawCheckerboardTexture(const RectD& rod)
{
    // Re-use drawCheckerboardTexture(const QPolygonF& polygon).
    // Another solution would be to use glScissor, but:
    // - glScissor is not used often in OpenGL, and often has bugs in OpenGL implementations.
    // - glScissor seems to have a bug, at least on macOS Catalina and Big Sur (10.15/11.x).
    // See:
    // - https://discuss.pixls.us/t/checker-mask-offset-issue/24784
    // - https://github.com/NatronGitHub/Natron/issues/614
    // glScissor-based implementation available from:
    // https://github.com/NatronGitHub/Natron/blob/c8e931817493afaf44bac0ca8f78c982b4c50a31/Gui/ViewerGLPrivate.cpp#L735

    QPolygonF polygon;
    polygon << QPointF(rod.x1, rod.y1) << QPointF(rod.x2, rod.y1) << QPointF(rod.x2, rod.y2) << QPointF(rod.x1, rod.y2);
    drawCheckerboardTexture(polygon);
}

void
ViewerGL::Implementation::drawCheckerboardTexture(const QPolygonF& polygon)
{
    ///We divide by 2 the tiles count because one texture is 4 tiles actually
    QPointF topLeft, btmRight;
    double screenW, screenH;
    {
        QMutexLocker l(&zoomCtxMutex);
        topLeft = zoomCtx.toZoomCoordinates(0, 0);
        screenW = zoomCtx.screenWidth();
        screenH = zoomCtx.screenHeight();
        btmRight = zoomCtx.toZoomCoordinates(screenW - 1, screenH - 1);
    }
    double xTilesCountF = screenW / (checkerboardTileSize * 4); //< 4 because the texture contains 4 tiles
    double yTilesCountF = screenH / (checkerboardTileSize * 4);
    GLuint savedTexture;

    glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&savedTexture);
    {
        GLProtectAttrib a(GL_ENABLE_BIT);

        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, checkerboardTextureID);
        glBegin(GL_POLYGON);
        for (QPolygonF::const_iterator it = polygon.begin();
             it != polygon.end();
             ++it) {
            // Count the y texture coordinate from the top, so that the checkerboard texture doesn't
            // change when we enable wipe (which removes space from the bottom of the window).
            glTexCoord2d( xTilesCountF * ( it->x() - topLeft.x() )  / ( btmRight.x() - topLeft.x() ),
                          yTilesCountF * ( topLeft.y() - it->y() ) / ( topLeft.y() - btmRight.y() ) );
            glVertex2d( it->x(), it->y() );
        }
        glEnd();


        //glDisable(GL_SCISSOR_TEST);
    } // GLProtectAttrib a(GL_SCISSOR_BIT | GL_ENABLE_BIT);
    glBindTexture(GL_TEXTURE_2D, savedTexture);
    glCheckError();
}

void
ViewerGL::Implementation::initializeCheckerboardTexture(bool mustCreateTexture)
{
    if (mustCreateTexture) {
        glGenTextures(1, &checkerboardTextureID);
    }
    GLuint savedTexture;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&savedTexture);
    {
        GLProtectAttrib a(GL_ENABLE_BIT);

        glEnable(GL_TEXTURE_2D);
        glBindTexture (GL_TEXTURE_2D, checkerboardTextureID);

        glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

        glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

        double color1[4];
        double color2[4];
        appPTR->getCurrentSettings()->getCheckerboardColor1(&color1[0], &color1[1], &color1[2], &color1[3]);
        appPTR->getCurrentSettings()->getCheckerboardColor2(&color2[0], &color2[1], &color2[2], &color2[3]);

        unsigned char checkerboardTexture[16];
        ///Fill the first line
        for (int i = 0; i < 4; ++i) {
            checkerboardTexture[i] = Color::floatToInt<256>(color1[i]);
            checkerboardTexture[i + 4] = Color::floatToInt<256>(color2[i]);
        }
        ///Copy the first line to the second line
        std::memcpy(&checkerboardTexture[8], &checkerboardTexture[4], sizeof(unsigned char) * 4);
        std::memcpy(&checkerboardTexture[12], &checkerboardTexture[0], sizeof(unsigned char) * 4);

        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, (void*)checkerboardTexture);
    } // GLProtectAttrib a(GL_ENABLE_BIT);
    glBindTexture(GL_TEXTURE_2D, savedTexture);

    checkerboardTileSize = appPTR->getCurrentSettings()->getCheckerboardTileSize();
}

ProjectColorManagement::DisplayProcessorPtr
ViewerGL::Implementation::getDisplayProcessor(int textureIndex) const
{
    ViewerInstance* node = _this->getInternalNode();
    if (node && (textureIndex >= 0)) {
        return node->getDisplayProcessor(textureIndex);
    }
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (!colorManagement) {
        return ProjectColorManagement::DisplayProcessorPtr();
    }
    std::string display, view, look;
    node->getResolvedDisplayTransform(&display, &view, &look);

    return colorManagement->getDisplayProcessor(project->getWorkingColorSpace(), display, view, look);
}

void
ViewerGL::Implementation::deleteOCIOTextures(ViewerRGBShader& shader)
{
    for (std::size_t i = 0; i < shader.ocioTextures.size(); ++i) {
        glDeleteTextures(1, &shader.ocioTextures[i].id);
    }
    shader.ocioTextures.clear();
}

void
ViewerGL::Implementation::releaseShadersRGB()
{
    for (ViewerRGBShader& shader : shadersRGB) {
        deleteOCIOTextures(shader);
        shader.ocioShaderDesc.reset();
        shader.cacheID.clear();
        if (shader.program) {
            shader.program->removeAllShaders();
            shader.program.reset();
        }
    }
    boundShaderRGB = 0;
}

static void
setOCIOTextureParameters(GLenum target,
                         OCIO_NAMESPACE::Interpolation interpolation)
{
    const GLint filter = (interpolation == OCIO_NAMESPACE::INTERP_NEAREST) ? GL_NEAREST : GL_LINEAR;

    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    if (target != GL_TEXTURE_1D) {
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (target == GL_TEXTURE_3D) {
        glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    }
}

bool
ViewerGL::Implementation::buildShaderRGB(ViewerRGBShader& shader,
                                         const ProjectColorManagement::DisplayProcessorPtr& processor)
{
    // always running in the main thread
    assert(qApp && qApp->thread() == QThread::currentThread());

    deleteOCIOTextures(shader);
    shader.ocioShaderDesc.reset();
    shader.cacheID.clear();
    if (shader.program) {
        shader.program->removeAllShaders();
        shader.program.reset();
    }

    QString error;
    OCIO_NAMESPACE::GpuShaderDescRcPtr desc;
    std::string ocioShaderText;
    if (!processor || !processor->processor) {
        error = QString::fromUtf8("the OpenColorIO config cannot build the display transform");
    } else {
        try {
            desc = OCIO_NAMESPACE::GpuShaderDesc::CreateShaderDesc();
            desc->setLanguage(OCIO_NAMESPACE::GPU_LANGUAGE_GLSL_1_2);
            desc->setFunctionName("OCIODisplay");
            desc->setResourcePrefix("ocio_");
            processor->processor->getDefaultGPUProcessor()->extractGpuShaderInfo(desc);
            ocioShaderText = desc->getShaderText();
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
    }

    if (error.isEmpty()) {
        // A bound unpack PBO would otherwise be read as the LUT source.
        GLint prevUnpackBuffer = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING_ARB, &prevUnpackBuffer);
        if (prevUnpackBuffer) {
            glBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, 0);
        }
        GLint prevActiveTexture = GL_TEXTURE0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);

        try {
            GLenum unit = GL_TEXTURE1;
            const unsigned num3D = desc->getNum3DTextures();
            for (unsigned idx = 0; idx < num3D; ++idx, ++unit) {
                const char* textureName = 0;
                const char* samplerName = 0;
                unsigned edgelen = 0;
                OCIO_NAMESPACE::Interpolation interpolation = OCIO_NAMESPACE::INTERP_LINEAR;
                desc->get3DTexture(idx, textureName, samplerName, edgelen, interpolation);
                const float* values = 0;
                desc->get3DTextureValues(idx, values);
                if (!samplerName || !values || (edgelen == 0)) {
                    throw std::runtime_error("an OpenColorIO 3D LUT has no data");
                }

                OCIOLutTexture texture;
                texture.target = GL_TEXTURE_3D;
                texture.samplerName = samplerName;
                glGenTextures(1, &texture.id);
                shader.ocioTextures.push_back(texture);
                glActiveTexture(unit);
                glBindTexture(GL_TEXTURE_3D, texture.id);
                setOCIOTextureParameters(GL_TEXTURE_3D, interpolation);
                glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB32F_ARB, edgelen, edgelen, edgelen, 0, GL_RGB, GL_FLOAT, values);
            }

            const unsigned numTextures = desc->getNumTextures();
            for (unsigned idx = 0; idx < numTextures; ++idx, ++unit) {
                const char* textureName = 0;
                const char* samplerName = 0;
                unsigned width = 0;
                unsigned height = 0;
                OCIO_NAMESPACE::GpuShaderDesc::TextureType channel = OCIO_NAMESPACE::GpuShaderDesc::TEXTURE_RGB_CHANNEL;
                OCIO_NAMESPACE::Interpolation interpolation = OCIO_NAMESPACE::INTERP_LINEAR;
#if OCIO_VERSION_HEX >= 0x02030000
                OCIO_NAMESPACE::GpuShaderCreator::TextureDimensions dimensions = OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_2D;
                desc->getTexture(idx, textureName, samplerName, width, height, channel, dimensions, interpolation);
                const bool is1D = (dimensions == OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_1D);
#else
                desc->getTexture(idx, textureName, samplerName, width, height, channel, interpolation);
                const bool is1D = (height <= 1);
#endif
                const float* values = 0;
                desc->getTextureValues(idx, values);
                if (!samplerName || !values || (width == 0)) {
                    throw std::runtime_error("an OpenColorIO LUT has no data");
                }
                if (height == 0) {
                    height = 1;
                }

                std::vector<float> rgb;
                const float* pixels = values;
                if (channel == OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_RED_CHANNEL) {
                    // Expanded to RGB because GL 2.0 has no single-channel float texture format.
                    const std::size_t count = (std::size_t)width * height;
                    rgb.resize(3 * count);
                    for (std::size_t i = 0; i < count; ++i) {
                        rgb[3 * i] = rgb[3 * i + 1] = rgb[3 * i + 2] = values[i];
                    }
                    pixels = &rgb[0];
                }

                OCIOLutTexture texture;
                texture.target = is1D ? GL_TEXTURE_1D : GL_TEXTURE_2D;
                texture.samplerName = samplerName;
                glGenTextures(1, &texture.id);
                shader.ocioTextures.push_back(texture);
                glActiveTexture(unit);
                glBindTexture(texture.target, texture.id);
                setOCIOTextureParameters(texture.target, interpolation);
                if (is1D) {
                    glTexImage1D(GL_TEXTURE_1D, 0, GL_RGB32F_ARB, width, 0, GL_RGB, GL_FLOAT, pixels);
                } else {
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F_ARB, width, height, 0, GL_RGB, GL_FLOAT, pixels);
                }
            }
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }

        for (std::size_t i = 0; i < shader.ocioTextures.size(); ++i) {
            glActiveTexture((GLenum)(GL_TEXTURE1 + i));
            glBindTexture(shader.ocioTextures[i].target, 0);
        }
        glActiveTexture((GLenum)prevActiveTexture);
        if (prevUnpackBuffer) {
            glBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, (GLuint)prevUnpackBuffer);
        }
    }

    if (error.isEmpty()) {
        shader.program.reset(new QOpenGLShaderProgram(_this->context()));
        const std::string fragmentSource = composeViewerFragmentShader(ocioShaderText);
        if (!shader.program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertRGB) || !shader.program->addShaderFromSourceCode(QOpenGLShader::Fragment, QString::fromUtf8(fragmentSource.c_str())) || !shader.program->link()) {
            error = shader.program->log();
            if (error.isEmpty()) {
                error = QString::fromUtf8("unknown compile or link error");
            }
        }
    }

    if (!error.isEmpty()) {
        deleteOCIOTextures(shader);
        if (shader.program) {
            shader.program->removeAllShaders();
            shader.program.reset();
        }
        const QString message = QString::fromUtf8("The viewer's OpenColorIO display shader could not be built (%1); "
                                                  "the viewer falls back to 8-bit textures transformed on the CPU.")
                                    .arg(error);
        qWarning() << "Viewer GL shader compile error:" << qPrintable(message);
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("Viewer"), QDateTime::currentDateTime(), message);
        shaderFailed = true;
        ViewerGL* viewer = _this;
        QMetaObject::invokeMethod(viewer, [viewer]() {
            ViewerInstance* node = viewer->getInternalNode();
            if (node) {
                node->renderCurrentFrame(true);
            } }, Qt::QueuedConnection);

        return false;
    }

    shader.ocioShaderDesc = desc;
    shader.cacheID = processor->cacheID;

    return true;
} // buildShaderRGB

bool
ViewerGL::Implementation::activateShaderRGB(int texIndex)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );

    if (shaderFailed) {
        return false;
    }
    ProjectColorManagement::DisplayProcessorPtr processor = getDisplayProcessor(texIndex);
    boundShaderRGB = (texIndex == 1) ? 1 : 0;
    ViewerRGBShader& shader = shadersRGB[boundShaderRGB];
    if (!shader.program || !processor || (processor->cacheID != shader.cacheID)) {
        if (!buildShaderRGB(shader, processor)) {
            return false;
        }
    }
    QOpenGLShaderProgram* const shaderRGB = shader.program.get();
    const std::vector<OCIOLutTexture>& ocioTextures = shader.ocioTextures;
    const OCIO_NAMESPACE::GpuShaderDescRcPtr& ocioShaderDesc = shader.ocioShaderDesc;

    if ( !shaderRGB->bind() ) {
        qDebug() << "Error when binding shader" << qPrintable( shaderRGB->log() );

        return false;
    }

    shaderRGB->setUniformValue("Tex", 0);
    shaderRGB->setUniformValue("gain", (float)displayTextures[texIndex].gain);
    shaderRGB->setUniformValue("offset", (float)displayTextures[texIndex].offset);
    shaderRGB->setUniformValue("gamma", (float)displayTextures[texIndex].gamma);

    for (std::size_t i = 0; i < ocioTextures.size(); ++i) {
        glActiveTexture((GLenum)(GL_TEXTURE1 + i));
        glBindTexture(ocioTextures[i].target, ocioTextures[i].id);
        shaderRGB->setUniformValue(ocioTextures[i].samplerName.c_str(), (GLint)(1 + i));
    }
    glActiveTexture(GL_TEXTURE0);

    if (ocioShaderDesc) {
        const unsigned numUniforms = ocioShaderDesc->getNumUniforms();
        for (unsigned i = 0; i < numUniforms; ++i) {
            OCIO_NAMESPACE::GpuShaderDesc::UniformData data;
            const char* name = ocioShaderDesc->getUniform(i, data);
            const GLint location = name ? shaderRGB->uniformLocation(name) : -1;
            if (location < 0) {
                continue;
            }
            if (data.m_getDouble) {
                glUniform1f(location, (GLfloat)data.m_getDouble());
            } else if (data.m_getBool) {
                glUniform1f(location, data.m_getBool() ? 1.f : 0.f);
            } else if (data.m_getFloat3) {
                glUniform3f(location, data.m_getFloat3()[0], data.m_getFloat3()[1], data.m_getFloat3()[2]);
            } else if (data.m_vectorFloat.m_getSize && data.m_vectorFloat.m_getVector) {
                glUniform1fv(location, (GLsizei)data.m_vectorFloat.m_getSize(), (const GLfloat*)data.m_vectorFloat.m_getVector());
            } else if (data.m_vectorInt.m_getSize && data.m_vectorInt.m_getVector) {
                glUniform1iv(location, (GLsizei)data.m_vectorInt.m_getSize(), (const GLint*)data.m_vectorInt.m_getVector());
            }
        }
    }

    return true;
} // activateShaderRGB

bool
ViewerGL::Implementation::isNearbyWipeCenter(const QPointF & pos,
                                             double zoomScreenPixelWidth,
                                             double zoomScreenPixelHeight) const
{
    double toleranceX = zoomScreenPixelWidth * 8.;
    double toleranceY = zoomScreenPixelHeight * 8.;
    QMutexLocker l(&wipeControlsMutex);

    if ( ( pos.x() >= (wipeCenter.x() - toleranceX) ) && ( pos.x() <= (wipeCenter.x() + toleranceX) ) &&
         ( pos.y() >= (wipeCenter.y() - toleranceY) ) && ( pos.y() <= (wipeCenter.y() + toleranceY) ) ) {
        return true;
    }

    return false;
}

bool
ViewerGL::Implementation::isNearbyWipeRotateBar(const QPointF & pos,
                                                double zoomScreenPixelWidth,
                                                double zoomScreenPixelHeight) const
{
    double toleranceX = zoomScreenPixelWidth * 8.;
    double toleranceY = zoomScreenPixelHeight * 8.;
    double rotateX, rotateY, rotateOffsetX, rotateOffsetY;

    rotateX = WIPE_ROTATE_HANDLE_LENGTH * zoomScreenPixelWidth;
    rotateY = WIPE_ROTATE_HANDLE_LENGTH * zoomScreenPixelHeight;
    rotateOffsetX = WIPE_ROTATE_OFFSET * zoomScreenPixelWidth;
    rotateOffsetY = WIPE_ROTATE_OFFSET * zoomScreenPixelHeight;

    QMutexLocker l(&wipeControlsMutex);
    QPointF outterPoint;

    outterPoint.setX( wipeCenter.x() + std::cos(wipeAngle) * (rotateX - rotateOffsetX) );
    outterPoint.setY( wipeCenter.y() + std::sin(wipeAngle) * (rotateY - rotateOffsetY) );
    if ( ( ( ( pos.y() >= (wipeCenter.y() - toleranceY) ) && ( pos.y() <= (outterPoint.y() + toleranceY) ) ) ||
           ( ( pos.y() >= (outterPoint.y() - toleranceY) ) && ( pos.y() <= (wipeCenter.y() + toleranceY) ) ) ) &&
         ( ( ( pos.x() >= (wipeCenter.x() - toleranceX) ) && ( pos.x() <= (outterPoint.x() + toleranceX) ) ) ||
           ( ( pos.x() >= (outterPoint.x() - toleranceX) ) && ( pos.x() <= (wipeCenter.x() + toleranceX) ) ) ) ) {
        Point a;
        a.x = ( outterPoint.x() - wipeCenter.x() );
        a.y = ( outterPoint.y() - wipeCenter.y() );
        double norm = sqrt(a.x * a.x + a.y * a.y);

        ///The point is in the bounding box of the segment, if it is vertical it must be on the segment anyway
        if (norm == 0) {
            return false;
        }

        a.x /= norm;
        a.y /= norm;
        Point b;
        b.x = ( pos.x() - wipeCenter.x() );
        b.y = ( pos.y() - wipeCenter.y() );
        norm = sqrt(b.x * b.x + b.y * b.y);

        ///This vector is not vertical
        if (norm != 0) {
            b.x /= norm;
            b.y /= norm;

            double crossProduct = b.y * a.x - b.x * a.y;
            if (std::abs(crossProduct) <  0.1) {
                return true;
            }
        }
    }

    return false;
} // ViewerGL::Implementation::isNearbyWipeRotateBar

bool
ViewerGL::Implementation::isNearbyWipeMixHandle(const QPointF & pos,
                                                double zoomScreenPixelWidth,
                                                double zoomScreenPixelHeight) const
{
    double toleranceX = zoomScreenPixelWidth * 8.;
    double toleranceY = zoomScreenPixelHeight * 8.;
    QMutexLocker l(&wipeControlsMutex);
    ///mix 1 is at rotation bar + pi / 8
    ///mix 0 is at rotation bar + 3pi / 8
    double alphaMix1, alphaMix0, alphaCurMix;

    alphaMix1 = wipeAngle + M_PI_4 / 2;
    alphaMix0 = wipeAngle + 3 * M_PI_4 / 2;
    alphaCurMix = mixAmount * (alphaMix1 - alphaMix0) + alphaMix0;
    QPointF mixPos;
    double mixX = WIPE_MIX_HANDLE_LENGTH * zoomScreenPixelWidth;
    double mixY = WIPE_MIX_HANDLE_LENGTH * zoomScreenPixelHeight;

    mixPos.setX(wipeCenter.x() + std::cos(alphaCurMix) * mixX);
    mixPos.setY(wipeCenter.y() + std::sin(alphaCurMix) * mixY);
    if ( ( pos.x() >= (mixPos.x() - toleranceX) ) && ( pos.x() <= (mixPos.x() + toleranceX) ) &&
         ( pos.y() >= (mixPos.y() - toleranceY) ) && ( pos.y() <= (mixPos.y() + toleranceY) ) ) {
        return true;
    }

    return false;
}

void
ViewerGL::Implementation::refreshSelectionRectangle(const QPointF & pos)
{
    double xmin = std::min( pos.x(), lastDragStartPos.x() );
    double xmax = std::max( pos.x(), lastDragStartPos.x() );
    double ymin = std::min( pos.y(), lastDragStartPos.y() );
    double ymax = std::max( pos.y(), lastDragStartPos.y() );

    selectionRectangle.setRect(xmin, ymin, xmax - xmin, ymax - ymin);
}

NATRON_NAMESPACE_EXIT
