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

#ifndef Gui_ViewerGLPrivate_h
#define Gui_ViewerGLPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/EdgeMode.h"
#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCursor>
#include <QElapsedTimer>
#include <QMutex>
#include <QRect>
#include <QSize>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Image.h"
#include "Engine/OverlayDrawListMap.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/OverlaySurfaceDraw.h"
#include "Engine/OverlayTextureGrid.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"

#include "Gui/GuiFwd.h"
#include "Gui/NodeOverlayRenderer.h"
#include "Gui/OverlayImageRenderer.h"
#include "Gui/TextRenderer.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerRootDownload.h"
#include "Gui/ZoomContext.h"

#define WIPE_MIX_HANDLE_LENGTH 50.
#define WIPE_ROTATE_HANDLE_LENGTH 100.
#define WIPE_ROTATE_OFFSET 30

#define MAX_MIP_MAP_LEVELS 20

NATRON_NAMESPACE_ENTER

class ColorSpaceView;

/*This class is the the core of the viewer : what displays images, overlays, etc...
   Everything related to OpenGL will (almost always) be in this class */


/**
 *@enum MouseStateEnum
 *@brief basic state switching for mouse events
 **/
enum MouseStateEnum {
    eMouseStateSelecting = 0,
    eMouseStateDraggingImage,
    eMouseStateDraggingRoiLeftEdge,
    eMouseStateDraggingRoiRightEdge,
    eMouseStateDraggingRoiTopEdge,
    eMouseStateDraggingRoiBottomEdge,
    eMouseStateDraggingRoiTopLeft,
    eMouseStateDraggingRoiTopRight,
    eMouseStateDraggingRoiBottomRight,
    eMouseStateDraggingRoiBottomLeft,
    eMouseStateDraggingRoiCross,
    eMouseStateBuildingUserRoI,
    eMouseStatePickingColor,
    eMouseStatePickingAlternateColor,
    eMouseStateBuildingPickerRectangle,
    eMouseStateDraggingWipeCenter,
    eMouseStateDraggingWipeMixHandle,
    eMouseStateRotatingWipeHandle,
    eMouseStateZoomingImage,
    // A plain left drag on a lit shader view turns its lights.
    eMouseStateRotatingShaderLights,
    // A press waits for its overlay's pen map: the gesture's motions and release are queued.
    eMouseStateHeldForOverlayMap,
    eMouseStateUndefined
};

enum HoverStateEnum
{
    eHoverStateNothing = 0,
    eHoverStateWipeMix,
    eHoverStateWipeRotateHandle
};

enum PickerStateEnum
{
    ePickerStateInactive = 0,
    ePickerStatePoint,
    ePickerStateRectangle
};

struct OCIOLutTexture {
    GLuint id;
    GLenum target;
    std::string samplerName;
};

// The display shader one texture is drawn with. An A/B wipe can draw its sides through different processors (one
// Display Encoded), so each side keeps its own rather than recompiling one shader for each side on every paint.
struct ViewerRGBShader {
    std::unique_ptr<QOpenGLShaderProgram> program;
    std::string cacheID; // cache ID of the processor program was built from
    std::vector<OCIOLutTexture> ocioTextures; // bound to texture units 1..N
    OCIO_NAMESPACE::GpuShaderDescRcPtr ocioShaderDesc;
};

struct TextureInfo
{
    TextureInfo()
        : texture()
        , roiNotRoundedToTileSize()
        , gain(1.)
        , gamma(1.)
        , offset(0.)
        , mipmapLevel(0)
        , time(0)
        , rod()
        , edgeMode(EdgeMode::Black)
        , format()
        , pixelAspectRatio(1.)
        , lastRenderedTiles(MAX_MIP_MAP_LEVELS)
#ifdef NATRON_HAVE_GPU
        , lastRenderedDeviceTiles(MAX_MIP_MAP_LEVELS)
        , pendingDeviceRoot()
#endif
        , memoryHeldByLastRenderedImages(0)
        , imageOnDemand(false)
        , onDemandLayer()
        , onDemandRect()
        , isPartialImage(false)
        , isVisible(false)
    {
    }

