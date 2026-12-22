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

#ifndef Engine_Nodes_Scene_USDDiffWrite_h
#define Engine_Nodes_Scene_USDDiffWrite_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDDIFFWRITE "USDDiffWrite"

// The same name as Write's file knob, which `NatronRenderer -w <node> <file>` overrides.
#define kUSDDiffWriteParamFile "filename"
#define kUSDDiffWriteParamPathMode "assetPaths"
#define kUSDDiffWriteParamFrameRange "frameRange"
#define kUSDDiffWriteParamFirstFrame "firstFrame"
#define kUSDDiffWriteParamLastFrame "lastFrame"
#define kUSDDiffWriteParamExportLiveTextures "exportLiveTextures"

NATRON_NAMESPACE_ENTER

/**
 * @brief Writes to one USD file the layer that, laid over the Base scene as its strongest layer,
 * reproduces the Layer scene: SceneOps::diffStages() of the two composed stages, every payload
 * loaded, authored by SceneOps::authorDelta() over the frame range. Render, the render queue and
 * `NatronRenderer -w` run it as one frame that writes the whole range. Its output is the Layer
 * scene, unchanged.
 *
 * Asset paths and live textures are written as USDWrite writes them, and layers already open on
 * the file are reloaded. Nothing is written when the render is aborted, or when the file is one
 * either scene reads.
 **/
class USDDiffWrite
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Base", .kind = eDataKindScene },
        InputSpec { .label = "Layer", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDDIFFWRITE,
        .label = "USDDiffWrite",
        .description = "Write to a USD file (.usd, .usda, .usdc) only what differs between the Base and the Layer "
                       "scenes, as overs, deactivations and new prims, so that the file sublayered over Base "
                       "reproduces Layer. Values are compared over the frame range. Its output is the Layer scene.",
        .grouping = PLUGIN_GROUP_USD_IO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDDiffWrite.png",
        .isWriter = true,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDDiffWrite(node);
    }

    explicit USDDiffWrite(NodePtr node);

    virtual ~USDDiffWrite();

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

    // Called by every write once per prim it compares or authors, before the abort check.
    static void setPrimHookForTests(const std::function<void()>& hook);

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

    void refreshFrameRangeKnobs();

    KnobOutputFileWPtr _filename;
    KnobChoiceWPtr _pathMode;
    KnobBoolWPtr _exportLiveTextures;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;
    std::atomic<U64> _writeCount;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDDiffWrite_h
