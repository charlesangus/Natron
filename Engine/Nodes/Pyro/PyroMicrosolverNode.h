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

#ifndef Engine_Nodes_Pyro_PyroMicrosolverNode_h
#define Engine_Nodes_Pyro_PyroMicrosolverNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/ViewIdx.h"

#define kPyroMicrosolverParamUseControlField "useControlField"
#define kPyroMicrosolverParamControlField "controlField"
#define kPyroMicrosolverParamControlRange "controlRange"
#define kPyroMicrosolverParamComputeControlRange "computeControlRange"
#define kPyroMicrosolverParamRemapControlField "remapControlField"
#define kPyroMicrosolverParamControlRamp "controlRamp"
#define kPyroMicrosolverParamExportGuideField "exportGuideField"
#define kPyroMicrosolverParamStencilField "stencilField"

#define kPyroBoundParamUseBoundControl "useBoundControl"
#define kPyroBoundParamBoundDirection "boundDirection"
#define kPyroBoundParamBoundRange "boundRange"
#define kPyroBoundParamBoundControlRamp "boundControlRamp"

NATRON_NAMESPACE_ENTER

class ContentHasher;
class PyroSolver;

/** @brief What the solver gives a microsolver for the substep a step is made for, besides its knobs. */
struct PyroMicrosolverInputs {
    // Indexed by input number; null for an input that is not a side input or is not connected.
    std::vector<GeoDetailConstPtr> geometry;
    // Indexed alike and null alike: the geometry's volumes on the simulation's tiles at the substep.
    std::vector<PyroSideInputTilesConstPtr> tiles;
    // The simulated time of the substep's frame, Time Scale included; secondsPerFrame is 0 when the
    // frame rate is unknown.
    PyroFrameClock clock;
    // The simulation's field at the substep, before the stepper adds the resident fields; null when
    // the caller has none.
    const SparseTileField* field = nullptr;
};

/**
 * @brief The base of the nodes that run inside PyroSolver's substep. A microsolver joins other
 * pyro microsolvers only, through input 0, and PyroSolver collects them by walking upstream.
 **/
class PyroMicrosolverNode
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Input", .kind = eDataKindNetwork, .optional = true },
    };

    /** @brief The spec of a microsolver: a network node with input 0 as its main input, in the Pyro group. */
    static constexpr NodeSpec makeSpec(std::string_view id,
                                       std::string_view label,
                                       std::string_view description,
                                       std::string_view icon = {})
    {
        NodeSpec spec = {
            .id = id,
            .label = label,
            .description = description,
            .grouping = PLUGIN_GROUP_PYRO,
            .icon = icon,
            .outputKind = eDataKindNetwork,
            .inputs = kInputs,
        };
        spec.mainInput = 0;

        return spec;
    }

    /**
     * @brief The step that runs this node's operation for the substep at @p substepTime, its
     * parameters read at that time. Null for a node with nothing to run. Throws std::exception
     * to fail the frame.
     **/
    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const
        = 0;

    /** @brief The numbers of the inputs that carry geometry makeStep() reads. None by default. */
    virtual std::vector<int> sideInputs() const;

    /** @brief The field Export Guide Field writes: the script name followed by "_guide". */
    std::string guideFieldName() const WARN_UNUSED_RETURN;

    /**
     * @brief The field Export Guide Field has this node's step write at @p time, or empty when the
     * toggle is off there or the node has none.
     **/
    std::string guideFieldAt(double time,
                             ViewIdx view) const WARN_UNUSED_RETURN;

    virtual bool refusesInputNode(int inputNb,
                                  const Node& upstream,
                                  std::string* reason) const OVERRIDE WARN_UNUSED_RETURN;

