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

#include "CurveNetImageSample.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <list>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageRender.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kSourcePage = "Source";
const char* const kSamplePage = "Sample";

NetworkAttribute
plainAttribute(const std::string& name,
               const std::string& page,
               NetworkKnobKind kind,
               int dimensions,
               const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = page;
    attribute.knob = kind;
    attribute.dimensions = dimensions;
    attribute.defaults.assign(dimensions, 0.);
    if (dimensions == 2) {
        attribute.dimensionNames = { "x", "y" };
    }
    attribute.port.attribute = name;
    attribute.port.page = page;

    return attribute;
}

NetworkNodeLayout
imageSampleLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_IMAGE_SAMPLE;
    layout.label = "Image Sample";
    layout.description = "Makes curves of an image node's output over time: the value of one pixel, or the mean, "
                         "minimum or maximum over a region, rendered at each sample's frame.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetImageSample.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSourcePage, kSamplePage };
    layout.searchAliases = { "image sample", "pixel", "region", "average", "luminance" };
    layout.buildEffect = &CurveNetImageSample::BuildEffect;

    NetworkAttribute layer = plainAttribute(kCurveNetImageSampleParamLayer, kSourcePage, NetworkKnobKind::Choice, 1,
                                            "The layer of the source to sample. There is one curve per channel of the layer.");
    NetworkChoice rgba;
    rgba.id = kNatronColorLayerID;
    rgba.label = kNatronColorLayerID;
    rgba.value = kNatronColorLayerID;
    layer.choices = { rgba };

    NetworkAttribute pixel = plainAttribute(kCurveNetImageSampleParamPixel, kSamplePage, NetworkKnobKind::Double, 2,
                                            "The pixel sampled in Pixel mode, in canonical coordinates. It may be animated.");
    NetworkAttribute bottomLeft = plainAttribute(kCurveNetImageSampleParamBottomLeft, kSamplePage, NetworkKnobKind::Double, 2,
                                                 "The bottom left corner of the region sampled in Region mode, in canonical coordinates. "
                                                 "It may be animated, and is the source's format when the source is first set.");
    NetworkAttribute size = plainAttribute(kCurveNetImageSampleParamSize, kSamplePage, NetworkKnobKind::Double, 2,
                                           "The width and height of the region sampled in Region mode, in canonical coordinates. It "
                                           "may be animated, and is the source's format when the source is first set.");

    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetImageSampleParamSource, kSourcePage, "",
                                              "The image node to sample: Grade1, or Group1.Grade1 for a node in a group. A node is "
                                              "looked for beside this one first, then in each group around it, up to the project; app. "
                                              "in front looks in the project only. Renaming the node updates this text, and pasting or "
                                              "duplicating this node together with that node makes the copy name the pasted node. It "
                                              "cannot have an expression."),
        layer,
        CurveNetGenerator::choiceAttribute(kCurveNetImageSampleParamMode, kSamplePage, { "pixel", "region" },
                                           (int)CurveNetImageSampleMode::Region,
                                           "Pixel samples the pixel under Pixel; Region reduces every pixel of the region "
                                           "Bottom Left and Size cover with Statistic. Pixels outside the image read 0."),
        pixel,
        bottomLeft,
        size,
        CurveNetGenerator::choiceAttribute(kCurveNetImageSampleParamStatistic, kSamplePage, { "mean", "minimum", "maximum" },
                                           (int)CurveNetImageSampleStatistic::Mean,
                                           "What a region reduces to, per channel: the mean, the minimum or the maximum of its "
                                           "pixels."),
        plainAttribute(kCurveNetImageSampleParamLuminance, kSamplePage, NetworkKnobKind::Bool, 1,
                       "Makes one curve, lum, of the luminance of the layer's colour channels after Luminance Math, "
                       "rather than one curve per channel."),
    };
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout);

    return layout;
}

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

// Untouched by the user: not animated, linked or driven by an expression, and at its default.
bool
isAtDefault(const KnobDoublePtr& knob)
{
    if (!knob) {
        return false;
    }
    for (int d = 0; d < knob->getDimension(); ++d) {
        if (knob->isAnimated(d) || knob->getMaster(d).second || !knob->getExpression(d).empty() || (knob->getValue(d) != knob->getDefaultValue(d))) {
            return false;
        }
    }

    return true;
}

