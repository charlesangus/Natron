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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoVolumeKernelBinding.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "Engine/Geo/GeoOpenVDBTools.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/Interpolation.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Kernel/KernelParser.h"

NATRON_NAMESPACE_ENTER

namespace {

namespace vdb = openvdb;

using B = KernelBaseType;
using LeafManager = vdb::tree::LeafManager<const vdb::MaskTree>;

enum class Builtin : std::int32_t {
    eP,
    eIx,
    eIy,
    eIz,
    eResx,
    eResy,
    eResz,
    eDPdx,
    eDPdy,
    eDPdz,
    eCenter,
    ePrimnum,
    eFrame,
    eTime,
    eTimeInc,
};

const std::map<std::string_view, std::pair<Builtin, B>>&
builtinTable()
{
    static const std::map<std::string_view, std::pair<Builtin, B>> table = {
        { "P", { Builtin::eP, B::eVector } },
        { "ix", { Builtin::eIx, B::eInt } },
        { "iy", { Builtin::eIy, B::eInt } },
        { "iz", { Builtin::eIz, B::eInt } },
        { "resx", { Builtin::eResx, B::eInt } },
        { "resy", { Builtin::eResy, B::eInt } },
        { "resz", { Builtin::eResz, B::eInt } },
        { "dPdx", { Builtin::eDPdx, B::eVector } },
        { "dPdy", { Builtin::eDPdy, B::eVector } },
        { "dPdz", { Builtin::eDPdz, B::eVector } },
        { "center", { Builtin::eCenter, B::eVector } },
        { "primnum", { Builtin::ePrimnum, B::eInt } },
        { "Frame", { Builtin::eFrame, B::eFloat } },
        { "Time", { Builtin::eTime, B::eFloat } },
        { "TimeInc", { Builtin::eTimeInc, B::eFloat } },
    };
    return table;
}

enum class Fn : std::uint8_t {
    eSample,
    eGradient,
    eIndex,
    ePosToIndex,
    eIndexToPos,
    eParameter,
};

struct FnEntry {
    KernelFunctionSignature signature;
    Fn fn;
};

std::vector<FnEntry>
buildFunctionTable()
{
    std::vector<FnEntry> table;
    const auto add = [&](const char* name, Fn fn, KernelType result, std::vector<KernelParameter> params) {
        FnEntry e;
        e.signature.name = name;
        e.signature.result = result;
        e.signature.params = std::move(params);
        // Ids must be unique per signature: the front end merges calls whose id, name and result match.
        e.signature.id = std::int32_t(table.size());
        e.fn = fn;
        table.push_back(std::move(e));
    };
    const KernelType i(B::eInt);
    const KernelType f(B::eFloat);
    const KernelType v(B::eVector);
    const KernelType s(B::eString);
    const auto constant = [](KernelType t) { return KernelParameter { t, true }; };
    const auto value = [](KernelType t) { return KernelParameter { t, false }; };

    for (const KernelType grid : { s, i }) {
        const std::vector<KernelParameter> params { constant(i), constant(grid), value(v) };
        // The float form comes first: it is the one taken when nothing says which result is wanted.
        add("volumesample", Fn::eSample, f, params);
        add("volumesample", Fn::eSample, v, params);
        add("volumesamplev", Fn::eSample, v, params);
        add("volumegradient", Fn::eGradient, v, params);
        add("volumeindex", Fn::eIndex, f, params);
        add("volumeindex", Fn::eIndex, v, params);
        add("volumeindexv", Fn::eIndex, v, params);
        add("volumepostoindex", Fn::ePosToIndex, v, params);
        add("volumeindextopos", Fn::eIndexToPos, v, params);
    }
    add("ch", Fn::eParameter, f, { constant(s) });
    add("chf", Fn::eParameter, f, { constant(s) });
    add("chi", Fn::eParameter, i, { constant(s) });
    add("chv", Fn::eParameter, v, { constant(s) });
    add("chs", Fn::eParameter, s, { constant(s) });
    add("chramp", Fn::eParameter, f, { constant(s), value(f) });
    return table;
}

const std::vector<FnEntry>&
functionTable()
{
    static const std::vector<FnEntry> table = buildFunctionTable();
    return table;
}

std::string
displayName(const std::string& name, std::int32_t input)
{
    return input == 0 ? "@" + name : "@opinput" + std::to_string(input) + "_" + name;
}

std::string
trimmed(const std::string& s)
{
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    const auto first = std::find_if(s.begin(), s.end(), notSpace);
    const auto last = std::find_if(s.rbegin(), s.rend(), notSpace).base();
    return first < last ? std::string(first, last) : std::string();
}

template <class GridT, class F>
bool
tryGridType(const vdb::GridBase& grid, F& f)
{
    if (!grid.isType<GridT>()) {
        return false;
    }
    f(static_cast<GridT*>(nullptr));
    return true;
}

// Calls f with a null pointer of the grid's type, for each value type the kernel reads.
template <class F>
bool
forGridType(const vdb::GridBase& grid, F&& f)
{
    return tryGridType<vdb::FloatGrid>(grid, f) || tryGridType<vdb::DoubleGrid>(grid, f)
        || tryGridType<vdb::Int32Grid>(grid, f) || tryGridType<vdb::Int64Grid>(grid, f)
        || tryGridType<vdb::BoolGrid>(grid, f) || tryGridType<vdb::Vec3SGrid>(grid, f)
        || tryGridType<vdb::Vec3DGrid>(grid, f) || tryGridType<vdb::Vec3IGrid>(grid, f);
}

template <class T>
constexpr bool kIsVec = vdb::VecTraits<T>::IsVec;

template <class T>
using ElementOf = typename vdb::VecTraits<T>::ElementType;

B
kernelTypeOf(const vdb::GridBase& grid)
{
    B type = B::eVoid;
    forGridType(grid, [&](auto* tag) {
        using T = typename std::remove_pointer_t<decltype(tag)>::ValueType;
        if constexpr (kIsVec<T>) {
            type = B::eVector;
        } else if constexpr (std::is_floating_point_v<T>) {
            type = B::eFloat;
        } else {
            type = B::eInt;
        }
    });
    return type;
}

template <class E>
E
fromDouble(double x)
{
    if constexpr (std::is_same_v<E, bool>) {
        return x != 0.;
    } else if constexpr (std::is_integral_v<E>) {
        if (!(x == x)) {
            return E(0);
        }
        if (x <= double(std::numeric_limits<E>::min())) {
            return std::numeric_limits<E>::min();
        }
        if (x >= double(std::numeric_limits<E>::max())) {
            return std::numeric_limits<E>::max();
        }
        return E(x);
    } else {
        return E(x);
    }
}

template <class T>
void
toDoubles(const T& value, double* out)
{
    if constexpr (kIsVec<T>) {
        for (int c = 0; c < 3; ++c) {
            out[c] = double(value[c]);
        }
    } else if constexpr (std::is_same_v<T, bool>) {
        out[0] = value ? 1. : 0.;
    } else {
        out[0] = double(value);
    }
}

template <class T>
T
fromDoubles(const double* in)
{
    if constexpr (kIsVec<T>) {
        using E = ElementOf<T>;
        return T(fromDouble<E>(in[0]), fromDouble<E>(in[1]), fromDouble<E>(in[2]));
    } else {
        return fromDouble<T>(in[0]);
    }
}

// Reads one grid on one thread.
class GridReader {
public:
    virtual ~GridReader() = default;
    virtual void at(const vdb::Coord& ijk, double* out) = 0;
    // At a continuous index-space position: trilinear for floating-point values, else the nearest voxel.
    virtual void sample(const vdb::Vec3d& index, double* out) = 0;
};

template <class GridT>
class TypedGridReader final : public GridReader {
public:
    explicit TypedGridReader(const GridT& grid)
        : _accessor(grid.getConstUnsafeAccessor())
    {
    }

