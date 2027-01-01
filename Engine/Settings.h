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

#ifndef NATRON_ENGINE_SETTINGS_H
#define NATRON_ENGINE_SETTINGS_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Knob.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"


#define kQSettingsSoftwareMajorVersionSettingName "SoftwareVersionMajor"

NATRON_NAMESPACE_ENTER

struct GpuDeviceSummary;
enum class AiModelTask;

// How a viewer marks an image that is out of date, in the order of the staleCueStyle choices.
enum StaleCueStyleEnum : int {
    eStaleCueStyleOff = 0,
    eStaleCueStyleSubtleOutline,
    eStaleCueStyleCornerDot
};

/*The current settings in the preferences menu.*/
class Settings
    : public KnobHolder
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum EditModeFeedbackEnum {
        eEditModeFeedbackCrosshairReveal = 0,
        eEditModeFeedbackWidgetCursor,
        eEditModeFeedbackCrosshairOnly
    };

    enum EditModeHintDisplayEnum {
        eEditModeHintDisplayBasic = 0,
        eEditModeHintDisplayAdvanced,
        eEditModeHintDisplayExpert
    };

    enum ColorTrackballWheelWidthEnum {
        eColorTrackballWheelWidthHalf = 0,
        eColorTrackballWheelWidthThird,
        eColorTrackballWheelWidthQuarter,
        eColorTrackballWheelWidthFifth
    };

    enum MonitorProfileModeEnum {
        eMonitorProfileModeAutomatic = 0,
        eMonitorProfileModeChooseFile,
        eMonitorProfileModeNone
    };

    enum RotoShapeDragRenderEnum {
        eRotoShapeDragRenderAdaptive = 0,
        eRotoShapeDragRenderAlwaysLive,
        eRotoShapeDragRenderOnRelease
    };

    // The mouse bindings of the 3D viewer's navigation and selection, named after the
    // application whose scheme they follow. Custom is whatever the shortcut editor made of them.
    enum Viewer3DNavigationEnum {
        eViewer3DNavigationNuke = 0,
        eViewer3DNavigationMaya,
        eViewer3DNavigationBlender,
        eViewer3DNavigationHoudini,
        eViewer3DNavigationCustom
    };

    // Where a drag of the 3D viewer's transform widget writes its change.
    enum Viewer3DTransformTargetEnum {
        // The knobs of the node that made the prim, else an edit node.
        eViewer3DTransformTargetOwner = 0,
        // The USDEditTransform whose panel is open, else a new one.
        eViewer3DTransformTargetOpenEdit,
        // A USDEditTransform after the viewed node, reused while the selection stays the same.
        eViewer3DTransformTargetAlwaysEdit
    };

    // What the 3D viewer's handle drags snap to while snapping is on.
    enum Viewer3DSnapModeEnum {
        // Moves land the handle on the grid; turns and scales are free.
        eViewer3DSnapModeGrid = 0,
        // Moves, turns and scales go in steps of their own size.
        eViewer3DSnapModeIncrements
    };

    // What drags in the viewer's UV view snap to while snapping is on; any number may be on at once.
    enum ViewerUVSnapTargetEnum {
        eViewerUVSnapTargetGrid = 0,
        eViewerUVSnapTargetPixel,
        eViewerUVSnapTargetTileEdge,
        eViewerUVSnapTargetPoint,
        eViewerUVSnapTargetCount
    };

    // What lights the 3D viewer's shaded mode, in the order of SceneViewportRenderer's lighting modes.
    enum Viewer3DLightingEnum {
        // The stage's lights when it has any, else a light at the camera.
        eViewer3DLightingAuto = 0,
        // Only the stage's lights: a stage with none shows as USDRender renders it, black in Storm and
        // lit by the delegate's own world in Cycles and MoonRay.
        eViewer3DLightingScene,
        // Only a light at the camera.
        eViewer3DLightingHeadlight
    };

    enum OutputStyleEnum {
        eOutputStyleArrow = 0,
        eOutputStyleNub
    };

    enum PipeShapeEnum {
        ePipeShapeStraight = 0,
        ePipeShapeBezier
    };

    enum VerticalInputNamesEnum {
        eVerticalInputNamesAlways = 0,
        eVerticalInputNamesHover
    };

    // How the node graph draws the nodes of a family; the values are the choices' indices.
    enum NodeStyleEnum {
        eNodeStyleClassic = 0,
        eNodeStyleVertical
    };

    // Where a node whose body has no room for an icon column shows its plug-in icon; the values are
    // the choices' indices.
    enum ShapedNodeIconPlacementEnum {
        eShapedNodeIconPlacementCentred = 0,
        eShapedNodeIconPlacementBeside,
        eShapedNodeIconPlacementNone
    };

    // The families of nodes that each have their own style preference.
    enum NodeFamilyEnum {
        eNodeFamilyImage = 0,
        eNodeFamilyUsd,
        eNodeFamilyGeometry
    };

    // When the 3D viewer draws boxes in place of the scene.
    enum SceneStandInModeEnum {
        eSceneStandInModeOff = 0,
        // While the view moves, when the last full frame took longer than the budget.
        eSceneStandInModeInteraction,
        // In place of every full frame.
        eSceneStandInModeAlways
    };

    // What the 3D viewer's stand-in draws a box for.
    enum SceneStandInBoxesEnum {
        // Each model prim, or each draw state row on a stage without models.
        eSceneStandInBoxesModels = 0,
        eSceneStandInBoxesRows
    };

    enum KnownHostNameEnum
    {
        eKnownHostNameNatron = 0,
        eKnownHostNameNuke,
        eKnownHostNameFusion,
        eKnownHostNameCatalyst,
        eKnownHostNameVegas,
        eKnownHostNameToxik,
        eKnownHostNameScratch,
        eKnownHostNameDustBuster,
        eKnownHostNameResolve,
        eKnownHostNameResolveLite,
        eKnownHostNameMistika,
        eKnownHostNamePablo,
        eKnownHostNameMotionStudio,
        eKnownHostNameShake,
        eKnownHostNameBaselight,
        eKnownHostNameFrameCycler,
        eKnownHostNameNucoda,
        eKnownHostNameAvidDS,
        eKnownHostNameDX,
        eKnownHostNameTitlerPro,
        eKnownHostNameNewBlueOFXBridge,
        eKnownHostNameRamen,
        eKnownHostNameTuttleOfx,
        eKnownHostNameNone,
    };

    Settings();

    virtual ~Settings()
    {
    }

    virtual bool canKnobsAnimate() const OVERRIDE FINAL
    {
        return false;
    }

    // Project digests fold in application settings such as transform concatenation and GPU use.
    virtual void onKnobContentChanged(const KnobI* knob) OVERRIDE FINAL;

    virtual bool onKnobValueChanged(KnobI* k,
                                    ValueChangedReasonEnum reason,
                                    double time,
                                    ViewSpec view,
                                    bool originatedFromMainThread) OVERRIDE FINAL;

    double getRamMaximumPercent() const;

    U64 getMaximumViewerDiskCacheSize() const;

    U64 getMaximumDiskCacheNodeSize() const;

    U64 getMaximumGeoDetailCacheSize() const;
    U64 getDiskTierSizeBytes() const;

    std::string getDiskTierLocation() const;

    static std::string defaultDiskTierLocation();

    double getUnreachableRamPercent() const;

    int getNumberOfThreads() const;

    void setNumberOfThreads(int threadsNb);

    int getNumberOfParallelRenders() const;

    void setNumberOfParallelRenders(int nb);

    int getNumberOfThreadsPerEffect() const;

    bool useGlobalThreadPool() const;

    void setUseGlobalThreadPool(bool use);

    void restorePluginSettings();

    void populateSystemFonts(const QSettings& settings, const std::vector<std::string>& fonts);

    // should settings be saved?
    void setSaveSettings(bool);

    bool getSaveSettings() const;

    ///save the settings to the application's settings
    void saveSettings(const std::vector<KnobI*>& settings, bool doWarnings, bool pluginSettings);

    void savePluginsSettings();

    void saveAllSettings();

    void saveSetting(KnobI* knob)
    {
        std::vector<KnobI*> knobs;

        knobs.push_back(knob);
        saveSettings(knobs, false, false);
    }

    ///restores the settings from disk
    void restoreSettings(bool useDefault);

    void restoreKnobsFromSettings(const KnobsVec& knobs);
    void restoreKnobsFromSettings(const std::vector<KnobI*>& knobs);

    bool isAutoPreviewOnForNewProjects() const;

    void getOpenFXPluginsSearchPaths(std::list<std::string>* paths) const;

    bool getUseStdOFXPluginsLocation() const;

    bool isRenderQueuingEnabled() const;

    void setRenderQueuingEnabled(bool enabled);

    void restoreDefault();

    int getMaximumUndoSteps() const;

    int getAutoSaveDelayMS() const;

    bool isAutoSaveEnabledForUnsavedProjects() const;

    int saveVersions() const;

    bool isSnapToNodeEnabled() const;

    bool isCreateLinkWithAnchorEnabled() const;

    bool isCheckForUpdatesEnabled() const;

    void setCheckUpdatesEnabled(bool enabled);

    int getMaxPanelsOpened() const;

    void setMaxPanelsOpened(int maxPanels);

    bool loadBundledPlugins() const;

    bool preferBundledPlugins() const;

    void getDefaultNodeColor(float *r, float *g, float *b) const;

    void getDefaultBackdropColor(float *r, float *g, float *b) const;

    int getDisconnectedArrowLength() const;

    int getPipeWidth() const;

    double getArrowheadWidth() const;

    double getArrowheadLength() const;

    int getOutputStubLength() const;

    OutputStyleEnum getOutputStyle() const;

    PipeShapeEnum getPipeShape() const;

    VerticalInputNamesEnum getVerticalInputNames() const;

    NodeStyleEnum getNodeStyle(NodeFamilyEnum family) const;

    ShapedNodeIconPlacementEnum getShapedNodeIconPlacement() const;

    void getGeneratorColor(float *r, float *g, float *b) const;
    void getReaderColor(float *r, float *g, float *b) const;
    void getWriterColor(float *r, float *g, float *b) const;
    void getColorGroupColor(float *r, float *g, float *b) const;
    void getFilterGroupColor(float *r, float *g, float *b) const;
    void getTransformGroupColor(float *r, float *g, float *b) const;
    void getTimeGroupColor(float *r, float *g, float *b) const;
    void getDrawGroupColor(float *r, float *g, float *b) const;
    void getKeyerGroupColor(float *r, float *g, float *b) const;
    void getChannelGroupColor(float *r, float *g, float *b) const;
    void getMergeGroupColor(float *r, float *g, float *b) const;
    void getViewsGroupColor(float *r, float *g, float *b) const;
    void getDeepGroupColor(float *r, float *g, float *b) const;
    void getNative3DGroupColor(float* r, float* g, float* b) const;
    void getUsd3DGroupColor(float* r, float* g, float* b) const;
    void getVDBGroupColor(float* r, float* g, float* b) const;

    void getNodeCategoryColor(NodeCategoryEnum category, float* r, float* g, float* b) const;

    void getEdgeDeepColor(float* r, float* g, float* b) const;
    void getEdgeSceneColor(float* r, float* g, float* b) const;
    void getEdgeRawColor(float* r, float* g, float* b) const;
    void getEdgeVDBColor(float* r, float* g, float* b) const;
    void getEdgeNetworkColor(float* r, float* g, float* b) const;

    /**
     * @brief The colour an edge should tint itself with for the given data kind, if any. Returns
     * false for eDataKindImage and eDataKindPolymorphic, which have no knob of their own and stay
     * untinted (the edge keeps its own default colour), leaving r/g/b untouched.
     **/
    bool getEdgeKindColor(DataKindEnum kind, float* r, float* g, float* b) const;

    /**
     * @brief Like getEdgeKindColor(), but a source node category with an edge colour of its own
     * (VDB) wins over the data kind it outputs, except for eDataKindNetwork: a network edge carries
     * no data of the category's domain.
     **/
    bool getEdgeColor(DataKindEnum kind, NodeCategoryEnum sourceCategory, float* r, float* g, float* b) const;

    /**
     * @brief The colour of the node graph lines between knobs that share a link group, the dashed lines
     * between Linked Nodes included.
     **/
    void getLinkLineColor(float* r, float* g, float* b) const;

    /**
     * @brief The colour of the node graph lines from a node to the nodes its expressions read.
     **/
    void getExpressionLineColor(float* r, float* g, float* b) const;

    bool isLinkLinesVisible() const;
    bool isExpressionLinesVisible() const;

    bool isGpuRegionOverlayEnabled() const;
    void setGpuRegionOverlayEnabled(bool enabled);

    bool getRenderOnEditingFinishedOnly() const;
    void setRenderOnEditingFinishedOnly(bool render);

    std::string getHostName() const;
    const std::string& getKnownHostName(KnownHostNameEnum e) const
    {
        return _knownHostNames[(int)e].id;
    }

    std::string getDefaultLayoutFile() const;

    /// The absolute path of the photo template chosen as Photo Default Template: empty for the
    /// built-in take, or when the chosen template's file is gone, which goes to the error log once
    /// per template. The choice keeps naming the template, so it comes back with the file.
    std::string getPhotoDefaultTemplate() const;

    // Whether the Photo Library renders take thumbnails nobody is looking at.
    bool getPhotoBackgroundThumbnails() const;
    void setPhotoBackgroundThumbnails(bool enabled);

    /// Fills the Photo Default Template menu from listPhotoTemplates(), after "Built-in Take". A
    /// chosen template whose file is gone stays chosen as a "<name> (missing)" entry.
    void refreshPhotoTemplates();