    GLTexturePtr texture;
    TextureRect roiNotRoundedToTileSize;
    double gain;
    double gamma;
    double offset;
    unsigned int mipmapLevel;
    SequenceTime time;
    RectD rod;
    // Displayed past rod: the edge pixels repeated under Stretch, nothing under Black.
    EdgeMode edgeMode;

    RectD format;

    double pixelAspectRatio;

    // Hold shared pointers here because some images might not be held by the cache
    std::vector<ImagePtr> lastRenderedTiles;
#ifdef NATRON_HAVE_GPU
    // The device root a level was drawn from when it went to the texture without a RAM image; downloaded into
    // lastRenderedTiles the first time the colour picker or the histogram reads that level.
    std::vector<GpuDeviceImagePtr> lastRenderedDeviceTiles;
    // Set by transferDeviceImageToGPU(), taken by the endTransferBufferFromRAMToGPU() of the same frame.
    GpuDeviceImagePtr pendingDeviceRoot;
#endif
    U64 memoryHeldByLastRenderedImages;
    // Set when the frame on screen came from the viewer cache without the image it was made from, which the
    // output picker and the histogram then render from the viewed node at mipmapLevel and time the first time
    // they read it. onDemandRect is the texture's rect, in pixel coordinates at mipmapLevel.
    bool imageOnDemand;
    ImageLayerDesc onDemandLayer;
    RectI onDemandRect;
    bool isPartialImage;

    // false if this input is disconnected for the viewer
    bool isVisible;
};

struct ViewerGL::Implementation
{
    Implementation(ViewerGL* this_,
                   ViewerTab* parent);

    ~Implementation();

    ViewerGL* _this; // link to parent, for access to public methods