    void at(const vdb::Coord& ijk, double* out) override
    {
        toDoubles(_accessor.getValue(ijk), out);
    }

    void sample(const vdb::Vec3d& index, double* out) override
    {
        using T = typename GridT::ValueType;
        T value;
        if constexpr (std::is_floating_point_v<ElementOf<T>>) {
            vdb::tools::BoxSampler::sample(_accessor, index, value);
        } else {
            vdb::tools::PointSampler::sample(_accessor, index, value);
        }
        toDoubles(value, out);
    }

private:
    typename GridT::ConstUnsafeAccessor _accessor;
};

// Writes one grid on one thread, a leaf at a time. Every leaf the run visits exists in the tree
// before the run starts, so workers on different leaves never change the tree's structure.
class GridWriter {
public:
    virtual ~GridWriter() = default;
    virtual void beginLeaf(const vdb::Coord& origin) = 0;
    virtual void write(const vdb::Coord& ijk, const double* in) = 0;
    // Leaves the stored value as it is, at full precision, applying only the activation rule.
    virtual void keep(const vdb::Coord& ijk) = 0;
};

template <class GridT>
class TypedGridWriter final : public GridWriter {
public:
    using TreeT = typename GridT::TreeType;
    using LeafT = typename TreeT::LeafNodeType;
    using ValueT = typename GridT::ValueType;

    TypedGridWriter(TreeT& tree, bool byValue)
        : _tree(tree)
        , _background(tree.background())
        , _byValue(byValue)
    {
    }

    void beginLeaf(const vdb::Coord& origin) override
    {
        _leaf = _tree.probeLeaf(origin);
    }

    void write(const vdb::Coord& ijk, const double* in) override
    {
        if (!_leaf) {
            return;
        }
        const vdb::Index offset = LeafT::coordToOffset(ijk);
        if (!_byValue && !_leaf->isValueOn(offset)) {
            return;
        }
        const ValueT value = fromDoubles<ValueT>(in);
        _leaf->setValueOnly(offset, value);
        if (_byValue) {
            _leaf->setActiveState(offset, !(value == _background));
        }
    }

    void keep(const vdb::Coord& ijk) override
    {
        if (!_leaf || !_byValue) {
            return;
        }
        const vdb::Index offset = LeafT::coordToOffset(ijk);
        _leaf->setActiveState(offset, !(_leaf->getValue(offset) == _background));
    }

private:
    TreeT& _tree;
    const ValueT _background;
    const bool _byValue;
    LeafT* _leaf = nullptr;
};

struct Channel {
    GeoVDBGridBaseConstPtr grid;
    int components = 1;
    std::unique_ptr<GridReader> (*makeReader)(const vdb::GridBase&) = nullptr;
};

template <class GridT>
std::unique_ptr<GridReader>
makeReader(const vdb::GridBase& grid)
{
    return std::make_unique<TypedGridReader<GridT>>(static_cast<const GridT&>(grid));
}

struct Target {
    std::string name;
    // kInvalidOffset for a grid the run creates.
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    vdb::GridBase::Ptr grid;
    std::unique_ptr<GridWriter> (*makeWriter)(vdb::GridBase&, bool) = nullptr;
    void (*prepare)(vdb::GridBase&, const LeafManager&) = nullptr;
    void (*finish)(vdb::GridBase&, bool) = nullptr;
};

template <class GridT>
std::unique_ptr<GridWriter>
makeWriter(vdb::GridBase& grid, bool byValue)
{
    return std::make_unique<TypedGridWriter<GridT>>(static_cast<GridT&>(grid).tree(), byValue);
}

template <class GridT>
void
touchLeaves(vdb::GridBase& grid, const LeafManager& leaves)
{
    typename GridT::TreeType& tree = static_cast<GridT&>(grid).tree();
    for (std::size_t k = 0; k < leaves.leafCount(); ++k) {
        tree.touchLeaf(leaves.leaf(k).origin());
    }
}

template <class GridT>
void
finishGrid(vdb::GridBase& grid, bool signedFloodFill)
{
    typename GridT::TreeType& tree = static_cast<GridT&>(grid).tree();
    vdb::tools::prune(tree);
    if constexpr (std::is_floating_point_v<typename GridT::ValueType>) {
        if (signedFloodFill && grid.getGridClass() == vdb::GRID_LEVEL_SET) {
            vdb::tools::signedFloodFill(tree);
        }
    }
}

std::string
gridName(const GeoDetail& detail, GeoOffset primitive)
{
    const std::string_view name = geoVDBName(detail, primitive);
    return name.empty() ? std::string("density") : std::string(name);
}

GeoOffset
findGrid(const GeoDetail* detail, const std::string& name)
{
    GeoOffset found = GeoIndexMap::kInvalidOffset;
    if (!detail) {
        return found;
    }
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset primitive) {
        if (found < 0 && detail->primitiveType(primitive) == eGeoPrimitiveVDB && gridName(*detail, primitive) == name) {
            found = primitive;
        }
    });
    return found;
}