#ifdef Q_OS_WIN
    bool getEnableConsoleWindow() const;
#endif

    bool useCursorPositionIncrements() const;

    EditModeFeedbackEnum getEditModeFeedback() const;

    EditModeHintDisplayEnum getEditModeHintDisplay() const;

    bool getEditModeRotateClockwise() const;

    ColorTrackballWheelWidthEnum getColorTrackballWheelWidth() const;

    /**
     * @brief The share of the adjust panel's width the colour wheel takes: 1/2, 1/3, 1/4 or 1/5.
     **/
    double getColorTrackballWheelFraction() const;

    bool isAutoProjectFormatEnabled() const;

    // Whether creating a Read of a camera raw file in the interface adds the Develop RAW chain.
    bool isDevelopRawOnReadEnabled() const;

    // Whether the Develop RAW chain demosaics with RawNeuralDenoise instead of RawDemosaic.
    bool isDevelopRawNeuralDemosaic() const;
    // Whether the Develop RAW chain has DenoiseProfiled between RawDemosaic and RawInputColor.
    bool isDevelopRawDenoiseEnabled() const;

    ///////////////////////////////////////////////////////
    // "AI" pane
    bool isAiEnabled() const;

    // The AIDevice choice, or NATRON_AI_DEVICE when that names one of its entries.
    AiDeviceEnum getAiDevice() const;

    /**
     * @brief env, when it is the id of an AIDevice entry (auto, cpu or vulkan; any case), else
     * setting, or eAiDeviceAuto when setting names no AiDeviceEnum value.
     **/
    static AiDeviceEnum resolveAiDevice(AiDeviceEnum setting, const char* env);

    int getAiGpuIndex() const;

    // 0 lets the inference engine choose.
    int getAiThreads() const;

    /**
     * @brief Re-reads ncnn and OpenVINO into the read-only AIDetectedProviders lines.
     * Loads the libraries if AI is enabled and nothing has loaded them yet.
     **/
    void refreshAiDetectedProviders();

    // The model the user made the default for task in Preferences > AI Models, empty when none.
    std::string getAiDefaultModel(AiModelTask task) const;
    void setAiDefaultModel(AiModelTask task, const std::string& id);

    bool isAutoFixRelativeFilePathEnabled() const;

    ///////////////////////////////////////////////////////
    // "Viewers" pane
    ImageBitDepthEnum getViewersBitDepth() const;
    int getViewerTilesPowerOf2() const;
    int getCheckerboardTileSize() const;
    StaleCueStyleEnum getStaleCueStyle() const;
    bool isViewerMessagesCollapsed() const;
    int getStaleCueDelayMs() const;
    int getStaleCueHoldMs() const;

    void getCheckerboardColor1(double* r, double* g, double* b, double* a) const;
    void getCheckerboardColor2(double* r, double* g, double* b, double* a) const;
    bool isAutoProxyEnabled() const;
    void setAutoProxyEnabled(bool enabled);
    // Whether the viewer rounds its zoom to the nearest power of two rather than the nearest finer one.
    bool isViewerMipRoundingNearest() const;
    // Whether Raw Demosaic below 100% demosaics at full resolution and downscales, rather than averaging photosites.
    bool isZoomedOutDemosaicFull() const;
    unsigned int getAutoProxyMipmapLevel() const;
    int getMaxOpenedNodesViewerContext() const;

    Viewer3DNavigationEnum getViewer3DNavigation() const;

    // How long camera frustums reach and how big light icons are in the viewer's 3D view, in
    // scene units.
    double getViewer3DGuideSize() const;

    // How many times their usual size the 3D view's transform handles are drawn.
    double getViewer3DHandleSize() const;

    // Sets the preference and saves it.
    void setViewer3DHandleSize(double size);

    // The 3D view's snapping: on or off, its mode and the increments' steps. The setters save.
    bool getViewer3DSnap() const;
    void setViewer3DSnap(bool snap);
    Viewer3DSnapModeEnum getViewer3DSnapMode() const;
    void setViewer3DSnapMode(Viewer3DSnapModeEnum mode);
    // In translate units, degrees and a step of the scale factor.
    double getViewer3DSnapTranslateStep() const;
    void setViewer3DSnapTranslateStep(double step);
    double getViewer3DSnapRotateStep() const;
    void setViewer3DSnapRotateStep(double step);
    double getViewer3DSnapScaleStep() const;
    void setViewer3DSnapScaleStep(double step);
    // The UV view's snap targets, the grid spacing in uv units and the texture resolution pixel
    // snapping uses, 0 by 0 to take the UV view's texture. Snapping on or off is getViewer3DSnap(). The setters save.
    bool getViewerUVSnapTarget(ViewerUVSnapTargetEnum target) const;
    void setViewerUVSnapTarget(ViewerUVSnapTargetEnum target, bool on);
    double getViewerUVSnapGridSpacing() const;
    void setViewerUVSnapGridSpacing(double spacing);
    int getViewerUVSnapPixelWidth() const;
    int getViewerUVSnapPixelHeight() const;
    void setViewerUVSnapPixelResolution(int width, int height);
    // A new Viewer node's polygon budget knobs start from these.
    bool getViewer3DPolygonBudget() const;
    double getViewer3DPolygonLimit() const;
    bool getViewer3DLoadBudget() const;
    double getViewer3DLoadLimit() const;
    bool getViewer3DCountWholeScene() const;
    double getViewer3DCullDistance() const;
    double getViewer3DFractionDistance() const;
    double getViewer3DFractionPercent() const;
    // A ViewerInstance::BudgetBoxesEnum.
    int getViewer3DBudgetBoxes() const;

    // Sets the preference, which applies a preset's bindings to the 3D viewer's shortcuts.
    void setViewer3DNavigation(Viewer3DNavigationEnum navigation);

    bool isViewer3DNavigationKnob(const KnobI* knob) const;

    Viewer3DTransformTargetEnum getViewer3DTransformTarget() const;
    bool viewerNumberKeys() const;

    RotoShapeDragRenderEnum getRotoShapeDragRender() const;

    // What lights the viewer's 3D views, shared by all of them.
    Viewer3DLightingEnum getViewer3DLighting() const;

    // Sets the preference and saves it.
    void setViewer3DLighting(Viewer3DLightingEnum lighting);

    SceneStandInModeEnum getSceneStandInMode() const;
    // Milliseconds a full frame of the 3D viewer may take before its stand-in shows while the view moves.
    int getSceneStandInBudgetMs() const;
    SceneStandInBoxesEnum getSceneStandInBoxes() const;
    // Milliseconds the view stays still before the full frame that replaces the stand-in starts.
    int getSceneStandInRefillDelayMs() const;
    ///////////////////////////////////////////////////////

    bool areRGBPixelComponentsSupported() const;

    bool isTransformConcatenationEnabled() const;

    /**
     * @brief A digest of the knobs that change what a render produces. Project::getContentDigest()
     * folds it in, so changing one of them re-keys every node. A Settings knob read while rendering
     * must be flagged with setRenderAffecting() unless either output may serve the other.
     **/
    U64 getRenderAffectingDigest() const;

    bool isRenderAffecting(const KnobI* knob) const;

    bool useInputAForMergeAutoConnect() const;

    /**
     * @brief The OCIO environment variable as it was when Natron started. It is empty when OCIO
     * was unset, or when it was exported by a parent Natron process from its preference
     * (NATRON_OCIO_ENV_IS_PREFERENCE=1). When non-empty it overrides every project's config.
     **/
    std::string getOCIOEnvOverride() const;

    static void recaptureOCIOEnvOverrideForTests();

    /**
     * @brief The preference's built-in config URI, or the custom config file path; the Studio
     * config URI when neither is set.
     **/
    std::string getDefaultOCIOConfigSourceForNewProjects() const;

    GpuComputeModeEnum getGpuComputeMode() const;
    // The UUID id of the chosen GPU device, or "" for automatic.
    std::string getGpuDevice() const;
    std::uint64_t getGpuMemoryBudgetMB() const;
    // 0 for half the memory of the graphics card.
    std::uint64_t getGpuTextureBudgetMB() const;

    bool isAutoTurboEnabled() const;

    void setAutoTurboModeEnabled(bool e);

    bool isFileDialogEnabledForNewWriters() const;

    void getPythonGroupsSearchPaths(std::list<std::string>* templates) const;
    void appendPythonGroupsPath(const std::string& path);

    // The Asset Gallery's library folders, as entered.
    void getAssetGalleryPaths(std::list<std::string>* paths) const;
    // False when the folder, compared by canonical path, is already listed.
    bool appendAssetGalleryPath(const std::string& path);
    // Removes every entry naming the folder; false when none does.
    bool removeAssetGalleryPath(const std::string& path);
    KnobPathPtr getAssetGalleryPathsKnob() const;

    // The shared output recipe folders, in search order, as entered.
    void getRecipeFolders(std::list<std::string>* paths) const;
    KnobPathPtr getRecipeFoldersKnob() const;

    MonitorProfileModeEnum getMonitorProfileMode() const;
    // The Monitor Profile File as entered; only used in Choose File mode.
    std::string getMonitorProfileFile() const;
    KnobChoicePtr getMonitorProfileModeKnob() const;
    KnobFilePtr getMonitorProfileFileKnob() const;

    std::string getOnProjectCreatedCB();
    std::string getDefaultOnProjectLoadedCB();
    std::string getDefaultOnProjectSaveCB();
    std::string getDefaultOnProjectCloseCB();
    std::string getDefaultOnNodeCreatedCB();
    std::string getDefaultOnNodeDeleteCB();

    void setOnProjectCreatedCB(const std::string& func);
    void setOnProjectLoadedCB(const std::string& func);

    bool isLoadFromPyPlugsEnabled() const;

    bool isAutoDeclaredVariablePrintActivated() const;

    void setAutoDeclaredVariablePrintEnabled(bool enabled);

    bool isPluginIconActivatedOnNodeGraph() const;

    bool isNodeGraphAntiAliasingEnabled() const;

    void getSunkenColor(double* r, double* g, double* b) const;
    void getBaseColor(double* r, double* g, double* b) const;
    void getRaisedColor(double* r, double* g, double* b) const;
    void getSelectionColor(double* r, double* g, double* b) const;
    void getInterpolatedColor(double* r, double* g, double* b) const;
    void getKeyframeColor(double* r, double* g, double* b) const;
    void getTrackerKeyframeColor(double* r, double* g, double* b) const;
    void getExprColor(double* r, double* g, double* b) const;
    void getDrivenColor(double* r, double* g, double* b) const;
    void getTextColor(double* r, double* g, double* b) const;
    void getAltTextColor(double* r, double* g, double* b) const;
    void getTimelinePlayheadColor(double* r, double* g, double* b) const;
    void getTimelineBoundsColor(double* r, double* g, double* b) const;
    void getTimelineBGColor(double* r, double* g, double* b) const;
    void getCachedFrameColor(double* r, double* g, double* b) const;
    void getDiskCachedColor(double* r, double* g, double* b) const;
    void getCurveEditorBGColor(double* r, double* g, double* b) const;
    void getCurveEditorGridColor(double* r, double* g, double* b) const;
    void getCurveEditorScaleColor(double* r, double* g, double* b) const;
    void getDopeSheetEditorBackgroundColor(double* r, double* g, double* b) const;
    void getDopeSheetEditorRootRowBackgroundColor(double* r, double* g, double* b, double *a) const;
    void getDopeSheetEditorKnobRowBackgroundColor(double* r, double* g, double* b, double *a) const;
    void getDopeSheetEditorScaleColor(double* r, double* g, double* b) const;
    void getDopeSheetEditorGridColor(double* r, double* g, double* b) const;
    void getSliderColor(double* r, double* g, double* b) const;


    void getSEKeywordColor(double* r, double* g, double* b) const;
    void getSEOperatorColor(double* r, double* g, double* b) const;
    void getSEBraceColor(double* r, double* g, double* b) const;
    void getSEDefClassColor(double* r, double* g, double* b) const;
    void getSEStringsColor(double* r, double* g, double* b) const;
    void getSECommentsColor(double* r, double* g, double* b) const;
    void getSESelfColor(double* r, double* g, double* b) const;
    void getSENumbersColor(double* r, double* g, double* b) const;
    void getSECurLineColor(double* r, double* g, double* b) const;

    int getSEFontSize() const;
    std::string getSEFontFamily() const;

    void getPluginIconFrameColor(int *r, int *g, int *b) const;
    int getDopeSheetEditorNodeSeparationWith() const;

    bool isCopyInputImageForPluginRenderEnabled() const;

    std::string getUserStyleSheetFilePath() const;

