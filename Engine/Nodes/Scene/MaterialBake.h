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

#ifndef Engine_Nodes_Scene_MaterialBake_h
#define Engine_Nodes_Scene_MaterialBake_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Freezes the look of the materials bound to meshes into UDIM texture files: each texel a
 * mesh's UV layout covers takes the value its material gives the point of the mesh it maps to.
 *
 * What evaluates a material is a Backend, so that other evaluators (a renderer's, MaterialX's)
 * can bake the same files. Files hold one material input each, its purpose, named as
 * UsdPreviewSurface names its inputs.
 *
 * Every image is size * size RGBA floats, row-major and bottom-up; a colour purpose holds its
 * colour with alpha 1, a scalar one its value in R, G and B with alpha 1.
 *
 * Some purposes are computed from the meshes rather than read from their materials, and bake only
 * when TilesArgs::purposes names them: ambientOcclusion, the share of cosine-weighted rays from a
 * texel's point that leave within TilesArgs::occlusionDistance unblocked, and normal, the material's
 * normal input as the renderer shades it, written in TilesArgs::normalSpace. A tangent-space map
 * (purpose normal) is in the MikkTSpace frame and encoded n * 0.5 + 0.5; an object- or world-space
 * one (purposes objectNormal and worldNormal) holds the signed unit normal.
 **/
namespace MaterialBake {
#define kMaterialBakePurposeDiffuseColor "diffuseColor"
#define kMaterialBakePurposeAmbientOcclusion "ambientOcclusion"
#define kMaterialBakePurposeNormal "normal"
#define kMaterialBakePurposeObjectNormal "objectNormal"
#define kMaterialBakePurposeWorldNormal "worldNormal"

// The purposes a backend may bake beyond diffuseColor, in the order their files are written.
const std::vector<std::string>& optionalPurposes() WARN_UNUSED_RETURN;

// The purposes computed from the meshes: ambientOcclusion and normal.
const std::vector<std::string>& computedPurposes() WARN_UNUSED_RETURN;

enum OcclusionScopeEnum {
    // Every drawn mesh of the stage blocks rays.
    eOcclusionScopeScene = 0,
    // Only the mesh being baked blocks its own rays.
    eOcclusionScopeSelf
};

enum NormalSpaceEnum {
    eNormalSpaceTangent = 0,
    eNormalSpaceObject,
    eNormalSpaceWorld
};

struct MeshArgs {
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::SdfPath mesh;
    // The texture coordinate primvar that lays out the tiles, with or without "primvars:".
    PXR_NS::TfToken stName = PXR_NS::TfToken("st");
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    int udimTile = 1001;
    int size = 0;
    // Checked between meshes and between stages of the evaluation; true stops the bake.
    std::function<bool()> cancelled;
};

class Backend {
public:
    virtual ~Backend() { }

    // Inserts into *purposes the optionalPurposes() the material bound to mesh gives a value of its
    // own, and normal when it gives its normal input one.
    virtual void addPurposes(const PXR_NS::UsdStageRefPtr& stage,
                             const PXR_NS::SdfPath& mesh,
                             PXR_NS::UsdTimeCode time,
                             std::set<std::string>* purposes) const
        = 0;

