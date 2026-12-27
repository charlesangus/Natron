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

#include "Gui/SceneUVView.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QPainter>
#include <QString>

#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

NATRON_NAMESPACE_ENTER

namespace {

// A mesh vertex carries its part's index into the highlight flags, so that a selection change
// uploads the flags alone; a grid vertex carries its tag.
const char* const kUVVertexShader = "#version 330 core\n"
                                    "uniform vec4 transform;\n"
                                    "uniform int partTags;\n"
                                    "uniform samplerBuffer highlight;\n"
                                    "layout(location = 0) in vec2 uv;\n"
                                    "layout(location = 1) in float tag;\n"
                                    "layout(location = 2) in vec3 stretch;\n"
                                    "layout(location = 3) in int part;\n"
                                    "out float vertexTag;\n"
                                    "out vec3 vertexStretch;\n"
                                    "void main() {\n"
                                    "    if (partTags != 0) {\n"
                                    "        vertexTag = (part >= 0) ? texelFetch(highlight, part).r : 0.0;\n"
                                    "    } else {\n"
                                    "        vertexTag = tag;\n"
                                    "    }\n"
                                    "    vertexStretch = stretch;\n"
                                    "    gl_Position = vec4(uv * transform.xy + transform.zw, 0.0, 1.0);\n"
                                    "}\n";
const char* const kUVFragmentShader = "#version 330 core\n"
                                      "uniform vec4 colour;\n"
                                      "uniform vec4 tagColour;\n"
                                      "uniform float stretchMix;\n"
                                      "in float vertexTag;\n"
                                      "in vec3 vertexStretch;\n"
                                      "out vec4 fragColour;\n"
                                      "void main() {\n"
                                      "    fragColour = (stretchMix > 0.5) ? vec4(vertexStretch, 0.9) : mix(colour, tagColour, vertexTag);\n"
                                      "}\n";

const char* const kTextureVertexShader = "#version 330 core\n"
                                         "uniform vec4 transform;\n"
                                         "out vec2 uv;\n"
                                         "void main() {\n"
                                         "    uv = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
                                         "    gl_Position = vec4(uv * transform.xy + transform.zw, 0.0, 1.0);\n"
                                         "}\n";
const char* const kTextureFragmentShader = "#version 330 core\n"
                                           "uniform sampler2D image;\n"
                                           "uniform float opacity;\n"
                                           "in vec2 uv;\n"
                                           "out vec4 fragColour;\n"
                                           "void main() {\n"
                                           "    vec4 c = texture(image, uv);\n"
                                           "    fragColour = vec4(c.rgb, clamp(c.a, 0.0, 1.0)) * opacity;\n"
                                           "}\n";

// Rows the display transform is applied to between two checks for an abort.
const int kDisplayChunkRows = 128;

// A grid vertex: u, v and a tag, which the grid's colours ignore.
const int kVertexFloats = 3;

struct MeshVertex {
    GLfloat u;
    GLfloat v;
    // The index of the vertex's part among the highlight flags, -1 for none.
    GLint part;
};

const GLint kHighlightUnit = 1;
// Beyond this many lines across the view the grid of tiles would be a grey wash.
const int kMaxGridLines = 400;
const double kMinPixelsPerUnit = 1e-3;
const double kMaxPixelsPerUnit = 1e7;
const double kFrameMargin = 1.1;
// Below this tile size in logical pixels, tile numbers would overlap.
const double kMinLabelledTilePixels = 32.;
const float kPointPixels = 4.f;

bool
underPath(const std::string& path,
          const std::string& ancestor)
{
    if (ancestor.empty()) {
        return false;
    }
    if (ancestor == "/") {
        return true;
    }

    return (path.size() >= ancestor.size()) && (path.compare(0, ancestor.size(), ancestor) == 0)
        && ((path.size() == ancestor.size()) || (path[ancestor.size()] == '/'));
}

GLuint
compileStage(GLenum type,
             const char* source)
{
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        glDeleteShader(shader);

        return 0;
    }

    return shader;
}

GLuint
linkProgram(const char* vertexSource,
            const char* fragmentSource)
{
    const GLuint vertex = compileStage(GL_VERTEX_SHADER, vertexSource);
    const GLuint fragment = compileStage(GL_FRAGMENT_SHADER, fragmentSource);
    GLint linked = GL_FALSE;
    GLuint program = 0;
    if (vertex && fragment) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
    }
    if (vertex) {
        glDeleteShader(vertex);
    }
    if (fragment) {
        glDeleteShader(fragment);
    }
    if ((linked != GL_TRUE) && program) {
        glDeleteProgram(program);
        program = 0;
    }

    return program;
}

