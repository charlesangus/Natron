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

#ifndef Engine_Nodes_Scene_USDComponentOutput_h
#define Engine_Nodes_Scene_USDComponentOutput_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCOMPONENTOUTPUT "USDComponentOutput"

#define kUSDComponentOutputParamRootPrim "rootPrim"
#define kUSDComponentOutputParamClassInherits "classInherits"
#define kUSDComponentOutputParamInstanceable "instanceable"
#define kUSDComponentOutputParamSetDefaultVariants "setDefaultVariants"
#define kUSDComponentOutputParamDefaultGeometryVariant "defaultGeometryVariant"
#define kUSDComponentOutputParamDefaultMaterialVariant "defaultMaterialVariant"
#define kUSDComponentOutputParamAssetName "assetName"
#define kUSDComponentOutputParamAssetVersion "assetVersion"
#define kUSDComponentOutputParamLocation "location"
#define kUSDComponentOutputParamPayloadLayer "payloadLayer"
#define kUSDComponentOutputParamGeometryLayer "geometryLayer"
#define kUSDComponentOutputParamMaterialLayer "materialLayer"
#define kUSDComponentOutputParamExtraLayer "extraLayer"
#define kUSDComponentOutputParamPathMode "pathMode"
#define kUSDComponentOutputParamFrameRange "frameRange"
#define kUSDComponentOutputParamFirstFrame "firstFrame"
#define kUSDComponentOutputParamLastFrame "lastFrame"
#define kUSDComponentOutputParamExportLiveTextures "exportLiveTextures"
#define kUSDComponentOutputParamVariantLayers "variantLayers"
#define kUSDComponentOutputParamVariantLayersSet "variantLayersSet"
#define kUSDComponentOutputParamVariantLayersDirectory "variantLayersDirectory"
#define kUSDComponentOutputParamRecordDependencies "recordDependencies"
#define kUSDComponentOutputParamThumbnailMode "thumbnailMode"
#define kUSDComponentOutputParamThumbnailFile "thumbnailFile"
#define kUSDComponentOutputParamThumbnailFrame "thumbnailFrame"
#define kUSDComponentOutputParamThumbnailYaw "thumbnailYaw"
#define kUSDComponentOutputParamThumbnailPitch "thumbnailPitch"
#define kUSDComponentOutputParamThumbnailPadding "thumbnailPadding"
#define kUSDComponentOutputParamThumbnailRenderer "thumbnailRenderer"
#define kUSDComponentOutputParamThumbnailResolution "thumbnailResolution"
#define kUSDComponentOutputParamThumbnailCamera "thumbnailCamera"
#define kUSDComponentOutputParamThumbnailDefaultLights "thumbnailDefaultLights"
#define kUSDComponentOutputParamThumbnailBackground "thumbnailBackground"
#define kUSDComponentOutputParamThumbnailBackgroundColor "thumbnailBackgroundColor"
#define kUSDComponentOutputParamWriteThumbnail "writeThumbnail"

#define kUSDComponentOutputInputScene 0
#define kUSDComponentOutputInputThumbnail 1
#define kUSDComponentOutputInputThumbnailScene 2

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
struct Scene;
}

