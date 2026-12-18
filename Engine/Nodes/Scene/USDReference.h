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

#ifndef Engine_Nodes_Scene_USDReference_h
#define Engine_Nodes_Scene_USDReference_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDREFERENCE "USDReference"

#define kUSDReferenceParamMode "mode"
#define kUSDReferenceParamSource "source"
#define kUSDReferenceParamFile "file"
#define kUSDReferenceParamReload "reload"
#define kUSDReferenceParamSourcePrim "sourcePrim"
#define kUSDReferenceParamInstanceable "instanceable"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;
namespace SceneClips {
struct AuthorArgs;
struct Knobs;
}

/**
 * @brief Brings a prim of another scene into the input scene at a prim path, by a USD reference
 * or payload arc authored on that prim: the prim and its descendants compose from the source
 * under the path. The prim is defined when the input scene lacks it, its missing ancestors as
 * Xforms; otherwise the arc is added to the prim's own.
 *
 * The source is a USD file, or the scene of the Source input. A Source input is referenced
 * through a layer sublayering its whole stack (SceneOps::createStackLayer()), so every layer of
 * it composes, and USDWrite writes that stack beside the file it writes. The source prim is the
 * Source Prim path when set, else the source's default prim; for the Source input, its first
 * root prim when it has no default prim.
 *
 * With Sequence on, File is a frame-number pattern: the arc targets the sequence's template file
 * and the sequence is authored as value clips (SceneClips) on the prim, the file numbered n
 * showing at frame n - Frame Offset. In Payload mode the clips are read only while the payload
 * is loaded.
 **/
class USDReference
    : public NativeEffectBase {
public:
    enum ModeEnum {
        eModeReference = 0,
        eModePayload
    };

    enum SourceEnum {
        eSourceFile = 0,
        eSourceInput
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Source", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDREFERENCE,
        .label = "USDReference",
        .description = "Reference a prim of a USD file, or of the scene connected to the Source input, at a prim path of "
                       "the input scene: the source prim and everything under it compose there. "
                       "A payload is a reference the viewer and renders may leave unloaded.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDReference.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        // Source only supplies the referenced prim; Scene is the stage it composes into.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDReference(node);
    }

    explicit USDReference(NodePtr node);

    virtual ~USDReference();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual SceneEvaluationContext getSceneInputContext(int inputNb,
                                                        const SceneEvaluationContext& ctx,
                                                        double time,
                                                        ViewIdx view) const OVERRIDE FINAL;

    virtual void mapSceneInputReach(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const OVERRIDE FINAL;

    /**
     * @brief Sets *targetPath to the arc's prim and *sourcePath to the Source input prim it points
     * at, empty when that is the input's default or first root, known only once it is evaluated.
     * False when the prim path is invalid.
     **/
    bool getArcPaths(std::string* targetPath,
                     std::string* sourcePath) const;

    // getArcPaths() with the knobs read at time and view.
    bool getArcPaths(double time,
                     ViewIdx view,
                     std::string* targetPath,
                     std::string* sourcePath) const;

    SourceEnum getSource() const;

    SourceEnum getSource(double time,
                         ViewIdx view) const;
    void refreshVisibility();
    void reloadFile();
    bool isSequence() const;

    // Authors clips on path in edit's layer, for the sequence whose template file the arc targets.
    bool authorClips(const SceneLayerEdit& edit,
                     const SceneClips::AuthorArgs& clips,
                     const std::string& path,
                     const std::string& templatePath,
                     const std::string& sourcePath,
                     double frameOffset,
                     std::string* errorMessage);

    KnobStringWPtr _primPath;
    KnobChoiceWPtr _mode;
    KnobChoiceWPtr _source;
    KnobFileWPtr _file;
    KnobButtonWPtr _reload;
    KnobStringWPtr _sourcePrim;
    KnobBoolWPtr _instanceable;
    std::unique_ptr<SceneClips::Knobs> _clips;
    // The warnings of the last clip authoring, and the sequence they are about: a layer the memo
    // returns without authoring it again still shows them.
    std::mutex _clipWarningsMutex;
    U64 _clipWarningsKey = 0;
    std::vector<std::string> _clipWarnings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDReference_h
