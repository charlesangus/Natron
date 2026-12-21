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

#ifndef Tests_Native_PyroMicrosolverTestSupport_h
#define Tests_Native_PyroMicrosolverTestSupport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Native/NativeGpuParity.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/Plugin.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"

#include "pyro_microsolver_test_add_spirv.h"
#endif

#define kPyroTestPushMicrosolverID "test.natron.built-in.PyroPushMicrosolver"
#define kPyroTestPushParamVelocity "velocity"
#define kPyroTestCpuOnlyMicrosolverID "test.natron.built-in.PyroCpuOnlyMicrosolver"

NATRON_NAMESPACE_ENTER

namespace pyrotest {

/** @brief A PyroStepHooks::makeMicrosolvers that gives every substep @p steps. */
inline std::function<std::vector<PyroMicrosolverStepConstPtr>(const SparseTileField&, const PyroSubstep&)>
fixedMicrosolvers(std::vector<PyroMicrosolverStepConstPtr> steps)
{
    return [steps = std::move(steps)](const SparseTileField& /*field*/,
                                      const PyroSubstep& /*sub*/) {
        return steps;
    };
}

// The CPU twin of pyro_microsolver_test.slang: each value gains value + slope * c, c being the
// voxel's coordinate inside its tile along the axis.
inline void
addRamp(float* data,
        std::size_t count,
        int axis,
        float value,
        float slope)
{
    const unsigned shift = static_cast<unsigned>(2 - axis) * 3u;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned voxel = static_cast<unsigned>(i % static_cast<std::size_t>(kSparseTileVoxels));
        const float c = static_cast<float>((voxel >> shift) & 7u);
        data[i] = data[i] + (value + slope * c);
    }
}

#ifdef NATRON_HAVE_GPU
// pyro_microsolver_test.slang's PyroMicrosolverTestParams.
struct PyroMicrosolverTestParams {
    std::uint32_t count = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
    float value = 0.f;
    float slope = 0.f;
};
static_assert(sizeof(PyroMicrosolverTestParams) == 20, "must match pyro_microsolver_test.slang");

// Registered on each runtime createRampRuntime() makes.
inline gpu::GpuKernelId gRampKernel = gpu::GpuKernelId::Count;

inline bool
createRampRuntime(std::unique_ptr<GpuParityRuntime>& rt)
{
    if (!createRuntime(rt)) {
        return false;
    }
    gpu::GpuKernelDesc d;
    d.spirv = pyro_microsolver_test_add_spirv;
    d.spirvWords = pyro_microsolver_test_add_spirv_words;
    d.entry = pyro_microsolver_test_add_entry;
    d.storageBufferCount = pyro_microsolver_test_add_storage_buffers;
    d.pushConstantBytes = pyro_microsolver_test_add_push_bytes;
    d.groupSize = { pyro_microsolver_test_add_group_size[0], pyro_microsolver_test_add_group_size[1], pyro_microsolver_test_add_group_size[2] };
    gRampKernel = rt->runtime().registerKernel(d);

    return true;
}

inline constexpr std::uint32_t kThreads = 256;
inline constexpr std::uint64_t kMaxGroupsX = 65535;

