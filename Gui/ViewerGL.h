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

#ifndef NATRON_GUI_VIEWERGL_H
#define NATRON_GUI_VIEWERGL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Global/GLIncludes.h" //!<must be included before QGlWidget because of gl.h and glew.h

#include <QSize>
#include <QVariantList>
#include <QVariantMap>

#include <QOpenGLWidget>

#include "Global/QtCompat.h"

#include "Engine/OpenGLViewerI.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"


NATRON_NAMESPACE_ENTER

enum StaleCueStyleEnum : int;

namespace OverlayPointMap {
class OverlayMapChain;
class PreparedSurfacePath;
typedef std::shared_ptr<const PreparedSurfacePath> PreparedSurfacePathConstPtr;
}

/**
 *@class ViewerGL
 *@brief The main viewport. This class is part of the ViewerTab GUI and handles all
 * OpenGL related code as well as user events.
 **/
class ViewerGL
    : public QOpenGLWidget, public OpenGLViewerI
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON
// GUI test scripts map canonical coordinates to widget pixels with this: widget origin of the
// canonical origin, then widget pixels per canonical unit in x and y (negative y: y points up).
Q_PROPERTY(QVariantList natronCanonicalToWidget READ canonicalToWidget)
// How many times this viewer has uploaded overlay draw-list geometry, so that GUI tests can check a
// redraw of an unchanged overlay uploads nothing.
Q_PROPERTY(qulonglong natronOverlayUploads READ overlayUploadCount)
// The anchors of the overlays mapped through surfaces last drawn: [canonical x, y, source x, y] each.
Q_PROPERTY(QVariantList natronSurfaceOverlayAnchors READ surfaceOverlayAnchors)
// GUI test scripts read whether the stale cue is drawn, and whether the image it marks is out of
// date, from these rather than from pixels.
Q_PROPERTY(bool natronStaleCueVisible READ isStaleCueVisible)
Q_PROPERTY(bool natronViewerStale READ isViewerImageStale)
Q_PROPERTY(int natronViewerStaleTransitions READ staleTransitionCount)