std::string
curveName(const std::string& text)
{
    std::string ret;

    for (char c : text) {
        ret += std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
    }

    return ret;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct CurveNetImageSample::Resolved {
    NodeWPtr source;
    std::string sourceName;
    ImageLayerDesc layer;
    std::string error;

    // Curve nodes of other networks driving what the source's image depends on.
    std::vector<NodeWPtr> cookDependencies;

    bool operator==(const Resolved& other) const
    {
        if ((source.lock() != other.source.lock()) || (sourceName != other.sourceName) || !(layer == other.layer) || (error != other.error) || (cookDependencies.size() != other.cookDependencies.size())) {
            return false;
        }
        for (std::size_t i = 0; i < cookDependencies.size(); ++i) {
            if (cookDependencies[i].lock() != other.cookDependencies[i].lock()) {
                return false;
            }
        }

        return true;
    }
};

// What a cook keeps alive. A node must not be destroyed on a worker, so only the main thread
// clears it: who drops the object itself last does not matter then.
struct CurveNetImageSample::Pins {
    NodePtr node;
    EffectInstancePtr effect;

    void clear()
    {
        effect.reset();
        node.reset();
    }
};

EffectInstance*
CurveNetImageSample::BuildEffect(NodePtr node)
{
    return new CurveNetImageSample(node);
}

CurveNetImageSample::CurveNetImageSample(NodePtr node)
    : CurveNetNode(node)
    , _hasExpression(false)
    , _populating(false)
    , _layerMissing(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

CurveNetImageSample::~CurveNetImageSample()
{
    for (const QMetaObject::Connection& connection : _sourceConnections) {
        QObject::disconnect(connection);
    }
    if (_observer && qApp && !isMainThread()) {
        Node::HashMarkObserver* const observer = _observer.release();
        QMetaObject::invokeMethod(qApp, [observer]() { delete observer; }, Qt::QueuedConnection);
    }
}

void
CurveNetImageSample::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetImageSampleParamSource);
    disableAnimation(kCurveNetImageSampleParamLayer);
    disableAnimation(kCurveNetImageSampleParamMode);
    disableAnimation(kCurveNetImageSampleParamStatistic);
    disableAnimation(kCurveNetImageSampleParamLuminance);

    const KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(std::string(kSamplePage) + "Page"));
    const KnobChoicePtr luminanceMath = ColorMath::addLuminanceMathKnob(this, page);
    luminanceMath->setAnimationEnabled(false);
    _luminanceMath = luminanceMath;

    if (const KnobDoublePtr pixel = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamPixel))) {
        pixel->setHasHostOverlayHandle(true);
    }
    const KnobDoublePtr bottomLeft = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamBottomLeft));
    const KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamSize));
    const NodePtr node = getNode();
    if (node && bottomLeft && size) {
        node->addRectangleInteract(bottomLeft, size, KnobBoolPtr());
    }
    refreshModeEnabled();

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const source = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetImageSampleParamSource).get())) {
        source->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodeWPtr weak = node;
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr locked = weak.lock();
        const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
        if (CurveNetImageSample* const sample = dynamic_cast<CurveNetImageSample*>(effect.get())) {
            sample->refresh();
        }
    });
    const AppInstancePtr app = getApp();
    if (CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr) {
        _drivers = drivers->subscribe([weak](const std::vector<CurveNetKnobDrivers::Dimension>& changed) {
            const NodePtr locked = weak.lock();
            const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
            CurveNetImageSample* const sample = dynamic_cast<CurveNetImageSample*>(effect.get());
            if (!sample || !sample->isProjectOpen()) {
                return;
            }
            for (const CurveNetKnobDrivers::Dimension& dimension : changed) {
                if (sample->_searched.count(dimension) != 0) {
                    sample->onDriversChanged();
                    break;
                }
            }
        });
    }
}

void
CurveNetImageSample::onKnobsLoaded()
{
    // The base enables every attribute knob.
    CurveNetNode::onKnobsLoaded();
    refreshModeEnabled();
}

