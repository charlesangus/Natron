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

#include "CurveKernelBinding.h"

#include <bit>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

using B = KernelBaseType;

enum class Builtin : std::int32_t {
    eI,
    eC,
    eNumSamples,
    eNumCurves,
    eFrame,
    eTime,
};

enum class Fn : std::uint8_t {
    eChFloat,
    eChInt,
    eChVector,
    eChString,
    eChRamp,
    eCurveSample,
    eCurveSampleAt,
    eCurveName,
};

struct FnEntry {
    KernelFunctionSignature signature;
    Fn fn;
};

KernelParameter
constantParam(KernelType t)
{
    return KernelParameter { t, true };
}

KernelParameter
param(KernelType t)
{
    return KernelParameter { t, false };
}

std::vector<FnEntry>
buildFunctionTable()
{
    std::vector<FnEntry> table;
    const auto add = [&](const char* name, Fn fn, KernelType result, std::vector<KernelParameter> params) {
        FnEntry e;
        e.signature.name = name;
        e.signature.result = result;
        e.signature.params = std::move(params);
        e.signature.sideEffects = false;
        // The front end merges calls whose id, name and result match, so each signature has its own.
        e.signature.id = std::int32_t(table.size());
        e.fn = fn;
        table.push_back(std::move(e));
    };
    const KernelType i(B::eInt);
    const KernelType f(B::eFloat);
    const KernelType v(B::eVector);
    const KernelType s(B::eString);

    add("ch", Fn::eChFloat, f, { constantParam(s) });
    add("chf", Fn::eChFloat, f, { constantParam(s) });
    add("chi", Fn::eChInt, i, { constantParam(s) });
    add("chv", Fn::eChVector, v, { constantParam(s) });
    add("chs", Fn::eChString, s, { constantParam(s) });
    add("chramp", Fn::eChRamp, f, { constantParam(s), param(f) });
    add("curveSample", Fn::eCurveSample, f, { constantParam(i), param(s), param(i) });
    add("curveSampleAt", Fn::eCurveSampleAt, f, { constantParam(i), param(s), param(f) });
    add("curveName", Fn::eCurveName, s, {});

    return table;
}

const std::vector<FnEntry>&
functionTable()
{
    static const std::vector<FnEntry> table = buildFunctionTable();

    return table;
}

bool
isParameterReader(Fn fn)
{
    return fn == Fn::eChFloat || fn == Fn::eChInt || fn == Fn::eChVector || fn == Fn::eChString || fn == Fn::eChRamp;
}

bool
readsInput(Fn fn)
{
    return fn == Fn::eCurveSample || fn == Fn::eCurveSampleAt;
}

bool
parameterReadable(Fn fn,
                  CurveKernelParameterKind kind)
{
    switch (fn) {
    case Fn::eChString:
        return kind == CurveKernelParameterKind::eString;
    case Fn::eChRamp:
        return kind == CurveKernelParameterKind::eRamp;
    default:
        return kind == CurveKernelParameterKind::eNumber;
    }
}

const char*
parameterKindName(CurveKernelParameterKind kind)
{
    switch (kind) {
    case CurveKernelParameterKind::eNumber:
        return "a number";
    case CurveKernelParameterKind::eString:
        return "a string";
    case CurveKernelParameterKind::eRamp:
        return "a ramp";
    }

    return "unknown";
}

// Empty when the parameter exists and fn can read it.
std::string
parameterError(const CurveKernelParameters* parameters,
               Fn fn,
               const std::string& function,
               const std::string& name)
{
    const auto it = parameters ? parameters->find(name) : CurveKernelParameters::const_iterator();
    if (!parameters || (it == parameters->end())) {
        return "unknown parameter '" + name + "'";
    }
    if (!parameterReadable(fn, it->second.kind)) {
        return "'" + function + "' cannot read the parameter '" + name + "': it is " + parameterKindName(it->second.kind);
    }

    return std::string();
}

std::string
inputError(std::int64_t input)
{
    return (input == 0) || (input == 1) ? std::string() : "a curve kernel reads input 0 or 1, not " + std::to_string(input);
}

const std::map<std::string_view, std::pair<Builtin, B>>&
builtinTable()
{
    static const std::map<std::string_view, std::pair<Builtin, B>> table = {
        { "I", { Builtin::eI, B::eInt } },
        { "C", { Builtin::eC, B::eInt } },
        { "NumSamples", { Builtin::eNumSamples, B::eInt } },
        { "NumCurves", { Builtin::eNumCurves, B::eInt } },
        { "Frame", { Builtin::eFrame, B::eFloat } },
        { "Time", { Builtin::eTime, B::eFloat } },
    };

    return table;
}

