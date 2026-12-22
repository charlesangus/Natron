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

#ifndef Engine_Nodes_Scene_USDWrite_h
#define Engine_Nodes_Scene_USDWrite_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <mutex>
#include <vector>

#include <QFuture>
#include <QString>
#include <QStringList>

#include "Engine/EngineFwd.h"
#include "Engine/KnobExportPreview.h"
#include "Engine/Nodes/NativeEffectBase.h"

class QTimer;

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDWRITE "USDWrite"

// The same name as Write's file knob, which `NatronRenderer -w <node> <file>` overrides.
#define kUSDWriteParamFile "filename"
#define kUSDWriteParamExportMode "exportMode"
#define kUSDWriteParamPathMode "assetPaths"
#define kUSDWriteParamFrameRange "frameRange"
#define kUSDWriteParamFirstFrame "firstFrame"
#define kUSDWriteParamLastFrame "lastFrame"
#define kUSDWriteParamExportLiveTextures "exportLiveTextures"
#define kUSDWriteParamBakeToTexture "bakeToTexture"
#define kUSDWriteParamBakeTexturePath "bakeTexturePath"
#define kUSDWriteParamBakeGrouping "bakeGrouping"
#define kUSDWriteParamBakeResolution "bakeResolution"
#define kUSDWriteParamStripLayersAboveBreaks "stripLayersAboveBreaks"
#define kUSDWriteParamSaveCollisions "saveCollisions"
#define kUSDWriteParamPreview "preview"

NATRON_NAMESPACE_ENTER

struct ExportSettings;

/**
 * @brief Writes its input scene to one .usd, .usda or .usdc file per render, whatever the frame
 * range: Render, the render queue and `NatronRenderer -w` all run it as a single frame that writes
 * the time samples of the whole range. Its output is its input, unchanged.
 *
 * Layered mode flattens every layer Natron authored into the file and keeps the files those
 * layers bring in (USDRead's) as sublayers. The layer regions a USDConfigureLayer names a file for (SceneLayerEntry::region) are
 * written to those files, which the file of the region around them sublayers in their place.
 * Flatten Layers mode flattens the whole layer stack, read files included, into the one layer and
 * keeps its composition arcs, the scenes the nodes reference inlined under /_references. Flattened
 * mode bakes the whole composed stage, external files included, into the one layer. Asset paths
 * are written relative to the written file, or absolute.
 *
 * With Strip Layers Above Breaks, every mode leaves out the scene's context layers, those above a
 * USDLayerBreak (SceneLayerEntry::context), and the files they read: the file holds only the edits
 * made after the break. The stage metadata still comes from the whole composed scene.
 *
 * Live textures (natron:// URIs a USDPreviewSurface's image inputs author) are rendered, with Export
 * Live Textures, to OpenEXR files in <file name>_textures beside it, one per frame for an image
 * that changes over time and one per UDIM tile, and the paths point at them; without it they are written as they
 * are, with a warning that only the Natron session that wrote them can read them.
 *
 * A USDProject3D projection is baked for renderers other than Storm: onto a mesh's UVs as the
 * projected st it is given, or, with Bake To Texture, for a mesh with st of its own, into UDIM
 * OpenEXR files at Bake Texture Path that the mesh reads through its own st. The default path,
 * like live textures', is named after the whole file name, so scene.usda and scene.usdc keep
 * their bakes apart.
 *
 * Whenever its input, anything upstream or a control the export plan or Bake To Texture reads
 * changes, the node plans the export off the main thread, without writing, and shows why it would
 * fail, a Bake To Texture setting that cannot be written included, as its error before anyone
 * renders it.
 *
 * Its Preview page lists the prims the export writes, by file and by authoring node, computed off
 * the main thread from the same plan while the page shows. Projection bakes are not in the plan,
 * so the materials and bindings they add are not listed.
 **/