bool
CurveNetImageSample::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum reason,
                                 ViewSpec view,
                                 double time,
                                 bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    // refresh() picks up an edit made on another thread.
    if (!isMainThread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetImageSampleParamSource).get()) {
        // The source's metadata readers are told of every edit upstream of it this way.
        if (reason != eValueChangedReasonSlaveRefresh) {
            resolve();
        }

        return true;
    }
    if (k == getAttributeKnob(kCurveNetImageSampleParamLayer).get()) {
        if (!_populating) {
            publish();
        }

        return true;
    }
    if (k == getAttributeKnob(kCurveNetImageSampleParamMode).get()) {
        refreshModeEnabled();

        return true;
    }

    return handled;
}

void
CurveNetImageSample::refreshModeEnabled()
{
    KnobChoice* const mode = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetImageSampleParamMode).get());
    if (!mode) {
        return;
    }
    // A disabled position or rectangle hides its handle in the viewer too.
    const bool isPixel = mode->getValue() == (int)CurveNetImageSampleMode::Pixel;
    setAttributeEnabled(kCurveNetImageSampleParamPixel, isPixel);
    setAttributeEnabled(kCurveNetImageSampleParamBottomLeft, !isPixel);
    setAttributeEnabled(kCurveNetImageSampleParamSize, !isPixel);
    setAttributeEnabled(kCurveNetImageSampleParamStatistic, !isPixel);
}

void
CurveNetImageSample::onReadDependenciesChanged(const KnobIPtr& reader,
                                               int dimension,
                                               KnobReadDependencyChangeEnum change,
                                               const std::string& oldName,
                                               const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetImageSampleParamSource)) {
        CurveNetNode::onReadDependenciesChanged(reader, dimension, change, oldName, newName);

        return;
    }
    switch (change) {
    case eKnobReadDependencyRenamed:
    case eKnobReadDependencyRestored:
        followRename();
        resolve();
        break;
    case eKnobReadDependencyDeleted:
    case eKnobReadDependencyRefreshed:
        resolve();
        break;
    }
}

void
CurveNetImageSample::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                                   const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetImageSampleParamSource, false, oldNewScriptNames, pasted);
}

void
CurveNetImageSample::resolve()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetImageSampleParamSource);
    if (!sourceKnob) {
        return;
    }
    std::string text;
    _resolveError.clear();
    _hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    if (_hasExpression) {
        _resolveError = "The parameter " + sourceKnob->getLabel() + " (" + sourceKnob->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetImageSampleParamSource, &text, &_resolveError)) {
        text.clear();
    }

    NodePtr found;
    if (_resolveError.empty() && !text.empty()) {
        found = CurveNetKnobPaths::findNodeByPath(getNode(), text);
        if (found && !found->isActivated()) {
            found.reset();
        }
        if (!found) {
            _resolveError = "There is no node named " + text;
        } else if ((found == getNode()) || dynamic_cast<CurveNetCookable*>(found->getEffectInstance().get()) || (found->getPluginID() == PLUGINID_NATRON_CURVENETWORK)) {
            _resolveError = found->getFullyQualifiedName() + " has no image";
        }
    }

    const NodePtr previous = _found.lock();
    _text.swap(text);
    _found = found;
    if (found != previous) {
        CurveNetDependencySearch::noteToldReadsChanged();
        followSource();
    }
    if (found && _resolveError.empty()) {
        populateLayers(found);
        if (found != previous) {
            fillRegionFromFormat(found);
        }
    }
    publish();
}

CurveNetImageSample::GraphStamp
CurveNetImageSample::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

