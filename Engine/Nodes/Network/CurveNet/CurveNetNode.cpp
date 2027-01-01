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

#include "CurveNetNode.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The frame at which an expression giving one value for the whole cook is evaluated.
const double kWholeCookFrame = 1.;

// Above it a double no longer holds every sample index.
const double kMaxSampleIndex = 9007199254740992.;

const char* const kCurvePageAttributes[] = {
    kCurveNetNodeParamRange,
    kCurveNetNodeParamStart,
    kCurveNetNodeParamEnd,
    kCurveNetNodeParamOverrideSampleRate,
    kCurveNetNodeParamSampleRate,
    kCurveNetNodeParamInterpolation,
    kCurveNetNodeParamExtendLeft,
    kCurveNetNodeParamExtendRight,
    kCurveNetNodeParamDefaultValue,
    kCurveNetNodeParamUseDefaultValue,
};

const std::vector<std::string> kInterpolationChoices = { "hold", "linear", "cubic" };
const std::vector<std::string> kExtendChoices = { "hold", "defaultValue", "cycle", "mirror", "slope" };

void
setError(std::string* error,
         const std::string& message)
{
    if (error) {
        *error = message;
    }
}

NetworkAttribute
pageAttribute(const std::string& name,
              NetworkKnobKind kind,
              const std::string& hint)
{
    NetworkAttribute attribute;
    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = kCurveNetNodePage;
    attribute.knob = kind;
    attribute.port.attribute = name;
    attribute.port.page = kCurveNetNodePage;

    return attribute;
}

NetworkAttribute
numberAttribute(const std::string& name,
                double defaultValue,
                double displayMinimum,
                double displayMaximum,
                const std::string& hint)
{
    NetworkAttribute attribute = pageAttribute(name, NetworkKnobKind::Double, hint);
    attribute.defaults = { defaultValue };
    attribute.hasDisplayMinimum = true;
    attribute.displayMinimum = displayMinimum;
    attribute.hasDisplayMaximum = true;
    attribute.displayMaximum = displayMaximum;

    return attribute;
}

NetworkAttribute
choiceAttribute(const std::string& name,
                const std::vector<std::string>& ids,
                int defaultChoice,
                const std::string& hint)
{
    NetworkAttribute attribute = pageAttribute(name, NetworkKnobKind::Choice, hint);
    for (const std::string& id : ids) {
        NetworkChoice choice;
        choice.id = id;
        choice.label = shaderLabelFromScriptName(id);
        choice.value = id;
        attribute.choices.push_back(choice);
    }
    attribute.defaultChoice = defaultChoice;

    return attribute;
}

// The choices of an Operator Curve page knob: From Input, then those of the Generator page.
std::vector<std::string>
withFromInput(const std::vector<std::string>& ids)
{
    std::vector<std::string> ret = { "fromInput" };

    ret.insert(ret.end(), ids.begin(), ids.end());

    return ret;
}

NetworkAttribute
operatorExtendAttribute(const std::string& name,
                        const std::string& where)
{
    return choiceAttribute(name, withFromInput(kExtendChoices), 0,
                           "What the curves return " + where + ". From Input keeps each input curve's own, Hold repeats "
                                                               "the nearest sample, Default Value returns the curve's default value, Cycle repeats the "
                                                               "curve, Mirror repeats it back and forth, and Slope continues in a straight line.");
}

NetworkAttribute
extendAttribute(const std::string& name,
                const std::string& where)
{
    return choiceAttribute(name, kExtendChoices, (int)CurveNetExtend::Hold,
                           "What the curves return " + where + ". Hold repeats the nearest sample, Default Value returns the "
                                                               "Default Value below, Cycle repeats the curve, Mirror repeats it back and forth, and Slope "
                                                               "continues in a straight line.");
}

// Where the value of a knob dimension is decided: the knob itself, or the one it is linked to.
struct ValueSource {
    KnobIPtr knob;
    int dimension = 0;
    bool hasExpression = false;
    bool driven = false;
    bool variesOverTime = false;
};