class USDWrite
    : public NativeEffectBase {
public:
    enum ExportModeEnum {
        eExportModeLayered = 0,
        eExportModeFlattenLayers,
        eExportModeFlattened
    };

    enum SaveCollisionsEnum {
        eSaveCollisionsError = 0,
        eSaveCollisionsMerge
    };

    enum PathModeEnum {
        ePathModeRelative = 0,
        ePathModeAbsolute
    };

    enum BakeGroupingEnum {
        eBakeGroupingPerMesh = 0,
        eBakeGroupingPerMaterial
    };

    enum FrameRangeEnum {
        eFrameRangeProject = 0,
        eFrameRangeManual
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDWRITE,
        .label = "USDWrite",
        .description = "Write the input scene to a USD file (.usd, .usda, .usdc), once per render, with the time "
                       "samples of the frame range. Layered mode keeps the files the scene reads as sublayers, "
                       "flattens what Natron authored and writes the layer regions USDConfigureLayer names to "
                       "their own files; Flatten Layers mode flattens every layer into one file, keeping "
                       "references, payloads and variants; Flattened mode bakes everything into one layer.",
        .grouping = PLUGIN_GROUP_USD_IO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDWrite.png",
        .isWriter = true,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDWrite(node);
    }

    explicit USDWrite(NodePtr node);

    virtual ~USDWrite();

    virtual bool writesFrameRangeAtOnce() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum writeFrameRange(int firstFrame,
                                       int lastFrame,
                                       ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // How many files this node has written.
    U64 getWriteCount() const WARN_UNUSED_RETURN
    {
        return _writeCount.load();
    }

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void onSettingsPanelOpened() OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    void refreshFrameRangeKnobs();
    void refreshBakeKnobs();

    /**
     * @brief Fills *settings from the controls and the project for a write of [firstFrame,
     * lastFrame], returning why File names nothing USDWrite can write or, with Bake To Texture on,
     * why the bake's files cannot be named, or an empty string.
     **/
    QString getExportSettings(int firstFrame,
                              int lastFrame,
                              ViewIdx view,
                              ExportSettings* settings) const;

    /**
     * @brief Main thread: the controls' settings for a check or a preview of the export, over the
     * frame range a render would write. False, with nothing to check, while File is empty; *error
     * is why File names nothing USDWrite can write.
     **/
    bool getPlannedExportSettings(ExportSettings* settings,
                                  QString* error) WARN_UNUSED_RETURN;

    // Main thread: the Preview knob's job, over the controls as they are now.
    KnobExportPreview::Job makeExportPreviewJob();

    // Any thread: (re)starts the debounce of the export check.
    void scheduleExportCheck();
    // Main thread.
    void launchExportCheck();
    // On a pool thread.
    void runExportCheck(U64 generation,
                        U64 quits,
                        const ExportSettings& settings);
    // Main thread.
    void applyExportCheck(U64 generation,
                          const QStringList& errors);
    bool isExportCheckSuperseded(U64 generation) const WARN_UNUSED_RETURN;

    /**
     * @brief Any thread: abort info for a background evaluation, which quitBackgroundWork()
     * aborts; already aborted when a quit came after quits read _quitCount.
     **/
    AbortableRenderInfoPtr startAbortableEvaluation(U64 quits);

    KnobOutputFileWPtr _filename;
    KnobChoiceWPtr _exportMode;
    KnobChoiceWPtr _pathMode;
    KnobBoolWPtr _exportLiveTextures;
    KnobBoolWPtr _bakeToTexture;
    KnobOutputFileWPtr _bakeTexturePath;
    KnobChoiceWPtr _bakeGrouping;
    KnobIntWPtr _bakeResolution;
    KnobBoolWPtr _stripLayersAboveBreaks;
    KnobChoiceWPtr _saveCollisions;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;
    KnobExportPreviewWPtr _preview;
    std::atomic<U64> _writeCount;

    // Bumped by every request and by a quit: a check started under an older value is stale.
    std::atomic<U64> _checkGeneration;
    std::atomic<bool> _checkRequestPending;
    // Main thread. Reads the node's own hash while the settings panel shows, since an upstream
    // edit only marks hashes and nothing else reads this one; stops itself once the panel hides.
    QTimer* _panelPollTimer;
    std::atomic<U64> _quitCount;
    std::mutex _evaluationsMutex;
    std::vector<AbortableRenderInfoWPtr> _evaluations;
    // Main thread only, as is everything below.
    bool _checkRunning;
    // A debounced request came due while a check ran: it starts once that one is done.
    bool _checkRerun;
    QFuture<void> _checkFuture;
    // The errors the check last posted, so that it only ever clears its own message.
    QStringList _checkErrors;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDWrite_h
