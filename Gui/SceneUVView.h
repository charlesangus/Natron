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
#include <string>
#include <vector>

#include "Global/GLIncludes.h" // must come before qopengl.h

#include "Engine/Geo/GeoUVView.h"

class QPainter;

NATRON_NAMESPACE_ENTER

/**
 * @brief One mesh's uv layout as the UV view shows it. path is the mesh prim's path, or the root
 * of the native geometry. A face belongs to the part facePart gives it, every face to part 0 when
 * facePart is empty; a part is highlighted when its path is a selected path or lies under one.
 **/
struct SceneUVMesh {
    std::string path;
    GeoUVViewData data;
    std::vector<std::string> partPaths;
    std::vector<std::int32_t> facePart;
};

/**
 * @brief What the UV view shows: the meshes read with attribute, the uv attribute or texcoord
 * primvar drawn (empty when none was found), and the names the geometry offers for it.
 **/
struct SceneUVSource {
    std::vector<SceneUVMesh> meshes;
    std::vector<std::string> attributes;
    std::string attribute;
};

/**
 * @brief The name to read among @p names: @p chosen when offered, else uv, else st, else the first
 * name; empty when there are none.
 **/
std::string sceneUVChooseAttribute(const std::string& chosen, const std::vector<std::string>& names);

/**
 * @brief The scene view's UV mode: an orthographic view of uv space, v up, with the UDIM tiles
 * under the meshes' wireframes. Sizes and positions are in logical pixels. The GL objects live in
 * the context draw() runs in, and are uploaded again only when the source, the selection or the
 * points toggle changes. Main thread.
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

    // True when that changes what is highlighted.
    bool setSelection(const std::vector<std::string>& paths);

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

    // The occupied UDIM tiles of every mesh, ascending, each once.
    std::vector<std::int32_t> getOccupiedTiles() const;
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
    void drawGrid(int width, int height);
    // Under the faces; there is no tile texture yet.
    void drawTexture(int width, int height);
    void drawFaces();
    void drawWireframe();
    void drawPoints();
    void setTransform(int width, int height);
    // The uv bounds of the view: umin, vmin, umax, vmax.
    void visibleRange(int width, int height, double range[4]) const;

    SceneUVSource _source;
    std::vector<std::string> _selection;
    bool _pending = false;
    bool _showPoints = false;
    bool _framed = false;
    double _centreU = 0.5;
    double _centreV = 0.5;
    double _pixelsPerUnit = 400.;

    bool _meshesDirty = true;
    GLuint _program = 0;
    bool _programFailed = false;
    GLuint _wireVao = 0;
    GLuint _wireBuffer = 0;
    GLsizei _wireVertices = 0;
    GLuint _faceVao = 0;
    GLuint _faceBuffer = 0;
    GLsizei _faceVertices = 0;
    GLuint _gridVao = 0;
    GLuint _gridBuffer = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneUVView_h