ValueSource
findValueSource(const KnobIPtr& knob,
                int dimension)
{
    ValueSource source;
    source.knob = knob;
    source.dimension = dimension;
    // Overrides, then drivers, then expressions, then links decide a value, as in
    // Knob::getValueAtTime(). An override, such as an export's, is not animation, so without this
    // an unkeyed exported knob would be read at one frame only.
    for (;;) {
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(source.knob.get());
        if (helper && (helper->getValueOverride(source.dimension) || helper->getDriver(source.dimension))) {
            source.driven = true;
            source.variesOverTime = true;

            return source;
        }
        if (!source.knob->getExpression(source.dimension).empty()) {
            source.hasExpression = true;
            source.variesOverTime = true;

            return source;
        }
        const std::pair<int, KnobIPtr> master = source.knob->getMaster(source.dimension);
        if (!master.second || (master.first < 0) || (master.first >= master.second->getDimension())) {
            source.variesOverTime = source.knob->isAnimated(source.dimension, ViewIdx(0));

            return source;
        }
        source.knob = master.second;
        source.dimension = master.first;
    }
}

std::string
knobTitle(const KnobIPtr& knob)
{
    return knob->getLabel() + " (" + knob->getName() + ")";
}

// Reads knob at frame through read, which returns its value. False when the expression deciding it
// fails there: the value read is then not one the expression computed.
template <typename T, typename Read>
bool
readChecked(const KnobIPtr& knob,
            const ValueSource& source,
            double frame,
            const Read& read,
            T* value,
            std::string* error)
{
    T result = read();
    if (source.hasExpression && !source.knob->isExpressionValid(source.dimension, nullptr)) {
        // The state is the expression's, not this read's: a kept result returns without looking at
        // it, so a failure at another frame still shows. Evaluating again settles this frame.
        // Clearing is safe from a worker, even on another node's knob: the results are only a
        // cache, cleared under its write lock, and the generation it moves makes any evaluation
        // already running drop its result instead of storing it. A render thread reading at the
        // same time computes its value again; nothing else changes.
        source.knob->clearExpressionsResults(source.dimension);
        result = read();
        std::string reason;
        if (!source.knob->isExpressionValid(source.dimension, &reason)) {
            setError(error, "The expression of " + knobTitle(knob) + " fails at frame " + QString::number(frame).toStdString() + ": " + reason);

            return false;
        }
    }
    *value = result;

    return true;
}

// A knob read as a number, with its type found once.
class NumericKnob {
public:
    explicit NumericKnob(const KnobIPtr& knob)
        : _double(dynamic_cast<KnobDoubleBase*>(knob.get()))
        , _int(dynamic_cast<KnobIntBase*>(knob.get()))
        , _bool(dynamic_cast<KnobBoolBase*>(knob.get()))
    {
    }

    bool isNumeric() const
    {
        return _double || _int || _bool;
    }

    double valueAt(double frame,
                   int dimension) const
    {
        if (_double) {
            return _double->getValueAtTime(frame, dimension, ViewIdx(0));
        }
        if (_int) {
            return (double)_int->getValueAtTime(frame, dimension, ViewIdx(0));
        }

        return _bool->getValueAtTime(frame, dimension, ViewIdx(0)) ? 1. : 0.;
    }

    // What valueAt() returns for a value read from the knob's curve.
    double fromCurve(double value) const
    {
        if (_double) {
            return value;
        }
        if (_int) {
            return (double)(int)value;
        }

        return (bool)value ? 1. : 0.;
    }

private:
    KnobDoubleBase* _double;
    KnobIntBase* _int;
    KnobBoolBase* _bool;
};

bool
isReadable(const KnobIPtr& knob,
           int dimension,
           std::string* error)
{
    if (!knob || (dimension < 0) || (dimension >= knob->getDimension()) || !NumericKnob(knob).isNumeric()) {
        setError(error, knob ? knobTitle(knob) + " is not a number" : std::string("A parameter is missing"));

        return false;
    }

    return true;
}

