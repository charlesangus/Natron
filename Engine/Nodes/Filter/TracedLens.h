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

#ifndef Engine_Nodes_Filter_TracedLens_h
#define Engine_Nodes_Filter_TracedLens_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Global/Enums.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Optics/ApertureKnobs.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/LensKnobs.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/ViewIdx.h"

#define kTracedLensModelProcedural "procedural"
#define kTracedLensParamCharacter "lensCharacter"
#define kTracedLensParamColour "lensColour"
#define kTracedLensParamClipSoftness "lensClipSoftness"
#define kTracedLensParamClampToLens "clampToLens"
#define kTracedLensParamQuality "lensQuality"
#define kTracedLensParamQualityHigh "high"
#define kTracedLensParamQualityDraft "draft"
#define kTracedLensParamDistortion "lensDistortion"
#define kTracedLensParamAnamorphicPlate "anamorphicPlate"
#define kTracedLensParamAnamorphicPlateAuto "auto"
#define kTracedLensParamAnamorphicPlateSqueezed "squeezed"
#define kTracedLensParamAnamorphicPlateDesqueezed "desqueezed"
#define kTracedLensParamBreathing "lensBreathing"
#define kTracedLensParamLateralCA "lensLateralCA"
#define kTracedLensParamVignetting "lensVignetting"
#define kTracedLensParamVignettingSpread "lensVignettingSpread"
#define kTracedLensParamVignettingMode "lensVignettingMode"
#define kTracedLensParamVignettingModeRelative "relative"
#define kTracedLensParamVignettingModeAbsolute "absolute"
#define kTracedLensParamDiagram "lensDiagram"

NATRON_NAMESPACE_ENTER

class KnobReader;

/**
 * @brief A traced lens's settings: the table to trace, how far its kernels depart from the ideal
 * lens, and whether a lens that cannot open to the F-Stop also shrinks the blur to its widest stop.
 **/
struct TracedLensSettings {
    bool enabled = false;
    // Anamorphic Plate: how an anamorphic lens's image was captured.
    enum class Plate {
        Auto,
        Squeezed,
        Desqueezed,
    };
    Plate plate = Plate::Auto;
    // Whether the plate is desqueezed once Auto is resolved from the pixel aspect; only an
    // anamorphic table's squeeze makes a difference.
    bool desqueezed = false;
    LensTrace::LensTableParams table;
    double character = 1.;
    // Feathers the rims' cut over this fraction of the kernel's radius; 0 cuts it hard.
    double clipSoftness = 0.;
    bool clampToLens = false;
    // Turns each traced kernel half a turn about its centre.
    bool flipInternals = false;
    // Rounds each kernel's weights coarsely (BokehTracedParams::fastRounding) for fewer gather runs.
    bool fastKernels = false;
    // The image stages' amounts, applied after the defocus.
    LensTrace::LensStageAmounts stages;
    // The filter in front of the lens, weighting each stop point of every kernel; its Image's pixels are read at render time.
    BokehFrontFilter frontFilter;
    // The Front Filter's image is the lens table's pupil phase (table.terms.phase) rather than a
    // transmission: it darkens nothing and sets no front filter.
    bool pupilPhase = false;
};

/**
 * @brief The traced lens controls of a defocus node: the shared lens selection with a Procedural
 * model first, then Lens Character, Lens Clip Softness, Lens Colour, Clamp To Lens and Lens Quality, and the image
 * stages' Lens Distortion, Lens Breathing, Lens Lateral CA, Lens Vignetting, Lens Vignetting Spread
 * and Lens Vignetting Mode.
 **/
class TracedLensKnobs {
public:
    void create(KnobHolder* holder,
                const KnobPagePtr& page,
                const Optics::ApertureKnobs& aperture);