/**
 * @brief Assembles a USD component from the parts tagged in its Scene input: the input's layers,
 * context layers left out, sorted into geometry, material and extra edits
 * (SceneComponent::sortEntries()), each part flattened, and the component assembled from them
 * (SceneComponent::assembleComponent()). The node's scene output is a stack of its own holding
 * the component's top layer, /<Root Prim> with kind component and a payload arc to the payload
 * layer, which references the part layers; the entry's dependencies hold those layers and the
 * input stack, so the output composes as long as it is held, and a USDReference can take it as
 * its Source. The input is evaluated on the output's load set seen through that payload arc,
 * /<Root Prim> standing for /ASSET.
 *
 * What SceneComponent::validateComponent() finds is checked on every evaluation: an error is
 * the node's error, warnings a persistent warning.
 *
 * writeFrameRange() writes the component's folder: Location, the top file, with the payload and
 * part layers named by the layer knobs beside it (UsdExport::writeScene() with those stacks
 * named), and with Variant Layers one file per variant of Variant Layers Set under Variant Layers
 * Directory, each sublayering the top file with that variant selected. Everything is checked and
 * built before a file is written; afterwards the node removes the files of its own an earlier
 * write left that this one did not produce, and reloads the written files open in the session.
 * Once the layer files are written, the thumbnail is written as Thumbnail Mode says
 * (ComponentThumbnail): a thumbnail that cannot be written is a warning, and the write succeeds.
 *
 * Write Thumbnail rewrites only the thumbnail of the folder already written at Location, as
 * Thumbnail Mode says, on a worker so that the main thread never waits for a render or for the
 * Thumbnail input. A press, any other knob change or the node's removal cancels the one still
 * running; the job holds the node until it ends, so it never outlives it.
 *
 * Default Geometry Variant and Default Material Variant list the variants of the geometry's and
 * the materials' variant sets, filled on a worker from the input scene. Every other variant set
 * of the component, and either set while its menu is empty, defaults to its first variant.
 **/