GeoOffset
gridAtNumber(const GeoDetail* detail, std::int64_t number)
{
    if (!detail || number < 0 || number >= detail->primitiveMap().size()) {
        return GeoIndexMap::kInvalidOffset;
    }
    const GeoOffset primitive = detail->primitiveMap().offsetFromIndex(GeoIndex(number));
    return detail->primitiveType(primitive) == eGeoPrimitiveVDB ? primitive : GeoIndexMap::kInvalidOffset;
}

std::int32_t
toInt32(double value)
{
    return fromDouble<std::int32_t>(value);
}

struct Slot {
    const KernelProgramBinding* binding = nullptr;
    bool builtin = false;
    Builtin builtinId = Builtin::eP;
    int channel = -1;
    // The channel shares the run's voxels, so the voxel itself is read rather than sampled.
    bool direct = false;
    int target = -1;
};

struct CallSite {
    bool active = false;
    Fn fn = Fn::eSample;
    int channel = -1;
    const GeoKernelParameter* parameter = nullptr;
};

class VolumeRun;

class VolumeWorker : public KernelRunWorker {
public:
    explicit VolumeWorker(VolumeRun& run);

    std::size_t beginItem(std::size_t item) override;
    void gather(std::size_t first, int laneCount, KernelRegisters& registers) override;
    void scatter(std::size_t first, int laneCount, const KernelRegisters& registers) override;
    void endItem(std::size_t /*item*/) override { }
    void call(const KernelCall& call) override;

private:
    void read(const Slot& slot, const vdb::Coord& ijk, double* out);

    VolumeRun& _run;
    std::vector<vdb::Coord> _voxels;
    std::vector<std::unique_ptr<GridReader>> _readers;
    std::vector<std::unique_ptr<GridWriter>> _writers;
    // Per target, the register bits each lane was gathered with. Registers hold float32 and int32,
    // so a lane the snippet leaves alone is kept from the grid rather than written back from them,
    // which would round doubles and clamp 64-bit ints.
    std::vector<std::vector<std::uint32_t>> _gathered;
};

class VolumeRun : public KernelRunContext {
public:
    VolumeRun(const KernelProgram& program,
              const GeoVolumeKernelLayout& layout,
              std::span<const GeoDetail* const> inputs,
              const GeoVolumeKernelRunOptions& options);

    std::size_t itemCount() const override
    {
        return _leaves ? _leaves->leafCount() : 0;
    }

    std::unique_ptr<KernelRunWorker> createWorker() override
    {
        return std::make_unique<VolumeWorker>(*this);
    }

    void finish(GeoDetailBuilder& output);

private:
    friend class VolumeWorker;

    const GeoDetail* input(std::int64_t n) const
    {
        return n >= 0 && std::size_t(n) < _inputs.size() ? _inputs[std::size_t(n)] : nullptr;
    }

    bool written(const std::string& name) const;
    void chooseVoxels();
    int addChannel(const GeoVDBGridBaseConstPtr& grid, const std::string& what);
    int addTarget(const KernelProgramBinding& binding, const GeoVolumeKernelGrid* grid);
    void prepareSlot(const KernelProgramBinding& binding);
    void prepareCall(std::uint32_t instruction, const KernelInstruction& in);

    const KernelProgram& _program;
    const GeoVolumeKernelLayout& _layout;
    std::span<const GeoDetail* const> _inputs;
    const GeoDetail& _input;
    GeoVolumeKernelRunOptions _options;

    vdb::math::Transform::ConstPtr _transform;
    std::string _reference;
    vdb::MaskTree _mask;
    std::unique_ptr<LeafManager> _leaves;
    std::int32_t _resolution[3] = { 0, 0, 0 };
    vdb::Vec3d _center { 0., 0., 0. };
    vdb::Vec3d _dP[3];
    std::int32_t _primnum = -1;

    std::vector<Channel> _channels;
    std::vector<Target> _targets;
    std::vector<Slot> _slots;
    std::vector<CallSite> _calls;
};

VolumeRun::VolumeRun(const KernelProgram& program,
                     const GeoVolumeKernelLayout& layout,
                     std::span<const GeoDetail* const> inputs,
                     const GeoVolumeKernelRunOptions& options)
    : _program(program)
    , _layout(layout)
    , _inputs(inputs)
    , _input(*inputs[0])
    , _options(options)
    , _mask(false)
{
    chooseVoxels();
    if (!_leaves) {
        return;
    }
    for (const KernelProgramBinding& b : program.bindings) {
        prepareSlot(b);
    }
    _calls.resize(program.instructions.size());
    for (std::uint32_t k = 0; k < program.instructions.size(); ++k) {
        prepareCall(k, program.instructions[k]);
    }
}

bool
VolumeRun::written(const std::string& name) const
{
    for (const KernelProgramBinding& b : _program.bindings) {
        if (b.written && b.input == 0 && b.variable.kind == KernelVariableKind::eAttribute && b.name == name) {
            return true;
        }
    }
    return false;
}