template <typename E>
E
choiceOf(double index,
         E last)
{
    return (E)std::clamp((int)index, 0, (int)last);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveNetNode::CurveNetNode(NodePtr node)
    : NetworkNode(node)
{
}

CurveNetNode::~CurveNetNode()
{
}

void
CurveNetNode::quitBackgroundWork(bool blocking)
{
    CurveNetCookScheduler::quitCooksOf(this, blocking);
}

void
CurveNetNode::addCurvePage(NetworkNodeLayout* layout,
                           CurvePageKind kind)
{
    layout->pages.push_back(kCurveNetNodePage);

    if (kind == CurvePageKind::Operator) {
        layout->attributes.push_back(choiceAttribute(kCurveNetNodeParamInterpolation, withFromInput(kInterpolationChoices), 0,
                                                     "How the curves are read between two samples. From Input keeps each input "
                                                     "curve's own."));
        layout->attributes.push_back(operatorExtendAttribute(kCurveNetNodeParamExtendLeft, "before the first sample"));
        layout->attributes.push_back(operatorExtendAttribute(kCurveNetNodeParamExtendRight, "after the last sample"));
        NetworkAttribute useDefault = pageAttribute(kCurveNetNodeParamUseDefaultValue, NetworkKnobKind::Bool,
                                                    "Give the curves Default Value as their default value, instead of each "
                                                    "input curve's own.");
        useDefault.defaults = { 0. };
        layout->attributes.push_back(useDefault);
        layout->attributes.push_back(numberAttribute(kCurveNetNodeParamDefaultValue, 0., -1., 1.,
                                                     "The value outside the samples where the extend is Default Value, and of a "
                                                     "curve without samples, when Use Default Value is on."));
        for (const NetworkAttribute& attribute : CurveNetExportFlag::attributes(kCurveNetNodePage)) {
            layout->attributes.push_back(attribute);
        }

        return;
    }

    layout->attributes.push_back(choiceAttribute(kCurveNetNodeParamRange, { "projectRange", "custom", "unbounded" }, (int)CurveNetRangeMode::Unbounded,
                                                 "The frames the curves are computed over: the project's frame range, Start to End, "
                                                 "or, for Unbounded, whatever frames the nodes below and the views ask for, so that "
                                                 "a curve moved in time still has values where it lands. Where a node needs an "
                                                 "Unbounded curve's start or end, they are the project's."));
    layout->attributes.push_back(numberAttribute(kCurveNetNodeParamStart, 1., 0., 100.,
                                                 "The frame of the first sample, when Curve Range is Custom."));
    layout->attributes.push_back(numberAttribute(kCurveNetNodeParamEnd, 100., 0., 100.,
                                                 "The last frame of the curves, when Curve Range is Custom. When it falls between "
                                                 "two samples, the later one is the last."));
    NetworkAttribute overrideRate = pageAttribute(kCurveNetNodeParamOverrideSampleRate, NetworkKnobKind::Bool,
                                                  "Use Sample Rate instead of one sample per frame.");
    overrideRate.defaults = { 0. };
    layout->attributes.push_back(overrideRate);
    layout->attributes.push_back(numberAttribute(kCurveNetNodeParamSampleRate, 24., 1., 240.,
                                                 "The number of samples per second, when Override Sample Rate is on. Frames are "
                                                 "converted to seconds with the project's frame rate."));
    layout->attributes.push_back(choiceAttribute(kCurveNetNodeParamInterpolation, kInterpolationChoices, (int)CurveNetInterpolation::Linear,
                                                 "How the curves are read between two samples."));
    layout->attributes.push_back(extendAttribute(kCurveNetNodeParamExtendLeft, "before the first sample"));
    layout->attributes.push_back(extendAttribute(kCurveNetNodeParamExtendRight, "after the last sample"));
    layout->attributes.push_back(numberAttribute(kCurveNetNodeParamDefaultValue, 0., -1., 1.,
                                                 "The value outside the samples where the extend is Default Value, and of a curve "
                                                 "without samples."));
    for (const NetworkAttribute& attribute : CurveNetExportFlag::attributes(kCurveNetNodePage)) {
        layout->attributes.push_back(attribute);
    }
}

bool
CurveNetNode::passesFirstInputThrough() const
{
    NodePtr node = getNode();

    while (node) {
        const KnobBoolPtr disabled = node->getDisabledKnob();
        if (disabled && disabled->getValueAtTime(kWholeCookFrame)) {
            return true;
        }
        const NodeCollectionPtr collection = node->getGroup();
        const NodeGroup* const group = dynamic_cast<const NodeGroup*>(collection.get());
        node = group ? group->getNode() : NodePtr();
    }

    return false;
}

bool
CurveNetNode::resolveCookSettings(CurveNetCookSettings* settings,
                                  std::string* error) const
{
    const AppInstancePtr app = getApp();
    if (!app) {
        setError(error, "The node is in no project");

        return false;
    }
    const ProjectPtr project = app->getProject();
    CurveNetCookSettings ret;

    ret.fps = project->getProjectFrameRate();
    if (!std::isfinite(ret.fps) || (ret.fps <= 0.)) {
        setError(error, "The project frame rate must be above 0");

        return false;
    }
    ret.sampleRate = ret.fps;
    project->getFrameRange(&ret.startFrame, &ret.endFrame);
    ret.projectStartFrame = ret.startFrame;
    ret.projectEndFrame = ret.endFrame;

    if (findAttribute(kCurveNetNodeParamRange)) {
        double range = 0., overrideRate = 0., interpolation = 0., extendLeft = 0., extendRight = 0.;
        const std::pair<const char*, double*> reads[] = {
            { kCurveNetNodeParamRange, &range },
            { kCurveNetNodeParamOverrideSampleRate, &overrideRate },
            { kCurveNetNodeParamInterpolation, &interpolation },
            { kCurveNetNodeParamExtendLeft, &extendLeft },
            { kCurveNetNodeParamExtendRight, &extendRight },
            { kCurveNetNodeParamDefaultValue, &ret.defaultValue },
        };
        for (const std::pair<const char*, double*>& read : reads) {
            if (!readValue(read.first, read.second, error)) {
                return false;
            }
        }
        const CurveNetRangeMode rangeMode = choiceOf(range, CurveNetRangeMode::Unbounded);
        if (rangeMode == CurveNetRangeMode::Custom) {
            if (!readValue(kCurveNetNodeParamStart, &ret.startFrame, error) || !readValue(kCurveNetNodeParamEnd, &ret.endFrame, error)) {
                return false;
            }
        }
        ret.unbounded = (rangeMode == CurveNetRangeMode::Unbounded);
        ret.ownRange = !ret.unbounded;
        if ((overrideRate != 0.) && !readValue(kCurveNetNodeParamSampleRate, &ret.sampleRate, error)) {
            return false;
        }
        ret.interpolation = choiceOf(interpolation, CurveNetInterpolation::Cubic);
        ret.extendLeft = choiceOf(extendLeft, CurveNetExtend::Slope);
        ret.extendRight = choiceOf(extendRight, CurveNetExtend::Slope);
        ret.interpolationFromInput = false;
        ret.extendLeftFromInput = false;
        ret.extendRightFromInput = false;
        ret.defaultValueFromInput = false;
    } else if (findAttribute(kCurveNetNodeParamUseDefaultValue)) {
        double interpolation = 0., extendLeft = 0., extendRight = 0., useDefault = 0.;
        const std::pair<const char*, double*> reads[] = {
            { kCurveNetNodeParamInterpolation, &interpolation },
            { kCurveNetNodeParamExtendLeft, &extendLeft },
            { kCurveNetNodeParamExtendRight, &extendRight },
            { kCurveNetNodeParamUseDefaultValue, &useDefault },
        };
        for (const std::pair<const char*, double*>& read : reads) {
            if (!readValue(read.first, read.second, error)) {
                return false;
            }
        }
        if ((useDefault != 0.) && !readValue(kCurveNetNodeParamDefaultValue, &ret.defaultValue, error)) {
            return false;
        }
        // Choice 0 is From Input, and the others are the Generator page's, one further on.
        ret.interpolationFromInput = (int)interpolation <= 0;
        ret.extendLeftFromInput = (int)extendLeft <= 0;
        ret.extendRightFromInput = (int)extendRight <= 0;
        ret.defaultValueFromInput = (useDefault == 0.);
        if (!ret.interpolationFromInput) {
            ret.interpolation = choiceOf(interpolation - 1., CurveNetInterpolation::Cubic);
        }
        if (!ret.extendLeftFromInput) {
            ret.extendLeft = choiceOf(extendLeft - 1., CurveNetExtend::Slope);
        }
        if (!ret.extendRightFromInput) {
            ret.extendRight = choiceOf(extendRight - 1., CurveNetExtend::Slope);
        }
    }

    if (!checkCookSettings(&ret, error)) {
        return false;
    }
    *settings = ret;

    return true;
} // CurveNetNode::resolveCookSettings

bool
CurveNetNode::checkCookSettings(CurveNetCookSettings* settings,
                                std::string* error)
{
    CurveNetCookSettings& ret = *settings;

    if (!std::isfinite(ret.fps) || (ret.fps <= 0.)) {
        setError(error, "The project frame rate must be above 0");

        return false;
    }
    if (!std::isfinite(ret.startFrame) || !std::isfinite(ret.endFrame)) {
        setError(error, "The range must start and end at finite frames");

        return false;
    }
    if (ret.endFrame < ret.startFrame) {
        setError(error, "The range ends at frame " + QString::number(ret.endFrame).toStdString() + ", before it starts at frame " + QString::number(ret.startFrame).toStdString());

        return false;
    }
    if (!std::isfinite(ret.sampleRate) || (ret.sampleRate <= 0.)) {
        setError(error, "The sample rate must be above 0");

        return false;
    }

    // An empty curve does the conversion, so that the count agrees to the last bit with where the
    // curves cooked from these settings place a frame.
    CurveNetDescription description = CurveNetCookContext(ret).describeCurve("range");
    CurveNetSampleSet probe;
    if (!probe.addCurve(std::move(description), error)) {
        return false;
    }
    const double lastIndex = std::ceil(probe.curve(0).indexAtFrame(ret.endFrame));
    if (!(lastIndex < kMaxSampleIndex)) {
        setError(error, "The range holds too many samples");

        return false;
    }
    ret.sampleCount = (std::size_t)lastIndex + 1;

    return true;
}

bool
CurveNetNode::dependsOnProjectFrameRange() const
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetNodeParamRange);
    if (!knob) {
        return true;
    }
    // Hashing asks this, and must not run Python.
    if (findValueSource(knob, 0).hasExpression) {
        return true;
    }

    return choiceOf(NumericKnob(knob).valueAt(kWholeCookFrame, 0), CurveNetRangeMode::Unbounded) != CurveNetRangeMode::Custom;
}