class USDComponentOutput
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Thumbnail", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Thumbnail Scene", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCOMPONENTOUTPUT,
        .label = "USDComponentOutput",
        .description = "Assemble a USD component from the geometry and material parts upstream: a root prim of kind "
                       "component with asset info, a class to inherit from and a payload holding the parts. The "
                       "output is the component, ready for a USDReference.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDComponentOutput.png",
        .isWriter = true,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    enum ThumbnailModeEnum {
        eThumbnailModeNone = 0,
        eThumbnailModeFile,
        eThumbnailModeInput,
        eThumbnailModeAutomatic,
    };

    enum ThumbnailBackgroundEnum {
        eThumbnailBackgroundTransparent = 0,
        eThumbnailBackgroundColour,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDComponentOutput(node);
    }

    explicit USDComponentOutput(NodePtr node);

    virtual ~USDComponentOutput();

    virtual bool writesFrameRangeAtOnce() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum writeFrameRange(int firstFrame,
                                       int lastFrame,
                                       ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Starts, on a worker, listing the variants of the geometry's and the materials'
     * variant sets in the input scene, and returns at once. The menus keep their entries until
     * applyVariantMenus() fills them with the job's result, which the job queues to the main
     * thread when it ends; a later refresh supersedes it. Main thread only; the node calls it
     * itself, queued, whenever its input, its knobs or anything upstream changes.
     **/
    std::shared_ptr<SceneMenuJob> refreshVariantMenus();

    /**
     * @brief Fills the menus from job, unless a later refresh superseded it or it is not done.
     * Returns whether it did. Main thread.
     **/
    bool applyVariantMenus(const std::shared_ptr<SceneMenuJob>& job);

    /**
     * @brief Builds, with ComponentThumbnail::buildScene(), the scene Thumbnail Mode Automatic
     * renders the component written at topPath in, from the Thumbnail knobs and the scene of the
     * Thumbnail Scene input at Thumbnail Frame. Returns false, adding to warnings why nothing can
     * be rendered, when it cannot, or when the node's write was aborted. It evaluates the
     * Thumbnail Scene input.
     **/
    bool buildThumbnailScene(const QString& topPath,
                             ComponentThumbnail::Scene* scene,
                             QStringList* warnings);

    /**
     * @brief What pressing Write Thumbnail does: cancels the thumbnail write still running, then
     * starts one on a worker that writes thumbnail.png beside the top file at Location, touching
     * no layer file. Sets an error message and returns false, starting nothing, when the top
     * file is missing or Location is no USD file name; Thumbnail Mode None is a warning, since
     * there is nothing to write. The worker's warnings become the node's message once it ends
     * uncancelled. Main thread.
     **/
    bool startThumbnailWrite();

    // Cancels the thumbnail write still running, if any, without waiting for it. Any thread.
    void cancelThumbnailWrite();

    // Waits up to timeoutMs for the worker to hold no thumbnail write. False on timeout. Any thread.
    bool waitThumbnailWrite(int timeoutMs) const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    // Starts Thumbnail Frame at the project's first frame.
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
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

    std::string getDefaultRootPrim() const;
    // "/<Root Prim>", empty when Root Prim is not a valid prim name.
    std::string getRootPath() const;
    // "assets/<Root Prim>/<Root Prim>.usd".
    std::string getDefaultLocation() const;
    void followRootPrim();
    void refreshKnobsEnabled();
    void scheduleMenuRefresh();
    // Gives a saved Thumbnail Renderer no plug-in provides an entry of its own, so it stays chosen.
    void keepLoadedThumbnailRenderer();
    /**
     * @brief Renders scene with Thumbnail Renderer at Thumbnail Resolution and writes it at path,
     * over Thumbnail Background. Returns false only when the write was aborted, adding to
     * warnings why no thumbnail was written otherwise.
     **/
    bool renderThumbnail(const ComponentThumbnail::Scene& scene,
                         const QString& path,
                         QStringList* warnings);
    /**
     * @brief Writes the thumbnail at path, beside the component's top file at topPath, as
     * Thumbnail Mode says, adding to warnings why it could not. Returns false only when the write
     * was aborted.
     **/
    bool writeThumbnail(const QString& topPath,
                        const QString& path,
                        QStringList* warnings);
    // Whether the write the calling thread works for is aborted: the render's, or that of a thumbnail write's worker.
    bool thumbnailAborted() const;
    /**
     * @brief What is wrong with the component the files at topPath compose to, opened in a stage of
     * its own with every payload loaded: empty when it is valid.
     **/
    static QStringList validateWrittenComponent(const QString& topPath,
                                                const std::string& rootName);

    void finishThumbnailWrite(const AbortableRenderInfoPtr& job,
                              const QStringList& warnings);

    KnobStringWPtr _rootPrim;
    KnobBoolWPtr _classInherits;
    KnobBoolWPtr _instanceable;
    KnobBoolWPtr _setDefaultVariants;
    KnobChoiceWPtr _defaultGeometryVariant;
    KnobChoiceWPtr _defaultMaterialVariant;
    KnobStringWPtr _assetName;
    KnobStringWPtr _assetVersion;
    KnobOutputFileWPtr _location;
    KnobStringWPtr _payloadLayer;
    KnobStringWPtr _geometryLayer;
    KnobStringWPtr _materialLayer;
    KnobStringWPtr _extraLayer;
    KnobChoiceWPtr _pathMode;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;
    KnobBoolWPtr _exportLiveTextures;
    KnobBoolWPtr _variantLayers;
    KnobStringWPtr _variantLayersSet;
    KnobStringWPtr _variantLayersDirectory;
    KnobBoolWPtr _recordDependencies;
    KnobChoiceWPtr _thumbnailMode;
    KnobFileWPtr _thumbnailFile;
    KnobIntWPtr _thumbnailFrame;
    KnobDoubleWPtr _thumbnailYaw;
    KnobDoubleWPtr _thumbnailPitch;
    KnobDoubleWPtr _thumbnailPadding;
    KnobChoiceWPtr _thumbnailRenderer;
    KnobIntWPtr _thumbnailResolution;
    KnobStringWPtr _thumbnailCamera;
    KnobBoolWPtr _thumbnailDefaultLights;
    KnobChoiceWPtr _thumbnailBackground;
    KnobColorWPtr _thumbnailBackgroundColor;
    KnobButtonWPtr _writeThumbnailButton;
    std::atomic<bool> _menuRefreshPending;
    SceneMenuRefresh _menuRefresh;
    SceneWorker _thumbnailWorker;
    mutable std::mutex _thumbnailLock;
    // The latest thumbnail write's abort flag; its result is applied only while it is this one.
    AbortableRenderInfoPtr _thumbnailJob;

    // The parts last flattened and what validating them found; defined with USD in the source
    // file.
    struct Memo;
    std::unique_ptr<Memo> _memo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDComponentOutput_h