void
CurveNetImageSample::publish()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetImageSampleParamSource);
    if (!sourceKnob) {
        return;
    }
    const NodePtr found = _found.lock();
    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    resolved->error = _resolveError;
    _searchedAt = currentGraphStamp();
    _searched.clear();
    if (found && resolved->error.empty()) {
        resolved->source = found;
        resolved->sourceName = found->getFullyQualifiedName();

        const AppInstancePtr app = getApp();
        CurveNetDependencySearch cycles(getNode(), sourceKnob, app ? app->getCurveNetKnobDrivers() : nullptr);
        const CurveNetDependencySearch::Cycle cycle = cycles.searchNode(found);
        const std::string driver = cycles.isInNetwork() ? "this network" : "this node";
        switch (cycle.closure) {
        case CurveNetDependencySearch::Closure::Driven:
            resolved->error = CurveNetKnobPaths::dimensionPath(*cycle.knob, cycle.dimension) + " is driven by " + driver + ", which samples " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::CurveNetRead:
            resolved->error = CurveNetKnobPaths::dimensionPath(*cycle.knob, cycle.dimension) + " reads " + driver + " through curveNet(), and " + driver + " samples " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::Self:
            resolved->error = "Sampling " + resolved->sourceName + " forms a cycle: it depends on this node";
            break;
        case CurveNetDependencySearch::Closure::None:
            break;
        }
        _searched = cycles.takeReached();
        if (resolved->error.empty()) {
            for (const NodePtr& dependency : cycles.takeForeignDrivers()) {
                resolved->cookDependencies.push_back(dependency);
            }
        } else {
            resolved->source.reset();
        }
    }

    _layerMissing = false;
    if (resolved->error.empty() && found) {
        if (!chooseLayer(found, &resolved->layer)) {
            KnobChoice* const layerKnob = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetImageSampleParamLayer).get());
            resolved->error = resolved->sourceName + " has no layer " + (layerKnob ? layerKnob->getActiveEntry().id : std::string());
            resolved->source.reset();
            resolved->cookDependencies.clear();
            _layerMissing = true;
        }
    }

    readFrom(resolved->error.empty() ? resolved->source.lock() : NodePtr());

    const std::shared_ptr<const Resolved> previous = getResolved();
    if (!(*previous == *resolved)) {
        {
            std::lock_guard<std::mutex> k(_mutex);
            _resolved = resolved;
        }
        // After publishing: a cook that took the old object is dropped for this mark.
        if (const NodePtr node = getNode()) {
            node->markHashDirty();
        }
    }
}

bool
CurveNetImageSample::chooseLayer(const NodePtr& source,
                                 ImageLayerDesc* layer)
{
    KnobChoice* const layerKnob = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetImageSampleParamLayer).get());
    const EffectInstancePtr effect = source ? source->getEffectInstance() : EffectInstancePtr();
    std::string id = layerKnob ? layerKnob->getActiveEntry().id : std::string();
    if (id.empty() || (id == kNatronColorLayerID)) {
        // Always four channels, so that the curves do not come and go with the source's alpha.
        *layer = ImageLayerDesc::getRGBAComponents();

        return true;
    }
    if (!effect) {
        return false;
    }
    std::list<ImageLayerDesc> layers;
    effect->getAvailableLayers(layerKnob->getCurrentTime(), ViewIdx(0), -1, &layers);
    for (const ImageLayerDesc& candidate : layers) {
        if (candidate.getLayerID() == id) {
            *layer = candidate;

            return true;
        }
    }

    return false;
}

void
CurveNetImageSample::populateLayers(const NodePtr& source)
{
    KnobChoice* const layerKnob = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetImageSampleParamLayer).get());
    const EffectInstancePtr effect = source ? source->getEffectInstance() : EffectInstancePtr();
    if (!layerKnob || !effect) {
        return;
    }
    std::list<ImageLayerDesc> layers;
    effect->getAvailableLayers(layerKnob->getCurrentTime(), ViewIdx(0), -1, &layers);

    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption(kNatronColorLayerID, kNatronColorLayerID, std::string()));
    for (const ImageLayerDesc& layer : layers) {
        if (layer.isColorLayer()) {
            continue;
        }
        const ChoiceOption option = layer.getLayerOption();
        if (std::find_if(options.begin(), options.end(), [&option](const ChoiceOption& other) { return other.id == option.id; }) == options.end()) {
            options.push_back(option);
        }
    }
    // A layer the source no longer has stays chosen, and the cook names it.
    const std::string active = layerKnob->getActiveEntry().id;
    if (!active.empty() && (std::find_if(options.begin(), options.end(), [&active](const ChoiceOption& other) { return other.id == active; }) == options.end())) {
        options.push_back(ChoiceOption(active, active, std::string()));
    }

    const std::vector<ChoiceOption> current = layerKnob->getEntries_mt_safe();
    bool same = current.size() == options.size();
    for (std::size_t i = 0; same && (i < options.size()); ++i) {
        same = current[i].id == options[i].id;
    }
    if (same) {
        return;
    }
    _populating = true;
    (void)layerKnob->populateChoices(options);
    _populating = false;
}