bool
CurveNetNode::applyDemand(CurveNetCookSettings* settings,
                          const CurveNetDemand& demand,
                          std::string* error)
{
    CurveNetCookSettings& ret = *settings;

    if (!ret.unbounded || demand.isEmpty()) {
        return true;
    }
    if (!std::isfinite(demand.startFrame) || !std::isfinite(demand.endFrame)) {
        setError(error, "The frames asked for must be finite");

        return false;
    }
    if (!std::isfinite(ret.fps) || (ret.fps <= 0.) || !std::isfinite(ret.sampleRate) || (ret.sampleRate <= 0.)) {
        setError(error, "The sample rate and the project frame rate must be above 0");

        return false;
    }
    if (demand.isStrided()) {
        // Every stride-th sample of the curve's own grid, so that each one is exact at its frame.
        const double stride = std::floor(demand.step * ret.sampleRate / ret.fps + 1e-9);
        if (std::isfinite(stride) && (stride >= 2.) && (stride < kMaxSampleIndex)) {
            ret.sampleRate /= stride;
            ret.sampleStride = stride;
        }
    }
    // The probe places the grid exactly as the curves cooked over it will.
    CurveNetCookSettings grid = ret;
    grid.startFrame = ret.projectStartFrame;
    CurveNetDescription description = CurveNetCookContext(grid).describeCurve("grid");
    CurveNetSampleSet probe;
    if (!probe.addCurve(std::move(description), error)) {
        return false;
    }
    const CurveNetSampleSet::SampledCurve& curve = probe.curve(0);
    const double tolerance = 1e-9;
    const double first = std::floor(curve.indexAtFrame(demand.startFrame) + tolerance);
    const double last = std::ceil(curve.indexAtFrame(demand.endFrame) - tolerance);
    if (!std::isfinite(first) || !std::isfinite(last) || !(std::fabs(first) < kMaxSampleIndex) || !(last - first < kMaxSampleIndex)) {
        setError(error, "The frames asked for hold too many samples");

        return false;
    }
    ret.startFrame = curve.frameAtIndex(first);
    ret.endFrame = std::max(ret.startFrame, curve.frameAtIndex(last));

    return checkCookSettings(&ret, error);
}

