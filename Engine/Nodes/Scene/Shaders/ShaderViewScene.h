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

#ifndef Engine_Nodes_Scene_Shaders_ShaderViewScene_h
#define Engine_Nodes_Scene_Shaders_ShaderViewScene_h

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <string>
#include <vector>

#include <QStringList>

NATRON_NAMESPACE_ENTER

namespace ShaderView {
// The prim the scene is authored under, and the names of its children.
extern const char* const kRootPath;
extern const char* const kShapeName;
extern const char* const kCameraName;
extern const char* const kLightsName;
extern const char* const kDomeName;
extern const char* const kKeyName;
extern const char* const kCoreName;
extern const char* const kBaseName;
extern const char* const kBarsName;
extern const char* const kGroundName;
extern const char* const kNeutralMaterialName;
// The primvars the shape authors besides its normals, all vertex-interpolated.
extern const char* const kStPrimvar;
extern const char* const kTangentsPrimvar;
// The default lights: a dome of uniform radiance kDomeIntensity and a normalized distant key light
// whose intensity is the illuminance it gives a surface facing it.
extern const float kDomeIntensity;
extern const float kKeyIntensity;
extern const float kKeyAngle;
// The dome's intensity when it shows the environment image.
extern const float kEnvironmentIntensity;
// The vertical (and, the image being square, horizontal) field of view of the perspective camera.
extern const double kFieldOfView;
// The shader ball's sphere radius and the height of its centre above the ground, in scene units at Size 1.
extern const double kShaderBallRadius;
extern const double kShaderBallCenter;
// The bundled shader ball's prim, holding the meshes named below, Y up, its base on y = 0.
extern const char* const kShaderBallPrim;
extern const char* const kShaderBallSurfaceName;
extern const char* const kShaderBallCoreName;
extern const char* const kShaderBallBaseName;
extern const char* const kShaderBallBarsName;

enum ShapeEnum {
    // A 0-1 UV square facing an orthographic camera that frames it exactly.
    eShapeTile = 0,
    eShapeSphere,
    /**
     * The bundled Standard Shader Ball's test surface. Lit, it also gets the ball's grey core, base
     * and subsurface bars, and stands on a ground disc with a two-tone grid.
     **/
    eShapeShaderBall,
};

struct SceneSettings {
    ShapeEnum shape = eShapeTile;
    // Scales the shape and the camera together: the image looks the same at any size.
    double size = 1.;
    // The UDIM tile the shape's st lies in, 1001 + u + 10 * v for st in [u, u + 1] x [v, v + 1].
    int udimTile = 1001;
    /**
     * For the Tile, when not empty, in place of udimTile: one square per tile, each over its own
     * st square, laid out as udimGrid() places them, the camera framing the whole grid. A tile of
     * the grid not listed has no square.
     **/
    std::vector<int> udimTiles;
    // Lights for BSDFs and surfaces; patterns are viewed unlit.
    bool lit = false;
    // The latlong image the dome shows when lit; empty for the neutral dome and the key light.
    std::string environmentPath;
    // The lights' turn about the up axis, then their tilt about the camera's horizontal axis, in degrees.
    double lightRotation = 0.;
    double lightTilt = 0.;
    // The tile's quads along each side, enough to displace.
    int tileSubdivisions = 64;
};

struct Scene {
    PXR_NS::SdfPath root;
    PXR_NS::SdfPath camera;
    // The prims a material is bound to.
    PXR_NS::SdfPathVector bindingPaths;
    // The lights authored, none when unlit.
    PXR_NS::SdfPathVector lights;
    // The lit shader ball's core, base, bars, ground and the fixed material they are bound to; not in bindingPaths.
    PXR_NS::SdfPathVector neutralPaths;
    // What udimTile adds to the shape's st; zero for a grid of udimTiles, whose st are the tiles' own.
    PXR_NS::GfVec2f stOffset;
    // The camera's frustum for an image of the shape's aspect: square, or a grid's columns by rows.
    PXR_NS::GfFrustum frustum;
};

// The columns and rows of tiles a UDIM grid spans from 1001 at its bottom left.
struct UdimGrid {
    int columns = 1;
    int rows = 1;
};

/**
 * @brief The grid holding tiles, each at column (tile - 1001) % 10 and row (tile - 1001) / 10:
 * columns and rows up to the farthest tile, 1 x 1 for none. Tiles below 1001 are ignored.
 **/
UdimGrid udimGrid(const std::vector<int>& tiles);

/**
 * @brief The offset the UDIM tile udimTile puts st at: (u, v) for udimTile = 1001 + u + 10 * v with
 * u in 0-9. Returns false when udimTile is below 1001.
 **/
bool udimOffset(int udimTile, PXR_NS::GfVec2f* offset);

/**
 * @brief <directory of the running executable>/../Resources/shaderball/standard_shader_ball.usdc,
 * where the build tree and the bundle both put it, or an empty string when no file is there.
 **/
std::string shaderBallPath();

/**
 * @brief Authors the scene that views a material on settings.shape at the edit target of stage, Y up:
 * the shape under kRootPath with normals, tangents and an st primvar in 0-1 offset to
 * settings.udimTile, a camera framing it for a square image, and the lights when settings.lit. The
 * Tile's and Sphere's st are vertex-interpolated and laid out without overlap; a Tile with
 * settings.udimTiles is a grid of squares instead, framed whole. The Shader Ball references the
 * bundled ball's test surface, with faceVarying st; lit, it also references the ball's core, base
 * and bars and gets a ground, whose st stay in 0-1. The camera frames the whole ball, lit or not.
 * Returns false, adding to warnings why, when the settings are out of range, the bundled ball
 * cannot be read, or USD cannot author the scene; out holds as much of it as was built.
 **/
bool authorScene(const SceneSettings& settings,
                 const PXR_NS::UsdStageRefPtr& stage,
                 Scene* out,
                 QStringList* warnings);

/**
 * @brief authorScene() into layer, which it also marks Y up.
 **/
bool authorScene(const SceneSettings& settings,
                 const PXR_NS::SdfLayerRefPtr& layer,
                 Scene* out,
                 QStringList* warnings);
} // namespace ShaderView

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderViewScene_h
