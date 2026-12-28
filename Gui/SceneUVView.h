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

#ifndef Gui_SceneUVView_h
#define Gui_SceneUVView_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Global/GLIncludes.h" // must come before qopengl.h

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoUVView.h"
#include "Gui/SceneUVChecker.h"

class QPainter;

NATRON_NAMESPACE_ENTER

class GeoUsdConvert;

/**
 * @brief The stretch metrics of each face of a mesh, by face id, from the worst of its triangles:
 * the area ratio furthest from 1 in log2 and the largest angle distortion. measured is 0 for a
 * face with no triangle measured, which has no uv or no positions.
 **/
struct SceneUVFaceStretch {
    std::vector<float> areaRatio;
    std::vector<float> angleDistortion;
    std::vector<std::uint8_t> measured;

    std::size_t faceCount() const
    {
        return measured.size();
    }
};

/** @brief The per-face metrics of @p data over faceCount face ids; triangles of a face id past them are ignored. */
std::shared_ptr<const SceneUVFaceStretch> sceneUVFaceStretch(const GeoUVViewData& data, std::size_t faceCount);

/**
 * @brief One mesh's uv layout as the UV view shows it. path is the mesh prim's path, or the root
 * of the native geometry. A face belongs to the part of partPaths facePart gives it. With facePart
 * empty every face belongs to path and to every path of partPaths, the other prims the same mesh
 * is drawn for, such as the instances of one prototype. A part is highlighted when one of its
 * paths is a selected path or lies under one. faces holds the per-face metrics, by face index for a mesh prim and by primitive offset for the
 * native geometry, whose convert is nativeConvert. primvar is the name Hydra knows the
 * attribute read by on the mesh, or on each mesh the native geometry is served as.
 **/
struct SceneUVMesh {
    std::string path;
    std::string primvar;
    GeoUVViewData data;
    std::vector<std::string> partPaths;
    std::vector<std::int32_t> facePart;
    std::shared_ptr<const SceneUVFaceStretch> faces;
    std::shared_ptr<const GeoUsdConvert> nativeConvert;
};

/** @brief A hash of what the UV view draws of @p meshes: their paths, parts and layouts. */
std::size_t sceneUVMeshesHash(const std::vector<SceneUVMesh>& meshes);

/**
 * @brief What the UV view shows: the meshes read with attribute, the uv attribute or texcoord
 * primvar drawn (empty when none was found), and the names the geometry offers for it.
 * geometryHash is sceneUVMeshesHash() of meshes, or a combination of the hashes of its parts.
 **/
struct SceneUVSource {
    std::vector<SceneUVMesh> meshes;
    std::vector<std::string> attributes;
    std::string attribute;
    std::size_t geometryHash = 0;
    // Whether the read found any geometry at all, with or without uvs.
    bool geometryShown = false;
};

/**
 * @brief The stage's meshes as one read for the UV view found them, with what the read depended
 * on, so that the next read can tell nothing changed without walking the stage. unchanged means
 * the read found that so, and left meshes empty; names, attribute and hash are the previous
 * read's then.
 **/
struct SceneUVStageRead {
    std::vector<SceneUVMesh> meshes;
    std::vector<std::string> names;
    std::string attribute;
    std::size_t hash = 0;
    bool unchanged = false;
    bool valid = false;
    // Moves with each change notice of the stage that can change what was read, and when the stage shown changes.
    unsigned long long changeSerial = 0;
    double timeCode = 0.;
    // Whether any value read may differ at another time code.
    bool timeVarying = false;
    // Whether the stage held any mesh outside skipUnder, with or without texcoords.
    bool anyMesh = false;
    std::string chosen;
    std::vector<std::string> otherNames;
    std::string skipUnder;
};

/**
 * @brief A viewer input's image as the UV view lays it on the 0-1 tile: RGBA floats, rows bottom
 * up, premultiplied as the image is and already through the display transform, as the 2D viewer
 * shows it.
 **/
struct SceneUVTexture {
    std::shared_ptr<const std::vector<float>> pixels;
    int width = 0;
    int height = 0;
    // The source's fully qualified name, and the live texture URI the pixels were fetched for.
    std::string sourceName;
    std::string uri;
    double frame = 0.;
    // Bumped by SceneUVView::setTexture() whenever the pixels change.
    unsigned long long revision = 0;
};