    /// Whether the Lens Model traces a lens rather than drawing the Kernel Type's shape.
    bool traced(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /**
     * @brief Enables settings and reads the image stages' amounts and every knob of the table into it but its geometry: focal
     * length, f-number, focus distance and field radius are the caller's. Anamorphic Plate's Auto
     * is resolved with the output format's pixelAspect: a plate with a pixel aspect other than 1 is
     * squeezed, one of 1 desqueezed.
     **/
    void read(const KnobReader& reader,
              TracedLensSettings* settings,
              double pixelAspect) const;

    /**
     * @brief Enables the knobs that apply under the Lens Model and, with imageKernel, none of
     * them; with a traced lens, disables the procedural aberrations it replaces. Returns whether
     * the lens is traced.
     **/
    bool refresh(KnobHolder* holder,
                 bool imageKernel) const;

    /// Lets the lens browser's previews read the node's settings; see TracedLensPreview.
    void setPreviewSettings(const Optics::LensKnobs::PreviewSettingsSource& source)
    {
        _lensKnobs.setPreviewSettings(source);
    }

    /**
     * @brief Adds the Lens Diagram knob to page, which draws provider's data. The holder calls
     * refreshDiagram() when what the provider reads changes, and releaseDiagram() first in its
     * destructor. provider runs on a worker thread.
     **/
    void createDiagram(KnobHolder* holder,
                       const KnobPagePtr& page,
                       const std::function<Optics::LensDiagramData(double time)>& provider) const;

    /// Drops the provider, waiting for a read of it in progress.
    void releaseDiagram(KnobHolder* holder) const;

    /// Shows the Lens Diagram only with a traced lens, and has it read its data again.
    void refreshDiagram(KnobHolder* holder,
                        bool traced) const;

    /// Has the Lens Diagram read its data again.
    void requestDiagramRefresh(KnobHolder* holder) const;

    /**
     * @brief Whether k is named in inputs, the knobs outside the lens selection whose value the
     * holder's provider reads, or is the Lens Coverage. The lens selection's own knobs reach the
     * diagram through knobChanged() and refreshDiagram().
     **/
    static bool affectsDiagram(const KnobI* k,
                               std::initializer_list<const char*> inputs) WARN_UNUSED_RETURN;

    /// Forwards to the lens selection's knobChanged(); true when k is one of its knobs.
    bool knobChanged(KnobI* k) const;

    /**
     * @brief How near the selected lens focuses at table's focal length, as a table's build
     * focuses it. For a negative Filmback Offset in table, reach's sensorLimitMm is the table
     * cache's traced limit: traced here when effect is rendering off the user interface's thread,
     * else only when already known. False when the lens cannot be read or has no paraxial focus.
     **/
    bool focusReach(const EffectInstance* effect,
                    const KnobReader& reader,
                    const LensTrace::LensTableParams& table,
                    LensTrace::LensFocusReach* reach) const WARN_UNUSED_RETURN;

    /**
     * @brief Into *clamp, the focus clamp a traced render at table's focus reports, from what is known
     * without tracing or waiting: the cached table's own clamp, or else an unclamped one when the
     * lens's paraxial reach and the cached sensor limit show the focus needs no hold. False when
     * neither settles it, so that a caller on any thread can refresh the render's warning.
     **/
    bool knownFocusClamp(const KnobReader& reader,
                         const LensTrace::LensTableParams& table,
                         LensTrace::LensFocusClamp* clamp) const WARN_UNUSED_RETURN;

    /**
     * @brief What a lens diagram draws for the selected lens as table's geometry and terms set it,
     * with the field coverage the node's kernels are looked up under. Invalid when the lens cannot
     * be read, scaled or focused.
     **/
    Optics::LensDiagramData diagramData(const KnobReader& reader,
                                        const LensTrace::LensTableParams& table,
                                        double coverage) const WARN_UNUSED_RETURN;

    /**
     * @brief The table of the selected lens with table's parameters, traced on a helper thread so
     * that an abort of effect's render stops it; null with *error set when the lens cannot be read
     * or traced, and with *cancelled set when the render was aborted.
     **/
    std::shared_ptr<const LensTrace::LensTable> table(const EffectInstance* effect,
                                                      double time,
                                                      ViewIdx view,
                                                      const LensTrace::LensTableParams& table,
                                                      std::string* error,
                                                      bool* cancelled) const WARN_UNUSED_RETURN;

    /**
     * @brief The table effect's passes are planned with: the traced one, waited for on a thread
     * that renders effect, and null outside a render or on the user interface's thread until
     * another render has traced it, or when the lens cannot be traced or the render was aborted.
     **/
    std::shared_ptr<const LensTrace::LensTable> planningTable(const EffectInstance* effect,
                                                              double time,
                                                              ViewIdx view,
                                                              const LensTrace::LensTableParams& table) const WARN_UNUSED_RETURN;

private:
    Optics::LensKnobs _lensKnobs;
    KnobDoubleWPtr _character;
    KnobDoubleWPtr _clipSoftness;
    KnobBoolWPtr _colour;
    KnobBoolWPtr _clampToLens;
    KnobChoiceWPtr _quality;
    KnobChoiceWPtr _plate;
    KnobDoubleWPtr _distortion;
    KnobDoubleWPtr _breathing;
    KnobDoubleWPtr _lateralCA;
    KnobDoubleWPtr _vignetting;
    KnobDoubleWPtr _vignettingSpread;
    KnobChoiceWPtr _vignettingMode;
};

/**
 * @brief A node's persistent error for a lens that cannot be traced, or warning for one traced at
 * another focus than asked, which only takes back the message it posted itself.
 **/
class TracedLensError {
public:
    /// Posts message as node's message of type, or with an empty one takes back the last one posted.
    void set(const NodePtr& node,
             const std::string& message,
             MessageTypeEnum type = eMessageTypeError);