#ifdef NATRON_DOCUMENTATION_ONLINE
    int getDocumentationSource() const;
#endif
    int getServerPort() const;
    void setServerPort(int port) const;

    QString makeHTMLDocumentation(bool genHTML) const;

    bool isAutoScrollEnabled() const;

    /**
     * @brief Fills the GPU device menu: "auto" first, then one entry per device, identified by its UUID.
     * Must be called before restoreSettings() so the saved choice can be matched.
     **/
    void populateGpuDevices(const std::vector<GpuDeviceSummary>& devices);

    void setGpuStatus(const std::string& status);

Q_SIGNALS:

    void settingChanged(KnobI* knob);

    /**
     * @brief Emitted by every saveSettings() call, even when writing to disk is turned off.
     **/
    void settingsSaved();

private:

    virtual void initializeKnobs() OVERRIDE FINAL;

    void initializeKnobsGeneral();
    void initializeKnobsThreading();
    void initializeKnobsRendering();
    void initializeKnobsGPU();
    void initializeKnobsAi();
    void initializeKnobsProjectSetup();
    // keepId stays listed, as missing, when no template has it.
    void populatePhotoTemplates(const std::string& keepId);
    void initializeKnobsDocumentation();
    void initializeKnobsUserInterface();
    void initializeKnobsColorManagement();
    void initializeKnobsCaching();
    void initializeKnobsViewers();
    void initializeKnobsNodeGraph();
    void initializeKnobsPlugins();
    void initializeKnobsPython();
    void initializeKnobsAppearance();
    void initializeKnobsGuiColors();
    void initializeKnobsCurveEditorColors();
    void initializeKnobsDopeSheetColors();
    void initializeKnobsNodeGraphColors();
    void initializeKnobsScriptEditorColors();


    void warnChangedKnobs(const std::vector<KnobI*>& knobs);

    void setCachingLabels();
    void setDefaultValues();

    bool tryLoadOpenColorIOConfig();

    KnobBoolPtr _saveSettings;


    // General
    KnobPagePtr _generalTab;
    KnobBoolPtr _checkForUpdates;
    KnobBoolPtr _autoSaveUnSavedProjects;
    KnobIntPtr _autoSaveDelay;
    KnobIntPtr _saveVersions;
    KnobChoicePtr _hostName;
    KnobStringPtr _customHostName;

    // General/Threading
    KnobPagePtr _threadingPage;
    KnobIntPtr _numberOfThreads;
    KnobIntPtr _numberOfParallelRenders;
    KnobBoolPtr _useThreadPool;
    KnobIntPtr _nThreadsPerEffect;
    KnobBoolPtr _queueRenders;

    // General/Rendering
    KnobPagePtr _renderingPage;
    KnobBoolPtr _pluginUseImageCopyForSource;
    KnobBoolPtr _activateRGBSupport;
    KnobBoolPtr _activateTransformConcatenationSupport;

    // Filled at knob creation only, so it is read without a lock.
    std::vector<KnobIPtr> _renderAffectingKnobs;

    // General/GPU
    KnobPagePtr _gpuPage;
    KnobChoicePtr _gpuComputeMode;
    KnobChoicePtr _gpuDevice;
    KnobIntPtr _gpuMemoryBudgetMB;
    KnobIntPtr _gpuTextureBudget;
    KnobStringPtr _gpuStatus;

    // AI
    KnobPagePtr _aiPage;
    KnobBoolPtr _aiEnabled;
    KnobChoicePtr _aiDevice;
    KnobIntPtr _aiGpuIndex;
    KnobIntPtr _aiThreads;
    KnobStringPtr _aiDetectedProviders;
    KnobStringPtr _aiDefaultModels;

    // General/Projects setup
    KnobPagePtr _projectsPage;
    KnobBoolPtr _firstReadSetProjectFormat;
    KnobBoolPtr _developRawOnRead;
    KnobChoicePtr _developRawDemosaic;
    KnobBoolPtr _developRawDenoise;
    KnobBoolPtr _autoPreviewEnabledForNewProjects;
    KnobBoolPtr _fixPathsOnProjectPathChanged;

    // General/Documentation
    KnobPagePtr _documentationPage;
    KnobIntPtr _wwwServerPort;