    /////////////////////////////////////////////////////////
    // The following are only accessed from the main thread:
    std::vector<GLuint> pboIds; //!< PBO's id's used by the OpenGL context
    //   GLuint vaoId; //!< VAO holding the rendering VBOs for texture mapping.
    GLuint vboVerticesId; //!< VBO holding the vertices for the texture mapping.
    GLuint vboTexturesId; //!< VBO holding texture coordinates.
    GLuint iboTriangleStripId; /*!< IBOs holding vertices indexes for triangle strip sets*/
    TextureInfo displayTextures[2]; /*!< A pointer to the textures that would be used if A and B are displayed*/
    std::vector<TextureInfo> partialUpdateTextures; /*!< Pointer to the partial rectangle textures overlayed onto the displayed texture when tracking*/
    ViewerRGBShader shadersRGB[2]; /*!< The shader programs used to render RGB data, by texture index*/
    int boundShaderRGB; // the entry of shadersRGB activateShaderRGB() last bound
    std::unique_ptr<QOpenGLShaderProgram> shaderBlack; /*!< The shader program used when the viewer is disconnected.*/
    bool shaderLoaded; /*!< Flag to check whether the shaders have already been loaded.*/
    // Set when the driver rejects the generated shader: the viewer then renders 8-bit textures on the CPU.
    // Read from render threads through getBitDepth().
    std::atomic<bool> shaderFailed;
#ifdef NATRON_HAVE_GPU
    // Created with the widget so that render threads can ask its rung at any time; it only touches GL once
    // initializeGL() has called create().
    std::unique_ptr<ViewerHandoff> handoff;
    // Releases the hand-off when the widget's context goes away, as it does when the viewer moves to another window.
    QMetaObject::Connection handoffContextConnection;
    // Downloads the roots of lastRenderedDeviceTiles the hover picker reads, off the main thread.
    ViewerRootDownload rootDownload;
    // Set while the hover picker reads a pixel: a level still on the device is then downloaded in
    // the background, and the picker asks again once it has arrived.
    bool pickWithoutWaiting = false;
    // Per texture, the root whose background download last failed, so that it is retried only once.
    const DeviceImage* failedRootDownload[2] = { NULL, NULL };
#endif
    InfoViewerWidget* infoViewer[2]; /*!< Pointer to the info bar below the viewer holding pixel/mouse/format related info*/
    ViewerTab* const viewerTab; /*!< Pointer to the viewer tab GUI*/
    bool zoomOrPannedSinceLastFit; //< true if the user zoomed or panned the image since the last call to fitToRoD
    QPoint oldClick;
    MouseStateEnum ms; /*!< Holds the mouse state*/
    HoverStateEnum hs;
    const QColor textRenderingColor;
    const QColor displayWindowOverlayColor;
    const QColor rodOverlayColor;
    double _screenPixelRatio;
    std::unique_ptr<QFont> _textFont;
    bool overlay; /*!< True if the user enabled overlay display*/
    StaleCueStyleEnum staleCueStyle = eStaleCueStyleOff;
    bool staleCueVisible = false;
    int staleTransitions = 0;
    bool updatingTexture;
    QColor clearColor;
    QMenu* menu;
    QStringList persistentMessages;
    int persistentMessageType;
    bool displayPersistentMessage;
    bool persistentMessagesCollapsed;
    // Collapsed banner width in widget pixels; 0 when there is none.
    int persistentMessageCollapsedWidth = 0;
    // In widget pixels: the chevron when expanded, the whole small banner when collapsed.
    QRect persistentMessageToggleRect;
    // Set by a press on the toggle, so that its release and any drag stay with the banner.
    bool persistentMessageToggleCapture = false;
    // Whether the press a double click follows toggled the banner.
    bool persistentMessageLastPressToggled = false;
    bool persistentMessageToggleCursorShown = false;
    bool hadCursorBeforeToggleHover = false;
    QCursor cursorBeforeToggleHover;
    TextRenderer textRenderer;
    // One renderer per draw list, so that each keeps its uploaded geometry while its list is
    // unchanged. Renderers whose list was not drawn in the last overlay pass are dropped.
    std::map<const OverlayDrawList*, std::unique_ptr<NodeOverlayRenderer>> overlayRenderers;
    std::set<const OverlayDrawList*> overlayRenderersDrawn;
    // The state shared by the draw lists of the open draw list batch, and how deeply batches are
    // nested; only the outermost sets up and restores it.
    NodeOverlayRenderer::PassState drawListPass;
    int drawListBatchDepth = 0;
    unsigned long long overlayUploadsReleased;
    // The placement the overlay being drawn goes through when a leg of it is non-linear.
    struct OverlayMapping {
        bool active = false;
        // The chain, its hash, the time and view, and the screen pixels per canonical unit through
        // the projection and the modelview below. Made once per node: a GL state query or a chain
        // hash per list would cost the pass in proportion to the lists drawn.
        OverlayDrawListMap::Mapper::Request request;
        const Node* node = nullptr;
        GLdouble modelview[16];
    };
    OverlayMapping overlayMapping;
    // One mapper per draw list drawn mapped, dropped with the list's renderer.
    struct OverlayMapperEntry {
        std::unique_ptr<OverlayDrawListMap::Mapper> mapper;
        const Node* node = nullptr;
    };
    std::map<const OverlayDrawList*, OverlayMapperEntry> overlayMappers;
    std::set<const OverlayDrawList*> overlayMappersDrawn;
    bool overlayMappingPending = false;
    // The surface path the overlay being drawn goes through, as overlayMapping is for chains.
    // path is null while it is being prepared.
    struct OverlaySurfaceMapping {
        bool active = false;
        OverlayPointMap::PreparedSurfacePathConstPtr path;
        const Node* node = nullptr;
        double step = 1.;
        GLdouble modelview[16];
    };
    OverlaySurfaceMapping overlaySurfaceMapping;
    struct OverlaySurfaceMapperEntry {
        std::unique_ptr<OverlaySurfaceDraw::Mapper> mapper;
        const Node* node = nullptr;
        // Keeps the copy drawn alive while its renderer is keyed on its address.
        OverlaySurfaceDraw::MappedConstPtr shown;
    };
    std::map<const OverlayDrawList*, OverlaySurfaceMapperEntry> overlaySurfaceMappers;
    std::set<const OverlayDrawList*> overlaySurfaceMappersDrawn;
    // Between beginOverlayCollection() and takeCollectedOverlays(): lists are kept, not drawn.
    bool collectingOverlays = false;
    bool collectingViewportSpace = false;
    std::vector<OverlayDrawList> collectedOverlays;
    // Set only while the overlay draw probe runs: the pass's time in Mapper::update (-1 when no mapper ran)
    // and whether any mapped copy still lacks a mapping.
    double overlayMapMs = -1.;
    bool overlayMapIncomplete = false;
    // Set only while the overlay draw probe runs: when the current paint began, -1 otherwise.
    double paintStartMs = -1.;
    // One texture and grid per raw-GL overlay drawn through a non-linear chain. The texture is
    // never larger than the viewport it was made for.
    struct OverlayTextureEntry {
        std::unique_ptr<OverlayTextureGrid::GridMapper> mapper;
        GLuint framebuffer = 0;
        GLuint texture = 0;
        int width = 0;
        int height = 0;
        // The framebuffer could not be made at this size.
        bool failed = false;

