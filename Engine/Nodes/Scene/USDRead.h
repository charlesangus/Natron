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

#ifndef Engine_Nodes_Scene_USDRead_h
#define Engine_Nodes_Scene_USDRead_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ScenePayload.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDREAD "USDRead"

#define kUSDReadParamFile "filename"
#define kUSDReadParamFrameOffset "frameOffset"
#define kUSDReadParamReload "reload"
#define kUSDReadParamMatchUpAxis "matchProjectUpAxis"
#define kUSDReadParamMatchUnits "matchProjectUnits"
#define kUSDReadParamUseFileMetrics "useFileMetricsForProject"
#define kUSDReadParamInitialDraw "initialDraw"
#define kUSDReadParamLevels "levels"
#define kUSDReadParamToKind "toKind"

#define kUSDReadInitialDrawBBox "bbox"
#define kUSDReadInitialDrawLevels "levels"
#define kUSDReadInitialDrawToKind "toKind"
#define kUSDReadInitialDrawGeometry "geometry"
#define kUSDReadInitialDrawGeometryLoad "geometryLoad"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;
namespace SceneClips {
struct AuthorArgs;
}

/**
 * @brief Reads a USD file (.usd, .usda, .usdc, .usdz), a MaterialX file (.mtlx) or, through USD's
 * Alembic file-format plug-in, an .abc file, as a scene.
 *
 * Its layer sublayers the file, so the file's prims keep their paths, and carries the file's
 * stage metadata (up axis, meters per unit, default prim, time codes per second). Time maps by
 * seconds: frame f of the project reads the file at timecode (f + frame offset) x the file's time
 * codes per second / the project frame rate, which a consumer gets by querying the composed stage
 * at SceneOps::frameToTimeCode(f).
 *
 * Match Project Up Axis and Match Project Units convert the file to the project's metrics with
 * corrective ops over its topmost xformable prims (SceneOps::authorMetricsCorrection); the layer
 * then carries the project's value for each aspect it converts.
 *
 * Initial Draw sets the draw rules its output carries for the file's top-level prims, the ones
 * the file defines at its root. They tell viewers how to draw those prims; the layer and the
 * stack hash are the same whatever they say.
 *
 * With Sequence on, File is a frame-number pattern: the layer sublayers the sequence's template
 * file in its place and authors the sequence as value clips (SceneClips) on an over of the clip
 * prim, the file numbered n showing at frame n - frame offset.
 **/
class USDRead
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDREAD,
        .label = "USDRead",
        .description = "Read a USD file (.usd, .usda, .usdc, .usdz), a MaterialX file (.mtlx) or an Alembic file (.abc) as a scene. "
                       "The file's prims keep their paths and the stage keeps the file's up axis and units, unless "
                       "Match Project Up Axis or Match Project Units converts them to the project's. "
                       "Time maps by seconds: a frame reads the file at the timecode of the same instant, "
                       "shifted by the frame offset.",
        .grouping = PLUGIN_GROUP_USD_IO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDRead.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRead(node);
    }

    explicit USDRead(NodePtr node);

    virtual ~USDRead();

    /**
     * @brief Drops the stamps of the file and the files it brings in, and the memoized layer, so
     * the next evaluation authors the layer again. Edits no USD layer: the Reload button reloads
     * them in place.
     **/
    virtual void purgeCaches() OVERRIDE FINAL;
    virtual void purgeCachesKeepingFileStamps() OVERRIDE FINAL;

    /**
     * @brief Re-walks and re-keys on the closure when another reader's Reload reloaded a file in
     * it: USD reloads each layer in place for every consumer.
     **/
    virtual bool refreshFileDependencies(const std::vector<std::string>& paths) OVERRIDE FINAL;

private:
    struct Implementation;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    // The file may author render settings prims and the stage's active one.
    virtual bool mayAuthorUntrackedRenderSettings() const OVERRIDE FINAL
    {
        return true;
    }

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    // Use File Metrics For Project is enabled while the File knob names a single file.
    void refreshUseFileMetricsEnabled();

    // Levels and To Kind show only for the Initial Draw that reads them.
    void refreshInitialDrawKnobs();

    // The rules Initial Draw sets on the top-level prims of the file at path.
    SceneDrawRules getInitialDrawRules(const std::string& path) const;

    // Sets the project's up axis and meters per unit to the file's, as one undo step.
    void useFileMetricsForProject();

    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;

    /**
     * @brief Opens the file, walks every file it brings in and keys the node on their stamps.
     * Outside any render: when the File changes and when the node is created or loaded.
     **/
    void stampClosure();

    /**
     * @brief The file the node reads its scene graph from: File, or with Sequence on, the
     * sequence's template file. Empty with *errorMessage set when Sequence names none.
     **/
    std::string getSourcePath(std::string* errorMessage) const;

    // Once a closed scene's stale layers are gone: keys the node on the files as they are now.
    void rekeyAfterTeardown();

    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool authorLayer(const SceneLayerEdit& edit,
                     const std::string& path,
                     double frameOffset,
                     bool matchUpAxis,
                     bool matchUnits,
                     const SceneLoadSetPtr& loadSet,
                     const std::shared_ptr<const SceneClips::AuthorArgs>& clips,
                     std::string* errorMessage);

    KnobFileWPtr _filename;
    KnobDoubleWPtr _frameOffset;
    KnobButtonWPtr _reload;
    KnobBoolWPtr _matchUpAxis;
    KnobBoolWPtr _matchUnits;
    KnobButtonWPtr _useFileMetrics;
    KnobChoiceWPtr _initialDraw;
    KnobIntWPtr _levels;
    KnobChoiceWPtr _toKind;

    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRead_h