void
VolumeRun::chooseVoxels()
{
    std::vector<const GeoVolumeKernelGrid*> visited;
    const auto usable = [](const GeoVolumeKernelGrid& g) { return g.primitive >= 0 && g.type != B::eVoid; };
    const std::string pattern = trimmed(_options.iterateOver);
    if (_layout.single || pattern.empty()) {
        for (const GeoVolumeKernelGrid& g : _layout.grids) {
            if (usable(g) && (_layout.single || written(g.name))) {
                visited.push_back(&g);
            }
        }
        if (visited.empty() && !_layout.single) {
            for (const GeoVolumeKernelGrid& g : _layout.grids) {
                if (usable(g)) {
                    visited.push_back(&g);
                }
            }
        }
    } else {
        for (const GeoVolumeKernelGrid& g : _layout.grids) {
            if (usable(g) && geoNameMatchesPattern(pattern, g.name)) {
                visited.push_back(&g);
            }
        }
        if (visited.empty()) {
            throw KernelRunError("no bound grid matches Iterate Over '" + pattern + "'");
        }
    }
    if (visited.empty()) {
        return;
    }

    const GeoVolumeKernelGrid& reference = *visited.front();
    const GeoVDBGridBaseConstPtr& referenceGrid = geoVDBGrid(_input, reference.primitive);
    _transform = referenceGrid->transformPtr();
    _reference = reference.name;
    for (const GeoVolumeKernelGrid* g : visited) {
        const vdb::GridBase& grid = *geoVDBGrid(_input, g->primitive);
        if (grid.transform() != *_transform) {
            throw KernelRunError("the grids '" + reference.name + "' and '" + g->name
                                 + "' do not share voxels, so one run cannot visit both; resample one onto the other first");
        }
        forGridType(grid, [&](auto* tag) {
            using GridT = std::remove_pointer_t<decltype(tag)>;
            _mask.topologyUnion(static_cast<const GridT&>(grid).tree());
        });
    }
    _mask.voxelizeActiveTiles();
    _leaves = std::make_unique<LeafManager>(_mask);

    vdb::CoordBBox bounds;
    if (_mask.evalActiveVoxelBoundingBox(bounds)) {
        const vdb::Coord dim = bounds.dim();
        for (int a = 0; a < 3; ++a) {
            _resolution[a] = dim[a];
        }
        _center = _transform->indexToWorld(vdb::Vec3d(bounds.min().asVec3d() + bounds.max().asVec3d()) * 0.5);
    }
    const vdb::Vec3d origin = _transform->indexToWorld(vdb::Vec3d(0., 0., 0.));
    for (int a = 0; a < 3; ++a) {
        vdb::Vec3d step(0., 0., 0.);
        step[a] = 1.;
        _dP[a] = _transform->indexToWorld(step) - origin;
    }
    _primnum = std::int32_t(_input.primitiveMap().indexFromOffset(reference.primitive));
}

int
VolumeRun::addChannel(const GeoVDBGridBaseConstPtr& grid, const std::string& what)
{
    Channel channel;
    channel.grid = grid;
    const bool known = forGridType(*grid, [&](auto* tag) {
        using GridT = std::remove_pointer_t<decltype(tag)>;
        channel.components = kIsVec<typename GridT::ValueType> ? 3 : 1;
        channel.makeReader = &makeReader<GridT>;
    });
    if (!known) {
        throw KernelRunError(what + " holds " + grid->valueType() + " values, which the kernel cannot read");
    }
    _channels.push_back(std::move(channel));
    return int(_channels.size()) - 1;
}

int
VolumeRun::addTarget(const KernelProgramBinding& b, const GeoVolumeKernelGrid* bound)
{
    Target target;
    target.name = b.name;
    vdb::GridBase::Ptr grid;
    if (bound && bound->primitive >= 0) {
        const vdb::GridBase& source = *geoVDBGrid(_input, bound->primitive);
        if (source.transform() != *_transform) {
            throw KernelRunError("the grid '" + b.name + "' does not share the voxels of '" + _reference
                                 + "', which the run visits; resample it onto them first");
        }
        target.primitive = bound->primitive;
        grid = source.deepCopyGrid();
    } else {
        if (!_layout.createMissing) {
            throw KernelRunError("no grid named '" + b.name + "' to write");
        }
        const B type = b.variable.type.base;
        if (type == B::eVector) {
            grid = vdb::Vec3SGrid::create(vdb::Vec3s(0.f, 0.f, 0.f));
        } else if (type == B::eInt) {
            grid = vdb::Int32Grid::create(0);
        } else {
            grid = vdb::FloatGrid::create(0.f);
        }
        grid->setTransform(_transform->copy());
        grid->setName(b.name);
        forGridType(*grid, [&](auto* tag) {
            using GridT = std::remove_pointer_t<decltype(tag)>;
            static_cast<GridT&>(*grid).tree().topologyUnion(_mask);
        });
    }
    const bool known = forGridType(*grid, [&](auto* tag) {
        using GridT = std::remove_pointer_t<decltype(tag)>;
        target.makeWriter = &makeWriter<GridT>;
        target.prepare = &touchLeaves<GridT>;
        target.finish = &finishGrid<GridT>;
    });
    if (!known) {
        throw KernelRunError("the grid '" + b.name + "' holds " + grid->valueType() + " values, which the kernel cannot write");
    }
    target.prepare(*grid, *_leaves);
    target.grid = std::move(grid);
    _targets.push_back(std::move(target));
    return int(_targets.size()) - 1;
}