protected:
    explicit PyroMicrosolverNode(NodePtr node);
    virtual ~PyroMicrosolverNode();

    template <typename KnobT>
    static void setKnobEnabled(const std::weak_ptr<KnobT>& knob,
                               bool enabled)
    {
        if (const std::shared_ptr<KnobT> locked = knob.lock()) {
            locked->setAllDimensionsEnabled(enabled);
        }
    }

    /**
     * @brief The Compute Range button handler: has the first PyroSolver this node's chain reaches set
     * @p range to the smallest and largest value of the field @p fieldKnob names in its solved frame
     * held in memory, or posts @p noSolverMessage on this node when the chain reaches none. Main
     * thread only.
     **/
    void computeRangeOnDownstreamSolver(const KnobStringWPtr& fieldKnob,
                                        const KnobDoubleWPtr& range,
                                        const KnobButtonWPtr& button,
                                        const std::string& noSolverMessage);

    /**
     * @brief Adds Use Control Field, Control Field, Control Range, Compute Control Range, Remap
     * Control Field and Control Ramp to @p page, with the tooltips of the three that say what the
     * control scales.
     **/
    void addControlFieldKnobs(const KnobPagePtr& page,
                              const std::string& useHint,
                              const std::string& fieldHint,
                              const std::string& rampHint);

    /** @brief Adds Export Guide Field to @p page, off by default. */
    void addExportGuideFieldKnob(const KnobPagePtr& page,
                                 const std::string& hint);

    /**
     * @brief Adds Stencil Field to @p page, empty by default. @p what names what the stencil
     * limits in the tooltip, as "buoyancy".
     **/
    void addStencilFieldKnob(const KnobPagePtr& page,
                             const std::string& what);

    /** @brief The Stencil Field knob at @p time; the default when the node has none. */
    PyroStencilSettings readStencilSettings(double time,
                                            ViewIdx view) const WARN_UNUSED_RETURN;

    /** @brief The control field knobs at @p time; the defaults when the node has none. */
    PyroControlSettings readControlSettings(double time,
                                            ViewIdx view) const WARN_UNUSED_RETURN;

    /** @brief Enables the control field knobs as Use Control Field and Remap Control Field ask. */
    void refreshControlKnobs();

    /**
     * @brief Handles a change of @p k when it is one of the control field knobs: true when it was,
     * the knobs then refreshed or the range computed.
     **/
    bool controlKnobChanged(KnobI* k) WARN_UNUSED_RETURN;

    /**
     * @brief Adds the pyroBoundKnobSpecs() knobs to @p page, each named after its stem. @p what
     * names what the bound scales in the tooltips, as "the wind".
     **/
    void addBoundControlKnobs(const KnobPagePtr& page,
                              const std::string& what);

    /** @brief pyroReadBound() of the knobs addBoundControlKnobs() added; the defaults without them. */
    PyroBoundSettings readBoundSettings(double time,
                                        ViewIdx view) const WARN_UNUSED_RETURN;

    /** @brief Enables the bound control knobs as Use Bound Control asks. */
    void refreshBoundKnobs();

    /** @brief Handles a change of @p k when it is Use Bound Control: true when it was, the knobs then refreshed. */
    bool boundKnobChanged(KnobI* k) WARN_UNUSED_RETURN;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;

    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE;

private:
    KnobBoolWPtr _useControlField;
    KnobStringWPtr _controlField;
    KnobDoubleWPtr _controlRange;
    KnobButtonWPtr _computeControlRange;
    KnobBoolWPtr _remapControlField;
    KnobParametricWPtr _controlRamp;
    KnobBoolWPtr _exportGuideField;
    KnobStringWPtr _stencilField;
    // The message computeRangeOnDownstreamSolver() last posted; main thread only.
    std::string _rangePosted;
};

/**
 * @brief The PyroSolvers @p node's chain reaches, through Dots, merges, other microsolvers and
 * groups, in the order a breadth-first walk finds them.
 **/
std::vector<std::shared_ptr<PyroSolver>> pyroSolversDownstreamOf(const NodePtr& node);

/**
 * @brief The row knobs of a bound control: Use Bound Control (off), Bound Direction (X, Y or Z; Y),
 * Bound Range ((0, 1) world units) and Bound Control Ramp (identity). @p what names what the bound
 * scales in the tooltips, as "the dissipation".
 **/
std::vector<RepeatedKnobSpec> pyroBoundKnobSpecs(const std::string& what);

/** @brief Returns the knob of a row (or node) by its stem; null when there is none. */
using PyroKnobLookup = std::function<KnobIPtr(const char* stem)>;

/** @brief The bound control pyroBoundKnobSpecs() knobs hold at @p time; the defaults for missing knobs. */
PyroBoundSettings pyroReadBound(const PyroKnobLookup& getKnob,
                                double time,
                                ViewIdx view);

/** @brief Enables Bound Direction, Bound Range and Bound Control Ramp as Use Bound Control asks. */
void pyroRefreshBoundKnobs(const PyroKnobLookup& getKnob);

/** @brief Whether @p node, seen through Dots, may join a pyro microsolver input. */
bool pyroIsMicrosolverChainNode(const Node& node);

/**
 * @brief Whether a microsolver chain input refuses @p upstream, seen through Dots; when it does,
 * @p reason says why.
 **/
bool pyroRefusesMicrosolverChainInput(const Node& upstream,
                                      std::string* reason);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroMicrosolverNode_h