    /// Takes back the last message posted only when it was a warning.
    void clearWarning(const NodePtr& node);

    /**
     * @brief Posts message as node's warning, or with an empty one takes back the last warning
     * posted; an error posted last stays, for only the render that finds it can take it back.
     **/
    void setWarning(const NodePtr& node,
                    const std::string& message);

private:
    std::mutex _mutex;
    std::string _error;
    MessageTypeEnum _type = eMessageTypeError;
};

/**
 * @brief Where the frame sits for a traced lens's image stages: its centre and half-diagonal, which
 * turn the stages' field radius into pixels at the render scale.
 **/
struct TracedStageGeometry {
    // The format's centre in full-resolution pixels.
    double centreX = 0.;
    double centreY = 0.;
    // The format's half-diagonal in canonical units, and the pixel aspect ratio.
    double halfDiagonal = 1.;
    double par = 1.;
    double scaleX = 1.;
    double scaleY = 1.;

    TracedStageGeometry() = default;
    TracedStageGeometry(const RectI& format,
                        double pixelAspectRatio,
                        const RenderScale& scale);
};

/// Whether any image stage's amount is set, so that a render may have to resample.
bool tracedStagesRequested(const TracedLensSettings& settings) WARN_UNUSED_RETURN;

/// The stages of table, or null when no stage is set; they may still leave the image as it is.
std::shared_ptr<const LensTrace::LensStages> tracedStages(const LensTrace::LensTable& table,
                                                          const TracedLensSettings& settings) WARN_UNUSED_RETURN;

/**
 * @brief The farthest, in field radii, the stages' pass moves a pixel, anywhere: the CPU and GPU passes
 * hold every pixel's displacement to it, so that tracedStageHalo() holds their reads at any tiling.
 **/
double tracedStageMaxDisplacement(const LensTrace::LensStages* stages) WARN_UNUSED_RETURN;

/**
 * @brief How far the stages' resampling pass reads past the pixels it writes. Without stages, which
 * is before the table is traced, the most any table's stages move the image.
 **/
void tracedStageHalo(const TracedLensSettings& settings,
                     const LensTrace::LensStages* stages,
                     const TracedStageGeometry& geometry,
                     int* haloX,
                     int* haloY);

/**
 * @brief Appends the stages' pass to list: it reads the list's result slot over window grown by its
 * halo and writes window of a new result slot, so the passes before it must compute that grown
 * window. Does nothing when no stage is set or stages is known to leave the image as it is; with no
 * stages otherwise, the pass has its halo and no work, for planning.
 **/
void appendTracedStagePass(PassList* list,
                           const TracedLensSettings& settings,
                           const std::shared_ptr<const LensTrace::LensStages>& stages,
                           const TracedStageGeometry& geometry,
                           const RectI& window);

/// The list of a render whose lens leaves nothing to defocus: just the stages' pass, or empty.
PassList tracedStagesOnlyPasses(const TracedLensSettings& settings,
                                const std::shared_ptr<const LensTrace::LensStages>& stages,
                                const TracedStageGeometry& geometry,
                                const RectI& window,
                                EdgeMode edgeMode) WARN_UNUSED_RETURN;

/// A focus at infinity, or past it, traces at a kilometre.
double tracedFocusDistanceMm(double focusMm) WARN_UNUSED_RETURN;

/**
 * @brief The warning for a table built at another focus than its params ask, because the lens
 * cannot reach theirs, or empty: a focus distance in unitName, of millimetresPerUnit, and a Filmback
 * Offset in millimetres.
 **/
std::string tracedFocusWarning(const LensTrace::LensFocusClamp& clamp,
                               double millimetresPerUnit,
                               const std::string& unitName) WARN_UNUSED_RETURN;

/**
 * @brief offsetMm held within reach: the Filmback Offset a table's build focuses at, by the
 * paraxial focus the node's own depth of field reads. A negative offset is held at reach's
 * sensorLimitMm when known, else at its paraxial smallestOffsetMm.
 **/
double tracedReachableOffsetMm(const LensTrace::LensFocusReach& reach,
                               double offsetMm) WARN_UNUSED_RETURN;

/// focusMm held within reach, as a table's build holds a focus distance.
double tracedReachableFocusMm(const LensTrace::LensFocusReach& reach,
                              double focusMm) WARN_UNUSED_RETURN;

/**
 * @brief The film back's half-diagonal in millimetres, filmBackWidthMm spanning an image of
 * imageWidth x imageHeight square pixels; half the width without an image.
 **/
double tracedFieldRadiusMm(double filmBackWidthMm,
                           double imageWidth,
                           double imageHeight) WARN_UNUSED_RETURN;

/**
 * @brief The table's relative defocus of a signed circle of confusion coc, relative to the circle
 * of a point at infinity; ±4 on coc's side when that circle is unknown.
 **/
double tracedRelativeDefocus(double cocAtInfinity,
                             double coc) WARN_UNUSED_RETURN;

/**
 * @brief The thin-lens blur radii at infinity in pixels at context's scale for a bokeh aspectRatio
 * wide, signed as the circle of confusion at infinity (negative for a virtual focus), 0 when it is
 * unknown.
 **/
void tracedRadiiAtInfinity(double cocAtInfinity,
                           double aspectRatio,
                           const PassContext& context,
                           double* radiusX,
                           double* radiusY);

/**
 * @brief The factor a desqueezed plate shortens the field positions an anamorphic traced lens's
 * kernels are looked up at along x by: the table's squeeze, and 1 on a squeezed plate and for a
 * rotationally symmetric lens. The kernels themselves are not rescaled.
 **/
double tracedDesqueeze(const LensTrace::LensTable& table,
                       const TracedLensSettings& settings) WARN_UNUSED_RETURN;

/**
 * @brief The field position, in table's field radii, that a kernel at frame position (px, py)
 * (LensAberration::cellPosition() with x divided by tracedDesqueeze()) is looked up at under the
 * lens's field coverage, and the chief ray's slope there (LensTable::chiefSlope()).
 **/
void tracedLookupField(const LensTrace::LensTable& table,
                       double coverage,
                       double px,
                       double py,
                       double* x,
                       double* y);
void tracedChiefSlope(const LensTrace::LensTable& table,
                      double coverage,
                      double px,
                      double py,
                      double* slopeX,
                      double* slopeY);

/**
 * @brief The scale of table's maps and meshes, traced at the lens's widest stop when the F-Stop
 * is wider: without Clamp To Lens, the ratio of the f-numbers, so that the blur keeps the F-Stop's
 * size.
 **/
double tracedStopScale(const LensTrace::LensTable& table,
                       const TracedLensSettings& settings) WARN_UNUSED_RETURN;

/**
 * @brief The factor a traced kernel of relative defocus u is scaled by, thin-lens radius and
 * radius at infinity alike, so that the whole extent of its on-axis kernel matches the thin-lens
 * radius it is drawn at: Manual Size sets the extent of the light, aberrations included, not the
 * defocus disc alone. The extent is the disc at Lens Character 0 and table's axialReach() at 1,
 * blended by the character between; 1 when it is unknown. It is judged on the axis because the
 * whole field's reach() may be many times larger towards and past the corners, which would shrink
 * the centre's kernel below a pixel; the kernels off the axis keep their size beside it.
 **/
double tracedManualSizeScale(const LensTrace::LensTable& table,
                             const TracedLensSettings& settings,
                             double u) WARN_UNUSED_RETURN;

/**
 * @brief The largest offsets of a traced kernel of relative defocus u, thin-lens radii radiusX and
 * radiusY and radii at infinity infX and infY: where table's reach() puts all but
 * LensTable::kReachTail of the kernel's light. Without a table, the extent of maxRadius, so that a
 * region found before the lens is traced holds every kernel.
 **/
void tracedKernelCaps(const LensTrace::LensTable* table,
                      const TracedLensSettings& settings,
                      double u,
                      double radiusX,
                      double radiusY,
                      double infX,
                      double infY,
                      double maxRadius,
                      int* capX,
                      int* capY);

/**
 * @brief The runs of table's kernel through cache for relative defocus u and thin-lens radii
 * radiusX and radiusY, in cell (i, j) of lens and channel group group, of iris shape. Its spot
 * meshes scale with the radii at infinity infX and infY, its maps and meshes with
 * tracedStopScale(), and it is cut to capX and capY, which the halo holds. Null once cancelled
 * answers true while another thread builds the same kernel.
 **/
BokehRunCache::Runs tracedKernelRuns(const LensTrace::LensTable& table,
                                     const TracedLensSettings& settings,
                                     const LensAberration& lens,
                                     const BokehShapeParams& shape,
                                     BokehRunCache& cache,
                                     double u,
                                     double radiusX,
                                     double radiusY,
                                     double infX,
                                     double infY,
                                     int capX,
                                     int capY,
                                     int group,
                                     int i,
                                     int j,
                                     const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

/**
 * @brief tracedKernelRuns()'s kernel before its weights are rounded, through cache: the dense
 * weights of BokehKernel::fromTracedExact() with their halo and the centre lensCellCentre() gives
 * their runs at capX and capY. Settings' Kernel Precision does not change it. Null once cancelled
 * answers true while another thread builds the same kernel.
 **/
BokehRunCache::Dense tracedKernelDense(const LensTrace::LensTable& table,
                                       const TracedLensSettings& settings,
                                       const LensAberration& lens,
                                       const BokehShapeParams& shape,
                                       BokehRunCache& cache,
                                       double u,
                                       double radiusX,
                                       double radiusY,
                                       double infX,
                                       double infY,
                                       int capX,
                                       int capY,
                                       int group,
                                       int i,
                                       int j,
                                       const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

/**
 * @brief For tests: BokehKernel::tracedChoice() of tracedKernelDense()'s kernel, uncached, the
 * candidate Accurate Kernel Precision rounds it by.
 **/
BokehTracedChoice tracedKernelChoice(const LensTrace::LensTable& table,
                                     const TracedLensSettings& settings,
                                     const LensAberration& lens,
                                     const BokehShapeParams& shape,
                                     double u,
                                     double radiusX,
                                     double radiusY,
                                     double infX,
                                     double infY,
                                     int capX,
                                     int capY,
                                     int group,
                                     int i,
                                     int j) WARN_UNUSED_RETURN;

/**
 * @brief tracedKernelRuns()'s kernel as zdefocus_traced.slang builds it: the query its lookup and
 * build read, kQueryFloats floats, and the iris and traced settings the kernel's slice record
 * holds, whose field and chief slope the query overrides.
 **/
struct TracedGpuQuery {
    static constexpr int kQueryFloats = 16;
    float query[kQueryFloats] = {};
    BokehShapeParams shape;
    BokehTracedParams traced;
};

TracedGpuQuery tracedGpuQuery(const LensTrace::LensTable& table,
                              const TracedLensSettings& settings,
                              const LensAberration& lens,
                              const BokehShapeParams& shape,
                              double u,
                              double infX,
                              double infY,
                              int capX,
                              int capY,
                              int group,
                              int i,
                              int j) WARN_UNUSED_RETURN;

/**
 * @brief At least as many samples as the spot mesh of tracedKernelRuns()'s kernel splats, for
 * thin-lens radii radiusX and radiusY, the float rounding of a device's count included; 0 when the
 * kernel is not drawn from a mesh.
 **/
uint64_t tracedMeshSamplesBound(const LensTrace::LensTable& table,
                                const TracedLensSettings& settings,
                                const LensAberration& lens,
                                const BokehShapeParams& shape,
                                double u,
                                double radiusX,
                                double radiusY,
                                double infX,
                                double infY,
                                int capX,
                                int capY,
                                int group,
                                int i,
                                int j) WARN_UNUSED_RETURN;

/**
 * @brief tracedGpuQuery() and, into *meshSamples, tracedMeshSamplesBound() of one kernel, from
 * one request.
 **/
TracedGpuQuery tracedGpuQueryAndMeshBound(const LensTrace::LensTable& table,
                                          const TracedLensSettings& settings,
                                          const LensAberration& lens,
                                          const BokehShapeParams& shape,
                                          double u,
                                          double radiusX,
                                          double radiusY,
                                          double infX,
                                          double infY,
                                          int capX,
                                          int capY,
                                          int group,
                                          int i,
                                          int j,
                                          uint64_t* meshSamples) WARN_UNUSED_RETURN;

/**
 * @brief A defocus node's settings as the lens browser's bokeh preview reads them: its traced lens
 * settings, the table's focal length, f-number, focus distance and field radius filled in whatever
 * the Lens Model, and its iris and aspect ratio.
 **/
struct TracedLensPreview
    : Optics::LensPreviewSettings {
    TracedLensSettings settings;
    BokehShapeParams iris;
    double aspectRatio = 1.;
    // The unit direction from the frame's centre to its top-right corner.
    double cornerX = 0.70710678118654752;
    double cornerY = 0.70710678118654752;
};

/**
 * @brief The red, green and blue kernels of a highlight at infinity seen through lens with
 * preview's settings, one triple per field radius in rhos (0 on axis, 1 at the corner), drawn as
 * tracedKernelRuns() draws them at a thin-lens radius of radius pixels and cut to maxHalo pixels
 * from the centre. The table is traced at Draft quality whatever the node's Lens Quality, so that
 * the preview comes quickly. Without Lens Colour the three kernels are the same. False with
 * *error set when the lens cannot be traced, and with *error empty when cancelled() returned true.
 **/
bool tracedPreviewKernels(const Optics::Prescription& lens,
                          const TracedLensPreview& preview,
                          const std::vector<double>& rhos,
                          double radius,
                          int maxHalo,
                          const std::function<bool()>& cancelled,
                          std::vector<std::array<BokehKernel, 3>>* kernels,
                          std::string* error);

/**
 * @brief What a side input's map or image was read from: the input's render hash, the time, view and
 * mipmap level it was fetched at, and the two numbers of the reader's own that shape the result.
 **/
struct SideInputReadKey {
    U64 hash = 0;
    double time = 0.;
    int view = 0;
    unsigned int level = 0;
    double a = 0.;
    double b = 0.;

    bool operator==(const SideInputReadKey& o) const
    {
        return (hash == o.hash) && (time == o.time) && (view == o.view) && (level == o.level) && (a == o.a) && (b == o.b);
    }
};

/**
 * @brief The last value read from one side input, so that the renders and tiles of an unchanged
 * input reuse it rather than fetching and resampling it again. Thread-safe.
 **/
template <typename Value>
class SideInputReadCache {
public:
    bool find(const SideInputReadKey& key,
              Value* value) const
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (!_valid || !(_key == key)) {
            return false;
        }
        *value = _value;

        return true;
    }

    void store(const SideInputReadKey& key,
               const Value& value)
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _key = key;
        _value = value;
        _valid = true;
    }

private:
    mutable std::mutex _mutex;
    bool _valid = false;
    SideInputReadKey _key;
    Value _value;
};

/// A front filter image as readFrontFilterImage() makes it.
struct FrontFilterImageRead {
    std::shared_ptr<const std::vector<float>> image;
    int width = 0;
    int height = 0;
    uint64_t hash = 0;
    bool blocksAll = false;
};

/// The caches of the Aperture and FrontFilter inputs of one effect.
struct SideInputReadCaches {
    SideInputReadCache<std::shared_ptr<const BokehApertureMap>> apertureMap;
    SideInputReadCache<FrontFilterImageRead> frontFilter;
};

/**
 * @brief The whole region of definition, in canonical coordinates, that a render at renderLevel asks
 * of effect's Aperture or FrontFilter input inputNb at time: such an input is read at the render's
 * level unless that leaves its longer side under BokehApertureMap::kSize pixels, and is then read at
 * the finer level that still gives that many, outside the render's request. False, with *rod
 * untouched, when the input is disconnected, has no region, or is not read at renderLevel.
 **/
bool sideInputRegionAtLevel(EffectInstance& effect,
                            int inputNb,
                            double time,
                            ViewIdx view,
                            unsigned int renderLevel,
                            RectD* rod) WARN_UNUSED_RETURN;

/**
 * @brief Sets ret's regions for effect's side inputs, each paired with the region a render reads of
 * it, null when it reads none: an unread side input is dropped from ret unless one of effect's other
 * inputs is the same effect, and a read one gets its region merged in.
 **/
void setSideInputRegions(EffectInstance& effect,
                         const std::vector<std::pair<int, RectD>>& regions,
                         RoIMap* ret);

/**
 * @brief The aperture map of effect's input inputNb at time, under p's fit and rotation: its red,
 * green and blue (or its one channel) over its whole region of definition, reduced to the coarsest
 * mipmap level whose longer side keeps BokehApertureMap::kSize pixels whatever the render's level
 * renderLevel, and fetched at renderLevel when that is no coarser. *map is null when the input has
 * no image, or when cancelled() returned true between two rows. eStatusFailed when the image is not
 * float. cache, when given, keeps the last map.
 **/
StatusEnum readApertureMap(EffectInstance& effect,
                           int inputNb,
                           double time,
                           ViewIdx view,
                           unsigned int renderLevel,
                           const Optics::ApertureParams& p,
                           SideInputReadCache<std::shared_ptr<const BokehApertureMap>>* cache,
                           std::shared_ptr<const BokehApertureMap>* map,
                           const std::function<bool()>& cancelled = std::function<bool()>()) WARN_UNUSED_RETURN;

/**
 * @brief The front filter image of effect's input inputNb at time: the input's whole region of
 * definition, read as readApertureMap() reads its map, as one transmission (the mean of its colour
 * channels, clamped to 0..1) per pixel of a BokehApertureMap::kSize square, its longer side fitted
 * and centred, clear outside the image. Sets filter's image, size and hash; leaves it without an
 * image when the input has none, or when cancelled() returned true between two rows. eStatusFailed when
 * the image is not float. *blocksAll is set when the image passes no light. cache, when given, keeps
 * the last image.
 **/
StatusEnum readFrontFilterImage(EffectInstance& effect,
                                int inputNb,
                                double time,
                                ViewIdx view,
                                unsigned int renderLevel,
                                SideInputReadCache<FrontFilterImageRead>* cache,
                                BokehFrontFilter* filter,
                                bool* blocksAll,
                                const std::function<bool()>& cancelled = std::function<bool()>()) WARN_UNUSED_RETURN;

/**
 * @brief Channel channel of image over frame, frame.width() x frame.height() floats from its bottom row,
 * 0 outside the image's bounds. False, with *values cleared, when cancelled() returned true between two rows.
 **/
bool readImageChannel(const ImagePtr& image,
                      int channel,
                      const RectI& frame,
                      std::vector<float>* values,
                      const std::function<bool()>& cancelled = std::function<bool()>()) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_TracedLens_h