CurveNetDemand
CurveNetNode::inputDemand(const CurveNetDemand& output,
                          int input,
                          const CurveNetDemandContext& context) const
{
    (void)input;
    if (context.settings && context.settings->ownRange) {
        return CurveNetDemand::frames(context.settings->startFrame, context.settings->endFrame);
    }

    return output;
}

void
CurveNetNode::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    if (findAttribute(kCurveNetNodeParamInterpolation)) {
        for (const char* attribute : kCurvePageAttributes) {
            disableAnimation(attribute);
        }
        refreshCurvePageEnabled();
    }
    _exportFlag = CurveNetExportFlag::watch(getNode());
}

void
CurveNetNode::onKnobsLoaded()
{
    // The base enables every attribute knob.
    NetworkNode::onKnobsLoaded();
    refreshCurvePageEnabled();
    if (_exportFlag) {
        _exportFlag->refresh();
    }
}

void
CurveNetNode::onReadDependenciesChanged(const KnobIPtr& reader,
                                        int /*dimension*/,
                                        KnobReadDependencyChangeEnum change,
                                        const std::string& /*oldName*/,
                                        const std::string& /*newName*/)
{
    if (_exportFlag) {
        _exportFlag->onReadDependenciesChanged(reader, change);
    }
}

void
CurveNetNode::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                            const NodesList& pasted)
{
    if (_exportFlag) {
        _exportFlag->retargetPasted(oldNewScriptNames, pasted);
    }
}