void
VolumeRun::prepareSlot(const KernelProgramBinding& b)
{
    Slot slot;
    slot.binding = &b;
    if (b.variable.kind == KernelVariableKind::eBuiltin) {
        slot.builtin = true;
        slot.builtinId = Builtin(b.variable.id);
        _slots.push_back(slot);
        return;
    }
    if (b.type.array || !(b.type.base == B::eFloat || b.type.base == B::eInt || b.type.base == B::eVector)) {
        throw KernelRunError("'" + displayName(b.name, b.input) + "' cannot be " + kernelTypeName(b.type) + ": grids hold floats, ints or vectors");
    }
    const GeoVolumeKernelGrid* bound = nullptr;
    GeoVDBGridBaseConstPtr grid;
    if (b.input == 0) {
        bound = _layout.find(b.name);
        if (bound && bound->primitive >= 0) {
            grid = geoVDBGrid(_input, bound->primitive);
        }
    } else {
        const GeoDetail* detail = input(b.input);
        const GeoOffset primitive = findGrid(detail, b.name);
        if (primitive >= 0) {
            grid = geoVDBGrid(*detail, primitive);
        }
    }
    // A masked or partial write gathers the grid too, so lanes the write skips keep their value.
    if (grid && (b.read || b.needsGather)) {
        slot.channel = addChannel(grid, "the grid '" + b.name + "' of input " + std::to_string(b.input));
        const int components = b.type.base == B::eVector ? 3 : 1;
        if (_channels[std::size_t(slot.channel)].components != components) {
            throw KernelRunError("'" + displayName(b.name, b.input) + "' is " + kernelTypeName(b.type) + ", but its grid holds "
                                 + (components == 3 ? "scalars" : "vectors"));
        }
        slot.direct = grid->transform() == *_transform;
    }
    if (b.written) {
        if (b.input != 0) {
            throw KernelRunError("'" + displayName(b.name, b.input) + "' is read-only");
        }
        if (bound && !bound->writable) {
            throw KernelRunError("the grid '" + b.name + "' is not one of the grids to write");
        }
        slot.target = addTarget(b, bound);
    }
    _slots.push_back(slot);
}

void
VolumeRun::prepareCall(std::uint32_t instruction, const KernelInstruction& in)
{
    if (in.op != KernelOp::eCall) {
        return;
    }
    const KernelProgramFunction& function = _program.functions.at(std::size_t(in.imm));
    if (function.provider != KernelFunctionProvider::eBinding) {
        return;
    }
    const std::vector<FnEntry>& table = functionTable();
    if (function.signature.id < 0 || std::size_t(function.signature.id) >= table.size()) {
        throw KernelRunError("'" + function.signature.name + "' is not a volume function");
    }
    const std::string& name = function.signature.name;
    const KernelOperand* args = _program.operands.data() + in.operandBegin + in.b;
    CallSite site;
    site.active = true;
    site.fn = table[std::size_t(function.signature.id)].fn;

    if (site.fn == Fn::eParameter) {
        const std::string* parameter = kernelConstantString(_program, args[0]);
        if (!parameter) {
            throw KernelRunError("'" + name + "' needs a literal name");
        }
        const std::string error = geoKernelParameterError(_options.parameters, name, *parameter);
        if (!error.empty()) {
            throw KernelRunError(error);
        }
        site.parameter = &_options.parameters->find(*parameter)->second;
        _calls[instruction] = site;
        return;
    }

    const std::optional<std::int32_t> handle = kernelConstantInt(_program, args[0]);
    if (!handle) {
        throw KernelRunError("'" + name + "' needs a literal input number");
    }
    const GeoDetail* detail = input(*handle);
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    std::string what;
    if (function.signature.params[1].type.base == B::eString) {
        const std::string* gridName = kernelConstantString(_program, args[1]);
        if (!gridName) {
            throw KernelRunError("'" + name + "' needs a literal grid name");
        }
        primitive = findGrid(detail, *gridName);
        what = "the grid '" + *gridName + "' of input " + std::to_string(*handle);
    } else {
        const std::optional<std::int32_t> number = kernelConstantInt(_program, args[1]);
        if (!number) {
            throw KernelRunError("'" + name + "' needs a literal primitive number");
        }
        primitive = gridAtNumber(detail, *number);
        what = "primitive " + std::to_string(*number) + " of input " + std::to_string(*handle);
    }
    if (primitive >= 0) {
        site.channel = addChannel(geoVDBGrid(*detail, primitive), what);
        const int components = _channels[std::size_t(site.channel)].components;
        const bool vectorResult = function.signature.result.base == B::eVector;
        if (site.fn == Fn::eGradient && components != 1) {
            throw KernelRunError("'" + name + "' needs a scalar grid, and " + what + " holds vectors");
        }
        if ((site.fn == Fn::eSample || site.fn == Fn::eIndex) && vectorResult != (components == 3)) {
            throw KernelRunError("'" + name + "' gives " + (vectorResult ? "a vector" : "a float") + " here, but " + what + " holds "
                                 + (components == 3 ? "vectors" : "scalars"));
        }
    }
    _calls[instruction] = site;
}

void
VolumeRun::finish(GeoDetailBuilder& output)
{
    for (Target& target : _targets) {
        target.finish(*target.grid, _options.signedFloodFill);
        GeoVDBGridBaseConstPtr grid = std::move(target.grid);
        if (target.primitive >= 0) {
            geoReplaceVDBGrid(output, target.primitive, std::move(grid));
        } else {
            geoAppendVDB(output, std::move(grid), target.name);
        }
    }
    _targets.clear();
}

VolumeWorker::VolumeWorker(VolumeRun& run)
    : _run(run)
{
    for (const Channel& channel : run._channels) {
        _readers.push_back(channel.makeReader(*channel.grid));
    }
    const bool byValue = run._options.activation == eGeoVolumeActivationByValue;
    for (Target& target : run._targets) {
        _writers.push_back(target.makeWriter(*target.grid, byValue));
    }
    _gathered.assign(run._targets.size(), std::vector<std::uint32_t>(std::size_t(3) * kKernelLaneCount, 0u));
}