typedef std::function<void(float* rgba, int width, int rows)> SceneUVDisplayFunction;

struct SceneUVTextureFetch {
    unsigned long long generation = 0;
    // False when the fetch was aborted or had nothing to fetch.
    bool done = false;
    // The image is the one shownUri names, so nothing was fetched.
    bool unchanged = false;
    SceneUVTexture texture;
};

/**
 * @brief Renders the image of source at frame into the live texture store and copies it through
 * display, for a pool thread. aborted is polled throughout. The image is none (done with no
 * pixels) when source renders nothing at frame. A viewer node is needed as the consumer the
 * texture is authored for.
 **/
SceneUVTextureFetch sceneUVFetchTexture(const NodeWPtr& source,
                                        const NodeWPtr& viewer,
                                        double frame,
                                        const std::string& shownUri,
                                        const SceneUVDisplayFunction& display,
                                        const std::function<bool()>& aborted);

/**
 * @brief The name to read among @p names: @p chosen when offered, else uv, else st, else the first
 * name; empty when there are none.
 **/
std::string sceneUVChooseAttribute(const std::string& chosen, const std::vector<std::string>& names);

/**
 * @brief The name one source of meshes reads, offering @p names while the other sources offer
 * @p otherNames: a @p chosen that some source offers is read alone, so a source without it shows
 * nothing rather than another attribute under the chosen one's label; otherwise as
 * sceneUVChooseAttribute().
 **/
std::string sceneUVSourceAttribute(const std::string& chosen,
                                   const std::vector<std::string>& names,
                                   const std::vector<std::string>& otherNames);

/**
 * @brief Components drawn over the meshes as selected, in uv: points and vertices as (u, v) pairs,
 * edges as (u0, v0, u1, v1) and faces as triangles of three (u, v) corners.
 **/
struct SceneUVComponentHighlight {
    std::vector<float> points;
    std::vector<float> segments;
    std::vector<float> triangles;

    bool empty() const
    {
        return points.empty() && segments.empty() && triangles.empty();
    }
};

enum SceneUVStretchEnum {
    eSceneUVStretchOff = 0,
    eSceneUVStretchArea,
    eSceneUVStretchAngle,
};

/**
 * @brief The scene view's UV mode: an orthographic view of uv space, v up, with the UDIM tiles
 * under the meshes' wireframes. Sizes and positions are in logical pixels. The GL objects live in
 * the context draw() runs in. The mesh buffers are uploaded again only when the source's
 * geometryHash changes, the stretch colours when the stretch mode does, and a selection change
 * uploads one flag per part. Main thread.
 **/
class SceneUVView {
public:
    SceneUVView();
    ~SceneUVView();
    SceneUVView(const SceneUVView&) = delete;
    SceneUVView& operator=(const SceneUVView&) = delete;

    void setSource(SceneUVSource source);
    const SceneUVSource& getSource() const;

    // Whether the source is being read again; no "no UVs" note is shown meanwhile.
    void setPending(bool pending);
    bool isPending() const;

    /**
     * True when that changes what is highlighted. Meshes of the stage match @p stagePaths, those
     * of the native geometry @p nativePaths, which name prims as its convert does.
     **/
    bool setSelection(const std::vector<std::string>& stagePaths,
                      const std::vector<std::string>& nativePaths);

    // Drawn above the points; only these few vertices are uploaded when it changes.
    void setComponentHighlight(SceneUVComponentHighlight highlight);
    const SceneUVComponentHighlight& getComponentHighlight() const;

    // The UDIM tiles whose checker is drawn each on its tile under the image and the faces; none draws none.
    void setCheckerTiles(std::vector<int> tiles);
    const std::vector<int>& getCheckerTiles() const;
    // Whether a tile on screen at the last draw() still shows no checker, or one drawn for another zoom.
    bool isCheckerPending() const;
    // From 0, hidden, to 1, hiding what lies under it.
    void setCheckerOpacity(double opacity);
    double getCheckerOpacity() const;

    // The image drawn on the 0-1 tile under the faces; empty pixels draw none.
    void setTexture(SceneUVTexture texture);
    const SceneUVTexture& getTexture() const;
    void setTextureOpacity(double opacity);
    double getTextureOpacity() const;