std::int32_t
toInt32(double value)
{
    if (!(value == value)) {
        return 0;
    }
    if (value >= 2147483647.) {
        return INT32_MAX;
    }
    if (value <= -2147483648.) {
        return INT32_MIN;
    }

    return std::int32_t(value);
}

std::int32_t
countToInt32(std::size_t count)
{
    return count > std::size_t(INT32_MAX) ? INT32_MAX : std::int32_t(count);
}

struct CallSite {
    bool active = false;
    Fn fn = Fn::eChFloat;
    const CurveKernelParameter* parameter = nullptr;
    const CurveNetSampleSet* set = nullptr;
};

enum class SlotKind {
    eBuiltin,
    eValue,
    eSecondValue,
};

struct Slot {
    const KernelProgramBinding* binding = nullptr;
    SlotKind kind = SlotKind::eValue;
    Builtin builtin = Builtin::eI;
};

class CurveKernelRun;

class CurveKernelWorker : public KernelRunWorker {
public:
    explicit CurveKernelWorker(const CurveKernelRun& run)
        : _run(run)
    {
    }

    std::size_t beginItem(std::size_t item) override;
    void gather(std::size_t first, int laneCount, KernelRegisters& registers) override;
    void scatter(std::size_t first, int laneCount, const KernelRegisters& registers) override;

    void endItem(std::size_t) override
    {
    }

    void call(const KernelCall& call) override;

private:
    void readParameter(const KernelCall& call, Fn fn, const CurveKernelParameter& parameter) const;
    void readCurve(const KernelCall& call, Fn fn, const CurveNetSampleSet* set) const;

    const CurveKernelRun& _run;
    const CurveKernelItem* _item = nullptr;
    const CurveNetSampleSet::SampledCurve* _curve = nullptr;
    const CurveNetSampleSet::SampledCurve* _second = nullptr;
    std::size_t _batchFirst = 0;
};

class CurveKernelRun : public KernelRunContext {
public:
    CurveKernelRun(const KernelProgram& program,
                   const CurveNetSampleSet& input,
                   const CurveNetSampleSet* second,
                   std::span<const CurveKernelItem> items,
                   const CurveKernelRunOptions& options)
        : _program(program)
        , _input(input)
        , _second(second)
        , _items(items)
        , _options(options)
    {
        for (const KernelProgramBinding& b : program.bindings) {
            prepareSlot(b);
        }
        _calls.resize(program.instructions.size());
        for (std::uint32_t k = 0; k < program.instructions.size(); ++k) {
            prepareCall(k, program.instructions[k]);
        }
    }

    std::size_t itemCount() const override
    {
        return _items.size();
    }

    std::unique_ptr<KernelRunWorker> createWorker() override
    {
        return std::make_unique<CurveKernelWorker>(*this);
    }

private:
    friend class CurveKernelWorker;

    void prepareSlot(const KernelProgramBinding& b)
    {
        Slot slot;
        slot.binding = &b;
        if (b.variable.kind == KernelVariableKind::eBuiltin) {
            slot.kind = SlotKind::eBuiltin;
            slot.builtin = Builtin(b.variable.id);
        } else if (b.name != "V") {
            throw KernelRunError("a curve has no attribute '" + b.name + "'");
        } else if (!b.type.is(B::eFloat)) {
            throw KernelRunError("'V' is a float");
        } else if (b.input == 0) {
            slot.kind = SlotKind::eValue;
        } else if (b.input == 1) {
            if (b.written) {
                throw KernelRunError("'@opinput1_V' is read-only");
            }
            slot.kind = SlotKind::eSecondValue;
        } else {
            throw KernelRunError(inputError(b.input));
        }
        _slots.push_back(slot);
    }