inline gpu::GpuStatus
recordRamp(gpu::GpuRecordContext& ctx,
           const gpu::GpuBuffer& data,
           std::uint64_t count,
           int axis,
           float value,
           float slope)
{
    if (count == 0) {
        return {};
    }
    PyroMicrosolverTestParams p;
    p.count = static_cast<std::uint32_t>(count);
    p.axis = static_cast<std::uint32_t>(axis);
    p.value = value;
    p.slope = slope;
    const std::uint64_t groups = std::max<std::uint64_t>((count + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    p.groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return ctx.dispatch(gRampKernel, { &data }, p,
                        { static_cast<std::uint32_t>(x) * kThreads, static_cast<std::uint32_t>(y), 1u });
}
#endif // NATRON_HAVE_GPU

// Adds value + slope * c to one velocity component, c being the face's coordinate inside its
// tile along that axis: with a slope the added velocity diverges.
class AddVelocityStep : public PyroMicrosolverStep {
public:
    AddVelocityStep(int axis,
                    float value,
                    float slope)
        : _axis(axis)
        , _value(value)
        , _slope(slope)
    {
    }

    bool writesVelocity() const override { return true; }

    bool gpuRuns(std::string* /*why*/) const override { return true; }

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& /*sub*/) const override
    {
        addRamp(field.velocityData(_axis), field.velocityTileCount() * kSparseTileVoxels, _axis, _value, _slope);
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& /*field*/,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& /*sub*/) const override
    {
        return recordRamp(recorder.context(), device.velocityData(_axis), static_cast<std::uint64_t>(device.velocityTileCount()) * kSparseTileVoxels, _axis,
                          _value, _slope);
    }
#endif

private:
    int _axis;
    float _value;
    float _slope;
};

// A step with no GPU form: gpuRuns() keeps its default.
class CpuOnlyStep : public PyroMicrosolverStep {
public:
    void applyCpu(SparseTileField& field,
                  const PyroSubstep& /*sub*/) const override
    {
        const int density = field.scalarFieldIndex(kPyroDensityField);
        addRamp(field.scalarData(density), field.tileCount() * kSparseTileVoxels, 0, 0.25f, 0.f);
    }
};

// A step the GPU does not run that gives no reason.
class SilentCpuOnlyStep : public CpuOnlyStep {
public:
    bool gpuRuns(std::string* /*why*/) const override { return false; }
};

inline constexpr int kPushSideInput = 1;

inline constexpr InputSpec kPushMicrosolverInputs[] = {
    InputSpec { .label = "Input", .kind = eDataKindNetwork, .optional = true },
    InputSpec { .label = "Side", .kind = eDataKindGeometry, .optional = true },
};

constexpr NodeSpec
pushMicrosolverSpec()
{
    NodeSpec spec = PyroMicrosolverNode::makeSpec(kPyroTestPushMicrosolverID, "Test Pyro Push Microsolver", "");
    spec.inputs = kPushMicrosolverInputs;

    return spec;
}

/**
 * @brief Adds Velocity to every y face each substep, times one plus the largest density of the
 * volume in Side, so a step made without its side input gives another result. Its GPU form runs only on a runtime
 * createRampRuntime() made, so a PyroSolver reading it must have Use GPU off.
 **/
class PushMicrosolver
    : public PyroMicrosolverNode {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new PushMicrosolver(n);
    }

    explicit PushMicrosolver(NodePtr n)
        : PyroMicrosolverNode(n)
    {
    }

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        float velocity = (float)geoKnobValueAt<double>(_velocity, 0., substepTime, view);
        if (const PyroSideInputTilesConstPtr& side = inputs.tiles.at(kPushSideInput)) {
            const SparseTileField& field = side->field();
            const int density = field.scalarFieldIndex(kPyroDensityField);
            const std::size_t count = field.tileCount() * kSparseTileVoxels;
            if ((density >= 0) && (count > 0)) {
                const float* data = field.scalarData(density);
                velocity *= 1.f + *std::max_element(data, data + count);
            }
        }

        return std::make_shared<AddVelocityStep>(1, velocity, 0.f);
    }

    virtual std::vector<int> sideInputs() const OVERRIDE FINAL
    {
        return { kPushSideInput };
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

private:
    static constexpr NodeSpec kNodeSpec = pushMicrosolverSpec();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        const KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));

        _velocity = geoAddDoubleKnob(this, page, "Velocity", kPyroTestPushParamVelocity, "", 0.5, -10., 10.);
    }

    KnobDoubleWPtr _velocity;
};

/** @brief Gives a CpuOnlyStep in frame 1, a SilentCpuOnlyStep in frame 3 and nothing to do in other frames. */
class CpuOnlyMicrosolver
    : public PyroMicrosolverNode {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new CpuOnlyMicrosolver(n);
    }

    explicit CpuOnlyMicrosolver(NodePtr n)
        : PyroMicrosolverNode(n)
    {
    }

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx /*view*/,
                                                 const PyroMicrosolverInputs& /*inputs*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (substepTime <= 1.) {
            return std::make_shared<CpuOnlyStep>();
        }
        if ((substepTime > 2.) && (substepTime <= 3.)) {
            return std::make_shared<SilentCpuOnlyStep>();
        }

        return PyroMicrosolverStepConstPtr();
    }

private:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(kPyroTestCpuOnlyMicrosolverID, "Test Pyro CPU Only Microsolver", "");

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

template <typename Microsolver>
void
registerMicrosolverOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(Microsolver::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;

        testRegisteredPluginIds().insert(node->getPluginID());
        functions.insert(std::make_pair("BuildEffect", (void (*)())&Microsolver::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);
        const QString label = QString::fromUtf8(node->getPluginLabel().c_str());
        Plugin* p = appPTR->registerPlugin(QString(), QStringList(QString::fromUtf8(PLUGIN_GROUP_OTHER)), QString::fromUtf8(node->getPluginID().c_str()), label,
                                           QString(), QStringList(), false, false, binary, false, node->getMajorVersion(), node->getMinorVersion(), false);
        // Registered after AppManager::load(), which assigns the label script names are made from.
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(label));
    });
}

inline void
registerPushMicrosolverOnce()
{
    registerMicrosolverOnce<PushMicrosolver>();
}

} // namespace pyrotest

NATRON_NAMESPACE_EXIT

#endif // Tests_Native_PyroMicrosolverTestSupport_h
