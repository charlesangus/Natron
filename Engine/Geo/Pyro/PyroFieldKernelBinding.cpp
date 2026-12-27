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

#include "PyroFieldKernelBinding.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/Kernel/KernelParser.h"

NATRON_NAMESPACE_ENTER

namespace {

using B = KernelBaseType;
using FieldType = PyroResidentField::Type;

// KernelVariable::domain of a resident field that Group leaves out.
constexpr std::int32_t kExcludedDomain = 1;

enum class Builtin : std::int32_t {
    eP,
    eIx,
    eIy,
    eIz,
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
        { "Frame", { Builtin::eFrame, B::eFloat } },
        { "Time", { Builtin::eTime, B::eFloat } },
        { "TimeInc", { Builtin::eTimeInc, B::eFloat } },
    };
    return table;
}

enum class Fn : std::uint8_t {
    eSample,
    eGradient,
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

    const std::vector<KernelParameter> params { constant(i), constant(s), value(v) };
    // The float form comes first: it is the one taken when nothing says which result is wanted.
    add("volumesample", Fn::eSample, f, params);
    add("volumesample", Fn::eSample, v, params);
    add("volumesamplev", Fn::eSample, v, params);
    add("volumegradient", Fn::eGradient, v, params);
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

const FnEntry*
bindingFunction(const KernelProgram& program, const KernelInstruction& in)
{
    if (in.op != KernelOp::eCall) {
        return nullptr;
    }
    const KernelProgramFunction& function = program.functions.at(std::size_t(in.imm));
    if (function.provider != KernelFunctionProvider::eBinding) {
        return nullptr;
    }
    const std::vector<FnEntry>& table = functionTable();
    if (function.signature.id < 0 || std::size_t(function.signature.id) >= table.size()) {
        throw KernelRunError("'" + function.signature.name + "' is not a field function");
    }
    return &table[std::size_t(function.signature.id)];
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

bool
isVelocity(const std::string& name)
{
    return name == kSparseTileVelocityGridName;
}

bool
isFieldBinding(const KernelProgramBinding& b)
{
    return b.variable.kind == KernelVariableKind::eAttribute && b.input == 0 && b.variable.domain != kExcludedDomain;
}

const char*
kindName(FieldType type)
{
    return type == FieldType::eVector ? "vectors" : "scalars";
}

const PyroFieldKernelField*
findField(const std::vector<PyroFieldKernelField>& fields, std::string_view name)
{
    for (const PyroFieldKernelField& f : fields) {
        if (f.name == name) {
            return &f;
        }
    }
    return nullptr;
}

// Whether fields hold name only as the other kind of value than wanted, which a run refuses.
bool
heldAsOther(const std::vector<PyroFieldKernelField>& fields, std::string_view name, bool vector)
{
    bool other = false;
    for (const PyroFieldKernelField& f : fields) {
        if (f.name != name) {
            continue;
        }
        if ((f.type == FieldType::eVector) == vector) {
            return false;
        }
        other = true;
    }
    return other;
}

// Where a value is read from: a field of the simulation or of the side input.
struct Source {
    enum class Kind {
        eNone,
        eScalar,
        eVector,
        eVelocity,
    };
    Kind kind = Kind::eNone;
    const SparseTileField* field = nullptr;
    int index = -1;
    // The field shares the run's tiles and slots, so the voxel itself is read rather than sampled.
    bool direct = false;
};

int
components(Source::Kind kind)
{
    return kind == Source::Kind::eScalar ? 1 : 3;
}

// The field named name of field, or none; throws when it holds the other kind of value than wanted.
Source
findSource(const SparseTileField* field, const std::string& name, bool vector, bool velocity, const std::string& what)
{
    Source source;
    if (!field) {
        return source;
    }
    if (velocity && isVelocity(name)) {
        if (!vector) {
            throw KernelRunError(what + " holds vectors");
        }
        source.kind = Source::Kind::eVelocity;
        source.field = field;
        return source;
    }
    const int scalar = field->scalarFieldIndex(name);
    const int vec = field->vectorFieldIndex(name);
    if ((vector && (vec < 0) && (scalar >= 0)) || (!vector && (scalar < 0) && (vec >= 0))) {
        throw KernelRunError(what + " holds " + (vector ? "scalars" : "vectors"));
    }
    if (vector && (vec >= 0)) {
        source.kind = Source::Kind::eVector;
        source.index = vec;
    } else if (!vector && (scalar >= 0)) {
        source.kind = Source::Kind::eScalar;
        source.index = scalar;
    } else {
        return source;
    }
    source.field = field;
    return source;
}

bool
sameTiles(const SparseTileField& a, const SparseTileField& b)
{
    return (&a == &b)
        || ((a.voxelSize() == b.voxelSize()) && (a.origin() == b.origin()) && (a.topology().coords() == b.topology().coords()));
}

struct Slot {
    const KernelProgramBinding* binding = nullptr;
    bool builtin = false;
    Builtin builtinId = Builtin::eP;
    Source source;
    int target = -1;
};

struct Target {
    Source::Kind kind = Source::Kind::eNone;
    int index = -1;
    // Values are written here; a copy of the field when other voxels may read the field during the run.
    float* data = nullptr;
    std::vector<float> copy;
};

struct CallSite {
    bool active = false;
    Fn fn = Fn::eSample;
    Source source;
    const GeoKernelParameter* parameter = nullptr;
};

class FieldRun;

class FieldWorker : public KernelRunWorker {
public:
    explicit FieldWorker(FieldRun& run);

    std::size_t beginItem(std::size_t item) override;
    void gather(std::size_t first, int laneCount, KernelRegisters& registers) override;
    void scatter(std::size_t first, int laneCount, const KernelRegisters& registers) override;
    void endItem(std::size_t /*item*/) override { }
    void call(const KernelCall& call) override;

private:
    std::array<int, 3> voxel(std::size_t element) const
    {
        const int e = int(element);
        return { _origin[0] + (e >> 6), _origin[1] + ((e >> 3) & 7), _origin[2] + (e & 7) };
    }

    SparseTileVec3d centre(std::size_t element) const;
    void read(const Source& source, std::size_t element, float* out) const;

    FieldRun& _run;
    std::int32_t _slot = -1;
    std::array<int, 3> _origin { 0, 0, 0 };
    // Per target, the register bits each lane was gathered with, so a lane the snippet leaves
    // alone is not written back.
    std::vector<std::vector<std::uint32_t>> _gathered;
    // The velocity at each lane's voxel before the snippet ran, which its delta is taken from.
    std::vector<float> _velocity;
};

class FieldRun : public KernelRunContext {
public:
    FieldRun(const KernelProgram& program,
             SparseTileField& field,
             const PyroFieldKernelRunOptions& options);

    std::size_t itemCount() const override
    {
        return _field.tileCount();
    }

    std::unique_ptr<KernelRunWorker> createWorker() override
    {
        return std::make_unique<FieldWorker>(*this);
    }

    void finish();

private:
    friend class FieldWorker;

    void addWrittenFields();
    void prepareSlot(const KernelProgramBinding& binding);
    void prepareCall(std::uint32_t instruction, const KernelInstruction& in);
    Source sourceOf(std::int64_t input, const std::string& name, bool vector, const std::string& what) const;
    void spreadVelocity();

    const KernelProgram& _program;
    SparseTileField& _field;
    PyroFieldKernelRunOptions _options;
    bool _buffered = false;

    std::vector<Slot> _slots;
    std::vector<Target> _targets;
    std::vector<CallSite> _calls;
    // What the run adds to the velocity, per scalar voxel, interleaved xyz.
    std::vector<float> _velocityDelta;
    int _velocityTarget = -1;
};

FieldRun::FieldRun(const KernelProgram& program,
                   SparseTileField& field,
                   const PyroFieldKernelRunOptions& options)
    : _program(program)
    , _field(field)
    , _options(options)
{
    addWrittenFields();
    // Workers write only their own tile, so a field written in place is only unsafe for reads of other voxels.
    _buffered = pyroFieldKernelReadsNeighbours(program);
    for (const KernelProgramBinding& b : program.bindings) {
        prepareSlot(b);
    }
    _calls.resize(program.instructions.size());
    for (std::uint32_t k = 0; k < program.instructions.size(); ++k) {
        prepareCall(k, program.instructions[k]);
    }
}

void
FieldRun::addWrittenFields()
{
    for (const PyroResidentField& f : pyroFieldKernelWrittenFields(_program)) {
        if ((_field.scalarFieldIndex(f.name) >= 0) || (_field.vectorFieldIndex(f.name) >= 0)) {
            continue;
        }
        if (f.type == FieldType::eVector) {
            (void)_field.addVectorField(f.name, { 0.f, 0.f, 0.f });
        } else {
            (void)_field.addScalarField(f.name, 0.f);
        }
    }
}

Source
FieldRun::sourceOf(std::int64_t input, const std::string& name, bool vector, const std::string& what) const
{
    if (input == 0) {
        Source s = findSource(&_field, name, vector, true, what);
        s.direct = true;
        return s;
    }
    if (input == 1) {
        Source s = findSource(_options.side, name, vector, false, what);
        s.direct = s.field && sameTiles(*s.field, _field);
        return s;
    }
    return Source();
}

void
FieldRun::prepareSlot(const KernelProgramBinding& b)
{
    Slot slot;
    slot.binding = &b;
    if (b.variable.kind == KernelVariableKind::eBuiltin) {
        slot.builtin = true;
        slot.builtinId = Builtin(b.variable.id);
        _slots.push_back(slot);
        return;
    }
    if (b.type.array || !((b.type.base == B::eFloat) || (b.type.base == B::eVector))) {
        throw KernelRunError("'" + displayName(b.name, b.input) + "' cannot be " + kernelTypeName(b.type) + ": fields hold floats or vectors");
    }
    if (b.variable.domain == kExcludedDomain) {
        _slots.push_back(slot);
        return;
    }
    const bool vector = b.type.base == B::eVector;
    const std::string what = "the field '" + b.name + "'" + (b.input == 0 ? std::string() : " of input " + std::to_string(b.input));
    slot.source = sourceOf(b.input, b.name, vector, what);
    if (b.written) {
        if (b.input != 0) {
            throw KernelRunError("'" + displayName(b.name, b.input) + "' is read-only");
        }
        if (slot.source.kind == Source::Kind::eNone) {
            throw KernelRunError("no field named '" + b.name + "' to write");
        }
        Target target;
        target.kind = slot.source.kind;
        target.index = slot.source.index;
        if (target.kind == Source::Kind::eVelocity) {
            _velocityDelta.assign(_field.tileCount() * std::size_t(kSparseTileVoxels) * 3, 0.f);
            target.data = _velocityDelta.data();
        } else {
            float* data = (target.kind == Source::Kind::eScalar) ? _field.scalarData(target.index) : _field.vectorData(target.index);
            if (_buffered) {
                const std::size_t size = _field.tileCount() * std::size_t(kSparseTileVoxels) * std::size_t(components(target.kind));
                target.copy.assign(data, data + size);
                data = target.copy.data();
            }
            target.data = data;
        }
        _targets.push_back(std::move(target));
        slot.target = int(_targets.size()) - 1;
        if (slot.source.kind == Source::Kind::eVelocity) {
            _velocityTarget = slot.target;
        }
    }
    _slots.push_back(slot);
}

void
FieldRun::prepareCall(std::uint32_t instruction, const KernelInstruction& in)
{
    const FnEntry* entry = bindingFunction(_program, in);
    if (!entry) {
        return;
    }
    const std::string& name = entry->signature.name;
    const KernelOperand* args = _program.operands.data() + in.operandBegin + in.b;
    CallSite site;
    site.active = true;
    site.fn = entry->fn;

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

    const std::optional<std::int32_t> input = kernelConstantInt(_program, args[0]);
    if (!input) {
        throw KernelRunError("'" + name + "' needs a literal input number");
    }
    const std::string* fieldName = kernelConstantString(_program, args[1]);
    if (!fieldName) {
        throw KernelRunError("'" + name + "' needs a literal field name");
    }
    const std::string what = "the field '" + *fieldName + "' of input " + std::to_string(*input);
    const bool vector = (site.fn == Fn::eSample) && (entry->signature.result.base == B::eVector);
    try {
        site.source = sourceOf(*input, *fieldName, vector, what);
    } catch (const KernelRunError&) {
        if (site.fn == Fn::eGradient) {
            throw KernelRunError("'" + name + "' needs a scalar field, and " + what + " holds vectors");
        }
        throw KernelRunError("'" + name + "' gives " + (vector ? "a vector" : "a float") + " here, but " + what + " holds "
                             + (vector ? "scalars" : "vectors"));
    }
    _calls[instruction] = site;
}

void
FieldRun::finish()
{
    for (Target& target : _targets) {
        if (target.copy.empty()) {
            continue;
        }
        float* data = (target.kind == Source::Kind::eScalar) ? _field.scalarData(target.index) : _field.vectorData(target.index);
        std::copy(target.copy.begin(), target.copy.end(), data);
        target.copy.clear();
    }
    if (_velocityTarget >= 0) {
        spreadVelocity();
    }
}

// Each face takes the trilinear interpolation of the deltas of the active voxels around it,
// renormalized over them, so a uniform change of the voxels moves every face they touch by it.
void
FieldRun::spreadVelocity()
{
    const SparseTileTopology& tiles = _field.topology();
    const SparseTileTopology& faces = _field.velocityTopology();
    float* velocity[3] = { _field.velocityData(0), _field.velocityData(1), _field.velocityData(2) };
    const float* delta = _velocityDelta.data();
    _field.forEachVelocityTile([&](std::int32_t slot) {
        const SparseTileCoord& coord = faces.coordOf(slot);
        SparseTileCoord lastTile { 0, 0, 0 };
        std::int32_t lastSlot = tiles.slotOf(lastTile);
        const auto slotOf = [&](const SparseTileCoord& c) {
            if (c != lastTile) {
                lastTile = c;
                lastSlot = tiles.slotOf(c);
            }
            return lastSlot;
        };
        for (int axis = 0; axis < 3; ++axis) {
            float* out = velocity[axis] + std::size_t(slot) * std::size_t(kSparseTileVoxels);
            for (int e = 0; e < kSparseTileVoxels; ++e) {
                const int i = coord.x * kSparseTileDim + (e >> 6);
                const int j = coord.y * kSparseTileDim + ((e >> 3) & 7);
                const int k = coord.z * kSparseTileDim + (e & 7);
                const SparseTileVec3d index = _field.worldToIndex(_field.velocityFaceToWorld(axis, i, j, k));
                int base[3];
                double frac[3];
                for (int a = 0; a < 3; ++a) {
                    const double lower = std::floor(index[a]);
                    base[a] = int(lower);
                    frac[a] = index[a] - lower;
                }
                double sum = 0.;
                double weights = 0.;
                for (int corner = 0; corner < 8; ++corner) {
                    double w = 1.;
                    int tap[3];
                    for (int a = 0; a < 3; ++a) {
                        const int d = (corner >> (2 - a)) & 1;
                        tap[a] = base[a] + d;
                        w *= d ? frac[a] : 1. - frac[a];
                    }
                    if (w <= 0.) {
                        continue;
                    }
                    const std::int32_t s = slotOf(sparseTileOfVoxel(tap[0], tap[1], tap[2]));
                    if (s < 0) {
                        continue;
                    }
                    const int offset = sparseTileVoxelOffset(tap[0] & 7, tap[1] & 7, tap[2] & 7);
                    sum += w * double(delta[(std::size_t(s) * std::size_t(kSparseTileVoxels) + std::size_t(offset)) * 3 + std::size_t(axis)]);
                    weights += w;
                }
                if (weights > 0.) {
                    out[e] = float(double(out[e]) + sum / weights);
                }
            }
        }
    });
}

FieldWorker::FieldWorker(FieldRun& run)
    : _run(run)
{
    _gathered.assign(run._targets.size(), std::vector<std::uint32_t>(std::size_t(3) * kKernelLaneCount, 0u));
    if (run._velocityTarget >= 0) {
        _velocity.assign(std::size_t(3) * kKernelLaneCount, 0.f);
    }
}

std::size_t
FieldWorker::beginItem(std::size_t item)
{
    _slot = std::int32_t(item);
    const SparseTileCoord& coord = _run._field.topology().coordOf(_slot);
    _origin = { coord.x * kSparseTileDim, coord.y * kSparseTileDim, coord.z * kSparseTileDim };
    return std::size_t(kSparseTileVoxels);
}

SparseTileVec3d
FieldWorker::centre(std::size_t element) const
{
    const std::array<int, 3> ijk = voxel(element);
    return _run._field.indexToWorld({ double(ijk[0]), double(ijk[1]), double(ijk[2]) });
}

void
FieldWorker::read(const Source& source, std::size_t element, float* out) const
{
    out[0] = out[1] = out[2] = 0.f;
    const SparseTileField* field = source.field;
    if (!field) {
        return;
    }
    const std::size_t at = std::size_t(_slot) * std::size_t(kSparseTileVoxels) + element;
    switch (source.kind) {
    case Source::Kind::eNone:
        return;
    case Source::Kind::eScalar:
        out[0] = source.direct ? field->scalarData(source.index)[at] : field->sampleScalar(source.index, centre(element));
        return;
    case Source::Kind::eVector: {
        if (source.direct) {
            const float* v = field->vectorData(source.index) + at * 3;
            out[0] = v[0];
            out[1] = v[1];
            out[2] = v[2];
            return;
        }
        const SparseTileVec3f v = field->sampleVector(source.index, centre(element));
        out[0] = v[0];
        out[1] = v[1];
        out[2] = v[2];
        return;
    }
    case Source::Kind::eVelocity: {
        const SparseTileVec3f v = field->sampleVelocity(centre(element));
        out[0] = v[0];
        out[1] = v[1];
        out[2] = v[2];
        return;
    }
    }
}

void
FieldWorker::gather(std::size_t first, int laneCount, KernelRegisters& registers)
{
    for (const Slot& slot : _run._slots) {
        const KernelProgramBinding& b = *slot.binding;
        if (slot.target == _run._velocityTarget && slot.target >= 0) {
            for (int l = 0; l < laneCount; ++l) {
                read(slot.source, first + std::size_t(l), &_velocity[std::size_t(l) * 3]);
            }
        }
        if (!b.needsGather) {
            continue;
        }
        if (slot.builtin) {
            const auto fillFloat = [&](double value) {
                float* out = registers.f(b.registers[0]);
                std::fill(out, out + laneCount, float(value));
            };
            switch (slot.builtinId) {
            case Builtin::eP:
                for (int l = 0; l < laneCount; ++l) {
                    const SparseTileVec3d p = centre(first + std::size_t(l));
                    for (int c = 0; c < 3; ++c) {
                        registers.f(b.registers[std::size_t(c)])[l] = float(p[std::size_t(c)]);
                    }
                }
                break;
            case Builtin::eIx:
            case Builtin::eIy:
            case Builtin::eIz: {
                const int axis = int(slot.builtinId) - int(Builtin::eIx);
                std::int32_t* out = registers.i(b.registers[0]);
                for (int l = 0; l < laneCount; ++l) {
                    out[l] = voxel(first + std::size_t(l))[std::size_t(axis)];
                }
                break;
            }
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
        const int count = b.type.base == B::eVector ? 3 : 1;
        std::uint32_t* gathered = slot.target >= 0 ? _gathered[std::size_t(slot.target)].data() : nullptr;
        for (int l = 0; l < laneCount; ++l) {
            float value[3];
            if (slot.target >= 0 && slot.target == _run._velocityTarget) {
                std::memcpy(value, &_velocity[std::size_t(l) * 3], sizeof(value));
            } else {
                read(slot.source, first + std::size_t(l), value);
            }
            for (int c = 0; c < count; ++c) {
                float& reg = registers.f(b.registers[std::size_t(c)])[l];
                reg = value[c];
                if (gathered) {
                    std::memcpy(&gathered[std::size_t(c) * kKernelLaneCount + std::size_t(l)], &reg, sizeof(reg));
                }
            }
        }
    }
}

void
FieldWorker::scatter(std::size_t first, int laneCount, const KernelRegisters& registers)
{
    for (const Slot& slot : _run._slots) {
        if (slot.target < 0) {
            continue;
        }
        const KernelProgramBinding& b = *slot.binding;
        const Target& target = _run._targets[std::size_t(slot.target)];
        const int count = components(target.kind);
        const std::uint32_t* gathered = b.needsGather ? _gathered[std::size_t(slot.target)].data() : nullptr;
        const bool velocity = target.kind == Source::Kind::eVelocity;
        for (int l = 0; l < laneCount; ++l) {
            bool unchanged = gathered != nullptr;
            float value[3];
            for (int c = 0; c < count; ++c) {
                value[c] = registers.f(b.registers[std::size_t(c)])[l];
                unchanged = unchanged && std::memcmp(&gathered[std::size_t(c) * kKernelLaneCount + std::size_t(l)], &value[c], sizeof(float)) == 0;
            }
            if (unchanged) {
                continue;
            }
            const std::size_t at = (std::size_t(_slot) * std::size_t(kSparseTileVoxels) + first + std::size_t(l)) * std::size_t(count);
            for (int c = 0; c < count; ++c) {
                target.data[at + std::size_t(c)] = velocity ? float(double(value[c]) - double(_velocity[std::size_t(l) * 3 + std::size_t(c)])) : value[c];
            }
        }
    }
}

void
FieldWorker::call(const KernelCall& call)
{
    const CallSite& site = _run._calls[call.instruction];
    if (!site.active) {
        throw KernelRunError("'" + call.function.signature.name + "' was not prepared");
    }
    if (site.fn == Fn::eParameter) {
        geoKernelReadParameter(call, *site.parameter);
        return;
    }
    const int count = kernelComponentCount(call.function.signature.result.base);
    const float* x = call.registers.f(call.arguments[2].reg);
    const float* y = call.registers.f(call.arguments[3].reg);
    const float* z = call.registers.f(call.arguments[4].reg);
    const Source& source = site.source;
    for (int l = 0; l < call.laneCount; ++l) {
        if (!call.mask[l]) {
            continue;
        }
        float out[3] = { 0.f, 0.f, 0.f };
        const SparseTileVec3d p { double(x[l]), double(y[l]), double(z[l]) };
        if (site.fn == Fn::eGradient) {
            if (source.kind == Source::Kind::eScalar) {
                const SparseTileField& field = *source.field;
                const SparseTileVec3d index = field.worldToIndex(p);
                for (int a = 0; a < 3; ++a) {
                    SparseTileVec3d ahead = index;
                    SparseTileVec3d behind = index;
                    ahead[std::size_t(a)] += 1.;
                    behind[std::size_t(a)] -= 1.;
                    const double difference = double(field.sampleScalarIndex(source.index, ahead)) - double(field.sampleScalarIndex(source.index, behind));
                    out[a] = float(0.5 * difference / field.voxelSize());
                }
            }
        } else {
            switch (source.kind) {
            case Source::Kind::eNone:
                break;
            case Source::Kind::eScalar:
                out[0] = source.field->sampleScalar(source.index, p);
                break;
            case Source::Kind::eVector: {
                const SparseTileVec3f v = source.field->sampleVector(source.index, p);
                std::copy(v.begin(), v.end(), out);
                break;
            }
            case Source::Kind::eVelocity: {
                const SparseTileVec3f v = source.field->sampleVelocity(p);
                std::copy(v.begin(), v.end(), out);
                break;
            }
            }
        }
        for (int c = 0; c < count; ++c) {
            call.registers.f(call.results[std::size_t(c)].reg)[l] = out[c];
        }
    }
}

} // namespace

const PyroFieldKernelField*
PyroFieldKernelLayout::find(std::string_view name) const
{
    return findField(fields, name);
}

const PyroFieldKernelField*
PyroFieldKernelLayout::findSide(std::string_view name) const
{
    return findField(sideFields, name);
}

std::string
PyroFieldKernelLayout::key() const
{
    std::string key = group;
    key += '\n';
    key += writable;
    for (const PyroFieldKernelField& f : fields) {
        key += '\n';
        key += f.name;
        key += ':';
        key += f.type == FieldType::eVector ? 'v' : 's';
        key += f.excluded ? 'x' : (f.writable ? 'w' : 'r');
    }
    key += '\n';
    key += '|';
    for (const PyroFieldKernelField& f : sideFields) {
        key += '\n';
        key += f.name;
        key += ':';
        key += f.type == FieldType::eVector ? 'v' : 's';
    }
    return key;
}

PyroFieldKernelLayout
pyroFieldKernelLayout(const SparseTileField& field,
                      const std::string& group,
                      const std::string& writable)
{
    PyroFieldKernelLayout layout;
    layout.group = trimmed(group).empty() ? std::string("*") : group;
    layout.writable = writable;
    const auto add = [&](const std::string& name, FieldType type) {
        PyroFieldKernelField f;
        f.name = name;
        f.type = type;
        f.excluded = !geoNameMatchesPattern(layout.group, name);
        f.writable = !f.excluded && geoNameMatchesPattern(layout.writable, name);
        layout.fields.push_back(std::move(f));
    };
    for (int k = 0; k < field.scalarFieldCount(); ++k) {
        add(field.scalarFieldName(k), FieldType::eScalar);
    }
    for (int k = 0; k < field.vectorFieldCount(); ++k) {
        add(field.vectorFieldName(k), FieldType::eVector);
    }
    add(kSparseTileVelocityGridName, FieldType::eVector);
    return layout;
}

std::vector<PyroFieldKernelField>
pyroFieldKernelSideFields(const SparseTileField& side)
{
    std::vector<PyroFieldKernelField> fields;
    const auto add = [&](const std::string& name, FieldType type) {
        PyroFieldKernelField f;
        f.name = name;
        f.type = type;
        f.writable = false;
        fields.push_back(std::move(f));
    };
    for (int k = 0; k < side.scalarFieldCount(); ++k) {
        add(side.scalarFieldName(k), FieldType::eScalar);
    }
    for (int k = 0; k < side.vectorFieldCount(); ++k) {
        add(side.vectorFieldName(k), FieldType::eVector);
    }
    return fields;
}

PyroFieldKernelBinding::PyroFieldKernelBinding(const PyroFieldKernelLayout& layout,
                                               const GeoKernelParameters* parameters)
    : _layout(layout)
    , _parameters(parameters)
{
}

std::optional<KernelVariable>
PyroFieldKernelBinding::builtinVariable(std::string_view name) const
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

std::optional<KernelType>
PyroFieldKernelBinding::attributeType(std::string_view name,
                                      std::int32_t input) const
{
    if ((input != 0) && (input != 1)) {
        return std::nullopt;
    }
    const PyroFieldKernelField* f = input == 0 ? _layout.find(name) : _layout.findSide(name);
    if (!f) {
        return std::nullopt;
    }
    return KernelType(f->type == FieldType::eVector ? B::eVector : B::eFloat);
}

KernelBindResult
PyroFieldKernelBinding::bindAttribute(const KernelAttributeRequest& request) const
{
    KernelBindResult result;
    const std::string shown = displayName(request.name, request.input);
    if (request.name.empty()) {
        result.error = "a field needs a name";
        return result;
    }
    const KernelType type = request.type;
    if (type.array || !((type.base == B::eFloat) || (type.base == B::eVector))) {
        result.error = "'" + shown + "' cannot be " + kernelTypeName(type) + ": fields hold floats or vectors";
        return result;
    }
    if (request.input > 1) {
        result.error = "'" + shown + "' names input " + std::to_string(request.input)
            + ", but a field kernel reads only input 0, the simulation, and input 1, the side input";
        return result;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eAttribute;
    v.type = type;
    v.id = 0;
    v.readOnly = request.input != 0;
    const bool vector = type.base == B::eVector;
    if (request.input != 0) {
        if (heldAsOther(_layout.sideFields, request.name, vector)) {
            result.error = "the field '" + request.name + "' of input 1 holds " + (vector ? "scalars" : "vectors")
                + " and cannot be used as " + kernelTypeName(type);
            return result;
        }
        result.variable = v;
        return result;
    }
    const PyroFieldKernelField* f = _layout.find(request.name);
    if (f) {
        if (f->excluded) {
            if (request.write) {
                result.error = "the field '" + request.name + "' is not one of the fields Group binds";
                return result;
            }
            v.domain = kExcludedDomain;
            result.variable = v;
            return result;
        }
        const bool fieldVector = f->type == FieldType::eVector;
        if (fieldVector != vector) {
            result.error = "the field '" + request.name + "' holds " + kindName(f->type) + " and cannot be used as " + kernelTypeName(type);
            return result;
        }
        if (request.write && !f->writable) {
            result.error = "the field '" + request.name + "' is not one of the fields to write";
            return result;
        }
    } else if (request.write) {
        if (!geoNameMatchesPattern(_layout.group, request.name)) {
            result.error = "the field '" + request.name + "' is not one of the fields Group binds";
            return result;
        }
        if (!geoNameMatchesPattern(_layout.writable, request.name)) {
            result.error = "the field '" + request.name + "' is not one of the fields to write";
            return result;
        }
    }
    result.variable = v;
    return result;
}

void
PyroFieldKernelBinding::functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const
{
    for (const FnEntry& e : functionTable()) {
        if (e.signature.name == name) {
            overloads.push_back(e.signature);
        }
    }
}

std::string
PyroFieldKernelBinding::checkLiteralArgument(const KernelFunctionSignature& function,
                                             std::size_t argument,
                                             const KernelLiteral& value) const
{
    const std::vector<FnEntry>& table = functionTable();
    if (argument != 0 || function.id < 0 || std::size_t(function.id) >= table.size()) {
        return std::string();
    }
    if (table[std::size_t(function.id)].fn != Fn::eParameter) {
        return (value.intValue == 0) || (value.intValue == 1)
            ? std::string()
            : std::string("a field kernel reads input 0, the simulation, or input 1, the side input");
    }
    return geoKernelParameterError(_parameters, function.name, value.text);
}

std::string
PyroFieldKernelBinding::checkCall(const KernelFunctionSignature& function,
                                  std::span<const KernelLiteral> arguments) const
{
    const std::vector<FnEntry>& table = functionTable();
    if (function.id < 0 || std::size_t(function.id) >= table.size()) {
        return std::string();
    }
    const Fn fn = table[std::size_t(function.id)].fn;
    if ((fn == Fn::eParameter) || (arguments.size() < 2) || (arguments[0].type == B::eVoid)
        || (arguments[1].type == B::eVoid)) {
        return std::string();
    }
    const std::int64_t input = arguments[0].intValue;
    if ((input != 0) && (input != 1)) {
        return std::string();
    }
    const std::string& name = arguments[1].text;
    const bool vector = (fn == Fn::eSample) && (function.result.base == B::eVector);
    if (!heldAsOther(input == 0 ? _layout.fields : _layout.sideFields, name, vector)) {
        return std::string();
    }
    const std::string what = "the field '" + name + "' of input " + std::to_string(input);
    if (fn == Fn::eGradient) {
        return "'" + function.name + "' needs a scalar field, and " + what + " holds vectors";
    }
    return "'" + function.name + "' gives " + (vector ? "a vector" : "a float") + " here, but " + what + " holds "
        + (vector ? "scalars" : "vectors");
}

std::vector<PyroResidentField>
pyroFieldKernelWrittenFields(const KernelProgram& program)
{
    std::vector<PyroResidentField> fields;
    for (const KernelProgramBinding& b : program.bindings) {
        if (!b.written || !isFieldBinding(b) || isVelocity(b.name)) {
            continue;
        }
        PyroResidentField f;
        f.name = b.name;
        f.type = b.type.base == B::eVector ? FieldType::eVector : FieldType::eScalar;
        fields.push_back(std::move(f));
    }
    return fields;
}

bool
pyroFieldKernelWritesVelocity(const KernelProgram& program)
{
    for (const KernelProgramBinding& b : program.bindings) {
        if (b.written && isFieldBinding(b) && isVelocity(b.name)) {
            return true;
        }
    }
    return false;
}

bool
pyroFieldKernelReadsNeighbours(const KernelProgram& program)
{
    for (const KernelInstruction& in : program.instructions) {
        const FnEntry* entry = bindingFunction(program, in);
        if (!entry || entry->fn == Fn::eParameter) {
            continue;
        }
        const KernelOperand* args = program.operands.data() + in.operandBegin + in.b;
        const std::optional<std::int32_t> input = kernelConstantInt(program, args[0]);
        if (!input || (*input == 0)) {
            return true;
        }
    }
    return false;
}

KernelRunResult
pyroFieldKernelRun(const KernelProgram& program,
                   SparseTileField& field,
                   const PyroFieldKernelRunOptions& options)
{
    KernelRunResult result;
    try {
        FieldRun run(program, field, options);
        KernelRunOptions runOptions;
        runOptions.threads = options.threads;
        runOptions.aborted = options.aborted;
        result = kernelRun(program, run, runOptions);
        if (result.status == KernelRunStatus::eDone) {
            run.finish();
        }
    } catch (const std::exception& e) {
        result.status = KernelRunStatus::eFailed;
        result.error = e.what();
    }
    return result;
}

NATRON_NAMESPACE_EXIT