std::size_t
VolumeWorker::beginItem(std::size_t item)
{
    const vdb::MaskTree::LeafNodeType& leaf = _run._leaves->leaf(item);
    _voxels.clear();
    for (auto it = leaf.cbeginValueOn(); it; ++it) {
        _voxels.push_back(it.getCoord());
    }
    for (const std::unique_ptr<GridWriter>& writer : _writers) {
        writer->beginLeaf(leaf.origin());
    }
    return _voxels.size();
}

void
VolumeWorker::read(const Slot& slot, const vdb::Coord& ijk, double* out)
{
    out[0] = out[1] = out[2] = 0.;
    if (slot.channel < 0) {
        return;
    }
    GridReader& reader = *_readers[std::size_t(slot.channel)];
    if (slot.direct) {
        reader.at(ijk, out);
        return;
    }
    const vdb::math::Transform& own = _run._channels[std::size_t(slot.channel)].grid->transform();
    reader.sample(own.worldToIndex(_run._transform->indexToWorld(ijk)), out);
}

void
VolumeWorker::gather(std::size_t first, int laneCount, KernelRegisters& registers)
{
    for (const Slot& slot : _run._slots) {
        const KernelProgramBinding& b = *slot.binding;
        if (!b.needsGather) {
            continue;
        }
        if (slot.builtin) {
            const auto fillInt = [&](std::int32_t value) {
                std::int32_t* out = registers.i(b.registers[0]);
                std::fill(out, out + laneCount, value);
            };
            const auto fillFloat = [&](double value) {
                float* out = registers.f(b.registers[0]);
                std::fill(out, out + laneCount, float(value));
            };
            const auto fillVector = [&](const vdb::Vec3d& value) {
                for (int c = 0; c < 3; ++c) {
                    float* out = registers.f(b.registers[std::size_t(c)]);
                    std::fill(out, out + laneCount, float(value[c]));
                }
            };
            switch (slot.builtinId) {
            case Builtin::eP:
                for (int l = 0; l < laneCount; ++l) {
                    const vdb::Vec3d p = _run._transform->indexToWorld(_voxels[first + std::size_t(l)]);
                    for (int c = 0; c < 3; ++c) {
                        registers.f(b.registers[std::size_t(c)])[l] = float(p[c]);
                    }
                }
                break;
            case Builtin::eIx:
            case Builtin::eIy:
            case Builtin::eIz: {
                const int axis = int(slot.builtinId) - int(Builtin::eIx);
                std::int32_t* out = registers.i(b.registers[0]);
                for (int l = 0; l < laneCount; ++l) {
                    out[l] = _voxels[first + std::size_t(l)][axis];
                }
                break;
            }
            case Builtin::eResx:
            case Builtin::eResy:
            case Builtin::eResz:
                fillInt(_run._resolution[int(slot.builtinId) - int(Builtin::eResx)]);
                break;
            case Builtin::eDPdx:
            case Builtin::eDPdy:
            case Builtin::eDPdz:
                fillVector(_run._dP[int(slot.builtinId) - int(Builtin::eDPdx)]);
                break;
            case Builtin::eCenter:
                fillVector(_run._center);
                break;
            case Builtin::ePrimnum:
                fillInt(_run._primnum);
                break;
            case Builtin::eFrame:
                fillFloat(_run._options.frame);
                break;
            case Builtin::eTime:
                fillFloat(_run._options.time);
                break;
            case Builtin::eTimeInc:
                fillFloat(_run._options.timeInc);
                break;
            }
            continue;
        }
        const bool integer = b.type.base == B::eInt;
        const int components = b.type.base == B::eVector ? 3 : 1;
        std::uint32_t* gathered = slot.target >= 0 ? _gathered[std::size_t(slot.target)].data() : nullptr;
        for (int l = 0; l < laneCount; ++l) {
            double value[3];
            read(slot, _voxels[first + std::size_t(l)], value);
            if (integer) {
                std::int32_t& reg = registers.i(b.registers[0])[l];
                reg = toInt32(value[0]);
                if (gathered) {
                    std::memcpy(&gathered[l], &reg, sizeof(reg));
                }
                continue;
            }
            for (int c = 0; c < components; ++c) {
                float& reg = registers.f(b.registers[std::size_t(c)])[l];
                reg = float(value[c]);
                if (gathered) {
                    std::memcpy(&gathered[std::size_t(c) * kKernelLaneCount + std::size_t(l)], &reg, sizeof(reg));
                }
            }
        }
    }
}

void
VolumeWorker::scatter(std::size_t first, int laneCount, const KernelRegisters& registers)
{
    for (const Slot& slot : _run._slots) {
        if (slot.target < 0) {
            continue;
        }
        const KernelProgramBinding& b = *slot.binding;
        GridWriter& writer = *_writers[std::size_t(slot.target)];
        const bool integer = b.type.base == B::eInt;
        const int components = b.type.base == B::eVector ? 3 : 1;
        const std::uint32_t* gathered = b.needsGather ? _gathered[std::size_t(slot.target)].data() : nullptr;
        for (int l = 0; l < laneCount; ++l) {
            const vdb::Coord& ijk = _voxels[first + std::size_t(l)];
            double value[3] = { 0., 0., 0. };
            bool unchanged = gathered != nullptr;
            if (integer) {
                const std::int32_t reg = registers.i(b.registers[0])[l];
                value[0] = double(reg);
                unchanged = unchanged && std::memcmp(&gathered[l], &reg, sizeof(reg)) == 0;
            } else {
                for (int c = 0; c < components; ++c) {
                    const float reg = registers.f(b.registers[std::size_t(c)])[l];
                    value[c] = double(reg);
                    unchanged = unchanged && std::memcmp(&gathered[std::size_t(c) * kKernelLaneCount + std::size_t(l)], &reg, sizeof(reg)) == 0;
                }
            }
            if (unchanged) {
                writer.keep(ijk);
            } else {
                writer.write(ijk, value);
            }
        }
    }
}

