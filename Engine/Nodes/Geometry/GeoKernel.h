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

#ifndef Engine_Nodes_Geometry_GeoKernel_h
#define Engine_Nodes_Geometry_GeoKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelDiagnostics.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Geometry/GeoKernelCook.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOKERNEL "GeoKernel"

#define kGeoKernelParamSnippet "snippet"
#define kGeoKernelParamRunOver "runOver"
#define kGeoKernelParamGroup "group"
#define kGeoKernelParamCreateParameters "createParameters"

NATRON_NAMESPACE_ENTER

/** @brief A parameter a snippet reads with a ch function, in the order the snippet first names it. */
struct GeoKernelParameterCall {
    std::string name;
    // The function that first names it: "ch", "chf", "chi", "chv", "chs" or "chramp".
    std::string function;
    // Where the name first appears, 1-based.
    int line = 0;
    int column = 0;
};

/** @brief The parameters source reads through ch functions with a literal name. */
std::vector<GeoKernelParameterCall> geoKernelParameterCalls(const std::string& source);

/** @brief Why name cannot be a user parameter of holder, empty when it can. */
std::string geoKernelParameterNameProblem(const KnobHolder& holder,
                                          const std::string& name);

/**
 * @brief False, with error at the name, when snippet reads a parameter that parameters lacks and
 * that cannot be a user parameter of holder.
 **/
bool geoKernelCheckParameterNames(const KnobHolder& holder,
                                  const std::string& snippet,
                                  const GeoKernelParameters& parameters,
                                  KernelCompileError* error);

/** @brief The user parameters of holder at time, as the ch functions read them. */
GeoKernelParameters geoKernelReadParameters(const KnobHolder& holder,
                                            double time,
                                            ViewIdx view);

/** @brief The script names of the user parameters ch functions can read, without evaluating any of them. */
std::vector<std::string> geoKernelParameterNames(const KnobHolder& holder);

/** @brief The name, kernel type and class of each attribute detail holds that a kernel can read. */
std::vector<KernelInputAttribute> geoDetailInputAttributes(const GeoDetail& detail);

/**
 * @brief Adds a user parameter to effect for each name snippet reads with a ch function that the
 * effect lacks, as one undo step. Returns the names added. A name that is not already a valid
 * parameter name, or that a built-in control holds, is skipped. Main thread only.
 **/
std::vector<std::string> geoKernelCreateParameters(EffectInstance& effect,
                                                   const std::string& snippet);

/**
 * @brief The error a kernel's cook showed on its node, kept with the node hash it describes.
 *
 * The geometry cache serves a result cooked before, under its own hash, without a cook, so an
 * error from another hash would outlive the edit that fixed it, as an undo back to a good snippet
 * does. When the hash moves, a runtime error is taken back and a compile error is checked again on
 * a worker thread, whose verdict is applied only while the hash is still the one it checked.
 **/
class GeoKernelCookError {
public:
    /**
     * @brief True when the inputs it was made from compile or the snippet is blank; otherwise
     * false with the message a cook would show. Runs on a worker thread, after the effect may be
     * gone, so it holds copies of everything it reads.
     **/
    typedef std::function<bool(std::string* message)> Compile;

    /** @brief Reads the node's snippet and parameters and returns their Compile. Main thread only. */
    typedef std::function<Compile()> Capture;

    GeoKernelCookError(EffectInstance* effect,
                       const Capture& capture);

    /** @brief Shows message as the node's error and remembers the hash it describes. */
    void post(const std::string& message,
              bool compileError,
              U64 hash);

    /** @brief Forgets the error without touching the node's message. */
    void forget();

    /** @brief Call from the effect's onNodeHashChanged(). */
    void onNodeHashChanged();

private:
    void takeBack();
    void startRecheck();
    void finishRecheck(U64 hash,
                       bool compiles,
                       const std::string& message);
    void applyRecheck(U64 hash,
                      bool compiles,
                      const std::string& message);