bool
CurveNetNode::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec view,
                          double time,
                          bool originatedFromMainThread)
{
    const bool handled = NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetNodeParamRange).get()) || (k == getAttributeKnob(kCurveNetNodeParamOverrideSampleRate).get()) || (k == getAttributeKnob(kCurveNetNodeParamUseDefaultValue).get())) {
        refreshCurvePageEnabled();

        return true;
    }

    return handled;
}

void
CurveNetNode::disableAnimation(const std::string& attribute)
{
    if (const KnobIPtr knob = getAttributeKnob(attribute)) {
        knob->setAnimationEnabled(false);
    }
}

bool
CurveNetNode::readValue(const std::string& attribute,
                        double* value,
                        std::string* error,
                        int dimension) const
{
    const KnobIPtr knob = getAttributeKnob(attribute);
    if (!isReadable(knob, dimension, error)) {
        return false;
    }
    const ValueSource source = findValueSource(knob, dimension);
    const NumericKnob numeric(knob);
    const auto read = [&]() { return numeric.valueAt(kWholeCookFrame, dimension); };

    return readChecked(knob, source, kWholeCookFrame, read, value, error);
}

bool
CurveNetNode::readText(const std::string& attribute,
                       std::string* text,
                       std::string* error) const
{
    const KnobIPtr knob = getAttributeKnob(attribute);
    if (!knob) {
        setError(error, "The parameter " + attribute + " is missing");

        return false;
    }

    return readTextKnob(knob, text, error);
}