    void prepareCall(std::uint32_t instruction,
                     const KernelInstruction& in)
    {
        if (in.op != KernelOp::eCall) {
            return;
        }
        const KernelProgramFunction& function = _program.functions.at(std::size_t(in.imm));
        if (function.provider != KernelFunctionProvider::eBinding) {
            return;
        }
        const std::vector<FnEntry>& table = functionTable();
        if ((function.signature.id < 0) || (std::size_t(function.signature.id) >= table.size())) {
            throw KernelRunError("'" + function.signature.name + "' is not a curve function");
        }
        CallSite site;
        site.active = true;
        site.fn = table[std::size_t(function.signature.id)].fn;
        const KernelOperand* args = _program.operands.data() + in.operandBegin + in.b;
        if (isParameterReader(site.fn)) {
            const std::string* name = kernelConstantString(_program, args[0]);
            if (!name) {
                throw KernelRunError("'" + function.signature.name + "' needs a literal name");
            }
            const std::string error = parameterError(_options.parameters, site.fn, function.signature.name, *name);
            if (!error.empty()) {
                throw KernelRunError(error);
            }
            site.parameter = &_options.parameters->find(*name)->second;
        } else if (readsInput(site.fn)) {
            const std::optional<std::int32_t> input = kernelConstantInt(_program, args[0]);
            if (!input) {
                throw KernelRunError("'" + function.signature.name + "' needs a literal input number");
            }
            const std::string error = inputError(*input);
            if (!error.empty()) {
                throw KernelRunError(error);
            }
            site.set = (*input == 0) ? &_input : _second;
        }
        _calls[instruction] = site;
    }

    const KernelProgram& _program;
    const CurveNetSampleSet& _input;
    const CurveNetSampleSet* _second;
    std::span<const CurveKernelItem> _items;
    const CurveKernelRunOptions& _options;
    std::vector<Slot> _slots;
    std::vector<CallSite> _calls;
};

std::size_t
CurveKernelWorker::beginItem(std::size_t item)
{
    _item = &_run._items[item];
    _curve = &_run._input.curve(_item->curve);
    _second = _run._second ? _run._second->find(_curve->name()) : nullptr;
    if (_item->description->samples.size() != _curve->sampleCount()) {
        throw KernelRunError("the curve " + _curve->name() + " changed its sample count before the run");
    }

    return _curve->sampleCount();
}

void
CurveKernelWorker::gather(std::size_t first,
                          int laneCount,
                          KernelRegisters& registers)
{
    _batchFirst = first;
    const std::vector<double>& samples = _item->description->samples;
    for (const Slot& slot : _run._slots) {
        const KernelProgramBinding& b = *slot.binding;
        if (!b.needsGather) {
            continue;
        }
        switch (slot.kind) {
        case SlotKind::eValue: {
            float* out = registers.f(b.registers[0]);
            for (int l = 0; l < laneCount; ++l) {
                out[l] = float(samples[first + std::size_t(l)]);
            }
            break;
        }
        case SlotKind::eSecondValue: {
            float* out = registers.f(b.registers[0]);
            for (int l = 0; l < laneCount; ++l) {
                const double frame = _curve->frameAtIndex(double(first + std::size_t(l)));
                out[l] = float(_second ? _second->sample(frame) : _item->description->defaultValue);
            }
            break;
        }
        case SlotKind::eBuiltin:
            if ((slot.builtin == Builtin::eFrame) || (slot.builtin == Builtin::eTime)) {
                float* out = registers.f(b.registers[0]);
                for (int l = 0; l < laneCount; ++l) {
                    const double frame = _curve->frameAtIndex(double(first + std::size_t(l)));
                    out[l] = float((slot.builtin == Builtin::eFrame) ? frame : frame / _curve->fps());
                }
                break;
            }
            std::int32_t* out = registers.i(b.registers[0]);
            for (int l = 0; l < laneCount; ++l) {
                switch (slot.builtin) {
                case Builtin::eI:
                    out[l] = countToInt32(first + std::size_t(l));
                    break;
                case Builtin::eC:
                    out[l] = countToInt32(_item->curve);
                    break;
                case Builtin::eNumSamples:
                    out[l] = countToInt32(_curve->sampleCount());
                    break;
                case Builtin::eNumCurves:
                    out[l] = countToInt32(_run._input.curveCount());
                    break;
                case Builtin::eFrame:
                case Builtin::eTime:
                    break;
                }
            }
            break;
        }
    }
}

void
CurveKernelWorker::scatter(std::size_t first,
                           int laneCount,
                           const KernelRegisters& registers)
{
    std::vector<double>& samples = _item->description->samples;
    for (const Slot& slot : _run._slots) {
        const KernelProgramBinding& b = *slot.binding;
        if ((slot.kind != SlotKind::eValue) || !b.written) {
            continue;
        }
        const float* in = registers.f(b.registers[0]);
        for (int l = 0; l < laneCount; ++l) {
            double& sample = samples[first + std::size_t(l)];
            // V is single precision in the kernel; a lane that still holds the value gathered from it keeps the
            // double sample, so only the values the program changes are rounded to float.
            if (std::bit_cast<std::uint32_t>(in[l]) != std::bit_cast<std::uint32_t>(float(sample))) {
                sample = double(in[l]);
            }
        }
    }
}