void
CurveNetImageSample::fillRegionFromFormat(const NodePtr& source)
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || project->isLoadingProject()) {
        return;
    }
    const KnobDoublePtr pixel = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamPixel));
    const KnobDoublePtr bottomLeft = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamBottomLeft));
    const KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kCurveNetImageSampleParamSize));
    const bool fillRegion = isAtDefault(bottomLeft) && isAtDefault(size);
    const bool fillPixel = isAtDefault(pixel);
    const EffectInstancePtr effect = source->getEffectInstance();
    if ((!fillRegion && !fillPixel) || !effect || !bottomLeft) {
        return;
    }
    const NodeMetadataConstPtr metadata = effect->getMetadata(bottomLeft->getCurrentTime(), ViewIdx(0));
    if (!metadata) {
        return;
    }
    const RectI format = metadata->getOutputFormat();
    const double par = metadata->getPixelAspectRatio(-1);
    if (format.isNull() || !(par > 0.)) {
        return;
    }
    if (fillRegion) {
        bottomLeft->setValue(format.x1 * par, ViewSpec::all(), 0);
        bottomLeft->setValue(format.y1, ViewSpec::all(), 1);
        size->setValue(format.width() * par, ViewSpec::all(), 0);
        size->setValue(format.height(), ViewSpec::all(), 1);
    }
    if (fillPixel) {
        pixel->setValue((format.x1 + format.width() / 2.) * par, ViewSpec::all(), 0);
        pixel->setValue(format.y1 + format.height() / 2., ViewSpec::all(), 1);
    }
}

void
CurveNetImageSample::readFrom(const NodePtr& source)
{
    const NodePtr previous = _readSource.lock();
    if (previous == source) {
        return;
    }
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetImageSampleParamSource);
    if (previous) {
        previous->removeMetadataReader(sourceKnob.get(), 0);
    }
    if (source) {
        source->addMetadataReader(sourceKnob, 0);
    }
    _readSource = source;
}

void
CurveNetImageSample::followSource()
{
    for (const QMetaObject::Connection& connection : _sourceConnections) {
        QObject::disconnect(connection);
    }
    _sourceConnections.clear();

    const NodePtr found = _found.lock();
    std::set<const Node*> followed;
    for (NodePtr node = found; node && followed.insert(node.get()).second; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        _sourceConnections.push_back(QObject::connect(node.get(), &Node::scriptNameChanged, this, [this]() {
            if (isProjectOpen()) {
                followRename();
                resolve();
            }
        }));
        if (node == found) {
            _sourceConnections.push_back(QObject::connect(node.get(), &Node::deactivated, this, [this]() {
                if (isProjectOpen()) {
                    resolve();
                }
            }));
        }
    }
}

void
CurveNetImageSample::onDriversChanged()
{
    // The signal that deletes or restores a node reaches its drivers and its parameters in either
    // order.
    if (isStale()) {
        followRename();
        resolve();
    } else {
        publish();
    }
}

bool
CurveNetImageSample::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

bool
CurveNetImageSample::isStale() const
{
    if (_text.empty() || _hasExpression) {
        return false;
    }
    NodePtr named = CurveNetKnobPaths::findNodeByPath(getNode(), _text);
    if (named && !named->isActivated()) {
        named.reset();
    }
    const NodePtr found = _found.lock();

    return (named != found) || (found && !found->isActivated());
}

void
CurveNetImageSample::refresh()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetImageSampleParamSource);
    if (!sourceKnob || !isProjectOpen()) {
        return;
    }
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kCurveNetImageSampleParamSource, &text, &error)) {
        text.clear();
    }
    if ((hasExpression != _hasExpression) || (text != _text)) {
        resolve();

        return;
    }
    if (isStale()) {
        followRename();
        resolve();

        return;
    }

    // The layers an edit upstream gave or took away.
    const NodePtr found = _found.lock();
    bool layerChanged = false;
    if (found && _resolveError.empty()) {
        populateLayers(found);
        const std::shared_ptr<const Resolved> resolved = getResolved();
        ImageLayerDesc layer;
        const bool hasLayer = chooseLayer(found, &layer);
        layerChanged = (hasLayer == _layerMissing) || (hasLayer && resolved->error.empty() && !(layer == resolved->layer));
    }
    if (layerChanged || !(currentGraphStamp() == _searchedAt)) {
        publish();
    }
}