bool
CurveNetNode::readTextKnob(const KnobIPtr& knob,
                           std::string* text,
                           std::string* error)
{
    KnobStringBase* string = dynamic_cast<KnobStringBase*>(knob.get());
    if (!string) {
        setError(error, knob ? knobTitle(knob) + " is not text" : std::string("A parameter is missing"));

        return false;
    }
    const ValueSource source = findValueSource(knob, 0);
    const auto read = [&]() { return string->getValueAtTime(kWholeCookFrame, 0, ViewIdx(0)); };

    return readChecked(knob, source, kWholeCookFrame, read, text, error);
}

void
CurveNetNode::retargetPastedAttribute(const std::string& attribute,
                                      bool parameterPaths,
                                      const std::map<std::string, std::string>& oldNewScriptNames,
                                      const NodesList& pasted)
{
    const KnobIPtr knob = getAttributeKnob(attribute);
    KnobStringBase* const string = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!string || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(attribute, &text, &error)) {
        return;
    }
    const NodePtr node = getNode();
    const std::string retargeted = parameterPaths ? CurveNetKnobPaths::retargetPastedPaths(node, text, oldNewScriptNames, pasted) : CurveNetKnobPaths::retargetPastedNode(node, text, oldNewScriptNames, pasted);
    if (retargeted != text) {
        string->setValue(retargeted);
    }
}

bool
CurveNetNode::sampleKnob(const CurveNetCookContext& context,
                         const KnobIPtr& knob,
                         int dimension,
                         CurveNetKnobValues* values,
                         std::string* error)
{
    if (!isReadable(knob, dimension, error)) {
        return false;
    }
    const ValueSource source = findValueSource(knob, dimension);
    const NumericKnob numeric(knob);
    const std::size_t count = source.variesOverTime ? context.sampleCount() : 1;

    values->values.assign(count, 0.);
    // Read once under the curve's lock, so that an edit during the cook cannot mix old and new
    // keys. Only an undriven, unexpressed, unlinked curve is read this way: anything else decides
    // the value elsewhere.
    std::shared_ptr<const Curve> curve;
    if (source.variesOverTime && !source.driven && !source.hasExpression && (source.knob == knob)) {
        if (const CurvePtr live = knob->getCurve(ViewIdx(0), dimension)) {
            curve = live->makeLockedCopy();
        }
    }
    if (curve && (curve->getKeyFramesCount() > 0)) {
        for (std::size_t i = 0; i < count; ++i) {
            if (context.isCancelled()) {
                return false;
            }
            values->values[i] = numeric.fromCurve(curve->getValueAt(context.sampleFrame(i)));
        }

        return true;
    }
    for (std::size_t i = 0; i < count; ++i) {
        // One expression can take longer than all the rest of a cook.
        if (context.isCancelled()) {
            return false;
        }
        const double frame = context.sampleFrame(i);
        const auto read = [&]() { return numeric.valueAt(frame, dimension); };
        if (!readChecked(knob, source, frame, read, &values->values[i], error)) {
            return false;
        }
    }

    return true;
}

void
CurveNetNode::setAttributeEnabled(const char* attribute,
                                  bool enabled)
{
    const KnobIPtr knob = getAttributeKnob(attribute);

    if (knob && !knob->getMaster(0).second) {
        knob->setEnabled(0, enabled);
    }
}

void
CurveNetNode::refreshCurvePageEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetNodeParamRange, &value, nullptr)) {
        const bool custom = choiceOf(value, CurveNetRangeMode::Unbounded) == CurveNetRangeMode::Custom;
        setAttributeEnabled(kCurveNetNodeParamStart, custom);
        setAttributeEnabled(kCurveNetNodeParamEnd, custom);
    }
    if (readValue(kCurveNetNodeParamOverrideSampleRate, &value, nullptr)) {
        setAttributeEnabled(kCurveNetNodeParamSampleRate, value != 0.);
    }
    if (readValue(kCurveNetNodeParamUseDefaultValue, &value, nullptr)) {
        setAttributeEnabled(kCurveNetNodeParamDefaultValue, value != 0.);
    }
}

NATRON_NAMESPACE_EXIT