void
CurveKernelWorker::call(const KernelCall& call)
{
    const CallSite& site = _run._calls.at(call.instruction);
    if (!site.active) {
        throw KernelRunError("'" + call.function.signature.name + "' is not a curve function");
    }
    if (isParameterReader(site.fn)) {
        readParameter(call, site.fn, *site.parameter);

        return;
    }
    if (readsInput(site.fn)) {
        readCurve(call, site.fn, site.set);

        return;
    }
    std::string* out = call.registers.s(call.results[0].reg);
    for (int l = 0; l < call.laneCount; ++l) {
        if (call.mask[l]) {
            out[l] = _curve->name();
        }
    }
}

void
CurveKernelWorker::readParameter(const KernelCall& call,
                                 Fn fn,
                                 const CurveKernelParameter& parameter) const
{
    KernelRegisters& r = call.registers;
    if (fn == Fn::eChString) {
        std::string* out = r.s(call.results[0].reg);
        for (int l = 0; l < call.laneCount; ++l) {
            if (call.mask[l]) {
                out[l] = parameter.string;
            }
        }

        return;
    }
    if (fn == Fn::eChRamp) {
        float* out = r.f(call.results[0].reg);
        const float* x = r.f(call.arguments[1].reg);
        for (int l = 0; l < call.laneCount; ++l) {
            if (call.mask[l]) {
                out[l] = parameter.ramp ? float(parameter.ramp(double(x[l]))) : 0.f;
            }
        }

        return;
    }
    for (std::size_t c = 0; c < call.results.size(); ++c) {
        const bool present = int(c) < parameter.components;
        const CurveNetKnobValues* values = (present && (c < parameter.perSample.size())) ? &parameter.perSample[c].of(_curve->name()) : nullptr;
        const double constant = present ? parameter.values[c] : 0.;
        const auto valueAt = [&](int l) { return values ? (*values)[_batchFirst + std::size_t(l)] : constant; };
        if (fn == Fn::eChInt) {
            std::int32_t* out = r.i(call.results[c].reg);
            for (int l = 0; l < call.laneCount; ++l) {
                if (call.mask[l]) {
                    out[l] = toInt32(std::round(valueAt(l)));
                }
            }
            continue;
        }
        float* out = r.f(call.results[c].reg);
        for (int l = 0; l < call.laneCount; ++l) {
            if (call.mask[l]) {
                out[l] = float(valueAt(l));
            }
        }
    }
}

