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

#ifndef Engine_Nodes_Generator_LensFlare_h
#define Engine_Nodes_Generator_LensFlare_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Generator/LensFlareUsdLights.h"
#include "Engine/Nodes/Image/NativeGenerator.h"
#include "Engine/Optics/ApertureKnobs.h"
#include "Engine/Optics/Coating.h"
#include "Engine/Optics/LensKnobs.h"
#include "Engine/Optics/Spectral.h"
#include "Serialization/SerializationFwd.h"

#define PLUGINID_NATRON_LENSFLARE "LensFlare"
#define PLUGIN_MAJOR_NATRON_LENSFLARE 1

#define kLensFlareInputGhostAperture 0
#define kLensFlareInputStarburstAperture 1
#define kLensFlareInputScene 2
#define kLensFlareInputDepth 3

#define kLensFlareParamAddLight "addLight"
#define kLensFlareParamLights "lights"
#define kLensFlareParamLightPrefix "light"
#define kLensFlareParamRemoveLightPrefix "removeLight"
#define kLensFlareLightEnabledSuffix "Enabled"
#define kLensFlareLightPositionSuffix "Position"
#define kLensFlareLightIntensitySuffix "Intensity"
#define kLensFlareLightIlluminantSuffix "Illuminant"
#define kLensFlareLightTintSuffix "Tint"
#define kLensFlareDefaultIlluminant "D65"

#define kLensFlareParamSensorSize "sensorSize"
#define kLensFlareParamFStop "fStop"

#define kLensFlareParamCoatingSeed "coatingSeed"
#define kLensFlareParamRandomizeCoatings "randomizeCoatings"
#define kLensFlareParamCoatingWavelengthRange "coatingWavelengthRange"
#define kLensFlareParamCoatingIorRange "coatingIorRange"
#define kLensFlareParamCoatings "coatings"
#define kLensFlareParamCoatingSource "coatingSource"

#define kLensFlareParamWavelengths "wavelengths"
#define kLensFlareParamSubWavelengths "subWavelengths"
#define kLensFlareParamMinDivisions "minDivisions"
#define kLensFlareParamMaxDivisions "maxDivisions"
#define kLensFlareParamMinArea "minArea"
#define kLensFlareParamMinSliver "minSliver"
#define kLensFlareParamCullPercentage "cullPercentage"
#define kLensFlareParamSupersampling "supersampling"
#define kLensFlareSupersamplingNone "none"
#define kLensFlareSupersampling2x "2x"

#define kLensFlareParamIsolateGhost "isolateGhost"
#define kLensFlareParamGhost "ghost"
#define kLensFlareParamWireframe "wireframe"
#define kLensFlareParamDiagramDivisions "diagramDivisions"
#define kLensFlareParamDiagramSize "diagramSize"
#define kLensFlareDefaultDiagramDivisions 8
#define kLensFlareDefaultDiagramWidth 2048
#define kLensFlareDefaultDiagramHeight 1024

#define kLensFlareParamOutput "output"
#define kLensFlareParamLightSize "lightSize"
#define kLensFlareOutputComp "comp"
#define kLensFlareOutputFlare "flare"
#define kLensFlareOutputStarburst "starburst"
#define kLensFlareOutputGhost "ghost"
#define kLensFlareOutputGhostAperture "ghostAperture"
#define kLensFlareOutputStarburstAperture "starburstAperture"
#define kLensFlareOutputDiagram "diagram"

// The layers LensFlare produces beside RGBA, named as the Output choices that show them.
#define kLensFlareLayerFlare kLensFlareOutputFlare
#define kLensFlareLayerStarburst kLensFlareOutputStarburst
#define kLensFlareLayerGhost kLensFlareOutputGhost
#define kLensFlareLayerGhostAperture kLensFlareOutputGhostAperture
#define kLensFlareLayerStarburstAperture kLensFlareOutputStarburstAperture

#define kLensFlareGhostAperturePrefix "ghostAperture"
#define kLensFlareParamGhostDistance "ghostDistance"
#define kLensFlareParamGhostVignette "ghostVignette"
#define kLensFlareParamGhostResolution "ghostResolution"