    /**
     * @brief Evaluates the material bound to args.mesh at each texel of the tile the mesh's UV
     * layout covers, for each of purposes into the image (*planes)[i] of purposes[i], which hold
     * args.size * args.size texels already, and sets (*covered)[t] to 1 for each texel t it writes;
     * texels not covered are left as they are. normal gives the normal input's vector as it is
     * before the shading frame applies it, (0, 0, 1) by default. Inputs it stands a fallback in for are named in
     * *warnings. False with *error set when the mesh cannot be baked, and with *error empty once
     * args.cancelled returns true.
     **/
    virtual bool bakeMesh(const MeshArgs& args,
                          const std::vector<std::string>& purposes,
                          std::vector<std::vector<float>>* planes,
                          std::vector<std::uint8_t>* covered,
                          std::vector<std::string>* warnings,
                          std::string* error)
        = 0;
};

/**
 * @brief The backend that evaluates UsdPreviewSurface on the CPU: constant inputs; UsdUVTexture
 * reading image files (UDIM ones included) or natron:// live textures, which must be in
 * LiveTextureStore already, through a UsdPrimvarReader_float2 and optionally a UsdTransform2d;
 * and a USDProject3D projection as the surface, which gives diffuseColor its projected colour.
 **/
std::unique_ptr<Backend> createPreviewSurfaceBackend() WARN_UNUSED_RETURN;

struct TilesArgs {
    PXR_NS::UsdStageRefPtr stage;
    std::vector<PXR_NS::SdfPath> meshes;
    PXR_NS::TfToken stName = PXR_NS::TfToken("st");
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    int size = 0;
    // An absolute path holding the <UDIM> token; see purposePath().
    std::string pathPattern;
    // When not empty, each of meshes bakes its own files at its entry here, which holds <UDIM>,
    // instead of every mesh sharing pathPattern's; see groupPathPatterns().
    std::map<PXR_NS::SdfPath, std::string> meshPatterns;
    // Names from kMaterialBakePurposeDiffuseColor, optionalPurposes() and computedPurposes(); empty
    // bakes every one but the computed ones.
    std::set<std::string> purposes;
    // How many texels beyond the meshes' UV islands take the value of the nearest covered texel.
    int padding = 0;
    // Rays per texel of ambientOcclusion, and how far, in scene units, a ray can be blocked.
    int occlusionSamples = 64;
    double occlusionDistance = 10.;
    OcclusionScopeEnum occlusionScope = eOcclusionScopeScene;
    // Which of normal, objectNormal and worldNormal choosing normal bakes.
    NormalSpaceEnum normalSpace = eNormalSpaceTangent;
    // Divides the diffuseColor tiles' rgb by their alpha where it is above zero, for files read
    // together with that alpha as opacity; texels of alpha zero stay as they are.
    bool unpremultiplyDiffuse = false;
    std::function<bool()> cancelled;
};

struct BakedFile {
    std::string purpose;
    int udimTile = 0;
    std::string path;
};

/**
 * @brief Bakes every purpose backend gives any of args.meshes, and diffuseColor, that
 * args.purposes holds (all of them when it is empty), and the computed purposes it names, into one half-float OpenEXR file per UDIM tile
 * the meshes cover, at the path purposePath() gives. Meshes sharing a pattern (all of them, when
 * args.meshPatterns is empty) share its files, and where their UV layouts overlap the later mesh
 * wins; a mesh missing from a non-empty args.meshPatterns is an error. Ambient occlusion traces
 * the whole stage whatever the grouping. Each tile then grows its covered texels args.padding rings outwards, a ring's texel
 * copying a neighbour of the ring within, edge neighbours before corner ones; texels further out
 * stay zero. A name in args.purposes that is no purpose, or a choice that leaves nothing to bake,
 * is an error before any file is written, as are occlusion samples or distance of zero or less when
 * ambientOcclusion is chosen. A mesh whose material gives no normal input bakes a flat normal map
 * and a warning naming it. *files receives the files written, and
 * *warnings the backend's warnings, each once. False with *error set on failure, and with *error
 * empty once args.cancelled returns true; files already written stay.
 **/
bool bakeTiles(Backend& backend,
               const TilesArgs& args,
               std::vector<BakedFile>* files,
               std::vector<std::string>* warnings,
               std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief The file of purpose at udimTile: pattern with <UDIM> replaced by the tile number and every
 * <channel> by purpose. A pattern without <channel> takes diffuseColor as it is, and for any other
 * purpose has "_<purpose>" inserted before the '.' or '_' that precedes <UDIM> (or "_<purpose>."
 * right before it when neither does). False with *error set when the
 * pattern holds no <UDIM>.
 **/
bool purposePath(const std::string& pattern,
                 const std::string& purpose,
                 int udimTile,
                 std::string* path,
                 std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief A file-name form of each of paths, unique among them: the path without its leading '/',
 * with '/' and every character but an ASCII letter, digit or '_' made '_' (World_Geo_Box for
 * /World/Geo/Box), which also makes it a valid prim name once prefixed. Where paths give one
 * name, each after the first in path order adds _2, _3 and so on, skipping names already given.
 **/
std::map<PXR_NS::SdfPath, std::string> pathFileNames(const std::vector<PXR_NS::SdfPath>& paths);

/**
 * @brief pattern with every <group> replaced by name. A pattern without <group> is returned as it
 * is, or, when insert is set, with the folder "<name>/" inserted before its file name.
 **/
std::string groupPathPattern(const std::string& pattern,
                             const std::string& name,
                             bool insert);

/**
 * @brief The group each of meshes bakes with: the mesh itself, or with perMaterial the material
 * bound to it for the preview purpose, which a mesh without one does not share.
 **/
std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> bakeGroups(const PXR_NS::UsdStageRefPtr& stage,
                                                      const std::vector<PXR_NS::SdfPath>& meshes,
                                                      bool perMaterial);

/**
 * @brief The files each mesh of groupOfMesh bakes into, with the other meshes of its group (a prim
 * path, such as the mesh's own or its material's): groupPathPattern() of pattern with the group's
 * pathFileNames() name, its folder inserted when pattern holds no <group> and there is more than
 * one group, so that a single group keeps the path as it is.
 **/
std::map<PXR_NS::SdfPath, std::string> groupPathPatterns(const std::string& pattern,
                                                         const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>& groupOfMesh);

/**
 * @brief The image at path as size * size RGBA texels into *rgba, resampled bilinearly when the
 * file is of another size, which *resampled tells. A file with fewer than four channels has its
 * colour spread and alpha 1. False with *error naming the path when it cannot be read.
 **/
bool readBaseTile(const std::string& path,
                  int size,
                  std::vector<float>* rgba,
                  bool* resampled,
                  std::string* error) WARN_UNUSED_RETURN;
} // namespace MaterialBake

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MaterialBake_h
