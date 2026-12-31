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

#ifndef Engine_Nodes_Geometry_VolumeKernel_h
#define Engine_Nodes_Geometry_VolumeKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoVolumeKernelBinding.h"
#include "Engine/Kernel/KernelDiagnostics.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VOLUMEKERNEL "VolumeKernel"

#define kVolumeKernelParamGroup "group"
#define kVolumeKernelParamBindEachToDensity "bindEachToDensity"
#define kVolumeKernelParamSnippet "snippet"
#define kVolumeKernelParamGridsToWrite "gridsToWrite"
#define kVolumeKernelParamCreateMissingGrids "createMissingGrids"
#define kVolumeKernelParamIterateOver "iterateOver"
#define kVolumeKernelParamActivate "activate"
#define kVolumeKernelParamSignedFloodFill "signedFloodFill"
#define kVolumeKernelParamCreateParameters "createParameters"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVolumeKernelInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = true },
    InputSpec { .label = "Second", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

inline constexpr std::string_view kVolumeKernelSearchAliases[] = { "volumewrangle", "wrangle" };

class VolumeKernel
    : public NativeEffectBase,
      public KernelSourceDiagnoser {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VOLUMEKERNEL,
        .label = "VolumeKernel",
        .description = "Run a snippet of the geometry kernel language once per active voxel of the input's VDB "
                       "primitives, reading and writing their grids by name as @density, @vel and so on. Second "
                       "is read by volumesample() and @opinput1_name. The ch functions read the node's user "
                       "parameters; Create Parameters adds the ones the snippet names. Other geometry passes "
                       "through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VolumeKernel.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVolumeKernelInputs,
        .searchAliases = kVolumeKernelSearchAliases,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VolumeKernel(node);
    }

    explicit VolumeKernel(NodePtr node);

    virtual ~VolumeKernel();

    /** @brief As geoKernelCreateParameters() for the node's snippet. Main thread only. */
    std::vector<std::string> createParameters();

    /**
     * @brief Compiles source against each run the last cook made over the input's grids, or,
     * before any cook or when it bound no grids, against a layout binding every name.
     **/
    virtual bool diagnoseKernelSource(const std::string& source,
                                      KernelCompileError& error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The grids the last cook bound on input 0, and those of input 1, by name. */
    virtual std::vector<KernelInputAttribute> kernelInputAttributes(int input) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<std::string> kernelParameterNames() const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    struct Compiled {
        std::shared_ptr<const KernelProgram> program;
        KernelCompileError error;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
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

    /** @brief The GeoKernelCookError::Capture of this node, against the runs of the last cook. */
    GeoKernelCookError::Compile captureCompile() const;

    GeoVolumeKernelSelection selection() const;
    std::shared_ptr<const Compiled> compile(const std::string& snippet,
                                            const GeoVolumeKernelLayout& layout,
                                            const GeoKernelParameters& parameters) const;

    KnobStringWPtr _group;
    KnobBoolWPtr _bindEachToDensity;
    KnobStringWPtr _snippet;
    KnobStringWPtr _gridsToWrite;
    KnobBoolWPtr _createMissingGrids;
    KnobStringWPtr _iterateOver;
    KnobChoiceWPtr _activate;
    KnobBoolWPtr _signedFloodFill;
    KnobButtonWPtr _createParameters;

    // One entry per layout key: Bind Each To Density compiles the snippet once per grid type.
    mutable std::mutex _compiledLock;
    mutable std::vector<std::pair<std::string, std::shared_ptr<const Compiled>>> _compiled;

    // The runs of the last cook, kept apart from the compile cache so a diagnosis never fills it.
    mutable std::mutex _cookedLayoutsLock;
    std::vector<GeoVolumeKernelLayout> _cookedLayouts;
    std::array<std::vector<KernelInputAttribute>, 2> _cookedGrids;

    // Bumped by every edit, which stops a run started before it even when the render carries no
    // abort information.
    std::atomic<std::uint64_t> _editGeneration { 0 };

    GeoKernelCookError _cookError;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VolumeKernel_h