void
makeVertexArray(GLuint* vao,
                GLuint* buffer)
{
    glGenVertexArrays(1, vao);
    glGenBuffers(1, buffer);
    glBindVertexArray(*vao);
    glBindBuffer(GL_ARRAY_BUFFER, *buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, kVertexFloats * sizeof(GLfloat), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, kVertexFloats * sizeof(GLfloat), reinterpret_cast<const void*>(2 * sizeof(GLfloat)));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void
makeMeshVertexArray(GLuint* vao,
                    GLuint* buffer)
{
    glGenVertexArrays(1, vao);
    glGenBuffers(1, buffer);
    glBindVertexArray(*vao);
    glBindBuffer(GL_ARRAY_BUFFER, *buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<const void*>(offsetof(MeshVertex, u)));
    glEnableVertexAttribArray(3);
    glVertexAttribIPointer(3, 1, GL_INT, sizeof(MeshVertex), reinterpret_cast<const void*>(offsetof(MeshVertex, part)));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

template <typename T>
void
hashBytes(std::size_t* seed,
          const std::vector<T>& values)
{
    const std::size_t h = std::hash<std::string_view>()(std::string_view(reinterpret_cast<const char*>(values.data()), values.size() * sizeof(T)));
    *seed ^= h + 0x9e3779b97f4a7c15ULL + (*seed << 6) + (*seed >> 2);
}

void
hashString(std::size_t* seed,
           const std::string& value)
{
    const std::size_t h = std::hash<std::string>()(value);
    *seed ^= h + 0x9e3779b97f4a7c15ULL + (*seed << 6) + (*seed >> 2);
}

void
pushLine(std::vector<GLfloat>* lines,
         double u0,
         double v0,
         double u1,
         double v1)
{
    lines->insert(lines->end(), { GLfloat(u0), GLfloat(v0), 0.f, GLfloat(u1), GLfloat(v1), 0.f });
}

} // namespace

std::shared_ptr<const SceneUVFaceStretch>
sceneUVFaceStretch(const GeoUVViewData& data,
                   std::size_t faceCount)
{
    auto faces = std::make_shared<SceneUVFaceStretch>();
    faces->areaRatio.assign(faceCount, 1.f);
    faces->angleDistortion.assign(faceCount, 0.f);
    faces->measured.assign(faceCount, 0);
    // How far from 1 a ratio is in log2, degenerate ratios furthest.
    const auto areaBadness = [](float ratio) {
        if (std::isnan(ratio) || (ratio <= 0.f) || std::isinf(ratio)) {
            return std::numeric_limits<float>::infinity();
        }

        return std::abs(std::log2(ratio));
    };
    const auto angleBadness = [](float angle) {
        return std::isnan(angle) ? std::numeric_limits<float>::infinity() : angle;
    };
    const bool hasArea = (data.triangleAreaRatio.size() == data.triangleCount());
    const bool hasAngle = (data.triangleAngleDistortion.size() == data.triangleCount());
    if (!hasArea || !hasAngle) {
        return faces;
    }
    for (std::size_t i = 0; i < data.triangleCount(); ++i) {
        const std::int32_t face = data.triangleFace[i];
        if ((face < 0) || (std::size_t(face) >= faceCount)) {
            continue;
        }
        const float area = data.triangleAreaRatio[i];
        const float angle = data.triangleAngleDistortion[i];
        if (!faces->measured[face]) {
            faces->measured[face] = 1;
            faces->areaRatio[face] = area;
            faces->angleDistortion[face] = angle;
            continue;
        }
        if (areaBadness(area) > areaBadness(faces->areaRatio[face])) {
            faces->areaRatio[face] = area;
        }
        if (angleBadness(angle) > angleBadness(faces->angleDistortion[face])) {
            faces->angleDistortion[face] = angle;
        }
    }

    return faces;
}

std::string
sceneUVChooseAttribute(const std::string& chosen,
                       const std::vector<std::string>& names)
{
    for (const char* preferred : { chosen.c_str(), "uv", "st" }) {
        if (*preferred && (std::find(names.begin(), names.end(), std::string(preferred)) != names.end())) {
            return preferred;
        }
    }

    return names.empty() ? std::string() : names.front();
}

std::string
sceneUVSourceAttribute(const std::string& chosen,
                       const std::vector<std::string>& names,
                       const std::vector<std::string>& otherNames)
{
    const auto offers = [&chosen](const std::vector<std::string>& list) {
        return std::find(list.begin(), list.end(), chosen) != list.end();
    };
    if (!chosen.empty() && offers(names)) {
        return chosen;
    }
    if (!chosen.empty() && offers(otherNames)) {
        return std::string();
    }

    return sceneUVChooseAttribute(chosen, names);
}

std::size_t
sceneUVMeshesHash(const std::vector<SceneUVMesh>& meshes)
{
    std::size_t seed = meshes.size();
    for (const SceneUVMesh& mesh : meshes) {
        hashString(&seed, mesh.path);
        hashString(&seed, mesh.primvar);
        for (const std::string& path : mesh.partPaths) {
            hashString(&seed, path);
        }
        hashBytes(&seed, mesh.facePart);
        const GeoUVViewData& data = mesh.data;
        hashBytes(&seed, data.segments);
        hashBytes(&seed, data.segmentFace);
        hashBytes(&seed, data.triangles);
        hashBytes(&seed, data.triangleFace);
        hashBytes(&seed, data.triangleAreaRatio);
        hashBytes(&seed, data.triangleAngleDistortion);
        hashBytes(&seed, data.udimSpans);
    }

    return seed;
}

SceneUVTextureFetch
sceneUVFetchTexture(const NodeWPtr& weakSource,
                    const NodeWPtr& weakViewer,
                    double frame,
                    const std::string& shownUri,
                    const SceneUVDisplayFunction& display,
                    const std::function<bool()>& aborted)
{
    SceneUVTextureFetch fetch;
    fetch.texture.frame = frame;
    const NodePtr sourceNode = weakSource.lock();
    const NodePtr viewerNode = weakViewer.lock();
    const EffectInstancePtr sourceEffect = sourceNode ? sourceNode->getEffectInstance() : EffectInstancePtr();
    const EffectInstancePtr viewerEffect = viewerNode ? viewerNode->getEffectInstance() : EffectInstancePtr();
    if (!sourceEffect || !viewerEffect || aborted()) {
        return fetch;
    }
    LiveTextureSource source;
    if (!SceneNodeAuthoring::getOwnLiveTextureSource(*sourceEffect, *viewerEffect, ImageLayerDesc::getRGBAComponents().getLayerID(), &source)) {
        fetch.done = true;

        return fetch;
    }
    // A frame without an image shows no texture, which is no failure to warn the viewer of.
    source.consumer.reset();
    source.consumerName.clear();
    const double wholeFrame = std::floor(frame);
    if ((wholeFrame < std::ceil(source.firstFrame)) || (wholeFrame > std::floor(source.lastFrame))) {
        // The image follows the frame past the project's range, where frame versions are not indexed.
        source.firstFrame = std::min(source.firstFrame, wholeFrame);
        source.lastFrame = std::max(source.lastFrame, wholeFrame);
        source.frameVersions.reset();
    }
    fetch.texture.sourceName = source.nodeName;
    fetch.texture.uri = source.getUri(frame);
    if (!shownUri.empty() && (fetch.texture.uri == shownUri)) {
        fetch.done = true;
        fetch.unchanged = true;

        return fetch;
    }
    LiveTextureStore& store = LiveTextureStore::instance();
    store.prepare(LiveTextureSourceList(1, source), frame, aborted);
    if (aborted()) {
        return fetch;
    }
    fetch.done = true;
    const LiveTextureBufferConstPtr buffer = store.find(fetch.texture.uri);
    if (!buffer || (buffer->getWidth() <= 0) || (buffer->getHeight() <= 0)) {
        return fetch;
    }
    const int width = buffer->getWidth();
    const int height = buffer->getHeight();
    auto pixels = std::make_shared<std::vector<float>>(std::size_t(width) * std::size_t(height) * 4);
    for (int y = 0; y < height; ++y) {
        std::memcpy(pixels->data() + std::size_t(y) * width * 4, buffer->getRow(y), std::size_t(width) * 4 * sizeof(float));
    }
    for (int y = 0; y < height; y += kDisplayChunkRows) {
        if (aborted()) {
            fetch.done = false;

            return fetch;
        }
        if (display) {
            display(pixels->data() + std::size_t(y) * width * 4, width, std::min(kDisplayChunkRows, height - y));
        }
    }
    fetch.texture.width = width;
    fetch.texture.height = height;
    fetch.texture.pixels = pixels;

    return fetch;
}

SceneUVView::SceneUVView() = default;

SceneUVView::~SceneUVView() = default;

void
SceneUVView::setSource(SceneUVSource source)
{
    if (source.geometryHash != _source.geometryHash) {
        _meshesDirty = true;
    }
    _source = std::move(source);
    std::vector<GeoUDIMSpan> spans;
    for (const SceneUVMesh& mesh : _source.meshes) {
        spans.insert(spans.end(), mesh.data.udimSpans.begin(), mesh.data.udimSpans.end());
    }
    _spans = geoMergeUDIMSpans(std::move(spans));
}

const SceneUVSource&
SceneUVView::getSource() const
{
    return _source;
}

void
SceneUVView::setPending(bool pending)
{
    _pending = pending;
}

void
SceneUVView::setCheckerTiles(std::vector<int> tiles)
{
    _checkerTiles = std::move(tiles);
}

const std::vector<int>&
SceneUVView::getCheckerTiles() const
{
    return _checkerTiles;
}

bool
SceneUVView::isCheckerPending() const
{
    return _checkerPending;
}

void
SceneUVView::setCheckerOpacity(double opacity)
{
    _checkerOpacity = std::clamp(opacity, 0., 1.);
}

double
SceneUVView::getCheckerOpacity() const
{
    return _checkerOpacity;
}

void
SceneUVView::setTexture(SceneUVTexture texture)
{
    texture.revision = _texture.revision + 1;
    _texture = std::move(texture);
}

const SceneUVTexture&
SceneUVView::getTexture() const
{
    return _texture;
}

void
SceneUVView::setTextureOpacity(double opacity)
{
    _textureOpacity = std::clamp(opacity, 0., 1.);
}

double
SceneUVView::getTextureOpacity() const
{
    return _textureOpacity;
}

bool
SceneUVView::isPending() const
{
    return _pending;
}

bool
SceneUVView::setSelection(const std::vector<std::string>& stagePaths,
                          const std::vector<std::string>& nativePaths)
{
    if ((stagePaths == _stageSelection) && (nativePaths == _nativeSelection)) {
        return false;
    }
    _stageSelection = stagePaths;
    _nativeSelection = nativePaths;
    _highlightDirty = true;

    return true;
}

void
SceneUVView::setStretchMode(SceneUVStretchEnum mode)
{
    if (mode != _stretchMode) {
        _stretchMode = mode;
        _stretchDirty = true;
    }
}

SceneUVStretchEnum
SceneUVView::getStretchMode() const
{
    return _stretchMode;
}

void
SceneUVView::setShowPoints(bool show)
{
    _showPoints = show;
}

bool
SceneUVView::getShowPoints() const
{
    return _showPoints;
}

double
SceneUVView::getCentreU() const
{
    return _centreU;
}

double
SceneUVView::getCentreV() const
{
    return _centreV;
}

double
SceneUVView::getPixelsPerUnit() const
{
    return _pixelsPerUnit;
}

void
SceneUVView::pan(double dx,
                 double dy)
{
    _centreU -= dx / _pixelsPerUnit;
    _centreV += dy / _pixelsPerUnit;
    _framed = true;
}

void
SceneUVView::zoomAt(double factor,
                    double x,
                    double y,
                    int width,
                    int height)
{
    const double offsetX = x - width * 0.5;
    const double offsetY = y - height * 0.5;
    const double u = _centreU + offsetX / _pixelsPerUnit;
    const double v = _centreV - offsetY / _pixelsPerUnit;
    _pixelsPerUnit = std::clamp(_pixelsPerUnit * factor, kMinPixelsPerUnit, kMaxPixelsPerUnit);
    _centreU = u - offsetX / _pixelsPerUnit;
    _centreV = v + offsetY / _pixelsPerUnit;
    _framed = true;
}

void
SceneUVView::frameTiles(int width,
                        int height)
{
    double umin = 0., vmin = 0., umax = 1., vmax = 1.;
    if (!_spans.empty()) {
        umin = vmin = 1e30;
        umax = vmax = -1e30;
        for (const GeoUDIMSpan& span : _spans) {
            umin = std::min(umin, double(span.uTile));
            vmin = std::min(vmin, double(span.vFirst));
            umax = std::max(umax, double(span.uTile) + 1.);
            vmax = std::max(vmax, double(span.vLast) + 1.);
        }
    }
    _centreU = (umin + umax) * 0.5;
    _centreV = (vmin + vmax) * 0.5;
    if ((width > 0) && (height > 0)) {
        _pixelsPerUnit = std::clamp(std::min(width / ((umax - umin) * kFrameMargin), height / ((vmax - vmin) * kFrameMargin)), kMinPixelsPerUnit, kMaxPixelsPerUnit);
    }
    _framed = true;
}

bool
SceneUVView::isFramed() const
{
    return _framed;
}

const std::vector<GeoUDIMSpan>&
SceneUVView::getOccupiedSpans() const
{
    return _spans;
}

std::size_t
SceneUVView::getSegmentCount() const
{
    std::size_t count = 0;
    for (const SceneUVMesh& mesh : _source.meshes) {
        count += mesh.data.segmentCount();
    }

    return count;
}

std::size_t
SceneUVView::getTriangleCount() const
{
    std::size_t count = 0;
    for (const SceneUVMesh& mesh : _source.meshes) {
        count += mesh.data.triangleCount();
    }

    return count;
}

void
SceneUVView::visibleRange(int width,
                          int height,
                          double range[4]) const
{
    const double halfU = width * 0.5 / _pixelsPerUnit;
    const double halfV = height * 0.5 / _pixelsPerUnit;
    range[0] = _centreU - halfU;
    range[1] = _centreV - halfV;
    range[2] = _centreU + halfU;
    range[3] = _centreV + halfV;
}

bool
SceneUVView::ensureProgram()
{
    if (_program) {
        return true;
    }
    if (_programFailed) {
        return false;
    }
    _program = linkProgram(kUVVertexShader, kUVFragmentShader);
    if (!_program) {
        // A driver that refuses the shaders once refuses them every frame.
        _programFailed = true;

        return false;
    }
    makeMeshVertexArray(&_wireVao, &_wireBuffer);
    makeMeshVertexArray(&_faceVao, &_faceBuffer);
    glGenBuffers(1, &_stretchBuffer);
    glBindVertexArray(_faceVao);
    glBindBuffer(GL_ARRAY_BUFFER, _stretchBuffer);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), nullptr);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    makeVertexArray(&_gridVao, &_gridBuffer);
    makeVertexArray(&_componentVao, &_componentBuffer);
    _componentDirty = true;
    glGenBuffers(1, &_highlightBuffer);
    glGenTextures(1, &_highlightTexture);
    _meshesDirty = true;

    return true;
}