    EffectInstance* const _effect;
    const Capture _capture;
    std::recursive_mutex _lock;
    std::string _text;
    U64 _hash = 0;
    bool _posted = false;
    bool _compile = false;
    std::atomic<bool> _refreshPending { false };
    // Main thread only. One check runs at a time; a hash move during it asks for one more after.
    bool _recheckRunning = false;
    bool _recheckAgain = false;
};

inline constexpr std::string_view kGeoKernelSearchAliases[] = { "geowrangle", "wrangle" };

inline constexpr InputSpec kGeoKernelInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = true },
    InputSpec { .label = "Second", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

class GeoKernel
    : public NativeEffectBase,
      public KernelSourceDiagnoser {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOKERNEL,
        .label = "GeoKernel",
        .description = "Run a snippet of the geometry kernel language over every point, primitive "
                       "or vertex of the input geometry, or once over the whole geometry, to read "
                       "and write its attributes and groups and edit its topology. Second reads "
                       "a second geometry. The ch functions read the node's user parameters; "
                       "Create Parameters adds the ones the snippet names.",
        .grouping = PLUGIN_GROUP_GEOMETRY_SCRIPT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoKernel.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kGeoKernelInputs,
        .geoGroupKnob = kGeoKernelParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kGeoKernelParamRunOver,
        .searchAliases = kGeoKernelSearchAliases,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoKernel(node);
    }

    explicit GeoKernel(NodePtr node);

    virtual ~GeoKernel();

    /**
     * @brief Adds a user parameter for each name the snippet reads with a ch function that the
     * node lacks, as one undo step. Returns the names added. A name that is not already a valid
     * parameter name, or that a built-in control holds, is skipped; compiling reports it. Main
     * thread only.
     **/
    std::vector<std::string> createParameters();

    /** @brief Compiles source over the Run Over class with the user parameters, as a cook would. */
    virtual bool diagnoseKernelSource(const std::string& source,
                                      KernelCompileError& error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<KernelInputAttribute> kernelInputAttributes(int input) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<std::string> kernelParameterNames() const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual const NodeSpec* nodeSpec() const OVERRIDE WARN_UNUSED_RETURN;

    /** @brief Replaces the recorded input attribute names and types with those of first and second (null for none). */
    void recordInputAttributes(const GeoDetail* first,
                               const GeoDetail* second) const;

    /** @brief Replaces only the first input's recorded attributes, for a cook that never sees the second. */
    void recordFirstInputAttributes(const GeoDetail& first) const;

    /** @brief The snippet a new node starts with. */
    virtual std::string defaultSnippet() const
    {
        return std::string();
    }

    /** @brief The kernel catalogue context the snippet compiles against. */
    virtual std::string kernelContextId() const
    {
        return "geometry";
    }

    /** @brief True to hide Run Over and always run over points. */
    virtual bool runsOverPointsOnly() const
    {
        return false;
    }

    /** @brief What a cook runs: the snippet's program and the options it runs with. */
    using KernelSetup = GeoKernelSetup;

    /**
     * @brief Fills setup as a cook at time and view sees it, @TimeInc from the solver substep
     * open on this thread, if any.
     **/
    void kernelSetup(double time,
                     ViewIdx view,
                     KernelSetup* setup) const;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    /** @brief The GeoKernelCookError::Capture of this node. */
    GeoKernelCookError::Compile captureCompile() const;

    GeoAttribClassEnum runOver() const;
    std::shared_ptr<const GeoKernelCook::Compiled> setupKernel(double time,
                                                               ViewIdx view,
                                                               KernelSetup* setup) const;

    KnobStringWPtr _snippet;
    KnobChoiceWPtr _runOver;
    KnobStringWPtr _group;
    KnobButtonWPtr _createParameters;

    GeoKernelCook _cook;

    // Names and types of the inputs of the last cook, never the geometry.
    mutable std::mutex _inputAttributesLock;
    mutable std::array<std::vector<KernelInputAttribute>, 2> _inputAttributes;

    GeoKernelCookError _cookError;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoKernel_h