#ifdef NATRON_DOCUMENTATION_ONLINE
    KnobChoicePtr _documentationSource;
#endif

    // General/User Interface
    KnobPagePtr _uiPage;

    KnobBoolPtr _filedialogForWriters;
    KnobBoolPtr _renderOnEditingFinished;
    KnobIntPtr _maxPanelsOpened;
    KnobBoolPtr _useCursorPositionIncrements;
    KnobChoicePtr _editModeFeedback;
    KnobChoicePtr _editModeHintDisplay;
    KnobBoolPtr _editModeRotateClockwise;
    KnobChoicePtr _colorTrackballWheelWidth;
    KnobFilePtr _defaultLayoutFile;
    KnobChoicePtr _photoDefaultTemplate;
    KnobBoolPtr _photoBackgroundThumbnails;
    mutable std::mutex _photoTemplatesLoggedMissingMutex;
    mutable std::set<std::string> _photoTemplatesLoggedMissing;
#ifdef Q_OS_WIN
    KnobBoolPtr _enableConsoleWindow;
#endif

    // Color-Management
    KnobPagePtr _ocioTab;
    KnobChoicePtr _ocioConfigKnob;
    KnobFilePtr _customOcioConfigFile;
    KnobPathPtr _recipeFolders;
    KnobChoicePtr _monitorProfile;
    KnobFilePtr _monitorProfileFile;

    // Caching
    KnobPagePtr _cachingTab;
    KnobChoicePtr _cacheAdmissionPolicy;
    ///The percentage of the value held by _maxRAMPercent to dedicate to playback cache (viewer cache's in-RAM portion) only
    KnobStringPtr _maxPlaybackLabel;

    ///The percentage of the system total's RAM to dedicate to caching in theory. In practise this is limited
    ///by _unreachableRamPercent that determines how much RAM should be left free for other use on the computer
    KnobIntPtr _maxRAMPercent;
    KnobStringPtr _maxRAMLabel;

    ///The percentage of the system total's RAM you want to keep free from cache usage
    ///When the cache grows and reaches a point where it is about to cross that threshold
    ///it starts freeing the LRU entries regardless of the _maxRAMPercent and _maxPlaybackPercent
    ///A reasonable value should be set for it, allowing Natron's caches to always stay in RAM and
    ///avoid being swapped-out on disk. Assuming the user isn't using many applications at the same time,
    ///10% seems a reasonable value.
    KnobIntPtr _unreachableRAMPercent;
    KnobStringPtr _unreachableRAMLabel;

    ///The total disk space allowed for all Natron's caches
    KnobIntPtr _maxViewerDiskCacheGB;
    KnobIntPtr _maxDiskCacheNodeGB;

    /// Geometry gets its own RAM-only budget, separate from the node cache.
    KnobIntPtr _maxGeometryCacheGB;
    KnobPathPtr _diskCachePath;
    KnobPathPtr _diskTierLocation;
    KnobIntPtr _diskTierSize;
    KnobButtonPtr _wipeDiskCache;

    // Viewer
    KnobPagePtr _viewersTab;
    KnobChoicePtr _texturesMode;
    KnobIntPtr _powerOf2Tiling;
    KnobIntPtr _checkerboardTileSize;
    KnobChoicePtr _staleCueStyle;
    KnobBoolPtr _viewerMessagesCollapsed;
    KnobIntPtr _staleCueDelay;
    KnobIntPtr _staleCueHold;
    KnobColorPtr _checkerboardColor1;
    KnobColorPtr _checkerboardColor2;
    KnobBoolPtr _autoProxyWhenScrubbingTimeline;
    KnobChoicePtr _autoProxyLevel;
    KnobChoicePtr _viewerMipRounding;
    KnobChoicePtr _zoomedOutDemosaic;
    KnobIntPtr _maximumNodeViewerUIOpened;
    KnobBoolPtr _viewerNumberKeys;
    KnobChoicePtr _rotoShapeDragRender;
    KnobChoicePtr _viewer3DNavigation;
    KnobDoublePtr _viewer3DGuideSize;
    KnobDoublePtr _viewer3DHandleSize;
    KnobBoolPtr _viewer3DSnap;
    KnobChoicePtr _viewer3DSnapMode;
    KnobDoublePtr _viewer3DSnapTranslateStep;
    KnobDoublePtr _viewer3DSnapRotateStep;
    KnobDoublePtr _viewer3DSnapScaleStep;
    KnobBoolPtr _viewerUVSnapGrid;
    KnobBoolPtr _viewerUVSnapPixel;
    KnobBoolPtr _viewerUVSnapTileEdge;
    KnobBoolPtr _viewerUVSnapPoint;
    KnobDoublePtr _viewerUVSnapGridSpacing;
    KnobIntPtr _viewerUVSnapPixelWidth;
    KnobIntPtr _viewerUVSnapPixelHeight;
    KnobBoolPtr _viewer3DPolygonBudget;
    KnobDoublePtr _viewer3DPolygonLimit;
    KnobBoolPtr _viewer3DLoadBudget;
    KnobDoublePtr _viewer3DLoadLimit;
    KnobBoolPtr _viewer3DCountWholeScene;
    KnobDoublePtr _viewer3DCullDistance;
    KnobDoublePtr _viewer3DFractionDistance;
    KnobDoublePtr _viewer3DFractionPercent;
    KnobChoicePtr _viewer3DBudgetBoxes;
    KnobChoicePtr _viewer3DTransformTarget;
    KnobChoicePtr _viewer3DLighting;
    KnobChoicePtr _sceneStandInMode;
    KnobIntPtr _sceneStandInBudget;
    KnobChoicePtr _sceneStandInBoxes;
    KnobIntPtr _sceneStandInRefillDelay;

    // Nodegraph
    KnobPagePtr _nodegraphTab;
    KnobBoolPtr _autoScroll;
    KnobBoolPtr _autoTurbo;
    KnobBoolPtr _snapNodesToConnections;
    KnobBoolPtr _createLinkWithAnchor;
    KnobIntPtr _maxUndoSteps;
    KnobIntPtr _pipeWidth;
    KnobDoublePtr _arrowheadWidth;
    KnobDoublePtr _arrowheadLength;
    KnobIntPtr _disconnectedArrowLength;
    KnobIntPtr _outputStubLength;
    KnobChoicePtr _outputStyle;
    KnobSeparatorPtr _nodeStylesSeparator;
    KnobChoicePtr _pipeShape;
    KnobChoicePtr _imageNodeStyle;
    KnobChoicePtr _usdNodeStyle;
    KnobChoicePtr _geometryNodeStyle;
    KnobChoicePtr _verticalInputNames;
    KnobChoicePtr _shapedNodeIconPlacement;
    KnobBoolPtr _useInputAForMergeAutoConnect;
    KnobBoolPtr _showLinkLines;
    KnobBoolPtr _showExpressionLines;
    KnobBoolPtr _showGpuRegions;
    KnobBoolPtr _usePluginIconsInNodeGraph;
    KnobBoolPtr _useAntiAliasing;
    KnobSeparatorPtr _tabMenuSeparator;
    KnobChoicePtr _tabMenuSearchModes;
    KnobBoolPtr _tabMenuScroll;

    // Plugins
    KnobPagePtr _pluginsTab;
    KnobPathPtr _extraPluginPaths;
    KnobBoolPtr _useStdOFXPluginsLocation;
    KnobPathPtr _templatesPluginPaths;
    KnobPathPtr _assetGalleryPaths;
    KnobBoolPtr _preferBundledPlugins;
    KnobBoolPtr _loadBundledPlugins;

    // Python
    KnobPagePtr _pythonPage;
    KnobStringPtr _onProjectCreated;
    KnobStringPtr _defaultOnProjectLoaded;
    KnobStringPtr _defaultOnProjectSave;
    KnobStringPtr _defaultOnProjectClose;
    KnobStringPtr _defaultOnNodeCreated;
    KnobStringPtr _defaultOnNodeDelete;
    KnobBoolPtr _loadPyPlugsFromPythonScript;
    KnobBoolPtr _echoVariableDeclarationToPython;

    // Appearance
    KnobPagePtr _appearanceTab;
    KnobChoicePtr _systemFontChoice;
    KnobIntPtr _fontSize;
    KnobFilePtr _qssFile;

    // Appearance/Main Window
    KnobPagePtr _guiColorsTab;
    KnobColorPtr _sunkenColor;
    KnobColorPtr _baseColor;
    KnobColorPtr _raisedColor;
    KnobColorPtr _selectionColor;
    KnobColorPtr _textColor;
    KnobColorPtr _altTextColor;
    KnobColorPtr _timelinePlayheadColor;
    KnobColorPtr _timelineBGColor;
    KnobColorPtr _timelineBoundsColor;
    KnobColorPtr _interpolatedColor;
    KnobColorPtr _keyframeColor;
    KnobColorPtr _trackerKeyframeColor;
    KnobColorPtr _exprColor;
    KnobColorPtr _drivenColor;
    KnobColorPtr _cachedFrameColor;
    KnobColorPtr _diskCachedFrameColor;
    KnobColorPtr _sliderColor;

    // Apprance/Curve Editor
    KnobPagePtr _curveEditorColorsTab;
    KnobColorPtr _curveEditorBGColor;
    KnobColorPtr _gridColor;
    KnobColorPtr _curveEditorScaleColor;

    // Appearance/Dope Sheet
    KnobPagePtr _dopeSheetEditorColorsTab;
    KnobColorPtr _dopeSheetEditorBackgroundColor;
    KnobColorPtr _dopeSheetEditorRootSectionBackgroundColor;
    KnobColorPtr _dopeSheetEditorKnobSectionBackgroundColor;
    KnobColorPtr _dopeSheetEditorScaleColor;
    KnobColorPtr _dopeSheetEditorGridColor;

    // Appearance/Script Editor
    KnobPagePtr _scriptEditorColorsTab;
    KnobColorPtr _curLineColor;
    KnobColorPtr _keywordColor;
    KnobColorPtr _operatorColor;
    KnobColorPtr _braceColor;
    KnobColorPtr _defClassColor;
    KnobColorPtr _stringsColor;
    KnobColorPtr _commentsColor;
    KnobColorPtr _selfColor;
    KnobColorPtr _numbersColor;
    KnobChoicePtr _scriptEditorFontChoice;
    KnobIntPtr _scriptEditorFontSize;

    // Appearance/Node Graph
    KnobPagePtr _nodegraphColorsTab;
    KnobColorPtr _defaultNodeColor;
    KnobColorPtr _defaultBackdropColor;
    KnobColorPtr _defaultGeneratorColor;
    KnobColorPtr _defaultReaderColor;
    KnobColorPtr _defaultWriterColor;
    KnobColorPtr _defaultColorGroupColor;
    KnobColorPtr _defaultFilterGroupColor;
    KnobColorPtr _defaultTransformGroupColor;
    KnobColorPtr _defaultTimeGroupColor;
    KnobColorPtr _defaultDrawGroupColor;
    KnobColorPtr _defaultKeyerGroupColor;
    KnobColorPtr _defaultChannelGroupColor;
    KnobColorPtr _defaultMergeGroupColor;
    KnobColorPtr _defaultViewsGroupColor;
    KnobColorPtr _defaultDeepGroupColor;
    KnobColorPtr _defaultNative3DGroupColor;
    KnobColorPtr _defaultUsd3DGroupColor;
    KnobColorPtr _defaultVDBGroupColor;
    KnobColorPtr _edgeDeepColor;
    KnobColorPtr _edgeSceneColor;
    KnobColorPtr _edgeRawColor;
    KnobColorPtr _edgeVDBColor;
    KnobColorPtr _edgeNetworkColor;
    KnobColorPtr _linkLineColor;
    KnobColorPtr _expressionLineColor;
    std::vector<ChoiceOption> _knownHostNames;
    bool _restoringSettings;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_SETTINGS_H