public:
    QVariantList canonicalToWidget() const;
    qulonglong overlayUploadCount() const;
    QVariantList surfaceOverlayAnchors() const;

    /*3 different constructors, that all take a different parameter related to OpenGL or Qt widget parenting.
       When constructing a viewer for the 1st time in the app, you must pass a NULL shareWidget. Otherwise,you
       can pass a pointer to the 1st viewer you created. It allows the viewers to share the same OpenGL context.
     */
    explicit ViewerGL(ViewerTab* parent,
                      const QOpenGLWidget* shareWidget = NULL);


    virtual ~ViewerGL() OVERRIDE;

    virtual QSize sizeHint() const OVERRIDE FINAL;
    const QFont & textFont() const;

    /**
     *@returns Returns true if the viewer is displaying something.
     **/
    bool displayingImage() const;


    /**
     *@returns Returns a const reference to the dataWindow of the currentFrame(BBOX) in canonical coordinates
     **/
    // MT-SAFE: used only by the main-thread, can return a const ref
    const RectD& getRoD(int textureIndex) const;


    /**
     *@returns Returns the displayWindow of the currentFrame(Resolution)
     **/
    RectD getCanonicalFormat(int texIndex) const;

    double getPAR(int texIndex) const;

    virtual bool isClippingImageToFormat() const OVERRIDE FINAL;
    virtual ImageBitDepthEnum getBitDepth() const OVERRIDE FINAL;

    /**
     *@brief Hack to allow the resizeEvent to be publicly used elsewhere.
     * It calls QOpenGLWidget::resizeEvent(QResizeEvent*).
     **/
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;

    /**
     *@returns Returns the height of the frame with the scale factor applied to it.
     **/
    //double zoomedHeight(){return std::floor(getDisplayWindow().height()*_zoomCtx._zoomFactor);}

    /**
     *@returns Returns the width of the frame with the scale factor applied to it.
     **/
    //double zoomedWidth(){return std::floor(getDisplayWindow().width()*_zoomCtx._zoomFactor);}

    /**
     *@returns Returns the current zoom factor that is applied to the display.
     **/
    double getZoomFactor() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void stepZoomPresets(int steps, const QPointF& pivot);

    /**
     * @brief Returns the rectangle of the image displayed by the viewer
     **/
    virtual RectI getImageRectangleDisplayed(const RectI & imageRoD, const double par, unsigned int mipmapLevel) OVERRIDE FINAL;
    virtual RectI getExactImageRectangleDisplayed(int texIndex, const RectD & rod, const double par, unsigned int mipmapLevel) OVERRIDE FINAL;
    virtual RectI getImageRectangleDisplayedRoundedToTileSize(int texIndex, const RectD & rod, const double par, unsigned int mipmapLevel, std::vector<RectI>* tiles, std::vector<RectI>* tilesRounded, int *tileSize, RectI* roiNotRounded) OVERRIDE FINAL WARN_UNUSED_RETURN;
    /**
     *@brief Set the pointer to the InfoViewerWidget. This is called once after creation
     * of the ViewerGL.
     **/
    void setInfoViewer(InfoViewerWidget* i, int textureIndex);

    /**
     *@brief Handy function that zoom automatically the viewer so it fit
     * the displayWindow  entirely in the viewer
     **/
    virtual void fitImageToFormat() OVERRIDE FINAL;

    /**
     *@brief Turns on the overlays on the viewer.
     **/
    void turnOnOverlay();

    /**
     *@brief Turns off the overlays on the viewer.
     **/
    void turnOffOverlay();

    virtual void clearPartialUpdateTextures() OVERRIDE FINAL;
    virtual bool isViewerUIVisible() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     *@brief Copies the data stored in the  RAM buffer into the currently
     * used texture.
     * It does:
     * 1) glMapBuffer
     * 2) memcpy to copy data from RAM to GPU
     * 3) glUnmapBuffer
     * 4) glTexSubImage2D or glTexImage2D depending whether we resize the texture or not.
     **/
    virtual void transferBufferFromRAMtoGPU(const unsigned char* ramBuffer,
                                            size_t bytesCount,
                                            const RectI &roiRoundedToTileSize,
                                            const RectI& roi,
                                            const TextureRect & tileRect,
                                            int textureIndex,
                                            bool isPartialRect,
                                            bool isFirstTile,
                                            TexturePtr* texture) OVERRIDE FINAL;
    virtual void setDisplayedEdgeMode(int textureIndex, EdgeMode mode) OVERRIDE FINAL;
    virtual void setDisplayedInputHash(int textureIndex, U64 hash) OVERRIDE FINAL;
    virtual void setRefinementOverlay(int textureIndex, int samples, int targetSamples, bool paused) OVERRIDE FINAL;
    virtual void setRefinementPaused(int textureIndex, bool paused) OVERRIDE FINAL;
    virtual void endTransferBufferFromRAMToGPU(int textureIndex,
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
                                               bool isPartialRect) OVERRIDE FINAL;
#ifdef NATRON_HAVE_GPU
    virtual ViewerHandoffRung handoffRung() const OVERRIDE FINAL;
    virtual ViewerHandoffPrepareFn handoffPreparer() OVERRIDE FINAL;
    virtual ViewerHandoffResult transferDeviceImageToGPU(const GpuDeviceImagePtr& root,
                                                         const TextureRect& roiRounded,
                                                         const RectI& roi,
                                                         int textureIndex,
                                                         const ViewerHandoffParams& params,
                                                         TexturePtr* texture) OVERRIDE FINAL;
    virtual ViewerHandoffResult stageDeviceImage(const GpuDeviceImagePtr& root,
                                                 const TextureRect& roiRounded,
                                                 int textureIndex,
                                                 const ViewerHandoffParams& params,
                                                 std::uint64_t* staged) OVERRIDE FINAL;
    virtual bool isStagedDeviceImageComputing(int textureIndex, std::uint64_t staged) OVERRIDE FINAL;
    virtual ViewerHandoffResult transferStagedDeviceImageToGPU(std::uint64_t staged,
                                                               const GpuDeviceImagePtr& root,
                                                               const TextureRect& roiRounded,
                                                               const RectI& roi,
                                                               int textureIndex,
                                                               TexturePtr* texture) OVERRIDE FINAL;
    virtual void discardStagedDeviceImage(int textureIndex, std::uint64_t staged) OVERRIDE FINAL;
    virtual void consumeCompletedHandoffReadbacks(const ViewerHandoffClaimFn& claim) OVERRIDE FINAL;