    // Colours the faces by a stretch metric instead of the faint fill; a mesh read without positions stays grey.
    void setStretchMode(SceneUVStretchEnum mode);
    SceneUVStretchEnum getStretchMode() const;

    void setShowPoints(bool show);
    bool getShowPoints() const;

    // The view's centre in uv and its zoom in logical pixels per uv unit.
    double getCentreU() const;
    double getCentreV() const;
    double getPixelsPerUnit() const;

    void pan(double dx, double dy);
    // Zooms by factor about the logical pixel (x, y), keeping the uv under it in place.
    void zoomAt(double factor, double x, double y, int width, int height);
    // Fits the occupied tiles, or the 0-1 tile when none is, in a view of width by height.
    void frameTiles(int width, int height);
    // Whether frameTiles() ran since the view was made; the first source to land frames it.
    bool isFramed() const;

    // The occupied UDIM tiles of every mesh, merged as geoMergeUDIMSpans() merges them.
    const std::vector<GeoUDIMSpan>& getOccupiedSpans() const;
    std::size_t getSegmentCount() const;
    std::size_t getTriangleCount() const;

    // Draws into the framebuffer bound, whose viewport covers width by height logical pixels.
    void draw(int width, int height, const float background[3]);

    // Tile numbers over the occupied tiles, and the note shown when the source has no uv.
    void paintOverlay(QPainter& painter, int width, int height) const;

    // With current false the GL objects are left to die with their context.
    void releaseGL(bool current);

private:
    bool ensureProgram();
    void uploadMeshes();
    void uploadStretch();
    void uploadHighlight();
    void drawGrid(int width, int height);
    // The texture on the 0-1 tile, under the faces.
    void drawTexture(int width, int height);
    void drawChecker(int width, int height);
    bool ensureTextureProgram();
    void uploadTexture();
    void drawFaces();
    void drawWireframe();
    void drawPoints();
    void drawComponentHighlight();
    void setTransform(int width, int height);
    // The uv bounds of the view: umin, vmin, umax, vmax.
    void visibleRange(int width, int height, double range[4]) const;

    SceneUVSource _source;
    std::vector<GeoUDIMSpan> _spans;
    std::vector<std::string> _stageSelection;
    std::vector<std::string> _nativeSelection;
    bool _pending = false;
    bool _showPoints = false;
    SceneUVStretchEnum _stretchMode = eSceneUVStretchOff;
    bool _framed = false;
    double _centreU = 0.5;
    double _centreV = 0.5;
    double _pixelsPerUnit = 400.;

    bool _meshesDirty = true;
    bool _stretchDirty = true;
    bool _highlightDirty = true;
    GLuint _program = 0;
    bool _programFailed = false;
    GLuint _wireVao = 0;
    GLuint _wireBuffer = 0;
    GLsizei _wireVertices = 0;
    GLuint _faceVao = 0;
    GLuint _faceBuffer = 0;
    GLuint _stretchBuffer = 0;
    GLsizei _faceVertices = 0;
    // The first highlight flag of each mesh of the source, and how many flags there are.
    std::vector<std::size_t> _partOffsets;
    std::size_t _partCount = 0;
    GLuint _highlightBuffer = 0;
    GLuint _highlightTexture = 0;
    GLuint _gridVao = 0;
    GLuint _gridBuffer = 0;
    SceneUVComponentHighlight _component;
    bool _componentDirty = true;
    GLuint _componentVao = 0;
    GLuint _componentBuffer = 0;
    GLsizei _componentTriangleVertices = 0;
    GLsizei _componentSegmentVertices = 0;
    GLsizei _componentPointVertices = 0;

    SceneUVTexture _texture;
    double _textureOpacity = 1.;
    GLuint _textureProgram = 0;
    bool _textureProgramFailed = false;
    GLuint _textureId = 0;
    unsigned long long _textureUploaded = 0;
    GLuint _textureVao = 0;

    struct CheckerTexture {
        int tile;
        int size;
        GLuint id;
    };

    std::vector<int> _checkerTiles;
    double _checkerOpacity = kSceneUVCheckerOpacity;
    // Only the tiles on screen have one, each drawn at about the size the tile shows at, so that
    // a layout over many tiles holds no more than the view shows.
    std::vector<CheckerTexture> _checkerTextures;
    bool _checkerPending = false;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneUVView_h