#define kLensFlareStarburstAperturePrefix "starburstAperture"
#define kLensFlareParamStarburstScaleWithFStop "starburstScaleWithFStop"
#define kLensFlareParamStarburstScale "starburstScale"
#define kLensFlareParamStarburstIntensity "starburstIntensity"
#define kLensFlareParamStarburstBlur "starburstBlur"
#define kLensFlareParamStarburstRotation "starburstRotation"
#define kLensFlareParamStarburstRotationWeight "starburstRotationWeight"
#define kLensFlareParamStarburstVignetting "starburstVignetting"
#define kLensFlareParamStarburstResolution "starburstResolution"
#define kLensFlareParamStarburstSamples "starburstSamples"

#define kLensFlareDefaultLens "Nikon/Nikon AF Zoom-Nikkor 28-85mm f3.5-4.5"
#define kLensFlareDefaultGhostBlades 64
#define kLensFlareDefaultGhostResolution 1024
#define kLensFlareDefaultStarburstResolutionIndex 2
#define kLensFlareDefaultStarburstSamples 7
#define kLensFlareMaxStarburstSamples 12

NATRON_NAMESPACE_ENTER

struct LensFlareLightSnapshot;

// The Output choice's entries, in its order.
enum LensFlareOutputEnum {
    eLensFlareOutputComp = 0,
    eLensFlareOutputFlare,
    eLensFlareOutputStarburst,
    eLensFlareOutputGhost,
    eLensFlareOutputGhostAperture,
    eLensFlareOutputStarburstAperture,
    eLensFlareOutputDiagram,
};

