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

#include "GeoCurvePoints.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <exception>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Project.h"
#include "Engine/PyCurveNet.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
isMainThread()
{
    return qApp && (QThread::currentThread() == qApp->thread());
}

bool
allDigits(const std::string& text)
{
    return !text.empty() && (text.size() <= 18) && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0') && (c <= '9'); });
}

// The component and point a curve named for attribute sets, false for a curve of another name.
bool
parseCurveName(const std::string& name,
               const std::string& attribute,
               int* component,
               std::size_t* point)
{
    if ((name.size() <= attribute.size() + 1) || (name.compare(0, attribute.size(), attribute) != 0) || (name[attribute.size()] != '_')) {
        return false;
    }
    const std::string rest = name.substr(attribute.size() + 1);
    if (allDigits(rest)) {
        *component = 0;
        *point = (std::size_t)std::stoull(rest);

        return true;
    }
    const std::size_t split = rest.find('_');
    if (split == std::string::npos) {
        return false;
    }
    const std::string componentText = rest.substr(0, split);
    const std::string pointText = rest.substr(split + 1);
    if (!allDigits(pointText)) {
        return false;
    }
    static const char* const kAxes[] = { "x", "y", "z", "w" };
    int found = -1;
    for (int i = 0; i < 4; ++i) {
        if (componentText == kAxes[i]) {
            found = i;
        }
    }
    if ((found < 0) && allDigits(componentText) && (componentText.size() <= 2)) {
        found = std::stoi(componentText);
    }
    if ((found < 0) || (found >= 16)) {
        return false;
    }
    *component = found;
    *point = (std::size_t)std::stoull(pointText);

    return true;
}

struct CurveTarget {
    std::size_t point = 0;
    int component = 0;
    const CurveNetSampleSet::SampledCurve* curve = nullptr;
};

} // namespace

GeoCurvePoints::GeoCurvePoints(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoCurvePoints::~GeoCurvePoints()
{
    for (const QMetaObject::Connection& connection : _renameConnections) {
        QObject::disconnect(connection);
    }
    if (!isMainThread() && qApp) {
        CurveNetReadPins::Handle* const handle = _handle.release();
        Node::HashMarkObserver* const observer = _observer.release();
        QMetaObject::invokeMethod(qApp, [handle, observer]() {
            delete handle;
            delete observer; }, Qt::QueuedConnection);
    }
}

const NodeSpec*
GeoCurvePoints::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoCurvePoints::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr curves = createKnob<KnobString>(tr("Curves").toStdString());
    curves->setName(kGeoCurvePointsParamCurves);
    curves->setHintToolTip(tr("The curve node whose curves set the points: Net1 for the Output of the curve network Net1, "
                              "or Net1/Geometry1 for a node in it. The network is looked for beside this node first, then "
                              "in each group around it, up to the project; app. in front looks in the project only. "
                              "Pasting or duplicating this node together with the network makes the copy name the pasted "
                              "network. A network that reads this node is refused.")
                               .toStdString());
    curves->setAnimationEnabled(false);
    page->addKnob(curves);
    _curves = curves;

    KnobStringPtr attribute = createKnob<KnobString>(tr("Attribute").toStdString());
    attribute->setName(kGeoCurvePointsParamAttribute);
    attribute->setHintToolTip(tr("The point attribute to set. The curve <attribute>_<component>_<point>, as P_x_12, sets that "
                                 "component of that point at each frame, and <attribute>_<point> an attribute of one component. "
                                 "Points and components without a curve keep their values; an absent attribute is made, with "
                                 "as many components as the curves name.")
                                  .toStdString());
    attribute->setDefaultValue(GeoDetail::kPositionName);
    attribute->setAnimationEnabled(false);
    page->addKnob(attribute);
    _attribute = attribute;

    const NodeWPtr weak = getNode();
    _reader = std::make_shared<CurveNetReadPins::Reader>([weak]() {
        const NodePtr node = weak.lock();
        GeoCurvePoints* const self = node ? dynamic_cast<GeoCurvePoints*>(node->getEffectInstance().get()) : nullptr;
        if (self) {
            node->markHashDirty();
            self->evaluate(true, true);
        }
    });
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr node = weak.lock();
        if (GeoCurvePoints* const self = node ? dynamic_cast<GeoCurvePoints*>(node->getEffectInstance().get()) : nullptr) {
            self->refresh(false);
        }
    });
}

