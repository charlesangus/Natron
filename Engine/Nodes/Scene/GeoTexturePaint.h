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

#ifndef Engine_Nodes_Scene_GeoTexturePaint_h
#define Engine_Nodes_Scene_GeoTexturePaint_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_GEOTEXTUREPAINT "GeoTexturePaint"

#define kGeoTexturePaintParamGroup "group"

#define kGeoTexturePaintInputGeometry 0
#define kGeoTexturePaintInputBase 1
#define kGeoTexturePaintInputCamera 2

NATRON_NAMESPACE_ENTER

/**
 * @brief Paints the polygons of the input geometry that Group selects, through their `uv`, into
 * one UDIM texture set. The strokes are painted over the Base image, else over the geometry's
 * `Cd`, else over transparent black.
 **/
class GeoTexturePaint
    : public TexturePaintBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Base", .optional = true },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Bg", .role = InputRole::Variadic, .optional = true, .time = InputTime::Any, .count = 9, .firstNumber = 2 },
    };

    static constexpr int kPaintThroughInputCount = 9;
    static constexpr int kFirstPaintThroughInput = 3;
    static_assert(kPaintThroughInputCount <= kMaxPaintThroughInputs, "the paint-through knobs are sized for kMaxPaintThroughInputs");

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOTEXTUREPAINT,
        .label = "GeoTexturePaint",
        .description = "Paint on the polygons of the input geometry that Group selects, in the Viewer's 3D view, with "
                       "RotoPaint's brushes. The polygons share one UDIM texture set, laid out by their uv attribute. "
                       "Strokes land in a paint buffer of Buffer Resolution through the view camera they were painted "
                       "through; each such camera is a session. Sessions are projected into the UDIM tiles, at Tile "
                       "Resolution, with occlusion. The strokes are painted over the Base image, each UDIM tile it "
                       "declares over that tile, else over the geometry's Cd, else over transparent black. Bake Output "
                       "Path names the texture files the node writes, with a <UDIM> token for the tile number. The "
                       "output image is the tile Output Tile names. Camera is a scene whose cameras the Paint Through "
                       "page's Camera mode projects through. Bg2 to Bg10 are images that the Reveal and Clone brushes "
                       "read as their Source, \"background2\" to \"background10\": the Paint Through page places "
                       "each on the view or projects it through a camera.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoTexturePaint.png",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
        .geoGroupKnob = kGeoTexturePaintParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoTexturePaint(node);
    }

    explicit GeoTexturePaint(NodePtr node);

    virtual ~GeoTexturePaint();

    virtual std::pair<int, int> paintThroughInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return std::make_pair(kFirstPaintThroughInput, kPaintThroughInputCount);
    }

    virtual int meshInput() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kGeoTexturePaintInputGeometry;
    }

    virtual std::string sessionViewPluginId() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string throughViewPluginId() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getPrimPatternExpression() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<KnobIPtr> getSourceKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void initializeSourceKnobs(const KnobPagePtr& page) OVERRIDE FINAL;
    virtual void initializeBaseKnobs(const KnobPagePtr& page) OVERRIDE FINAL;
    virtual void initializeBasePaths(const std::string& name) OVERRIDE FINAL;
    virtual bool openMeshSource(const EffectInstancePtr& input,
                                double time,
                                ViewIdx view,
                                double fps,
                                const std::string& pattern,
                                const std::string& stName,
                                std::shared_ptr<const PaintMeshSource>* source,
                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getUvPrimvar() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // The base file prepareBase() wrote for tile, diffuseColor only.
    virtual std::string getBasePath(const std::string& purpose, int tile, double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getViewBaseFiles(double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<std::string> getBaseFiles() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<KnobStringPtr> getBaseRecordKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<KnobOutputFilePtr> getBasePathKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int cameraInput() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kGeoTexturePaintInputCamera;
    }

    /**
     * @brief Writes the base of tile into the tile directory unless it is there already: the Base
     * image's tile, else the geometry's `Cd` rasterized through `uv`, else nothing.
     **/
    virtual bool prepareBase(int tile,
                             double time,
                             ViewIdx view,
                             const std::function<bool()>& cancelled,
                             std::string* warning,
                             std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool prepareFrameBase(int tile,
                                  double frame,
                                  ViewIdx view,
                                  const std::function<bool()>& cancelled,
                                  std::string* warning,
                                  std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getFrameBasePath(const std::string& purpose, int tile, double frame) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasConstantBase() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual U64 getBaseHash() const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // What the base of tile at time, a texture time, is made from: the files are named by it.
    U64 getBaseKey(int tile, double time) const WARN_UNUSED_RETURN;

    // The base file of tile under key in directory, whether or not it exists.
    static std::string baseFileName(const std::string& directory, U64 key, int tile) WARN_UNUSED_RETURN;

    std::string getGroup() const WARN_UNUSED_RETURN;

    // The Base image's tile rendered by baseNode, resampled to Tile Resolution; empty for a tile it does not declare.
    bool renderBaseImage(const NodePtr& baseNode,
                         int tile,
                         double time,
                         ViewIdx view,
                         const std::function<bool()>& cancelled,
                         std::vector<float>* rgba,
                         std::string* warning,
                         std::string* error) const WARN_UNUSED_RETURN;

    // The geometry's `Cd` over tile, alpha 1 where a polygon covers it; empty without `Cd`.
    // False with *error empty when cancelled.
    bool rasterizeCd(int tile,
                     double time,
                     ViewIdx view,
                     const std::function<bool()>& cancelled,
                     std::vector<float>* rgba,
                     std::string* error) const WARN_UNUSED_RETURN;

    GeoGroupKnobs _group;
    // One base is written at a time, so two threads never write the same file.
    std::mutex _baseMutex;
    // The bases that have no file, by key, with the warning each was made with.
    std::map<U64, std::string> _baseWithoutFile;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_GeoTexturePaint_h