inline constexpr InputSpec kLensFlareInputs[] = {
    InputSpec { .label = "Ghost Aperture", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Starburst Aperture", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Scene", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Depth", .role = InputRole::Aux, .optional = true },
};

/**
 * @brief LensFlare: ghosts of lights traced through a lens prescription, emitted as light with
 * alpha 0, plus the diffraction starburst of each light. It has no Source input; the optional Ghost
 * Aperture and Starburst Aperture inputs feed those apertures' image layers.
 *
 * Each light is a numbered group of knobs, light<N> holding light<N>Enabled, light<N>Position,
 * light<N>Intensity, light<N>Illuminant, light<N>Tint and the removeLight<N> button. Add Light
 * creates the group numbered one past the highest, and a light keeps its number for its whole
 * life: removing light 2 of 3 leaves lights 1 and 3. The hidden lights knob lists the live
 * numbers, such as "1 3"; it is what a project saves, and loading creates the groups it lists
 * before the knob values are restored into them.
 *
 * The coatings table lists one row per coatable surface of the lens. It is filled from the seed
 * and the two ranges when the lens, the seed or a range changes and by Randomize Coatings, and
 * keeps what the user edits until then; loading a project restores the saved table. The hidden
 * coatingSource knob holds what the table was last filled for.
 **/
struct LensFlareOp {
    struct Params {
        double sensorWidth;
        double fStop;
        int wavelengths;
        int subWavelengths;
        int minDivisions;
        int maxDivisions;
        double minArea;
        double minSliver;
        double cullPercentage;
        bool supersample;
        bool isolateGhost;
        int ghost;
        bool wireframe;
        int diagramDivisions;
        int diagramWidth;
        int diagramHeight;
        LensFlareOutputEnum output;
        // Degrees.
        double lightSize;
        double ghostDistance;
        double ghostVignette;
        int ghostResolution;
        bool starburstScaleWithFStop;
        double starburstScale;
        double starburstIntensity;
        double starburstBlur;
        double starburstRotation;
        double starburstRotationWeight;
        double starburstVignetting;
        int starburstResolution;
        int starburstSamples;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_LENSFLARE,
        .label = "LensFlare",
        .description = "Traces the ghosts of lights through a lens and renders them as emitted light with alpha 0.",
        .grouping = PLUGIN_GROUP_IMAGE,
        .majorVersion = PLUGIN_MAJOR_NATRON_LENSFLARE,
        .minorVersion = 0,
        .inputs = kLensFlareInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = {},
        .layers = LayerPolicy::targetSelect(),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    bool isIdentity(const Params& params) const;

    void row(const Params& params,
             const RowIO& io) const;

    GpuOpRef gpu(const Params& params) const;

    bool knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason);

    /**
     * @brief Creates the light groups serialization's lights knob lists and deletes the others,
     * so that the values it holds have knobs to be restored into.
     **/
    void onKnobsAboutToBeLoaded(KnobHolder* knobHolder,
                                const Serialization::NodeSerialization& serialization);

    /**
     * @brief The same for a preset or pasted settings applied to the existing node; the panel and
     * the Python attributes follow the new groups.
     **/
    void onPresetAboutToBeApplied(KnobHolder* knobHolder,
                                  const Serialization::NodeSerialization& serialization);

    struct LightKnobs {
        int number = 0;
        KnobGroupWPtr group;
        KnobBoolWPtr enabled;
        KnobDoubleWPtr position;
        KnobDoubleWPtr intensity;
        KnobChoiceWPtr illuminant;
        KnobColorWPtr tint;
        KnobButtonWPtr remove;
    };

    /**
     * @brief The script name of light number's knob with suffix, such as light2Position; the
     * light's group with an empty suffix.
     **/
    static std::string lightKnobName(int number,
                                     const char* suffix);

    /**
     * @brief The live lights, in increasing number.
     **/
    std::vector<LightKnobs> lights() const;

    std::vector<int> lightNumbers() const;

    /**
     * @brief Creates a light numbered one past the highest, as one undoable edit. Returns its
     * number, 0 on failure.
     **/
    int addLight();

    /**
     * @brief Deletes light number, animated or not, as one undoable edit that brings it back
     * with its values, animation and expressions.
     **/
    bool removeLight(int number);

    /**
     * @brief The coatings the table holds, one per surface of a lens with surfaceCount surfaces:
     * a surface without a row, or with a row that does not parse, has none.
     **/
    std::vector<Optics::Coating> coatings(std::size_t surfaceCount) const;

    Optics::LensKnobs lensKnobs;
    Optics::ApertureKnobs ghostAperture;
    Optics::ApertureKnobs starburstAperture;
    KnobDoubleWPtr sensorSize;
    KnobDoubleWPtr fStop;
    KnobIntWPtr wavelengths;
    KnobIntWPtr subWavelengths;
    KnobIntWPtr minDivisions;
    KnobIntWPtr maxDivisions;
    KnobDoubleWPtr minArea;
    KnobDoubleWPtr minSliver;
    KnobDoubleWPtr cullPercentage;
    KnobChoiceWPtr supersampling;
    KnobBoolWPtr isolateGhost;
    KnobIntWPtr ghost;
    KnobBoolWPtr wireframe;
    KnobIntWPtr diagramDivisions;
    KnobIntWPtr diagramSize;
    KnobChoiceWPtr output;
    KnobDoubleWPtr lightSize;
    KnobDoubleWPtr ghostDistance;
    KnobDoubleWPtr ghostVignette;
    KnobChoiceWPtr ghostResolution;
    KnobBoolWPtr starburstScaleWithFStop;
    KnobDoubleWPtr starburstScale;
    KnobDoubleWPtr starburstIntensity;
    KnobDoubleWPtr starburstBlur;
    KnobDoubleWPtr starburstRotation;
    KnobDoubleWPtr starburstRotationWeight;
    KnobDoubleWPtr starburstVignetting;
    KnobChoiceWPtr starburstResolution;
    KnobIntWPtr starburstSamples;
    KnobIntWPtr coatingSeed;
    KnobButtonWPtr randomizeCoatings;
    KnobDoubleWPtr coatingWavelengthRange;
    KnobDoubleWPtr coatingIorRange;
    KnobCoatingsWPtr coatingTable;
    KnobStringWPtr coatingSource;
    // The node's, which sees knob changes first; null outside a node.
    LensFlareUsdLights* usdLights = nullptr;

private:
    friend class LensFlareLightsCommand;

    bool createLight(int number);
    bool deleteLight(int number);
    LensFlareLightSnapshot captureLight(int number) const;
    void restoreLight(const LensFlareLightSnapshot& snapshot);
    void recordLightsEdit(const std::vector<LensFlareLightSnapshot>& removed,
                          const std::vector<LensFlareLightSnapshot>& added,
                          const std::string& text);
    void writeLightList();
    void lightsChanged();
    std::string savedLightList(const Serialization::NodeSerialization& serialization) const;
    bool syncLights(const std::vector<int>& wanted);
    // Makes the groups follow the lights knob after it was set other than by Add or Remove Light.
    void reconcileLights();
    bool isCoatingTrigger(KnobI* k) const;
    std::string coatingSourceText() const;
    void refillCoatings(bool asDefault = false);
    void randomizeCoatingSeed();

    KnobHolder* effectHolder = nullptr;
    KnobPageWPtr lightPage;
    KnobButtonWPtr addLightButton;
    KnobStringWPtr lightList;
    mutable std::mutex lightsMutex;
    std::vector<LightKnobs> lightGroups;
    bool panelRefreshPending = false;
};

static_assert(PointOp<LensFlareOp>);

/**
 * @brief What a LensFlare node's settings contribute to the lens browser's flare preview: its trace
 * and starburst parameters, its lights placed over the film as fractions of its width and height, the
 * coating seed and ranges, its apertures and the working-space matrix. Coatings are drawn again for
 * the previewed lens, whose surfaces the node's table does not describe.
 **/
struct LensFlarePreviewSettings {
    struct Light {
        double u = 0.5;
        double v = 0.5;
        double intensity = 1.;
        std::string illuminant;
        Optics::Rgb tint { 1., 1., 1. };
    };

    LensFlareOp::Params params;
    std::vector<Light> lights;
    std::uint64_t coatingSeed = 0;
    Optics::Range coatingWavelengthNm { 390., 730. };
    Optics::Range coatingIor { 1.38, 2.2 };
    Optics::ApertureParams ghostAperture;
    Optics::ApertureParams starburstAperture;
    Optics::Matrix3 xyzToWorking;
};

class LensFlareTraceCache;
class LensFlareGridCache;

/**
 * @brief The LensFlare node: a GeneratorNode over LensFlareOp whose render traces every enabled
 * light's ghosts through the lens and rasterises them into the render window. The traces of recent
 * lights are kept, keyed by everything they depend on, so a render that only changes how the
 * ghosts are drawn (intensity, colour, the ghost aperture, the window) does not trace again.
 **/
class LensFlare
    : public GeneratorNode<LensFlareOp> {
    typedef GeneratorNode<LensFlareOp> Base;

public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new LensFlare(node);
    }

    explicit LensFlare(NodePtr node);

    virtual ~LensFlare();

    /**
     * @brief How many light traces every LensFlare in the process has computed rather than found
     * in its cache.
     **/
    static std::uint64_t traceCount();

    /**
     * @brief How many times every LensFlare in the process has rasterised one light's ghosts.
     **/
    static std::uint64_t ghostRasterCount();

    /**
     * @brief How many times every LensFlare in the process has drawn the flare for a render
     * action, whatever planes it drew.
     **/
    static std::uint64_t drawCount();

    /**
     * @brief How many times every LensFlare in the process has run the CPU preprocess of one
     * light (the cull, the divisions and the grid fit), for a CPU render or a GPU one.
     **/
    static std::uint64_t preprocessCount();

    /**
     * @brief How many light traces every LensFlare in the process has recorded on a device rather
     * than found in the device's cache.
     **/
    static std::uint64_t gpuTraceCount();

    /**
     * @brief The layer that carries output, which is neither Comp nor Diagram: RGB, the
     * single-channel images repeated in all three.
     **/
    static const ImageLayerDesc& outputLayer(LensFlareOutputEnum output);

    /**
     * @brief The settings of this node a preview of another lens renders with, as the browser's
     * context carries them. Main thread only. The lights are the enabled knob lights, or one off-axis
     * light when none gives off light; the Scene input's lights and camera sensor are not read,
     * because collecting them composes the stage, which the main thread must not wait on.
     **/
    std::shared_ptr<const LensFlarePreviewSettings> previewSettings(double time,
                                                                    ViewIdx view);

    /**
     * @brief Renders the flare of context's lens as the node does, without a node, on the GPU when one
     * is usable and else on the CPU: the lights, f-stop, apertures and coatings of context.nodeSettings,
     * or one off-axis light with the node's defaults when that is empty or not a LensFlare's. It traces
     * with 3 wavelengths and at most 32 divisions. Writes width x height interleaved linear RGB, the bottom row first, and,
     * when lightPixels is given, the (x, y) pixel position of each light drawn, from the bottom left. False once
     * aborted returns true, or when the lens cannot be traced; rgb and lightPixels are then unspecified. Safe to call
     * from any thread.
     **/
    static bool renderPreview(const Optics::Prescription& lens,
                              const Optics::LensPreviewContext& context,
                              int width,
                              int height,
                              const std::function<bool()>& aborted,
                              std::vector<float>* rgb,
                              std::vector<std::pair<double, double>>* lightPixels = nullptr);

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE WARN_UNUSED_RETURN;

    // Every plane of a render comes from one drawFlare(), so they are rendered in one action.
    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The output layer knob still chooses the planes and their channels.
    virtual bool hostPlansMultiPlanarLayers() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;

    virtual void purgeCaches() OVERRIDE;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE;

    virtual void onInputChanged(int inputNo) OVERRIDE;

    virtual void onNodeHashChanged(U64 hash) OVERRIDE;

protected:
    virtual void initializeKnobs() OVERRIDE;

    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE;

    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE;

    virtual void addProducedPlanesChannels(double time,
                                           ViewIdx view,
                                           const std::list<ImageLayerDesc>& outputPlanes,
                                           ProcessChannelsPerPlaneMap* processChannelsPerPlane) OVERRIDE;

    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE WARN_UNUSED_RETURN;

    // The GPU renders every plane and Output choice but Diagram. Diagram, ghosts on a device that
    // cannot blend float attachments, and a connected Depth input render on the CPU.
    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // An aperture input is read on the GPU as the CPU reads it: its whole region of definition, in
    // the layer of its clip preferences, at the render's scale. The Scene and Depth inputs are not.
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool opRendersCustomGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool opGpuRecordsDraws(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Resolves the lights and the lens as drawFlare() does, runs the CPU preprocess of each
     * light it has no device trace for, and records on the device what the cache lacks: the
     * traces, their triangles, the ghost image and the starburst textures. An image or texture made
     * from an aperture input is left to renderOpGpu(), which records it in the region after the
     * input, without a cache. Fails, so that the CPU
     * renders and shows the error, wherever drawFlare() would set one.
     **/
    virtual StatusEnum prepareOpGpu(const GpuPrepareArgs& args,
                                    std::shared_ptr<const void>* prepared) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // One interleaved RGB buffer over the render window, row y1 first, per output to draw; null
    // skips that output's work. Comp is ghosts plus starbursts.
    struct Buffers {
        float* ghosts = nullptr;
        float* starbursts = nullptr;
        float* ghostImage = nullptr;
        float* ghostAperture = nullptr;
        float* starburstAperture = nullptr;
        float* diagram = nullptr;
    };
    /**
     * @brief Draws over args.roi into every buffer given: the ghosts and starbursts are added into
     * theirs, the other outputs overwrite theirs. False once aborted returns true.
     **/
    bool drawFlare(const RenderActionArgs& args,
                   const std::function<bool()>& aborted,
                   const Buffers& buffers);

    /**
     * @brief Where an image of size x size pixels sits when it is shown centred in the generator's
     * format, in pixels at render scale 1.
     **/
    RectI centredImageRect(double time,
                           ViewIdx view,
                           int size) const;

    /**
     * @brief The region of definition of the Ghost, aperture and Diagram outputs, in canonical
     * coordinates: the image centred in the format, or the diagram at the origin. Null for the
     * others, which keep the generator's.
     **/
    RectD outputRegion(double time,
                       ViewIdx view,
                       const LensFlareOp::Params& params) const;

    void setRenderError(const std::string& message);

    // The format the lights are placed over, in canonical coordinates.
    RectD filmFormat(double time,
                     ViewIdx view);

    /**
     * @brief The Scene input's lights, when they are used. eOutcomeFailed, with *errorMessage set,
     * on an error the node shows; eOutcomeOk with no lights when they are not used.
     **/
    LensFlareUsdLights::OutcomeEnum usdLightsAt(double time,
                                                ViewIdx view,
                                                LensFlareUsdLights::Result* result,
                                                std::string* errorMessage);

    double depthPixelAspectRatio(double time,
                                 ViewIdx view);

    /**
     * @brief usdLightsAt() for a render, each light's intensity scaled by the share of it the
     * Depth input leaves visible and the lights it hides wholly left out.
     **/
    LensFlareUsdLights::OutcomeEnum occludedUsdLights(const RenderActionArgs& args,
                                                      LensFlareUsdLights::Result* result,
                                                      std::string* errorMessage);

    // Whether a render reads the Depth input: the Scene input's lights are used and Depth Layer
    // names a channel of it.
    bool depthUsed(double time,
                   ViewIdx view,
                   ImageLayerDesc* layer,
                   int* channel);

    std::unique_ptr<LensFlareTraceCache> _traceCache;
    // The preprocessed grids of recent lights, which a GPU render traces on the device.
    std::unique_ptr<LensFlareGridCache> _gridCache;
    std::unique_ptr<LensFlareUsdLights> _usdLights;
    std::mutex _renderErrorMutex;
    std::string _renderError;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlare_h