bool
GeoCurvePoints::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobStringPtr curves = _curves.lock();
    if (!curves || (k != curves.get())) {
        return false;
    }
    if (isMainThread()) {
        refresh(true);
    } else if (qApp) {
        const NodeWPtr weak = getNode();
        QMetaObject::invokeMethod(qApp, [weak]() {
            const NodePtr node = weak.lock();
            if (GeoCurvePoints* const self = node ? dynamic_cast<GeoCurvePoints*>(node->getEffectInstance().get()) : nullptr) {
                self->refresh(true);
            } }, Qt::QueuedConnection);
    }

    return true;
}

GeoCurvePoints::GraphStamp
GeoCurvePoints::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

NodePtr
GeoCurvePoints::findCurveNode(const KnobI* reader,
                              const std::string& path,
                              std::string* error)
{
    std::size_t parts = 1;
    bool malformed = path.empty() || (path.front() == '/') || (path.back() == '/') || (path.find("//") != std::string::npos);
    for (const char c : path) {
        parts += (c == '/') ? 1 : 0;
    }
    if (malformed || (parts > 2)) {
        *error = "Curves takes \"<network>\" or \"<network>/<node>\", not \"" + path + "\"";

        return NodePtr();
    }
    PyCurveNet::Location location;
    std::string resolveError;
    // The curve name is a placeholder: which curves exist only a cooked set knows.
    if (PyCurveNet::resolve(reader, path + "/_", &location, &resolveError) != PyCurveNet::ResolveResult::eResolved) {
        static const std::string kPrefix = "curveNet(): ";
        if (resolveError.compare(0, kPrefix.size(), kPrefix) == 0) {
            resolveError.erase(0, kPrefix.size());
        }
        if (!resolveError.empty()) {
            resolveError[0] = (char)std::toupper((unsigned char)resolveError[0]);
        }
        *error = resolveError;

        return NodePtr();
    }

    return location.node;
}

std::string
GeoCurvePoints::readError() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _error;
}

void
GeoCurvePoints::refresh(bool force)
{
    const KnobStringPtr curves = _curves.lock();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!curves || !isMainThread() || !project || project->isProjectClosing()) {
        return;
    }
    const std::string text = curves->getValue();
    const GraphStamp stamp = currentGraphStamp();
    if (!force && (text == _text) && (stamp == _resolvedAt)) {
        return;
    }
    if ((text == _text) && followRename()) {
        refresh(true);

        return;
    }
    _text = text;
    _resolvedAt = stamp;

    std::string error;
    NodePtr found;
    if (!text.empty()) {
        found = findCurveNode(curves.get(), text, &error);
    }
    if (found != _named.lock()) {
        watchRenames(found);
    }
    if (found) {
        CurveNetDependencySearch cycles(getNode(), curves, app->getCurveNetKnobDrivers());
        const CurveNetDependencySearch::Cycle cycle = cycles.searchNode(found);
        const std::string name = found->getFullyQualifiedName();
        switch (cycle.closure) {
        case CurveNetDependencySearch::Closure::Driven:
            error = "Reading " + name + " forms a cycle: " + cycle.path + " is driven by its network and reads this node";
            break;
        case CurveNetDependencySearch::Closure::CurveNetRead:
            error = "Reading " + name + " forms a cycle: " + cycle.path + " reads its network through curveNet() and this node";
            break;
        case CurveNetDependencySearch::Closure::Self:
            error = "Reading " + name + " forms a cycle: its curves depend on this node";
            break;
        case CurveNetDependencySearch::Closure::None:
            break;
        }
        if (!error.empty()) {
            found.reset();
        }
    }

    NodePtr previous;
    {
        std::lock_guard<std::mutex> k(_mutex);
        previous = _read.lock();
        if ((previous == found) && (_error == error)) {
            return;
        }
        _read = found;
        _error = error;
    }
    if (found != previous) {
        _handle.reset();
        CurveNetReadPins* const pins = app->getCurveNetReadPins();
        if (found && pins) {
            _handle = pins->acquire(found, _reader);
        }
        // Curve nodes reading this node search through what it reads.
        CurveNetDependencySearch::noteToldReadsChanged();
    }
    getNode()->markHashDirty();
    evaluate(true, true);
}