#endif
    virtual void clearLastRenderedImage() OVERRIDE FINAL;
    virtual void disconnectInputTexture(int textureIndex, bool clearRoD) OVERRIDE FINAL;


    /**
     *@brief Disconnects the viewer.
     * Clears out the viewer and reset the viewer info. Note that calling this
     * function while the engine is processing will abort the engine.
     **/
    void disconnectViewer();

    void updatePersistentMessage();
    void updatePersistentMessageToWidth(int w);

    void setPersistentMessagesCollapsed(bool collapsed);
    bool arePersistentMessagesCollapsed() const;

    virtual void getViewerFrameRange(int* first, int* last) const OVERRIDE FINAL;

    bool operatorIsWipe(ViewerCompositingOperatorEnum compOperator)
    {
        return (compOperator != eViewerCompositingOperatorNone &&
                compOperator != eViewerCompositingOperatorStackUnder &&
                compOperator != eViewerCompositingOperatorStackOver &&
                compOperator != eViewerCompositingOperatorStackMinus &&
                compOperator != eViewerCompositingOperatorStackOnionSkin &&
                true);
    }

    bool operatorIsStack(ViewerCompositingOperatorEnum compOperator)
    {
        return (compOperator != eViewerCompositingOperatorNone &&
                compOperator != eViewerCompositingOperatorWipeUnder &&
                compOperator != eViewerCompositingOperatorWipeOver &&
                compOperator != eViewerCompositingOperatorWipeMinus &&
                compOperator != eViewerCompositingOperatorWipeOnionSkin &&
                true);
    }

public Q_SLOTS:

    void onOverlayMapChanged();

    /**
     *@brief Slot used by the GUI to zoom at the current center the viewport.
     *@param v[in] an integer holding the desired zoom factor (in percent).
     **/
    void zoomSlot(int v);

    /**
     *@brief Convenience function. See ViewerGL::zoomSlot(int)
     **/
    void zoomSlot(double v);


    void setRegionOfDefinition(const RectD & rod, double par, int textureIndex);
    void setFormat(const std::string& formatName, const RectD& format, double par, int textureIndex);

    virtual void updateColorPicker(int textureIndex, int x = std::numeric_limits<int>::max(), int y = std::numeric_limits<int>::max()) OVERRIDE FINAL;

    void clearColorBuffer(double r = 0., double g = 0., double b = 0., double a = 1.);

    void toggleOverlays();

    // Repaints only when the style or the visibility changed.
    void setStaleCue(StaleCueStyleEnum style, bool visible);
    bool isStaleCueVisible() const;
    bool isViewerImageStale() const;
    void noteStaleTransition();
    int staleTransitionCount() const;

    void toggleWipe();

    void centerWipe();

    void onCheckerboardSettingsChanged();

    /**
     * @brief Shows the wipe handle at the given place, as the viewer node's wipe knobs hold it.
     **/
    void setWipeControls(const QPointF& center, double mixAmount, double angle);

    void clearLastRenderedTexture();


public:


    virtual void makeOpenGLcontextCurrent() OVERRIDE FINAL;
    virtual void removeGUI() OVERRIDE FINAL;
    virtual ViewIdx getCurrentView() const OVERRIDE FINAL;
    virtual TimeLinePtr getTimeline() const OVERRIDE FINAL;