void
VolumeWorker::call(const KernelCall& call)
{
    const CallSite& site = _run._calls[call.instruction];
    if (!site.active) {
        throw KernelRunError("'" + call.function.signature.name + "' was not prepared");
    }
    if (site.fn == Fn::eParameter) {
        geoKernelReadParameter(call, *site.parameter);
        return;
    }
    const int components = kernelComponentCount(call.function.signature.result.base);
    const float* x = call.registers.f(call.arguments[2].reg);
    const float* y = call.registers.f(call.arguments[3].reg);
    const float* z = call.registers.f(call.arguments[4].reg);
    GridReader* reader = site.channel >= 0 ? _readers[std::size_t(site.channel)].get() : nullptr;
    const vdb::math::Transform* transform = reader ? &_run._channels[std::size_t(site.channel)].grid->transform() : nullptr;
    for (int l = 0; l < call.laneCount; ++l) {
        if (!call.mask[l]) {
            continue;
        }
        double out[3] = { 0., 0., 0. };
        if (reader) {
            const vdb::Vec3d p(x[l], y[l], z[l]);
            switch (site.fn) {
            case Fn::eSample:
                reader->sample(transform->worldToIndex(p), out);
                break;
            case Fn::eGradient: {
                const vdb::Vec3d index = transform->worldToIndex(p);
                vdb::Vec3d gradient(0., 0., 0.);
                for (int a = 0; a < 3; ++a) {
                    vdb::Vec3d step(0., 0., 0.);
                    step[a] = 1.;
                    double ahead[3];
                    double behind[3];
                    reader->sample(index + step, ahead);
                    reader->sample(index - step, behind);
                    gradient[a] = 0.5 * (ahead[0] - behind[0]);
                }
                const vdb::Vec3d world = transform->baseMap()->applyIJT(gradient, index);
                for (int c = 0; c < 3; ++c) {
                    out[c] = world[c];
                }
                break;
            }
            case Fn::eIndex:
                reader->at(vdb::Coord::round(p), out);
                break;
            case Fn::ePosToIndex: {
                const vdb::Vec3d index = transform->worldToIndex(p);
                for (int c = 0; c < 3; ++c) {
                    out[c] = index[c];
                }
                break;
            }
            case Fn::eIndexToPos: {
                const vdb::Vec3d world = transform->indexToWorld(p);
                for (int c = 0; c < 3; ++c) {
                    out[c] = world[c];
                }
                break;
            }
            case Fn::eParameter:
                break;
            }
        }
        for (int c = 0; c < components; ++c) {
            call.registers.f(call.results[std::size_t(c)].reg)[l] = float(out[c]);
        }
    }
}

} // namespace

const GeoVolumeKernelGrid*
GeoVolumeKernelLayout::find(std::string_view name) const
{
    for (const GeoVolumeKernelGrid& g : grids) {
        if (g.name == name) {
            return &g;
        }
    }
    return nullptr;
}

std::string
GeoVolumeKernelLayout::key() const
{
    std::string key = createMissing ? "c1" : "c0";
    key += single ? "s1\n" : "s0\n";
    key += writable;
    for (const GeoVolumeKernelGrid& g : grids) {
        key += '\n';
        key += g.name;
        key += ':';
        key += std::to_string(int(g.type));
        key += g.writable ? 'w' : 'r';
    }
    return key;
}

std::vector<GeoVolumeKernelLayout>
geoVolumeKernelLayouts(const GeoDetail& detail,
                       const GeoVolumeKernelSelection& selection,
                       std::vector<std::string>* notes)
{
    std::vector<GeoVolumeKernelLayout> layouts;
    GeoVolumeKernelLayout shared;
    shared.createMissing = selection.createMissing;
    shared.writable = selection.writable;
    const std::string group = trimmed(selection.group).empty() ? std::string("*") : selection.group;
    std::vector<std::string> duplicates;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitiveVDB) {
            return;
        }
        const std::string name = gridName(detail, primitive);
        if (!geoNameMatchesPattern(group, name)) {
            return;
        }
        GeoVolumeKernelGrid grid;
        grid.name = name;
        grid.primitive = primitive;
        grid.type = kernelTypeOf(*geoVDBGrid(detail, primitive));
        grid.writable = geoNameMatchesPattern(selection.writable, name);
        if (selection.bindEachToDensity) {
            GeoVolumeKernelLayout each = shared;
            each.single = true;
            grid.name = "density";
            each.grids.push_back(std::move(grid));
            layouts.push_back(std::move(each));
            return;
        }
        if (shared.find(name)) {
            if (std::find(duplicates.begin(), duplicates.end(), name) == duplicates.end()) {
                duplicates.push_back(name);
            }
            return;
        }
        shared.grids.push_back(std::move(grid));
    });
    if (!selection.bindEachToDensity) {
        layouts.push_back(std::move(shared));
    }
    if (notes) {
        for (const std::string& name : duplicates) {
            notes->push_back("Several VDB primitives are named '" + name + "'; only the first is bound, and the others pass through.");
        }
    }
    return layouts;
}

GeoVolumeKernelBinding::GeoVolumeKernelBinding(const GeoVolumeKernelLayout& layout,
                                               const GeoKernelParameters* parameters)
    : _layout(layout)
    , _parameters(parameters)
{
}

