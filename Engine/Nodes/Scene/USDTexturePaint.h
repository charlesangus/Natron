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

#ifndef Engine_Nodes_Scene_USDTexturePaint_h
#define Engine_Nodes_Scene_USDTexturePaint_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDTEXTUREPAINT "USDTexturePaint"

#define kUSDTexturePaintParamPrimPattern "primPattern"
#define kUSDTexturePaintParamUVPrimvar "UVPrimvar"
#define kUSDTexturePaintParamTileResolution kTexturePaintParamTileResolution
#define kUSDTexturePaintParamBufferResolution kTexturePaintParamBufferResolution
#define kUSDTexturePaintParamTextureMode kTexturePaintParamTextureMode
#define kUSDTexturePaintParamFootprint kTexturePaintParamFootprint
#define kUSDTexturePaintParamPaintModel kTexturePaintParamPaintModel
#define kUSDTexturePaintParamBakeInputsPath "bakeInputsPath"
#define kUSDTexturePaintParamBakeInputs "bakeInputs"
#define kUSDTexturePaintParamBakedInputs "bakedInputs"
#define kUSDTexturePaintParamBakeOutputPath kTexturePaintParamBakeOutputPath
#define kUSDTexturePaintParamBakeOutput kTexturePaintParamBakeOutput
#define kUSDTexturePaintParamBakedOutput kTexturePaintParamBakedOutput
#define kUSDTexturePaintParamBakeGeneration kTexturePaintParamBakeGeneration
#define kUSDTexturePaintParamPaintIdle kTexturePaintParamPaintIdle
#define kUSDTexturePaintParamPaintSynced kTexturePaintParamPaintSynced
#define kUSDTexturePaintParamOutputTile kTexturePaintParamOutputTile
#define kUSDTexturePaintParamOutputMode kTexturePaintParamOutputMode

#define kUSDTexturePaintMetadataPurposePrefix kTexturePaintMetadataPurposePrefix
#define kUSDTexturePaintPurposeDiffuseColor kTexturePaintPurposeDiffuseColor

#define kUSDTexturePaintSessionParamCameraToWorld kTexturePaintSessionParamCameraToWorld
#define kUSDTexturePaintSessionParamViewHeight kTexturePaintSessionParamViewHeight
#define kUSDTexturePaintSessionParamAspect kTexturePaintSessionParamAspect
#define kUSDTexturePaintSessionParamOrthographic kTexturePaintSessionParamOrthographic
#define kUSDTexturePaintSessionParamNearClip kTexturePaintSessionParamNearClip
#define kUSDTexturePaintSessionParamFarClip kTexturePaintSessionParamFarClip
#define kUSDTexturePaintSessionParamFrozen kTexturePaintSessionParamFrozen
#define kUSDTexturePaintSessionParamFootprint kTexturePaintSessionParamFootprint
#define kUSDTexturePaintSessionParamPaintModel kTexturePaintSessionParamPaintModel

NATRON_NAMESPACE_ENTER

struct TexturePaintInputScene;

/**
 * @brief Paints on the meshes of the input scene that Prim Pattern matches, laid out by UV Primvar
 * (TexturePaintBase). Bake Inputs bakes the look of the materials bound to the meshes into the
 * Bake Inputs files, which the strokes are then painted over.
 **/