public:

    virtual bool renderText(double x,
                            double y,
                            const std::string &string,
                            double r,
                            double g,
                            double b,
                            int flags = 0) OVERRIDE FINAL; //!< see http://doc.qt.io/qt-4.8/qpainter.html#drawText-10

    virtual bool renderViewportText(double x,
                                    double y,
                                    const std::string& string,
                                    double r,
                                    double g,
                                    double b,
                                    int flags = 0) OVERRIDE FINAL;

    virtual void drawInViewportSpace(const std::function<void()>& draw) OVERRIDE FINAL;

    virtual void getCursorPositionInOverlay(double& x,
                                            double& y) const OVERRIDE FINAL;

    void renderText(double x,
                    double y,
                    const QString &string,
                    const QColor & color,
                    const QFont & font,
                    int flags = 0); //!< see http://doc.qt.io/qt-4.8/qpainter.html#drawText-10

    void getProjection(double *zoomLeft, double *zoomBottom, double *zoomFactor, double *zoomAspectRatio) const;

    void setProjection(double zoomLeft, double zoomBottom, double zoomFactor, double zoomAspectRatio);

    /**
     * @brief Frames the colour space inset's cloud and pins when the pointer is over it; returns
     * whether it was.
     **/
    bool frameColorSpaceViewUnderPointer();

    /**
     * @brief Whether keys belong to the colour space inset: the pointer is over it or a drag that
     * started in it is running.
     **/
    bool isColorSpaceInsetUnderPointer() const;

    /**
     * @brief A read-only summary of the colour space inset for scripts (see ColorSpaceView::state()),
     * empty while no inset is drawn.
     **/
    Q_INVOKABLE QVariantMap colorSpaceViewState() const;

    /**
     * @brief Where working-space colour (r, g, b) sits in the colour space view (see
     * ColorSpaceView::probe()), empty while no inset is drawn.
     **/
    Q_INVOKABLE QVariantMap colorSpaceViewProbe(double r,
                                                double g,
                                                double b) const;

    /**
     * @brief The 2D pan and zoom as getProjection() gives them: left, bottom, factor and aspect
     * ratio, for scripts.
     **/
    Q_INVOKABLE QVariantList viewProjection() const;

    // Shows or hides the RoI the viewer node's knobs enable; rendering follows the knobs.
    void setUserRoIEnabled(bool b);

    void setBuildNewUserRoI(bool b);

    virtual bool isUserRegionOfInterestEnabled() const OVERRIDE FINAL;
    virtual RectD getUserRegionOfInterest() const OVERRIDE FINAL;

    // The RoI drawn and dragged, which the viewer node's knobs hold once a drag ends.
    void setUserRoI(const RectD & r);

    /**
     * @brief Swap the OpenGL buffers.
     **/
    virtual void swapOpenGLBuffers() OVERRIDE FINAL;

    /**
     * @brief update()
     **/
    virtual void redraw() OVERRIDE FINAL;

    /**
     * @brief updateGL();
     **/
    virtual void redrawNow() OVERRIDE FINAL;

    /**
     * @brief Returns the width and height of the viewport in window coordinates.
     **/
    virtual void getViewportSize(double &width, double &height) const OVERRIDE FINAL;

    /**
     * @brief Returns the pixel scale of the viewport.
     **/
    virtual void getPixelScale(double & xScale, double & yScale) const OVERRIDE FINAL;

#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE FINAL;
#endif

    virtual void drawOverlayDrawList(const OverlayDrawList& list, const OverlayDrawState& state) OVERRIDE FINAL;
    virtual void beginDrawListBatch() OVERRIDE FINAL;
    virtual void endDrawListBatch() OVERRIDE FINAL;

    /**
     * @brief Until clearOverlayMapping(), draw lists are drawn as their copies mapped through chain
     * at time and view, mapped off this thread, with the modelview current now; and a redraw follows
     * when a leg's node reports its map changed. The modelview may change in between, for overlays
     * that draw with raw GL.
     **/
    void setOverlayMapping(const OverlayPointMap::OverlayMapChain& chain, double time, ViewIdx view, const Node* node);
    void clearOverlayMapping();

    /**
     * @brief Until clearOverlayMapping(), draw lists are drawn on the surfaces of path, a path
     * through a scene into this viewer's render, mapped off this thread, with the modelview current
     * now. A null path is still being prepared: the last mapping of each list is drawn meanwhile.
     **/
    void setOverlaySurfaceMapping(const OverlayPointMap::PreparedSurfacePathConstPtr& path, const Node* node);

    /**
     * @brief Until takeCollectedOverlays(), overlays drawn keep copies of their draw lists in place
     * of drawing them, for a view that draws them itself; lists drawn in viewport space are left out.
     **/
    void beginOverlayCollection();
    std::vector<OverlayDrawList> takeCollectedOverlays();

    /**
     * @brief Draws an overlay that draws with raw GL, which cannot be mapped point by point, through
     * a non-linear chain: drawOverlay draws into a texture the size of the viewport with matrix
     * applied, and the texture is drawn on a grid forward-mapped through chain, built off this
     * thread. Until the grid is ready the overlay draws directly with matrix. The GL state is as
     * it was on return.
     **/
    void drawOverlayThroughTexture(const OverlayPointMap::OverlayMapChain& chain,
                                   double time,
                                   ViewIdx view,
                                   const Transform::Matrix3x3& matrix,
                                   const NodePtr& node,
                                   const std::function<void()>& drawOverlay);

    /**
     * @brief The source position of the point, handle or anchored-shape anchor nearest (x, y), in the
     * viewed node's canonical space, among node's lists last drawn mapped, within radiusPx screen
     * pixels.
     **/
    bool nearestMappedOverlayAnchor(const Node* node, double x, double y, double radiusPx, double* sourceX, double* sourceY) const;

    /**
     * @brief Makes getPixelScale() return xScale and yScale, the overlay space's canonical units per
     * screen pixel where an event lands through a non-linear chain, until clearPixelScaleOverride().
     **/
    void setPixelScaleOverride(double xScale, double yScale);
    void clearPixelScaleOverride();

    // Mapped overlay geometry drawn in the last paint went through a pending leg.
    bool isOverlayMappingPending() const;