void
CurveNetImageSample::followRename()
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetImageSampleParamSource);
    KnobStringBase* const source = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!source || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetImageSampleParamSource, &text, &error) || (text != _text)) {
        return;
    }
    const std::string renamed = CurveNetKnobPaths::followNodeRename(getNode(), text, _found.lock());
    if (renamed != text) {
        source->setValue(renamed);
    }
}

std::shared_ptr<const CurveNetImageSample::Resolved>
CurveNetImageSample::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
CurveNetImageSample::appendToldReads(const KnobI& knob,
                                     std::vector<std::pair<KnobIPtr, int>>* /*dimensions*/,
                                     std::vector<NodePtr>* nodes) const
{
    if (&knob != getAttributeKnob(kCurveNetImageSampleParamSource).get()) {
        return;
    }
    if (const NodePtr found = _found.lock()) {
        nodes->push_back(found);
    }
}

void
CurveNetImageSample::appendNodeContentHash(ContentHasher& h) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();

    h.appendString(resolved->error);
    h.appendString(resolved->sourceName);
    h.appendString(resolved->layer.getLayerID());
    const std::vector<std::string>& channels = resolved->layer.getChannels();
    h.appendU64(channels.size());
    for (const std::string& channel : channels) {
        h.appendString(channel);
    }

    // Being the source's metadata reader only marks this node when the source moves; the hash
    // itself must move too, or the scheduler keeps the set cooked from the old image.
    const NodePtr source = resolved->source.lock();
    h.appendBool(bool(source));
    if (source) {
        h.appendU64(source->getStoredContentHash());
    }
}

void
CurveNetImageSample::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    CurveNetNode::appendExtraHashSources(sources);
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (const NodePtr source = resolved->source.lock()) {
        sources->push_back(source);
    }
}

void
CurveNetImageSample::appendCookDependencies(std::vector<NodePtr>* nodes) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    for (const NodeWPtr& weak : resolved->cookDependencies) {
        if (const NodePtr dependency = weak.lock()) {
            nodes->push_back(dependency);
        }
    }
}

void
CurveNetImageSample::quitBackgroundWork(bool blocking)
{
    CurveNetNode::quitBackgroundWork(blocking);
    if (!blocking || !isMainThread()) {
        return;
    }

    // The cooks are over, but their request to release what they held may still be queued.
    std::vector<std::weak_ptr<Pins>> pins;
    {
        std::lock_guard<std::mutex> k(_mutex);
        pins.swap(_pins);
    }
    for (const std::weak_ptr<Pins>& weak : pins) {
        if (const std::shared_ptr<Pins> held = weak.lock()) {
            held->clear();
        }
    }
}