class USDTexturePaint
    : public TexturePaintBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Bg", .role = InputRole::Variadic, .optional = true, .time = InputTime::Any, .count = 9, .firstNumber = 2 },
    };

    static constexpr int kPaintThroughInputCount = 9;
    static constexpr int kFirstPaintThroughInput = 1;
    static_assert(kPaintThroughInputCount <= kMaxPaintThroughInputs, "the paint-through knobs are sized for kMaxPaintThroughInputs");

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDTEXTUREPAINT,
        .label = "USDTexturePaint",
        .description = "Paint on the meshes of the input scene that Prim Pattern selects, in the Viewer's 3D view, with "
                       "RotoPaint's brushes. The matched meshes share one UDIM texture set, laid out by their UV Primvar. "
                       "Strokes land in a paint buffer of Buffer Resolution through the view camera they were painted "
                       "through; each such camera is a session. Sessions are projected into the UDIM tiles, at Tile "
                       "Resolution, with occlusion. Bake Inputs Path and Bake Output Path name the texture files the "
                       "node writes, with a <UDIM> token for the tile number. The output image is the tile Output Tile "
                       "names. Bg2 to Bg10 are images that the Reveal and Clone brushes read as their Source, \"background 2\" to "
                       "\"background 10\": the Paint Through page places each on the view or projects it through a "
                       "scene camera.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDTexturePaint.png",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
        .primPathKnob = kUSDTexturePaintParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDTexturePaint(node);
    }

    explicit USDTexturePaint(NodePtr node);

    virtual ~USDTexturePaint();

    virtual std::pair<int, int> paintThroughInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return std::make_pair(kFirstPaintThroughInput, kPaintThroughInputCount);
    }

    virtual int meshInput() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string sessionViewPluginId() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string throughViewPluginId() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual bool getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getPrimPatternExpression() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<KnobIPtr> getSourceKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Bake Inputs: bakes the look of the materials bound to the matched meshes at time
     * into the Bake Inputs Path files (MaterialBake), one per UDIM tile they cover and material
     * input, and makes them the base the strokes are painted over. *files receives the files
     * written, *warning what the bake stood fallbacks in for. False with *error set on failure.
     * Waits for the bake, which runs on a thread of its own so that live textures can render:
     * for tests and scripts; the Bake Inputs button uses enqueueBakeInputs().
     **/
    bool bakeInputs(double time,
                    ViewIdx view,
                    std::vector<std::string>* files,
                    std::string* warning,
                    std::string* error);

    /**
     * @brief The Bake Inputs files the tiles are painted over, as the last bake wrote them:
     * the file of each purpose at each tile, Bake Inputs Path expanded. Empty before any bake.
     **/
    std::vector<std::string> getBakedInputFiles() const WARN_UNUSED_RETURN;

    // bakeInputs() queued on the node's baker, as enqueueBakeOutput() queues Bake Output.
    bool enqueueBakeInputs(double time, ViewIdx view);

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
    // The Bake Inputs file of purpose at tile, as getBakedInputPath(), else the look base's.
    virtual std::string getBasePath(const std::string& purpose, int tile, double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getViewBaseFiles(double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    /**
     * @brief Without Bake Inputs files, and when a matched mesh's UsdPreviewSurface takes its
     * diffuseColor from a texture, bakes the matched meshes' diffuseColor as Bake Inputs would
     * into the look base files of the tile cache directory, so the tiles start from what the
     * meshes look like instead of grey. Otherwise the tiles keep the meshes' constant colour.
     **/
    virtual bool prepareBase(int tile,
                             double time,
                             ViewIdx view,
                             const std::function<bool()>& cancelled,
                             std::string* warning,
                             std::string* error) OVERRIDE FINAL;
    virtual bool prepareFrameBase(int tile,
                                  double frame,
                                  ViewIdx view,
                                  const std::function<bool()>& cancelled,
                                  std::string* warning,
                                  std::string* error) OVERRIDE FINAL;
    virtual std::string getFrameBasePath(const std::string& purpose, int tile, double frame) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<std::string> getBaseFiles() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<KnobStringPtr> getBaseRecordKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<KnobOutputFilePtr> getBasePathKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    struct BakeInputsRun;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool prepareBakeInputs(double time, ViewIdx view, BakeInputsRun* run, std::string* error);
    bool runBakeInputs(BakeInputsRun& run, const BakeControl& control, std::string* error);
    void applyBakeInputs(BakeInputsRun& run, std::vector<std::string>* files, std::string* warning);

    // Bake Inputs Path with [Project] expanded; false with *error set unless it is absolute.
    bool getBakeInputsPattern(std::string* pattern, std::string* error) const WARN_UNUSED_RETURN;

    // The purposes and UDIM tiles the last Bake Inputs wrote, from the saved record of it.
    void getBakedInputs(std::vector<std::string>* purposes, std::vector<int>* tiles, std::pair<int, int>* frames = 0) const;

    // The baked file of purpose at tile, empty when the last bake wrote none.
    std::string getBakedInputPath(const std::string& purpose, int tile, double time) const WARN_UNUSED_RETURN;

    // Opens the scene of input at time into *scene, which Bake Inputs bakes the look of whole.
    bool openInputScene(const EffectInstancePtr& input,
                        double time,
                        ViewIdx view,
                        double fps,
                        TexturePaintInputScene* scene,
                        std::string* error) const WARN_UNUSED_RETURN;

    // What the look base of time depends on, which its files are named by.
    U64 getLookBaseKey(double textureTime) const WARN_UNUSED_RETURN;
    // The look base file of key at tile, which may be "<UDIM>".
    static std::string lookBaseFileName(const std::string& directory, U64 key, const std::string& tile) WARN_UNUSED_RETURN;
    // The look base file of tile at textureTime, empty when there is none.
    std::string getLookBasePath(int tile, double textureTime) const WARN_UNUSED_RETURN;
    // Bakes the look base of tile at textureTime unless it is there already, as prepareBase().
    bool prepareLookBase(int tile,
                         double textureTime,
                         ViewIdx view,
                         const std::function<bool()>& cancelled,
                         std::string* warning,
                         std::string* error);

    PrimSelector _primPattern;
    KnobStringWPtr _uvPrimvar;
    KnobOutputFileWPtr _bakeInputsPath;
    KnobButtonWPtr _bakeInputs;
    // What the last Bake Inputs wrote, saved with the project, so the tiles keep painting over
    // those files and their cache key changes with each bake.
    KnobStringWPtr _bakedInputs;
    // Held while a look base is checked for or baked.
    std::mutex _lookBaseMutex;
    // The look base keys and tiles known to bake no file: tile 0 for a key whose meshes have no
    // textured diffuseColor, which bakes nothing.
    std::set<std::pair<U64, int>> _lookBaseWithoutFile;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDTexturePaint_h