private:
    void releaseUndrawnOverlayRenderers();

    /**
     * @brief Closes a draw list batch an overlay left open, restoring the state it saved.
     **/
    void closeOpenDrawListBatch();
    void connectOverlayMapChanged(const OverlayPointMap::OverlayMapChain& chain);
    /**
     * @brief Draws list on the surfaces of the surface mapping, inside the open draw list batch
     * if any. Returns the milliseconds the mapper's update took when the draw probe runs, else 0.
     **/
    double drawOverlayDrawListOnSurfaces(const OverlayDrawList& list, const OverlayDrawState& state);

public:
    /**
     * @brief Returns the colour of the background (i.e: clear color) of the viewport.
     **/
    virtual void getBackgroundColour(double &r, double &g, double &b) const OVERRIDE FINAL;
    virtual void getTextureColorAt(int x, int y, double* r, double *g, double *b, double *a) OVERRIDE FINAL;

    /**
     * @brief Converts the given (x,y) coordinates which are in OpenGL canonical coordinates to widget coordinates.
     **/
    virtual void toWidgetCoordinates(double *x,
                                     double *y) const OVERRIDE FINAL
    {
        QPointF p = toWidgetCoordinates( QPointF(*x, *y) );

        *x = p.x();
        *y = p.y();
    }

    /**
     * @brief Converts the given (x,y) coordinates which are in widget coordinates to OpenGL canonical coordinates
     **/
    virtual void toCanonicalCoordinates(double *x,
                                        double *y) const OVERRIDE FINAL
    {
        QPointF p = toZoomCoordinates( QPointF(*x, *y) );

        *x = p.x();
        *y = p.y();
    }

    /**
     * @brief Returns the font height, i.e: the height of the highest letter for this font
     **/
    virtual int getWidgetFontHeight() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Returns for a string the estimated pixel size it would take on the widget
     **/
    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    ViewerInstance* getInternalNode() const;
    ViewerTab* getViewerTab() const;

    /**
     * @brief Returns the viewport visible portion in canonical coordinates
     **/
    virtual RectD getViewportRect() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Returns the cursor position in canonical coordinates
     **/
    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL;
    virtual ViewerInstance* getInternalViewerNode() const OVERRIDE FINAL;

    /**
     * @brief Takes the gain each texture is drawn with from the viewer node (see ViewerInstance::getDisplayGain()).
     * Can only be called on the main thread.
     **/
    void refreshGain();

    void setGamma(double g);

    /**
     * @brief Redraws with the viewer node's current display, view and look, which the 32f shader
     * and the colour picker use for both the A and B textures.
     **/
    void refreshDisplayTransform();

    bool isWipeHandleVisible() const;

    void setZoomOrPannedSinceLastFit(bool enabled);

    // Fits unless the user zoomed or panned since the last fit, or the viewer has no size yet, in
    // which case its first resize fits.
    void fitImageToFormatUnlessNavigated();

    bool getZoomOrPannedSinceLastFit() const;

    virtual ViewerCompositingOperatorEnum getCompositingOperator() const OVERRIDE FINAL;
    virtual void setCompositingOperator(ViewerCompositingOperatorEnum op) OVERRIDE FINAL;

    ///Not MT-Safe
    void getSelectionRectangle(double &left, double &right, double &bottom, double &top) const;

    /**
     * @brief Must save all relevant OpenGL bits so that they can be restored as-is after the draw action of a plugin.
     **/
    virtual void saveOpenGLContext() OVERRIDE FINAL;

    /**
     * @brief Must restore all OpenGL bits saved in saveOpenGLContext()
     **/
    virtual void restoreOpenGLContext() OVERRIDE FINAL;

    /**
     * @brief Called by the Histogram when it wants to refresh. It returns a pointer to the last
     * rendered image by the viewer. It doesn't re-render the image if it is not present.
     **/
    ImagePtr getLastRenderedImage(int textureIndex) const;

    ImagePtr getLastRenderedImageByMipmapLevel(int textureIndex, unsigned int mipmapLevel) const;

    struct ShownImage {
        ImagePtr image;
        // The project format and the image's region of definition, in the pixel coordinates of
        // the level the image is drawn at.
        RectI format;
        RectI rod;
        unsigned int mipmapLevel = 0;
        double pixelAspectRatio = 1.;
        // A progressive render's counter shows fewer samples than its target.
        bool incomplete = false;
        SequenceTime time = 0;
        // UpdateViewerParams::inputHash of the render the image came from.
        U64 inputHash = 0;
    };

    /**
     * @brief The float image on screen for textureIndex, at the level it is drawn at, without
     * rendering anything: false when the viewer does not hold it.
     **/
    bool getShownImage(int textureIndex, ShownImage* shown) const;

    // The image the picker reads: the Viewer Process's input while one applies, else the one drawn.
    ImagePtr getPickedImage(int textureIndex, unsigned int mipmapLevel) const;

    /**
     * @brief Get the color of the currently displayed image at position x,y.
     * r, g, b and a are the rendered image's scene-referred values, before gain, gamma
     * and the display transform.
     * X and Y are in CANONICAL COORDINATES
     * @return true if the point is inside the image and colors were set
     **/
    bool getColorAt(double x, double y, int textureIndex, float* r,
                    float* g, float* b, float* a, unsigned int* mipmapLevel) WARN_UNUSED_RETURN;

    // same as getColor, but computes the mean over a given rectangle
    bool getColorAtRect(const RectD& rect, // rectangle in canonical coordinates
                        int textureIndex, float* r, float* g, float* b, float* a, unsigned int* mipmapLevel);

    virtual unsigned int getCurrentMipmapLevel() const OVERRIDE FINAL;

    ///same as getMipmapLevel but with the zoomFactor taken into account
    unsigned int getMipmapLevelCombinedToZoomFactor() const WARN_UNUSED_RETURN;

    virtual int getCurrentlyDisplayedTime() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The frame texture textureIndex (0 for A, 1 for B) shows; false when it shows no image.
    bool getDisplayedTextureTime(int textureIndex, int* time) const WARN_UNUSED_RETURN;

    QPointF toZoomCoordinates(const QPointF& position) const;

    QPointF toZoomCoordinatesAtPixelCentre(const QPointF& position) const;

    QPointF toWidgetCoordinates(const QPointF& position) const;

    void getTopLeftAndBottomRightInZoomCoords(QPointF* topLeft, QPointF* bottomRight) const;

    void checkIfViewPortRoIValidOrRender();

    void s_selectionCleared()
    {
        Q_EMIT selectionCleared();
    }