void
CurveKernelWorker::readCurve(const KernelCall& call,
                             Fn fn,
                             const CurveNetSampleSet* set) const
{
    KernelRegisters& r = call.registers;
    float* out = r.f(call.results[0].reg);
    const std::string* names = r.s(call.arguments[1].reg);
    const CurveNetSampleSet::SampledCurve* curve = nullptr;
    const std::string* curveName = nullptr;
    for (int l = 0; l < call.laneCount; ++l) {
        if (!call.mask[l]) {
            continue;
        }
        if (!curveName || (*curveName != names[l])) {
            curveName = &names[l];
            curve = set ? set->find(names[l]) : nullptr;
        }
        if (!curve) {
            out[l] = 0.f;
        } else if (fn == Fn::eCurveSample) {
            out[l] = float(curve->sampleAtIndex(double(r.i(call.arguments[2].reg)[l])));
        } else {
            out[l] = float(curve->sample(double(r.f(call.arguments[2].reg)[l])));
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveKernelParameters
curveKernelParametersFrom(const GeoKernelParameters& parameters)
{
    CurveKernelParameters result;
    for (const auto& entry : parameters) {
        CurveKernelParameter p;
        switch (entry.second.kind) {
        case GeoKernelParameterKind::eNumber:
            p.kind = CurveKernelParameterKind::eNumber;
            break;
        case GeoKernelParameterKind::eString:
            p.kind = CurveKernelParameterKind::eString;
            break;
        case GeoKernelParameterKind::eRamp:
            p.kind = CurveKernelParameterKind::eRamp;
            break;
        }
        p.components = entry.second.components;
        p.values = entry.second.values;
        p.string = entry.second.string;
        p.ramp = entry.second.ramp;
        result.emplace(entry.first, std::move(p));
    }

    return result;
}

CurveKernelBinding::CurveKernelBinding(const CurveKernelParameters* parameters)
    : _parameters(parameters)
{
}

std::optional<KernelVariable>
CurveKernelBinding::builtinVariable(std::string_view name) const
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
CurveKernelBinding::bindAttribute(const KernelAttributeRequest& request) const
{
    KernelBindResult result;
    if (request.name != "V") {
        result.error = "a curve has no attribute '" + request.name + "': its value is @V";

        return result;
    }
    const std::string input = inputError(request.input);
    if (!input.empty()) {
        result.error = input;

        return result;
    }
    if (!request.type.is(B::eFloat)) {
        result.error = "'V' is a float";

        return result;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eAttribute;
    v.type = request.type;
    v.readOnly = request.input != 0;
    result.variable = v;

    return result;
}

void
CurveKernelBinding::functions(std::string_view name,
                              std::vector<KernelFunctionSignature>& overloads) const
{
    for (const FnEntry& e : functionTable()) {
        if (e.signature.name == name) {
            overloads.push_back(e.signature);
        }
    }
}

std::vector<KernelFunctionSignature>
CurveKernelBinding::functionSignatures()
{
    std::vector<KernelFunctionSignature> out;
    for (const FnEntry& e : functionTable()) {
        out.push_back(e.signature);
    }

    return out;
}

std::vector<std::pair<std::string, KernelType>>
CurveKernelBinding::builtinVariables()
{
    std::vector<std::pair<std::string, KernelType>> out;
    for (const auto& entry : builtinTable()) {
        out.emplace_back(std::string(entry.first), KernelType(entry.second.second));
    }

    return out;
}

std::string
CurveKernelBinding::checkLiteralArgument(const KernelFunctionSignature& function,
                                         std::size_t argument,
                                         const KernelLiteral& value) const
{
    const std::vector<FnEntry>& table = functionTable();
    if ((argument != 0) || (function.id < 0) || (std::size_t(function.id) >= table.size())) {
        return std::string();
    }
    const Fn fn = table[std::size_t(function.id)].fn;
    if (isParameterReader(fn)) {
        return parameterError(_parameters, fn, function.name, value.text);
    }
    if (readsInput(fn)) {
        return inputError(value.intValue);
    }

    return std::string();
}

const CurveKernelContext&
CurveKernelContext::instance()
{
    static const CurveKernelContext context;

    return context;
}

std::string
CurveKernelContext::getName() const
{
    return "curve";
}

std::unique_ptr<KernelBinding>
CurveKernelContext::createBinding(int /*domain*/) const
{
    return std::make_unique<CurveKernelBinding>();
}

const std::vector<KernelContextBuiltin>&
CurveKernelContext::getBuiltins() const
{
    static const std::vector<KernelContextBuiltin> builtins = {
        { "I", "int" },
        { "C", "int" },
        { "NumSamples", "int" },
        { "NumCurves", "int" },
        { "Frame", "float" },
        { "Time", "float" },
    };

    return builtins;
}

const std::vector<KernelContextAttribute>&
CurveKernelContext::getStandardAttributes() const
{
    static const std::vector<KernelContextAttribute> attributes = {
        { "V", "float" },
    };

    return attributes;
}

std::string
CurveKernelContext::getInputLabel(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < getInputCount()) ? "Input " + std::to_string(inputNb) : std::string();
}

bool
CurveKernelContext::hasInputBuiltin(int inputNb,
                                    const std::string& name) const
{
    return (inputNb <= 0) || (name == "Frame") || (name == "Time");
}

std::string
CurveKernelContext::getOutputDescription() const
{
    return "The result of the curve kernel: the value connected to V becomes the value of the sample "
           "the kernel runs on. With nothing connected the sample keeps its value.";
}

std::string
CurveKernelContext::getOutputPortHint(const KernelContextAttribute& attribute) const
{
    return "The sample's new " + attribute.name + " when connected; with nothing connected the sample keeps its value.";
}

KernelRunResult
curveKernelRun(const KernelProgram& program,
               const CurveNetSampleSet& input,
               const CurveNetSampleSet* second,
               std::span<const CurveKernelItem> items,
               const CurveKernelRunOptions& options)
{
    try {
        CurveKernelRun run(program, input, second, items, options);
        KernelRunOptions runOptions;
        runOptions.threads = options.threads;
        runOptions.aborted = options.aborted;

        return kernelRun(program, run, runOptions);
    } catch (const KernelRunError& e) {
        KernelRunResult result;
        result.status = KernelRunStatus::eFailed;
        result.error = e.what();

        return result;
    }
}

NATRON_NAMESPACE_EXIT