        // With the viewer's context current.
        void releaseGL()
        {
            if (framebuffer) {
                glDeleteFramebuffers(1, &framebuffer);
                framebuffer = 0;
            }
            if (texture) {
                glDeleteTextures(1, &texture);
                texture = 0;
            }
            width = 0;
            height = 0;
            failed = false;
        }
    };
    std::map<const Node*, OverlayTextureEntry> overlayTextures;
    std::set<const Node*> overlayTexturesDrawn;
    std::set<NodeWPtr, std::owner_less<NodeWPtr>> overlayApproximationNoted;
    QString overlayNote;
    QElapsedTimer overlayNoteTimer;
    bool pixelScaleOverridden = false;
    double pixelScaleOverrideX = 1.;
    double pixelScaleOverrideY = 1.;
    OverlayImageRenderer overlayImageRenderer;
    QPoint lastMousePosition; //< in widget coordinates
    QPointF lastDragStartPos; //< in zoom coordinates
    bool hasMovedSincePress;
    bool setColorPickerCursor; //< was the color picker cursor set?

    /////// currentViewerInfo
    QString currentViewerInfo_btmLeftBBOXoverlay[2]; /*!< The string holding the bottom left corner coordinates of the dataWindow*/
    QString currentViewerInfo_topRightBBOXoverlay[2]; /*!< The string holding the top right corner coordinates of the dataWindow*/
    int refinementSamples[2]; /*!< The counts behind refinementOverlay, negative when it is empty*/
    int refinementTarget[2];
    QString refinementOverlay[2]; /*!< "N / M samples" while the texture shown is a pass of a refining render, empty otherwise*/
    QString currentViewerInfo_resolutionOverlay[2]; /*!< The string holding the resolution overlay, e.g: "1920x1080"*/

    ///////Picker info, used only by the main-thread
    PickerStateEnum pickerState;
    QPointF lastPickerPos;
    QRectF pickerRect;
    // Whether the current pick reads the viewed node's output rather than its input. It is fixed at
    // press, since rectangle picks sample on release and re-picks follow drags, when the modifiers
    // and eyedropper state may no longer match.
    bool pickerReadsOutput;

    // projection info, only used by the main thread
    QPointF glShadow; //!< pixel size in projection coordinates - used to create shadow

    //////////////////////////////////////////////////////////
    // The following are accessed from various threads
    QMutex userRoIMutex;
    bool userRoIEnabled;
    RectD userRoI; //< in canonical coords
    bool buildUserRoIOnNextPress;
    RectD draggedUserRoI;
    ZoomContext zoomCtx; /*!< All zoom related variables are packed into this object. */
    mutable QMutex zoomCtxMutex; /// protectx zoomCtx*
    mutable QMutex wipeControlsMutex;
    double mixAmount; /// the amount of the second input to blend, by default 1.
    double wipeAngle; /// the angle to the X axis
    QPointF wipeCenter; /// the center of the wipe control
    bool wipeInitialized;
    QRectF selectionRectangle;
    GLuint checkerboardTextureID;
    int checkerboardTileSize; // to avoid a call to getValue() of the settings at each draw
    GLuint savedTexture; // @see saveOpenGLContext/restoreOpenGLContext
    GLuint prevBoundTexture; // @see bindTextureAndActivateShader/unbindTextureAndReleaseShader
    mutable QMutex lastRenderedImageMutex; //protects lastRenderedImage & memoryHeldByLastRenderedImages
    QSize sizeH;
    PenType pointerTypeOnPress;
    double pressureOnPress, pressureOnRelease;
    int wheelDeltaSeekFrame; // accumulated wheel delta for frame seeking (crtl+wheel)
    double wheelZoomRaw; // the wheel's unsnapped zoom factor
    double wheelZoomFactor; // the factor the last wheel step left the viewer at
    bool isUpdatingTexture;
    bool renderOnPenUp;
    int updateViewerPboIndex;  // always accessed in the main thread: initialized in the constructor, then always accessed and modified by updateViewer()
    std::unique_ptr<ColorSpaceView> colorSpaceView;
    bool colorSpaceViewActive;
    // A press in the inset sends the moves and the release that follow it there too.
    bool colorSpaceViewCapture;

public:

    /**
     *@brief Fill the rendering VAO with vertices and texture coordinates
     * that depends upon the currently displayed texture.
     **/
    void drawRenderingVAO(unsigned int mipmapLevel, int textureIndex, DrawPolygonModeEnum polygonMode, bool background);

    void initializeGL();

    bool isNearbyWipeCenter(const QPointF & pos, double zoomScreenPixelWidth, double zoomScreenPixelHeight ) const;
    bool isNearbyWipeRotateBar(const QPointF & pos, double zoomScreenPixelWidth, double zoomScreenPixelHeight) const;
    bool isNearbyWipeMixHandle(const QPointF & pos, double zoomScreenPixelWidth, double zoomScreenPixelHeight) const;

    void drawArcOfCircle(const QPointF & center, double radiusX, double radiusY, double startAngle, double endAngle);

    void bindTextureAndActivateShader(int i,
                                      bool useShader);

    void unbindTextureAndReleaseShader(bool useShader);

    /**
     *@brief Starts using the RGB shader to display the frame. Returns false when no usable shader
     * could be built for the current display transform.
     **/
    bool activateShaderRGB(int texIndex);

    /**
     * @brief The processor for the current display, view and look, from the project's working space;
     * with textureIndex 0 or 1, the one that texture is drawn with (see ViewerInstance::getDisplayProcessor()).
     **/
    ProjectColorManagement::DisplayProcessorPtr getDisplayProcessor(int textureIndex = -1) const;

    /**
     * @brief Rebuilds \p shader and its LUT textures from \p processor. On failure logs the
     * compile log, sets shaderFailed and returns false.
     **/
    bool buildShaderRGB(ViewerRGBShader& shader,
                        const ProjectColorManagement::DisplayProcessorPtr& processor);

    static void deleteOCIOTextures(ViewerRGBShader& shader);

    // Deletes both shaders and their LUT textures; the context must be current.
    void releaseShadersRGB();

    enum WipePolygonEnum
    {
        eWipePolygonEmpty = 0,  // don't draw anything
        eWipePolygonFull,  // draw the whole texture as usual
        eWipePolygonPartial, // use the polygon returned to draw
    };

    WipePolygonEnum getWipePolygon(const RectD & texRectClipped, //!< in canonical coordinates
                                   bool rightPlane,
                                   QPolygonF * polygonPoints) const;

    static void getBaseTextureCoordinates(const RectI & texRect, int closestPo2, int texW, int texH,
                                          GLfloat & bottom, GLfloat & top, GLfloat & left, GLfloat & right);
    static void getPolygonTextureCoordinates(const QPolygonF & polygonPoints,
                                             const RectD & texRect, //!< in canonical coordinates
                                             QPolygonF & texCoords);

    void refreshSelectionRectangle(const QPointF & pos);

    void drawSelectionRectangle();

    void initializeCheckerboardTexture(bool mustCreateTexture);

    void drawCheckerboardTexture(const RectD& rod);

    /**
     * @brief Whether the viewer displays a pixel of texture textureIndex at the canonical point (x, y): inside its RoD,
     * or anywhere past it under Stretch.
     **/
    bool displaysImageAt(int textureIndex, double x, double y) const;

    /**
     * @brief Under Stretch, the pixels at mipmapLevel whose values the viewer repeats past the RoD of texture
     * textureIndex: a pixel read outside them reads the nearest of them. False under Black.
     **/
    bool getStretchPixelBounds(int textureIndex, unsigned int mipmapLevel, double par, RectI* bounds) const;

    void drawCheckerboardTexture(const QPolygonF& polygon);


private:
    /**
     *@brief Checks extensions and init glew on windows. Called by  initializeGL()
     **/
    bool initAndCheckGlExtensions ();
};

NATRON_NAMESPACE_EXIT

#endif //_Gui_ViewerGLPrivate_h_