Q_SIGNALS:

    /**
     *@brief Signal emitted when the current zoom factor changed.
     **/
    void zoomChanged(int v);

    /**
     * @brief Emitted when the image texture changes.
     **/
    void imageChanged(int texIndex, bool hasImageBackEnd);

    /**
     * @brief Emitted when the selection rectangle has changed.
     * @param onRelease When true, this signal is emitted on the mouse release event
     * which means this is the last selection desired by the user.
     * Receivers can either update the selection always or just on mouse release.
     **/
    void selectionRectangleChanged(bool onRelease);

    void selectionCleared();

private:
    /**
     *@brief The paint function. That's where all the drawing is done.
     **/
    virtual void paintGL() OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseDoubleClickEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE FINAL;
    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void tabletEvent(QTabletEvent* e) OVERRIDE FINAL;
    virtual bool event(QEvent* e) OVERRIDE FINAL;

    /**
     * @brief Points the colour space inset at the first ColorWarp, in overlay order, whose Show 3D
     * View is on, and places it in that node's corner; hides it when there is none.
     **/
    void refreshColorSpaceInset();

    /**
     * @brief Whether the pointer at widgetPos, in logical pixels, is over the colour space inset.
     **/
    bool isOverColorSpaceInset(const QPointF& widgetPos) const;

    /**
     *@brief initializes OpenGL context related stuff. This is called once after widget creation.
     **/
    virtual void initializeGL() OVERRIDE FINAL;

    /**
     *@brief Handles the resizing of the viewer
     **/
    virtual void resizeGL(int width, int height) OVERRIDE FINAL;