bool
CurveNetImageSample::cook(const CurveNetCookContext& context,
                          CurveNetSampleSet* out,
                          std::string* error)
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (!resolved->error.empty()) {
        *error = resolved->error;

        return false;
    }
    if (resolved->sourceName.empty()) {
        return true;
    }

    double mode = 0.;
    double statistic = 0.;
    double luminance = 0.;
    if (!readValue(kCurveNetImageSampleParamMode, &mode, error) || !readValue(kCurveNetImageSampleParamStatistic, &statistic, error) || !readValue(kCurveNetImageSampleParamLuminance, &luminance, error)) {
        return false;
    }
    const bool isPixel = (int)mode == (int)CurveNetImageSampleMode::Pixel;
    const bool isLuminance = luminance != 0.;

    CurveNetKnobValues mathValues;
    if (!sampleKnob(context, _luminanceMath.lock(), 0, &mathValues, error)) {
        return false;
    }
    const ColorMath::LuminanceMathEnum math = mathValues.values.empty() ? ColorMath::eLuminanceMathRec709 : (ColorMath::LuminanceMathEnum)(int)mathValues[0];

    CurveNetKnobValues x;
    CurveNetKnobValues y;
    CurveNetKnobValues width;
    CurveNetKnobValues height;
    if (isPixel) {
        const KnobIPtr pixel = getAttributeKnob(kCurveNetImageSampleParamPixel);
        if (!sampleKnob(context, pixel, 0, &x, error) || !sampleKnob(context, pixel, 1, &y, error)) {
            return false;
        }
    } else {
        const KnobIPtr bottomLeft = getAttributeKnob(kCurveNetImageSampleParamBottomLeft);
        const KnobIPtr size = getAttributeKnob(kCurveNetImageSampleParamSize);
        if (!sampleKnob(context, bottomLeft, 0, &x, error) || !sampleKnob(context, bottomLeft, 1, &y, error) || !sampleKnob(context, size, 0, &width, error) || !sampleKnob(context, size, 1, &height, error)) {
            return false;
        }
    }

    const std::shared_ptr<Pins> pins = std::make_shared<Pins>();
    {
        std::lock_guard<std::mutex> k(_mutex);
        _pins.erase(std::remove_if(_pins.begin(), _pins.end(), [](const std::weak_ptr<Pins>& weak) { return weak.expired(); }), _pins.end());
        _pins.push_back(pins);
    }
    struct ReleasePins {
        std::shared_ptr<Pins> pins;

        ~ReleasePins()
        {
            if (isMainThread()) {
                pins->clear();
            } else {
                const std::shared_ptr<Pins> held = pins;
                QMetaObject::invokeMethod(qApp, [held]() { held->clear(); }, Qt::QueuedConnection);
            }
        }
    } release { pins };

    // Each goes straight into pins: a local reference could be the last one here.
    pins->node = resolved->source.lock();
    pins->effect = pins->node ? pins->node->getEffectInstance() : EffectInstancePtr();
    if (!pins->effect) {
        *error = "There is no node named " + resolved->sourceName;

        return false;
    }

    std::vector<std::string> names;
    if (isLuminance) {
        names.push_back("lum");
    } else {
        const bool isColor = resolved->layer.isColorLayer();
        for (const std::string& channel : resolved->layer.getChannels()) {
            names.push_back(isColor ? curveName(channel) : curveName(resolved->layer.getLayerID() + "_" + channel));
        }
    }
    const std::size_t count = context.sampleCount();
    std::vector<std::vector<double>> values(names.size(), std::vector<double>(count, 0.));

    for (std::size_t i = 0; i < count; ++i) {
        if (context.isCancelled()) {
            return false;
        }
        const double frame = context.sampleFrame(i);
        const NodeMetadataConstPtr metadata = pins->effect->getMetadata(frame, ViewIdx(0));
        const double par = (metadata && (metadata->getPixelAspectRatio(-1) > 0.)) ? metadata->getPixelAspectRatio(-1) : 1.;
        RectI window;
        if (isPixel) {
            const int px = (int)std::floor(x[i] / par);
            const int py = (int)std::floor(y[i]);
            window = RectI(px, py, px + 1, py + 1);
        } else {
            RectD region(x[i], y[i], x[i] + width[i], y[i] + height[i]);
            if (region.x2 < region.x1) {
                std::swap(region.x1, region.x2);
            }
            if (region.y2 < region.y1) {
                std::swap(region.y1, region.y2);
            }
            window = region.toPixelEnclosing(0u, par);
        }

        CurveNetImageStatistics statistics;
        if (!renderImageStatistics(pins->node, frame, resolved->layer, window, math, context, &statistics, error)) {
            return false;
        }
        // A pixel is its own mean, minimum and maximum.
        const int reduction = isPixel ? (int)CurveNetImageSampleStatistic::Mean : (int)statistic;
        const bool isMinimum = reduction == (int)CurveNetImageSampleStatistic::Minimum;
        const bool isMaximum = reduction == (int)CurveNetImageSampleStatistic::Maximum;
        if (isLuminance) {
            values[0][i] = isMinimum ? statistics.luminanceMinimum : (isMaximum ? statistics.luminanceMaximum : statistics.luminanceMean);
        } else {
            const std::vector<double>& reduced = isMinimum ? statistics.minimum : (isMaximum ? statistics.maximum : statistics.mean);
            for (std::size_t c = 0; (c < names.size()) && (c < reduced.size()); ++c) {
                values[c][i] = reduced[c];
            }
        }
        context.setProgress((double)(i + 1) / (double)count);
    }

    for (std::size_t c = 0; c < names.size(); ++c) {
        CurveNetDescription curve = context.describeCurve(names[c]);
        curve.samples = std::move(values[c]);
        if (!out->addCurve(std::move(curve), error)) {
            return false;
        }
    }

    return true;
}

void
registerCurveNetImageSamplePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(imageSampleLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