void
GeoCurvePoints::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                              const NodesList& pasted)
{
    const KnobStringPtr curves = _curves.lock();
    if (!curves || curves->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(curves)) {
        return;
    }
    const std::string text = curves->getValue();
    if (text.empty()) {
        return;
    }
    // Only the network is a node path: the node after the slash is named inside it, and a pasted
    // network keeps the names of the nodes it holds.
    const std::size_t slash = text.find('/');
    const std::string network = text.substr(0, slash);
    const std::string retargeted = CurveNetKnobPaths::retargetPastedNode(getNode(), network, oldNewScriptNames, pasted);
    if (retargeted != network) {
        curves->setValue(retargeted + ((slash == std::string::npos) ? std::string() : text.substr(slash)));
    }
}

bool
GeoCurvePoints::followRename()
{
    const KnobStringPtr curves = _curves.lock();
    const NodePtr named = _named.lock();
    if (!curves || !named || !named->isActivated() || curves->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(curves)) {
        return false;
    }
    const std::string text = curves->getValue();
    std::string error;
    if (text.empty() || (text != _text) || (findCurveNode(curves.get(), text, &error) == named)) {
        return false;
    }
    const NodePtr network = CurveNetKnobPaths::enclosingGroup(*named);
    if (!network) {
        return false;
    }
    const std::size_t slash = text.find('/');
    std::string renamed = CurveNetKnobPaths::followNodeRename(getNode(), text.substr(0, slash), network);
    if (slash != std::string::npos) {
        renamed += "/" + named->getScriptName();
    }
    if ((renamed == text) || (findCurveNode(curves.get(), renamed, &error) != named)) {
        return false;
    }
    curves->setValue(renamed);

    return true;
}

void
GeoCurvePoints::watchRenames(const NodePtr& named)
{
    for (const QMetaObject::Connection& connection : _renameConnections) {
        QObject::disconnect(connection);
    }
    _renameConnections.clear();
    _named = named;

    std::set<const Node*> watched;
    for (NodePtr node = named; node && watched.insert(node.get()).second; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        _renameConnections.push_back(QObject::connect(node.get(), &Node::scriptNameChanged, this, [this]() { refresh(true); }));
    }
}

void
GeoCurvePoints::release()
{
    watchRenames(NodePtr());
    _handle.reset();
    _text.clear();
    std::lock_guard<std::mutex> k(_mutex);
    _read.reset();
    _error.clear();
}

void
GeoCurvePoints::quitBackgroundWork(bool blocking)
{
    NativeEffectBase::quitBackgroundWork(blocking);
    if (blocking && isMainThread()) {
        release();
    }
}

void
GeoCurvePoints::appendNodeContentHash(ContentHasher& h) const
{
    NodePtr read;
    std::string error;
    {
        std::lock_guard<std::mutex> k(_mutex);
        read = _read.lock();
        error = _error;
    }
    h.appendString(error);
    h.appendBool(bool(read));
    if (!read) {
        return;
    }
    h.appendString(read->getScriptName_mt_safe());
    const AppInstancePtr app = read->getApp();
    const CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;
    h.appendBool(bool(pins));
    if (!pins) {
        return;
    }
    // The pinned set, never the curve node's current hash: the render reads the pinned set, so an
    // edit of the curve node changes this node's output only once its cook is published.
    const CurveNetReadPins::PinConstPtr pin = pins->pin(read);
    h.appendU64(pin->cookHash);
    h.appendU64(pin->serial);
}

StatusEnum
GeoCurvePoints::getPreferredMetadataAt(double /*time*/,
                                       ViewIdx /*view*/,
                                       NodeMetadata& metadata)
{
    // The curves are sampled at the render's frame, but neither the knobs nor the input need be
    // animated, so without this one cooked detail would be served at every frame.
    std::lock_guard<std::mutex> k(_mutex);
    if (_read.lock()) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

void
GeoCurvePoints::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    std::lock_guard<std::mutex> k(_mutex);
    if (const NodePtr read = _read.lock()) {
        sources->push_back(read);
    }
}