std::optional<KernelVariable>
GeoVolumeKernelBinding::builtinVariable(std::string_view name) const
{
    const auto& table = builtinTable();
    const auto it = table.find(name);
    if (it == table.end()) {
        return std::nullopt;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eBuiltin;
    v.id = std::int32_t(it->second.first);
    v.type = KernelType(it->second.second);
    v.readOnly = true;
    return v;
}

KernelBindResult
GeoVolumeKernelBinding::bindAttribute(const KernelAttributeRequest& request) const
{
    KernelBindResult result;
    const std::string shown = displayName(request.name, request.input);
    if (request.name.empty()) {
        result.error = "a grid needs a name";
        return result;
    }
    const KernelType type = request.type;
    if (type.array || !(type.base == B::eFloat || type.base == B::eInt || type.base == B::eVector)) {
        result.error = "'" + shown + "' cannot be " + kernelTypeName(type) + ": grids hold floats, ints or vectors";
        return result;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eAttribute;
    v.type = type;
    v.readOnly = request.input != 0;
    if (request.input != 0) {
        result.variable = v;
        return result;
    }
    const GeoVolumeKernelGrid* grid = _layout.find(request.name);
    if (grid) {
        if (grid->type == B::eVoid) {
            result.error = "the grid '" + request.name + "' holds values the kernel cannot read";
            return result;
        }
        const bool gridVector = grid->type == B::eVector;
        if (gridVector != (type.base == B::eVector)) {
            if (gridVector && !request.typeExplicit) {
                result.error = "the grid '" + request.name + "' holds vectors; write it as v@" + request.name;
            } else {
                result.error = "the grid '" + request.name + "' holds " + (gridVector ? "vectors" : "scalars") + " and cannot be used as "
                    + kernelTypeName(type);
            }
            return result;
        }
        if (request.write && !grid->writable) {
            result.error = "the grid '" + request.name + "' is not one of the grids to write";
            return result;
        }
        v.id = std::int32_t(grid - _layout.grids.data());
        v.type = KernelType(grid->type);
    } else if (request.write) {
        if (!_layout.createMissing) {
            result.error = "no grid named '" + request.name + "' to write; turn on Create Missing Grids to create it";
            return result;
        }
        if (!geoNameMatchesPattern(_layout.writable, request.name)) {
            result.error = "the grid '" + request.name + "' is not one of the grids to write";
            return result;
        }
    }
    result.variable = v;
    return result;
}

void
GeoVolumeKernelBinding::functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const
{
    for (const FnEntry& e : functionTable()) {
        if (e.signature.name == name) {
            overloads.push_back(e.signature);
        }
    }
}

std::vector<KernelFunctionSignature>
GeoVolumeKernelBinding::functionSignatures()
{
    std::vector<KernelFunctionSignature> out;
    for (const FnEntry& e : functionTable()) {
        out.push_back(e.signature);
    }
    return out;
}

std::vector<std::pair<std::string, KernelType>>
GeoVolumeKernelBinding::builtinVariables()
{
    std::vector<std::pair<std::string, KernelType>> out;
    for (const auto& entry : builtinTable()) {
        out.emplace_back(std::string(entry.first), KernelType(entry.second.second));
    }
    return out;
}

std::string
GeoVolumeKernelBinding::checkLiteralArgument(const KernelFunctionSignature& function,
                                             std::size_t argument,
                                             const KernelLiteral& value) const
{
    const std::vector<FnEntry>& table = functionTable();
    if (argument != 0 || function.id < 0 || std::size_t(function.id) >= table.size()) {
        return std::string();
    }
    if (table[std::size_t(function.id)].fn != Fn::eParameter) {
        return value.intValue < 0 ? "an input number cannot be negative" : std::string();
    }
    return geoKernelParameterError(_parameters, function.name, value.text);
}

KernelRunResult
geoVolumeKernelRunLayout(const KernelProgram& program,
                         const GeoVolumeKernelLayout& layout,
                         std::span<const GeoDetail* const> inputs,
                         GeoDetailBuilder& output,
                         const GeoVolumeKernelRunOptions& options)
{
    KernelRunResult result;
    if (inputs.empty() || !inputs[0]) {
        result.status = KernelRunStatus::eFailed;
        result.error = "volume kernel: input 0 is missing";
        return result;
    }
    geoInitializeOpenVDB();
    try {
        VolumeRun run(program, layout, inputs, options);
        KernelRunOptions runOptions;
        runOptions.threads = options.threads;
        runOptions.aborted = options.aborted;
        result = kernelRun(program, run, runOptions);
        if (result.status == KernelRunStatus::eDone) {
            run.finish(output);
        }
    } catch (const std::exception& e) {
        result.status = KernelRunStatus::eFailed;
        result.error = e.what();
    }
    return result;
}

GeoVolumeKernelRunResult
geoVolumeKernelRun(std::string_view source,
                   std::span<const GeoDetail* const> inputs,
                   const GeoVolumeKernelSelection& selection,
                   const GeoVolumeKernelRunOptions& options)
{
    GeoVolumeKernelRunResult result;
    if (inputs.empty() || !inputs[0]) {
        result.status = KernelRunStatus::eFailed;
        result.error = "volume kernel: input 0 is missing";
        return result;
    }
    result.detail = *inputs[0];
    const std::vector<GeoVolumeKernelLayout> layouts = geoVolumeKernelLayouts(*inputs[0], selection, &result.notes);
    GeoDetailBuilder builder(*inputs[0]);
    for (const GeoVolumeKernelLayout& layout : layouts) {
        const GeoVolumeKernelBinding binding(layout, options.parameters);
        KernelProgram program;
        KernelCompileError error;
        if (!kernelCompile(source, binding, program, error)) {
            result.status = KernelRunStatus::eFailed;
            result.error = std::to_string(error.line) + ":" + std::to_string(error.column) + ": " + error.message;
            return result;
        }
        const KernelRunResult r = geoVolumeKernelRunLayout(program, layout, inputs, builder, options);
        result.batches += r.batches;
        if (r.status != KernelRunStatus::eDone) {
            result.status = r.status;
            result.error = r.error;
            return result;
        }
    }
    result.detail = builder.finish();
    return result;
}

bool
geoVolumeKernelReadsTime(const KernelProgram& program)
{
    for (const KernelProgramBinding& b : program.bindings) {
        if (b.variable.kind == KernelVariableKind::eBuiltin
            && (Builtin(b.variable.id) == Builtin::eFrame || Builtin(b.variable.id) == Builtin::eTime)) {
            return true;
        }
    }
    return false;
}

NATRON_NAMESPACE_EXIT