private:
#ifdef NATRON_HAVE_GPU
    // Sizes the display texture of textureIndex to roiRounded and runs upload into it, keeping root for the colour
    // picker once upload succeeds.
    ViewerHandoffResult transferHandoffFrame(const GpuDeviceImagePtr& root,
                                             const TextureRect& roiRounded,
                                             const RectI& roi,
                                             int textureIndex,
                                             const std::function<ViewerHandoffResult(unsigned int glTexture, const ViewerHandoffFrame& frame)>& upload,
                                             TexturePtr* texture);

    ViewerHandoffFrame handoffFrameFor(const TextureRect& roiRounded) const;

    // Starts compiling the viewer process of the current depth and display transform, and builds the hand-off rings
    // at the largest frame the viewport can show, so that the first frame pays for neither.
    void prepareHandoffAhead();
#endif

    void setParametricParamsPickerColor(const OfxRGBAColourD& color, bool setColor, bool hasColor);

    bool checkIfViewPortRoIValidOrRenderForInput(int texIndex);

    bool penMotionInternal(int x, int y, double pressure, double timestamp, QInputEvent* event);

    // Ends a drag of the shader view's lights, if one runs, for any path that can lose its release.
    void cancelShaderLightsDrag();

    /**
     * @brief Returns the OpenGL handle of the PBO at the given index.
     * If PBO at the given index doesn't exist, this function will create it.
     **/
    GLuint getPboID(int index);


    void populateMenu();

    /**
     *@brief Prints a message if the current frame buffer is incomplete.
     * where will be printed to indicate a function. If silent is off,
     * this function will report even when the frame buffer is complete.
     **/
    void checkFrameBufferCompleteness(const char where[], bool silent = true);

    /**
     *@brief Initialises shaders. If they were initialized ,returns instantly.
     **/
    void initShaderGLSL(); // init shaders


    enum DrawPolygonModeEnum
    {
        eDrawPolygonModeWhole = 0,
        eDrawPolygonModeWipeLeft,
        eDrawPolygonModeWipeRight
    };

    /**
     *@brief Makes the viewer display black only.
     **/
    void clearViewer();

    /**
     *@brief Returns !=0 if the extension given by its name is supported by this OpenGL version.
     **/
    int isExtensionSupported(const char* extension);

    /**
     *@brief Called inside paintGL(). It will draw all the overlays.
     **/
    void drawOverlay(unsigned int mipmapLevel);

    /**
     * @brief Called by drawOverlay to draw the user region of interest.
     **/
    void drawUserRoI(double screenPixelRatio);

    void drawPickerRectangle(double screenPixelRatio);

    void drawPickerPixel(double screenPixelRatio);

    void drawWipeControl(double screenPixelRatio);

    /**
     *@brief Draws the persistent message if it is on.
     **/
    void drawPersistentMessage();

    // The height in widget pixels of the banner drawPersistentMessage() draws for the messages held.
    double persistentMessageBannerHeight() const;
    int persistentMessageBannerWidth() const;

    bool isOverPersistentMessageToggle(const QPointF& widgetPos) const;
    void updatePersistentMessageToggleCursor(const QPointF& widgetPos);
    // Toggles the banner on a left press over its toggle, accepting the event; false when the press is not for it.
    bool handlePersistentMessageTogglePress(QMouseEvent* e);

    bool isNearByUserRoITopEdge(const RectD & roi,
                                const QPointF & zoomPos,
                                double zoomScreenPixelWidth,
                                double zoomScreenPixelHeight);

    bool isNearByUserRoIRightEdge(const RectD & roi,
                                  const QPointF & zoomPos,
                                  double zoomScreenPixelWidth,
                                  double zoomScreenPixelHeight);

    bool isNearByUserRoILeftEdge(const RectD & roi,
                                 const QPointF & zoomPos,
                                 double zoomScreenPixelWidth,
                                 double zoomScreenPixelHeight);


    bool isNearByUserRoIBottomEdge(const RectD & roi,
                                   const QPointF & zoomPos,
                                   double zoomScreenPixelWidth,
                                   double zoomScreenPixelHeight);

    bool isNearByUserRoI(double x,
                         double y,
                         const QPointF & zoomPos,
                         double zoomScreenPixelWidth,
                         double zoomScreenPixelHeight);

    void updateInfoWidgetColorPicker(const QPointF & imgPos,
                                     const QPoint & widgetPos);

    void updateInfoWidgetColorPickerInternal(const QPointF& imgPos,
                                             const QPoint& widgetPos,
                                             int width,
                                             int height,
                                             const RectD& dispW, // in canonical coordinates
                                             int texIndex);
    void updateRectangleColorPicker();
    void updateRectangleColorPickerInternal(bool pickOutput);

    /**
     * @brief X and Y are in widget coords!
     **/
    bool pickColor(double x, double y, bool pickOutput);
    bool pickColorInternal(double x, double y, bool pickOutput);

    /**
     * @brief The node feeding the one displayed in textureIndex at time: the preferred input
     * (Source, else B before A, else the first connected input, mandatory before optional
     * before masks) of the nearest enabled node upstream of the viewer's active input, itself
     * resolved past disabled nodes. Null when the displayed node has no connected input.
     **/
    NodePtr getViewedNodeInput(int textureIndex, double time) const WARN_UNUSED_RETURN;

    /**
     * @brief The node displayed in textureIndex at time: the viewer's active input, resolved past disabled nodes.
     **/
    NodePtr getViewedNode(int textureIndex, double time) const WARN_UNUSED_RETURN;

    /**
     * @brief Renders the image the frame on screen in textureIndex was made from, when that frame came from the
     * viewer cache without it, so that the getters of the last rendered image never return an earlier frame's.
     **/
    void renderLastImageOnDemand(int textureIndex) const;

    /**
     * @brief The scale and layer the frame on screen in textureIndex was rendered at, without rendering the image
     * it was made from. False when nothing is displayed.
     **/
    bool getDisplayedLevelAndLayer(int textureIndex, unsigned int mipmapLevel, unsigned int* displayedLevel,
                                   ImageLayerDesc* layer) const WARN_UNUSED_RETURN;

    /**
     * @brief Mean colour of the viewed node's input over canonicalRect, at least one pixel wide
     * and high, read at the time, view, mipmapLevel and layer the frame displayed in textureIndex
     * was rendered with, and converted to pixels with the input's own pixel aspect ratio. Channels
     * the layer lacks are filled as getColorAt() fills them.
     **/
    bool getInputColorAtCanonicalRect(int textureIndex, unsigned int mipmapLevel, const ImageLayerDesc& layer,
                                      const RectD& canonicalRect, float* r, float* g, float* b, float* a) WARN_UNUSED_RETURN;

    /**
     * @brief getColorAt() and getColorAtRect() read from the viewed node's input unless pickOutput
     * is set, and from its output when the input cannot be read. fromInput is set to which one
     * was read.
     **/
    bool pickColorAt(double x, double y, int textureIndex, bool pickOutput, float* r, float* g, float* b, float* a,
                     unsigned int* mipmapLevel, bool* fromInput) WARN_UNUSED_RETURN;
    bool pickColorAtRect(const RectD& rect, int textureIndex, bool pickOutput, float* r, float* g, float* b, float* a,
                         unsigned int* mipmapLevel, bool* fromInput) WARN_UNUSED_RETURN;

    static double currentTimeForEvent(QInputEvent* e);

private:
    void onZoomStepped(double oldZoomFactor, double zoomFactor);

    struct Implementation;
    std::unique_ptr<Implementation> _imp; // PIMPL: hide implementation details
};

NATRON_NAMESPACE_EXIT

#endif // GLVIEWER_H