bool
GeoCurvePoints::applyCurves(GeoDetailBuilder& builder,
                            const CurveNetSampleSet& set,
                            const std::string& attribute,
                            double frame,
                            std::string* error)
{
    if (attribute.empty()) {
        return true;
    }
    std::vector<CurveTarget> targets;
    int components = 0;
    for (std::size_t i = 0; i < set.curveCount(); ++i) {
        CurveTarget target;
        if (parseCurveName(set.curve(i).name(), attribute, &target.component, &target.point)) {
            target.curve = &set.curve(i);
            components = std::max(components, target.component + 1);
            targets.push_back(target);
        }
    }
    if (targets.empty()) {
        return true;
    }

    const GeoAttribute* const existing = builder.detail().findAttribute(eGeoAttribClassPoint, attribute);
    if (existing && !geoIsNumeric(*existing)) {
        *error = "The point attribute " + attribute + " is not numeric";

        return false;
    }
    GeoAttribute* writable = nullptr;
    if (attribute == GeoDetail::kPositionName) {
        writable = &builder.positionForWriting();
    } else if (existing) {
        writable = builder.attributeForWriting(eGeoAttribClassPoint, attribute);
    } else {
        GeoAttributeDesc desc;
        desc.name = attribute;
        desc.storage = eGeoStorageFloat32;
        desc.tupleSize = components;
        writable = &builder.addAttribute(eGeoAttribClassPoint, desc);
    }
    if (!writable) {
        *error = "The point attribute " + attribute + " cannot be written";

        return false;
    }

    const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
    const int tupleSize = writable->tupleSize();
    std::sort(targets.begin(), targets.end(), [](const CurveTarget& a, const CurveTarget& b) {
        return (a.point < b.point) || ((a.point == b.point) && (a.component < b.component));
    });
    std::vector<double> values((std::size_t)tupleSize);
    for (std::size_t i = 0; i < targets.size();) {
        const std::size_t point = targets[i].point;
        std::size_t end = i;
        while ((end < targets.size()) && (targets[end].point == point)) {
            ++end;
        }
        if (point < offsets.size()) {
            const std::size_t offset = offsets[point];
            geoReadNumeric(*writable, offset, std::span<double>(values));
            for (std::size_t t = i; t < end; ++t) {
                if (targets[t].component < tupleSize) {
                    values[(std::size_t)targets[t].component] = targets[t].curve->sample(frame);
                }
            }
            geoWriteNumeric(*writable, offset, std::span<const double>(values));
        }
        i = end;
    }

    return true;
}

StatusEnum
GeoCurvePoints::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    NodePtr read;
    std::string error;
    {
        std::lock_guard<std::mutex> k(_mutex);
        read = _read.lock();
        error = _error;
    }
    if (!error.empty()) {
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }
    const KnobStringPtr attributeKnob = _attribute.lock();
    const std::string attribute = attributeKnob ? attributeKnob->getValue() : std::string(GeoDetail::kPositionName);

    CurveNetSampleSetConstPtr set;
    if (read) {
        const AppInstancePtr app = read->getApp();
        CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;
        CurveNetReadPins::PinConstPtr pin = pins ? pins->pin(read) : CurveNetReadPins::PinConstPtr();
        // Before the first publish there is nothing pinned to fold; wait for the cook instead of
        // passing the points through unset.
        if (pin && !pin->set) {
            if (const CurveNetReadPins::PinConstPtr waited = pins->pinForRender(read)) {
                pin = waited;
            }
        }
        if (pin && !pin->set && !pin->error.empty()) {
            if (errorMessage) {
                *errorMessage = read->getFullyQualifiedName() + " failed to cook: " + pin->error;
            }

            return eStatusFailed;
        }
        set = pin ? pin->set : CurveNetSampleSetConstPtr();
    }

    const double frame = args.time;

    return renderGeometryFromInput(args, 0, [&set, &attribute, frame](GeoDetailBuilder& detail, std::string* applyError) {
        if (!set) {
            return eStatusOK;
        }
        try {
            return applyCurves(detail, *set, attribute, frame, applyError) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (applyError) {
                *applyError = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