void
SceneUVView::uploadMeshes()
{
    std::size_t segments = 0, triangles = 0;
    for (const SceneUVMesh& mesh : _source.meshes) {
        segments += mesh.data.segmentCount();
        triangles += mesh.data.triangleCount();
    }
    std::vector<MeshVertex> wire;
    wire.reserve(segments * 2);
    std::vector<MeshVertex> faces;
    faces.reserve(triangles * 3);
    _partOffsets.clear();
    _partCount = 0;
    for (const SceneUVMesh& mesh : _source.meshes) {
        const std::size_t offset = _partCount;
        const std::size_t parts = mesh.facePart.empty() ? 1 : std::max<std::size_t>(1, mesh.partPaths.size());
        _partOffsets.push_back(offset);
        _partCount += parts;
        const auto partOf = [&mesh, offset, parts](std::int32_t face) -> GLint {
            if (mesh.facePart.empty()) {
                return GLint(offset);
            }
            const std::int32_t part = ((face >= 0) && (std::size_t(face) < mesh.facePart.size())) ? mesh.facePart[face] : -1;

            return ((part >= 0) && (std::size_t(part) < parts)) ? GLint(offset + std::size_t(part)) : -1;
        };
        const GeoUVViewData& data = mesh.data;
        for (std::size_t i = 0; i < data.segmentCount(); ++i) {
            const GLint part = partOf(data.segmentFace[i]);
            const float* q = &data.segments[i * 4];
            wire.push_back(MeshVertex { q[0], q[1], part });
            wire.push_back(MeshVertex { q[2], q[3], part });
        }
        for (std::size_t i = 0; i < data.triangleCount(); ++i) {
            const GLint part = partOf(data.triangleFace[i]);
            const float* t = &data.triangles[i * 6];
            for (int k = 0; k < 3; ++k) {
                faces.push_back(MeshVertex { t[k * 2], t[k * 2 + 1], part });
            }
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, _wireBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(wire.size() * sizeof(MeshVertex)), wire.empty() ? nullptr : wire.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, _faceBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(faces.size() * sizeof(MeshVertex)), faces.empty() ? nullptr : faces.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    _wireVertices = GLsizei(wire.size());
    _faceVertices = GLsizei(faces.size());
    _meshesDirty = false;
    _stretchDirty = true;
    _highlightDirty = true;
} // SceneUVView::uploadMeshes

void
SceneUVView::uploadStretch()
{
    std::vector<GLfloat> stretch;
    if (_stretchMode != eSceneUVStretchOff) {
        stretch.reserve(std::size_t(_faceVertices) * 3);
        for (const SceneUVMesh& mesh : _source.meshes) {
            const GeoUVViewData& data = mesh.data;
            for (std::size_t i = 0; i < data.triangleCount(); ++i) {
                GeoStretchColor c;
                c.r = c.g = c.b = 0.5f;
                if (_stretchMode == eSceneUVStretchArea) {
                    if (i < data.triangleAreaRatio.size()) {
                        c = geoStretchAreaColor(data.triangleAreaRatio[i]);
                    }
                } else if (i < data.triangleAngleDistortion.size()) {
                    c = geoStretchAngleColor(data.triangleAngleDistortion[i]);
                }
                for (int k = 0; k < 3; ++k) {
                    stretch.insert(stretch.end(), { c.r, c.g, c.b });
                }
            }
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, _stretchBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(stretch.size() * sizeof(GLfloat)), stretch.empty() ? nullptr : stretch.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    _stretchDirty = false;
}

void
SceneUVView::uploadHighlight()
{
    // A buffer texture needs storage even when no part is drawn.
    std::vector<std::uint8_t> flags(std::max<std::size_t>(1, _partCount), 0);
    const auto selected = [](const std::string& path,
                             const std::vector<std::string>& selection) {
        for (const std::string& entry : selection) {
            if (underPath(path, entry)) {
                return true;
            }
        }

        return false;
    };
    for (std::size_t m = 0; (m < _source.meshes.size()) && (m < _partOffsets.size()); ++m) {
        const SceneUVMesh& mesh = _source.meshes[m];
        const std::vector<std::string>& selection = mesh.nativeConvert ? _nativeSelection : _stageSelection;
        if (selection.empty()) {
            continue;
        }
        std::uint8_t* meshFlags = &flags[_partOffsets[m]];
        if (mesh.facePart.empty()) {
            bool on = selected(mesh.path, selection);
            for (std::size_t i = 0; !on && (i < mesh.partPaths.size()); ++i) {
                on = selected(mesh.partPaths[i], selection);
            }
            meshFlags[0] = on ? 255 : 0;
            continue;
        }
        const std::size_t parts = std::max<std::size_t>(1, mesh.partPaths.size());
        for (std::size_t part = 0; part < parts; ++part) {
            meshFlags[part] = selected(mesh.partPaths.empty() ? mesh.path : mesh.partPaths[part], selection) ? 255 : 0;
        }
    }
    glBindBuffer(GL_TEXTURE_BUFFER, _highlightBuffer);
    glBufferData(GL_TEXTURE_BUFFER, GLsizeiptr(flags.size()), flags.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
    _highlightDirty = false;
}

void
SceneUVView::setTransform(int width,
                          int height)
{
    const double sx = 2. * _pixelsPerUnit / std::max(width, 1);
    const double sy = 2. * _pixelsPerUnit / std::max(height, 1);
    glUniform4f(glGetUniformLocation(_program, "transform"), GLfloat(sx), GLfloat(sy), GLfloat(-_centreU * sx), GLfloat(-_centreV * sy));
}

void
SceneUVView::draw(int width,
                  int height,
                  const float background[3])
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(background[0], background[1], background[2], 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    if ((width <= 0) || (height <= 0) || !ensureProgram()) {
        return;
    }
    if (_meshesDirty) {
        uploadMeshes();
    }
    if (_stretchDirty) {
        uploadStretch();
    }
    if (_highlightDirty) {
        uploadHighlight();
    }
    GLint activeUnit = GL_TEXTURE0;
    GLint boundBufferTexture = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
    glActiveTexture(GL_TEXTURE0 + kHighlightUnit);
    glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &boundBufferTexture);
    glBindTexture(GL_TEXTURE_BUFFER, _highlightTexture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R8, _highlightBuffer);
    glActiveTexture(GLenum(activeUnit));
    glUseProgram(_program);
    glUniform1i(glGetUniformLocation(_program, "highlight"), kHighlightUnit);
    glUniform1i(glGetUniformLocation(_program, "partTags"), 0);
    setTransform(width, height);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glLineWidth(1.f);
    drawChecker(width, height);
    drawGrid(width, height);
    drawTexture(width, height);
    drawFaces();
    drawWireframe();
    drawPoints();
    drawComponentHighlight();
    glDisable(GL_BLEND);
    glBindVertexArray(0);
    glUseProgram(0);
    glActiveTexture(GL_TEXTURE0 + kHighlightUnit);
    glBindTexture(GL_TEXTURE_BUFFER, GLuint(boundBufferTexture));
    glActiveTexture(GLenum(activeUnit));
}

void
SceneUVView::drawGrid(int width,
                      int height)
{
    double range[4];
    visibleRange(width, height, range);
    const double u0 = std::floor(range[0]), u1 = std::ceil(range[2]);
    const double v0 = std::floor(range[1]), v1 = std::ceil(range[3]);
    std::vector<GLfloat> lines;
    if (((u1 - u0) <= kMaxGridLines) && ((v1 - v0) <= kMaxGridLines)) {
        for (double u = u0; u <= u1; u += 1.) {
            pushLine(&lines, u, v0, u, v1);
        }
        for (double v = v0; v <= v1; v += 1.) {
            pushLine(&lines, u0, v, u1, v);
        }
    }
    const GLsizei minorVertices = GLsizei(lines.size() / kVertexFloats);
    // Each run's outline, and the borders between its tiles where they are few enough on screen to
    // tell apart; work follows what is in view, not how many tiles are occupied.
    const bool tileBorders = (v1 - v0) <= kMaxGridLines;
    for (const GeoUDIMSpan& span : _spans) {
        const double u = span.uTile;
        const double first = span.vFirst;
        const double last = double(span.vLast) + 1.;
        if ((u + 1. < range[0]) || (u > range[2]) || (last < range[1]) || (first > range[3])) {
            continue;
        }
        const double bottom = std::max(first, v0);
        const double top = std::min(last, v1);
        pushLine(&lines, u, bottom, u, top);
        pushLine(&lines, u + 1., bottom, u + 1., top);
        if (first >= v0) {
            pushLine(&lines, u, first, u + 1., first);
        }
        if (last <= v1) {
            pushLine(&lines, u, last, u + 1., last);
        }
        if (tileBorders) {
            for (double v = bottom + 1.; v < top; v += 1.) {
                pushLine(&lines, u, v, u + 1., v);
            }
        }
    }
    const GLsizei occupiedVertices = GLsizei(lines.size() / kVertexFloats) - minorVertices;
    pushLine(&lines, 0., 0., 1., 0.);
    pushLine(&lines, 1., 0., 1., 1.);
    pushLine(&lines, 1., 1., 0., 1.);
    pushLine(&lines, 0., 1., 0., 0.);
    glBindBuffer(GL_ARRAY_BUFFER, _gridBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(lines.size() * sizeof(GLfloat)), lines.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(_gridVao);
    const GLint colour = glGetUniformLocation(_program, "colour");
    const GLint tagColour = glGetUniformLocation(_program, "tagColour");
    glUniform4f(colour, 0.32f, 0.32f, 0.32f, 1.f);
    glUniform4f(tagColour, 0.32f, 0.32f, 0.32f, 1.f);
    if (minorVertices > 0) {
        glDrawArrays(GL_LINES, 0, minorVertices);
    }
    glUniform4f(colour, 0.5f, 0.5f, 0.55f, 1.f);
    glUniform4f(tagColour, 0.5f, 0.5f, 0.55f, 1.f);
    if (occupiedVertices > 0) {
        glDrawArrays(GL_LINES, minorVertices, occupiedVertices);
    }
    glUniform4f(colour, 0.8f, 0.8f, 0.85f, 1.f);
    glUniform4f(tagColour, 0.8f, 0.8f, 0.85f, 1.f);
    glDrawArrays(GL_LINES, minorVertices + occupiedVertices, 8);
} // SceneUVView::drawGrid

bool
SceneUVView::ensureTextureProgram()
{
    if (_textureProgram) {
        return true;
    }
    if (_textureProgramFailed) {
        return false;
    }
    _textureProgram = linkProgram(kTextureVertexShader, kTextureFragmentShader);
    if (!_textureProgram) {
        // A driver that refuses the shaders once refuses them every frame.
        _textureProgramFailed = true;

        return false;
    }
    glGenVertexArrays(1, &_textureVao);

    return true;
}

void
SceneUVView::uploadTexture()
{
    GLint boundTexture = 0;
    GLint unpackBuffer = 0;
    GLint alignment = 4;
    GLint rowLength = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
    if (!_textureId) {
        glGenTextures(1, &_textureId);
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glBindTexture(GL_TEXTURE_2D, _textureId);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, _texture.width, _texture.height, 0, GL_RGBA, GL_FLOAT, _texture.pixels->data());
    glBindTexture(GL_TEXTURE_2D, GLuint(boundTexture));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(unpackBuffer));
    _textureUploaded = _texture.revision;
}

void
SceneUVView::drawTexture(int width,
                         int height)
{
    if (!_texture.pixels || (_textureOpacity <= 0.) || !ensureTextureProgram()) {
        if (!_texture.pixels && _textureId) {
            glDeleteTextures(1, &_textureId);
            _textureId = 0;
        }

        return;
    }
    if (!_textureId || (_textureUploaded != _texture.revision)) {
        uploadTexture();
    }
    GLint boundTexture = 0;
    GLint activeUnit = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
    const double sx = 2. * _pixelsPerUnit / std::max(width, 1);
    const double sy = 2. * _pixelsPerUnit / std::max(height, 1);
    glUseProgram(_textureProgram);
    glUniform4f(glGetUniformLocation(_textureProgram, "transform"), GLfloat(sx), GLfloat(sy), GLfloat(-_centreU * sx), GLfloat(-_centreV * sy));
    glUniform1i(glGetUniformLocation(_textureProgram, "image"), 0);
    glUniform1f(glGetUniformLocation(_textureProgram, "opacity"), GLfloat(_textureOpacity));
    glBindTexture(GL_TEXTURE_2D, _textureId);
    glBindVertexArray(_textureVao);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, GLuint(boundTexture));
    glActiveTexture(GLenum(activeUnit));
    glUseProgram(_program);
}

void
SceneUVView::drawChecker(int width,
                         int height)
{
    _checkerPending = false;
    double range[4];
    visibleRange(width, height, range);
    const auto onScreen = [&range](int tile) {
        const int u = (tile - 1001) % 10;
        const int v = (tile - 1001) / 10;

        return (u + 1 > range[0]) && (u < range[2]) && (v + 1 > range[1]) && (v < range[3]);
    };
    const bool drawn = !_checkerTiles.empty() && ensureTextureProgram();
    for (std::size_t i = 0; i < _checkerTextures.size();) {
        const CheckerTexture& texture = _checkerTextures[i];
        if (drawn && onScreen(texture.tile) && std::binary_search(_checkerTiles.begin(), _checkerTiles.end(), texture.tile)) {
            ++i;
        } else {
            glDeleteTextures(1, &texture.id);
            _checkerTextures.erase(_checkerTextures.begin() + std::ptrdiff_t(i));
        }
    }
    // Hidden tiles keep their textures, so that raising the opacity again shows them at once.
    if (!drawn || (_checkerOpacity <= 0.)) {
        return;
    }
    // Twice the tile's size on screen leaves the mipmaps something to filter, also on a high
    // density screen.
    int size = 64;
    while ((size < kSceneUVCheckerSize) && (size < 2. * _pixelsPerUnit)) {
        size *= 2;
    }
    GLint boundTexture = 0;
    GLint activeUnit = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
    {
        GLint unpackBuffer = 0;
        GLint alignment = 4;
        GLint rowLength = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        // Drawing a tile's image takes long enough that a paint draws a few at most; the rest
        // come in the paints that follow, the tile keeping its old texture meanwhile.
        const qint64 budgetMs = 12;
        QElapsedTimer timer;
        timer.start();
        bool first = true;
        for (int tile : _checkerTiles) {
            if (!onScreen(tile)) {
                continue;
            }
            auto found = std::find_if(_checkerTextures.begin(), _checkerTextures.end(), [tile](const CheckerTexture& texture) {
                return texture.tile == tile;
            });
            if ((found != _checkerTextures.end()) && (found->size == size)) {
                continue;
            }
            if (!first && timer.hasExpired(budgetMs)) {
                _checkerPending = true;
                break;
            }
            first = false;
            // The image's top row is v = 1, the texture's first row t = 0.
            const QImage rgba = sceneUVCheckerImage(tile, size).convertToFormat(QImage::Format_RGBA8888).mirrored();
            GLuint id = (found != _checkerTextures.end()) ? found->id : 0;
            if (!id) {
                glGenTextures(1, &id);
            }
            glBindTexture(GL_TEXTURE_2D, id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
            glGenerateMipmap(GL_TEXTURE_2D);
            if (found != _checkerTextures.end()) {
                found->size = size;
            } else {
                _checkerTextures.push_back(CheckerTexture { tile, size, id });
            }
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(unpackBuffer));
    }
    const double sx = 2. * _pixelsPerUnit / std::max(width, 1);
    const double sy = 2. * _pixelsPerUnit / std::max(height, 1);
    glUseProgram(_textureProgram);
    glUniform1i(glGetUniformLocation(_textureProgram, "image"), 0);
    glUniform1f(glGetUniformLocation(_textureProgram, "opacity"), GLfloat(_checkerOpacity));
    glBindVertexArray(_textureVao);
    // The shader premultiplies by the opacity.
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    for (const CheckerTexture& texture : _checkerTextures) {
        const int u = (texture.tile - 1001) % 10;
        const int v = (texture.tile - 1001) / 10;
        glUniform4f(glGetUniformLocation(_textureProgram, "transform"), GLfloat(sx), GLfloat(sy), GLfloat((u - _centreU) * sx), GLfloat((v - _centreV) * sy));
        glBindTexture(GL_TEXTURE_2D, texture.id);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, GLuint(boundTexture));
    glActiveTexture(GLenum(activeUnit));
    glUseProgram(_program);
} // SceneUVView::drawChecker

void
SceneUVView::drawFaces()
{
    if (_faceVertices <= 0) {
        return;
    }
    glUniform4f(glGetUniformLocation(_program, "colour"), 0.6f, 0.65f, 0.75f, 0.08f);
    glUniform4f(glGetUniformLocation(_program, "tagColour"), 1.f, 0.6f, 0.2f, 0.2f);
    glUniform1f(glGetUniformLocation(_program, "stretchMix"), (_stretchMode != eSceneUVStretchOff) ? 1.f : 0.f);
    glUniform1i(glGetUniformLocation(_program, "partTags"), 1);
    glBindVertexArray(_faceVao);
    if (_stretchMode != eSceneUVStretchOff) {
        glEnableVertexAttribArray(2);
    } else {
        glDisableVertexAttribArray(2);
    }
    glDrawArrays(GL_TRIANGLES, 0, _faceVertices);
    glUniform1f(glGetUniformLocation(_program, "stretchMix"), 0.f);
}

void
SceneUVView::drawWireframe()
{
    if (_wireVertices <= 0) {
        return;
    }
    glUniform4f(glGetUniformLocation(_program, "colour"), 0.78f, 0.8f, 0.85f, 1.f);
    glUniform4f(glGetUniformLocation(_program, "tagColour"), 1.f, 0.62f, 0.22f, 1.f);
    glUniform1i(glGetUniformLocation(_program, "partTags"), 1);
    glBindVertexArray(_wireVao);
    glDrawArrays(GL_LINES, 0, _wireVertices);
}

void
SceneUVView::drawPoints()
{
    if (!_showPoints || (_wireVertices <= 0)) {
        return;
    }
    glPointSize(kPointPixels);
    glUniform4f(glGetUniformLocation(_program, "colour"), 0.45f, 0.85f, 1.f, 1.f);
    glUniform4f(glGetUniformLocation(_program, "tagColour"), 1.f, 0.85f, 0.4f, 1.f);
    glUniform1i(glGetUniformLocation(_program, "partTags"), 1);
    glBindVertexArray(_wireVao);
    glDrawArrays(GL_POINTS, 0, _wireVertices);
    glPointSize(1.f);
}

void
SceneUVView::setComponentHighlight(SceneUVComponentHighlight highlight)
{
    _component = std::move(highlight);
    _componentDirty = true;
}

const SceneUVComponentHighlight&
SceneUVView::getComponentHighlight() const
{
    return _component;
}

void
SceneUVView::drawComponentHighlight()
{
    if (_componentDirty) {
        std::vector<GLfloat> vertices;
        vertices.reserve((_component.triangles.size() + _component.segments.size() + _component.points.size()) / 2 * kVertexFloats);
        const auto pushPairs = [&vertices](const std::vector<float>& pairs) {
            for (std::size_t i = 0; (i + 1) < pairs.size(); i += 2) {
                vertices.insert(vertices.end(), { pairs[i], pairs[i + 1], 1.f });
            }
        };
        pushPairs(_component.triangles);
        _componentTriangleVertices = GLsizei(vertices.size() / kVertexFloats);
        pushPairs(_component.segments);
        _componentSegmentVertices = GLsizei(vertices.size() / kVertexFloats) - _componentTriangleVertices;
        pushPairs(_component.points);
        _componentPointVertices = GLsizei(vertices.size() / kVertexFloats) - _componentTriangleVertices - _componentSegmentVertices;
        glBindBuffer(GL_ARRAY_BUFFER, _componentBuffer);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertices.size() * sizeof(GLfloat)), vertices.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        _componentDirty = false;
    }
    if ((_componentTriangleVertices + _componentSegmentVertices + _componentPointVertices) <= 0) {
        return;
    }
    const GLint colour = glGetUniformLocation(_program, "colour");
    const GLint tagColour = glGetUniformLocation(_program, "tagColour");
    glUniform1i(glGetUniformLocation(_program, "partTags"), 0);
    glBindVertexArray(_componentVao);
    if (_componentTriangleVertices > 0) {
        glUniform4f(colour, 1.f, 0.75f, 0.1f, 0.35f);
        glUniform4f(tagColour, 1.f, 0.75f, 0.1f, 0.35f);
        glDrawArrays(GL_TRIANGLES, 0, _componentTriangleVertices);
    }
    if (_componentSegmentVertices > 0) {
        glUniform4f(colour, 1.f, 0.85f, 0.2f, 1.f);
        glUniform4f(tagColour, 1.f, 0.85f, 0.2f, 1.f);
        glDrawArrays(GL_LINES, _componentTriangleVertices, _componentSegmentVertices);
    }
    if (_componentPointVertices > 0) {
        glPointSize(kPointPixels * 1.75f);
        glUniform4f(colour, 1.f, 0.9f, 0.3f, 1.f);
        glUniform4f(tagColour, 1.f, 0.9f, 0.3f, 1.f);
        glDrawArrays(GL_POINTS, _componentTriangleVertices + _componentSegmentVertices, _componentPointVertices);
        glPointSize(1.f);
    }
}

void
SceneUVView::paintOverlay(QPainter& painter,
                          int width,
                          int height) const
{
    const auto toX = [this, width](double u) {
        return width * 0.5 + (u - _centreU) * _pixelsPerUnit;
    };
    const auto toY = [this, height](double v) {
        return height * 0.5 - (v - _centreV) * _pixelsPerUnit;
    };
    if (_pixelsPerUnit >= kMinLabelledTilePixels) {
        painter.setPen(QColor(200, 200, 205));
        const int ascent = painter.fontMetrics().ascent();
        double range[4];
        visibleRange(width, height, range);
        for (const GeoUDIMSpan& span : _spans) {
            const double x = toX(span.uTile);
            if ((x + _pixelsPerUnit < 0.) || (x > width)) {
                continue;
            }
            const double first = std::max(double(span.vFirst), std::floor(range[1]));
            const double last = std::min(double(span.vLast), std::ceil(range[3]));
            for (double v = first; v <= last; v += 1.) {
                const double y = toY(v + 1.);
                if ((y + _pixelsPerUnit < 0.) || (y > height)) {
                    continue;
                }
                painter.drawText(QPointF(x + 4., y + 4. + ascent), QString::number(geoUDIMTileNumber(span.uTile, int(v))));
            }
        }
    }
    if (_pending || (getTriangleCount() > 0)) {
        return;
    }
    QString note;
    if (!_source.geometryShown) {
        note = QCoreApplication::translate("SceneUVView", "No UVs: no geometry is shown yet.");
    } else if (_source.meshes.empty() && _source.attributes.empty()) {
        note = QCoreApplication::translate("SceneUVView", "No UVs: the geometry shown has no uv attribute or texcoord primvar.");
    } else {
        note = QCoreApplication::translate("SceneUVView", "No UVs: no face has valid values in %1.").arg(QString::fromStdString(_source.attribute));
    }
    QRect box = painter.fontMetrics().boundingRect(note).adjusted(-10, -6, 10, 6);
    box.moveCenter(QPoint(width / 2, height / 2));
    painter.fillRect(box, QColor(40, 40, 40));
    painter.setPen(QColor(200, 200, 200));
    painter.drawText(box, Qt::AlignCenter, note);
} // SceneUVView::paintOverlay

void
SceneUVView::releaseGL(bool current)
{
    if (current) {
        if (_program) {
            glDeleteProgram(_program);
        }
        if (_textureProgram) {
            glDeleteProgram(_textureProgram);
        }
        if (_textureId) {
            glDeleteTextures(1, &_textureId);
        }
        if (_textureVao) {
            glDeleteVertexArrays(1, &_textureVao);
        }
        if (_highlightTexture) {
            glDeleteTextures(1, &_highlightTexture);
        }
        for (const CheckerTexture& texture : _checkerTextures) {
            glDeleteTextures(1, &texture.id);
        }
        const GLuint arrays[] = { _wireVao, _faceVao, _gridVao, _componentVao };
        const GLuint buffers[] = { _wireBuffer, _faceBuffer, _gridBuffer, _stretchBuffer, _highlightBuffer, _componentBuffer };
        for (GLuint vao : arrays) {
            if (vao) {
                glDeleteVertexArrays(1, &vao);
            }
        }
        for (GLuint buffer : buffers) {
            if (buffer) {
                glDeleteBuffers(1, &buffer);
            }
        }
    }
    _program = 0;
    _programFailed = false;
    _textureProgram = 0;
    _textureProgramFailed = false;
    _textureId = 0;
    _textureVao = 0;
    _textureUploaded = 0;
    _checkerTextures.clear();
    _checkerPending = false;
    _wireVao = _faceVao = _gridVao = _componentVao = 0;
    _wireBuffer = _faceBuffer = _gridBuffer = _stretchBuffer = _highlightBuffer = _componentBuffer = 0;
    _componentDirty = true;
    _componentTriangleVertices = _componentSegmentVertices = _componentPointVertices = 0;
    _highlightTexture = 0;
    _wireVertices = _faceVertices = 0;
    _meshesDirty = true;
}

NATRON_NAMESPACE_EXIT
