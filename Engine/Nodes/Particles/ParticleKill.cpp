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

#include "ParticleKill.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

// The operators in the order the panel lists them.
const GeoCompareOpEnum kOperators[] = {
    eGeoCompareLess,
    eGeoCompareLessEqual,
    eGeoCompareGreater,
    eGeoCompareGreaterEqual,
    eGeoCompareEqual,
    eGeoCompareNotEqual,
};

constexpr int kOperatorCount = (int)(sizeof(kOperators) / sizeof(kOperators[0]));

template <typename T>
bool
insideRegion(const GeoAttribute& position,
             std::size_t offset,
             const ParticleKillParams& params)
{
    const std::array<double, 3>& center = params.planar ? params.pixelCenter : params.center;
    double delta[3];
    for (int c = 0; c < 3; ++c) {
        delta[c] = (double)position.get<T>(offset, c) - center[(std::size_t)c];
    }
    if (params.shape == eParticleKillShapeSphere) {
        const double radius = params.planar ? params.pixelRadius : params.radius;

        return delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2] <= radius * radius;
    }
    const std::array<double, 3>& size = params.planar ? params.pixelSize : params.size;
    for (int c = 0; c < 3; ++c) {
        if (std::fabs(delta[c]) > size[(std::size_t)c] * 0.5) {
            return false;
        }
    }

    return true;
}

// Fills selected, indexed by point offset, with the points the mode selects.
bool
selectPoints(const GeoDetail& detail,
             const ParticleKillParams& params,
             GeoElementMask* selected,
             std::string* error)
{
    const GeoIndexMap& points = detail.pointMap();

    switch (params.mode) {
    case eParticleKillModeGroup:
        return geoSelectElements(detail, eGeoAttribClassPoint, params.group, selected, error);
    case eParticleKillModeRegion: {
        const GeoAttribute& position = detail.position();
        const bool wide = detail.pointPrecision64();
        points.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            (*selected)[std::size_t(offset)] = wide ? insideRegion<double>(position, std::size_t(offset), params)
                                                    : insideRegion<float>(position, std::size_t(offset), params);
        });

        return true;
    }
    case eParticleKillModeAttribute: {
        GeoAttribCompare compare;
        compare.op = params.op;
        if (!geoParseAttribComponent(params.attribute, &compare.attribute, &compare.component)) {
            if (error) {
                *error = "'" + params.attribute + "' is not an attribute name";
            }

            return false;
        }
        const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, compare.attribute);
        if (!attribute) {
            if (error) {
                *error = "the point attribute '" + compare.attribute + "' does not exist";
            }

            return false;
        }
        char text[40];
        std::snprintf(text, sizeof(text), "%.17g", params.value);
        compare.value = text;
        points.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            (*selected)[std::size_t(offset)] = geoEvalAttribCompare(*attribute, std::size_t(offset), compare);
        });

        return true;
    }
    }

    return true;
}
} // anonymous namespace

bool
ParticleKill::kill(GeoDetailBuilder& builder,
                   const ParticleKillParams& params,
                   GeoIndex* killed,
                   std::string* error)
{
    if (killed) {
        *killed = 0;
    }
    // A blank group pattern is no test at all, so a node left at its defaults kills nothing.
    if ((params.mode == eParticleKillModeGroup) && (params.group.find_first_not_of(" \t") == std::string::npos)) {
        return true;
    }
    const GeoDetail& detail = builder.detail();
    GeoElementMask selected(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    if (!selectPoints(detail, params, &selected, error)) {
        return false;
    }
    const GeoAttribute* existing = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead);
    if (existing && ((existing->storage() != eGeoStorageInt32) || (existing->tupleSize() != 1) || existing->isArray())) {
        if (error) {
            *error = std::string("the point attribute '") + kGeoParticleAttrDead + "' must be an int";
        }

        return false;
    }

    std::vector<GeoOffset> doomed;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        const bool hit = (selected[std::size_t(offset)] != 0) != params.invert;
        if (hit && (!existing || existing->get<std::int32_t>(std::size_t(offset)) == 0)) {
            doomed.push_back(offset);
        }
    });
    if (doomed.empty()) {
        return true;
    }
    if (!existing) {
        GeoAttributeDesc desc;
        desc.name = kGeoParticleAttrDead;
        desc.storage = eGeoStorageInt32;
        desc.tupleSize = 1;
        builder.addAttribute(eGeoAttribClassPoint, desc);
    }
    GeoAttribute* dead = builder.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrDead);
    for (GeoOffset offset : doomed) {
        dead->set<std::int32_t>(std::size_t(offset), 1);
    }
    if (killed) {
        *killed = (GeoIndex)doomed.size();
    }

    return true;
}

ParticleKill::ParticleKill(NodePtr node)
    : NativeEffectBase(node)
{
}

ParticleKill::~ParticleKill()
{
}

const NodeSpec*
ParticleKill::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleKill::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    // One mode at a time, as a choice: a kill that needs two tests is two nodes in a row, which
    // also say which test killed what, and Invert reads the same way for every mode.
    KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(this, tr("Mode").toStdString());
    mode->setName(kParticleKillParamMode);
    mode->setHintToolTip(tr("What selects the particles to kill. To kill by more than one test, chain ParticleKill nodes.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("group", tr("Group").toStdString(),
                                       tr("Kills the points a group pattern selects.").toStdString()));
        options.push_back(ChoiceOption("region", tr("Region").toStdString(),
                                       tr("Kills the points inside a box or a sphere.").toStdString()));
        options.push_back(ChoiceOption("attribute", tr("Attribute").toStdString(),
                                       tr("Kills the points whose attribute compares true against a value, such as age >= 2.").toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eParticleKillModeGroup);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kParticleKillParamGroup);
    group->setHintToolTip(tr("The points to kill: point numbers and ranges (0-10, 0-20:2), group names or globs, * for "
                             "everything, @attribute comparisons (@P.x<0), and the prefixes ! (everything the term does "
                             "not select) and ^ (remove the term's points). Blank kills nothing; use * to kill every point.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobChoicePtr shape = AppManager::createKnob<KnobChoice>(this, tr("Shape").toStdString());
    shape->setName(kParticleKillParamShape);
    shape->setHintToolTip(tr("The shape of the region.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("box", tr("Box").toStdString(), tr("An axis-aligned box.").toStdString()));
        options.push_back(ChoiceOption("sphere", tr("Sphere").toStdString(), tr("A sphere.").toStdString()));
        shape->populateChoices(options);
    }
    shape->setDefaultValue((int)eParticleKillShapeBox);
    shape->setAnimationEnabled(false);
    page->addKnob(shape);
    _shape = shape;

    KnobDoublePtr center = AppManager::createKnob<KnobDouble>(this, tr("Center").toStdString(), 3);
    center->setName(kParticleKillParamCenter);
    for (int d = 0; d < 3; ++d) {
        center->setDisplayMinimum(-10., d);
        center->setDisplayMaximum(10., d);
    }
    center->setHintToolTip(tr("The center of the region in a solver whose Space is 3D, in scene units.").toStdString());
    for (int d = 0; d < 3; ++d) {
        center->setDefaultValue(0., d);
    }
    page->addKnob(center);
    _center = center;

    KnobDoublePtr pixelCenter = AppManager::createKnob<KnobDouble>(this, tr("Pixel Center").toStdString(), 3);
    pixelCenter->setName(kParticleKillParamPixelCenter);
    pixelCenter->setSpatial(true);
    pixelCenter->setHintToolTip(tr("The center of the region in a solver whose Space is 2D, in pixels.").toStdString());
    for (int d = 0; d < 3; ++d) {
        pixelCenter->setDefaultValue(0., d);
    }
    page->addKnob(pixelCenter);
    _pixelCenter = pixelCenter;

    KnobDoublePtr size = AppManager::createKnob<KnobDouble>(this, tr("Size").toStdString(), 3);
    size->setName(kParticleKillParamSize);
    for (int d = 0; d < 3; ++d) {
        size->setDisplayMinimum(0., d);
        size->setDisplayMaximum(10., d);
    }
    size->setHintToolTip(tr("The extent of the box along each axis in a solver whose Space is 3D, in scene units: it "
                            "reaches half of it either side of Center.")
                             .toStdString());
    const ParticleKillParams defaults;
    for (int d = 0; d < 3; ++d) {
        size->setDefaultValue(defaults.size[(std::size_t)d], d);
    }
    page->addKnob(size);
    _size = size;

    KnobDoublePtr pixelSize = AppManager::createKnob<KnobDouble>(this, tr("Pixel Size").toStdString(), 3);
    pixelSize->setName(kParticleKillParamPixelSize);
    pixelSize->setSpatial(true);
    pixelSize->setHintToolTip(tr("The extent of the box along each axis in a solver whose Space is 2D, in pixels: it "
                                 "reaches half of it either side of Center.")
                                  .toStdString());
    for (int d = 0; d < 3; ++d) {
        pixelSize->setDefaultValue(defaults.pixelSize[(std::size_t)d], d);
    }
    page->addKnob(pixelSize);
    _pixelSize = pixelSize;

    KnobDoublePtr radius = AppManager::createKnob<KnobDouble>(this, tr("Radius").toStdString());
    radius->setName(kParticleKillParamRadius);
    radius->setHintToolTip(tr("The radius of the sphere in a solver whose Space is 3D, in scene units.").toStdString());
    radius->setDefaultValue(defaults.radius);
    page->addKnob(radius);
    _radius = radius;

    KnobDoublePtr pixelRadius = AppManager::createKnob<KnobDouble>(this, tr("Pixel Radius").toStdString());
    pixelRadius->setName(kParticleKillParamPixelRadius);
    pixelRadius->setHintToolTip(tr("The radius of the sphere in a solver whose Space is 2D, in pixels.").toStdString());
    pixelRadius->setDefaultValue(defaults.pixelRadius);
    pixelRadius->setDisplayMinimum(0.);
    pixelRadius->setDisplayMaximum(1000.);
    page->addKnob(pixelRadius);
    _pixelRadius = pixelRadius;

    KnobStringPtr attribute = createKnob<KnobString>(tr("Attribute").toStdString());
    attribute->setName(kParticleKillParamAttribute);
    attribute->setHintToolTip(tr("The point attribute to compare, with a component for a vector, as in P.y. age is the seconds "
                                 "since birth.")
                                  .toStdString());
    attribute->setDefaultValue(ParticleKillParams().attribute);
    attribute->setAnimationEnabled(false);
    page->addKnob(attribute);
    _attribute = attribute;

    KnobChoicePtr op = AppManager::createKnob<KnobChoice>(this, tr("Operator").toStdString());
    op->setName(kParticleKillParamOperator);
    op->setHintToolTip(tr("How the attribute is compared with Value. Points for which the comparison is true are killed.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("less", "<", ""));
        options.push_back(ChoiceOption("lessEqual", "<=", ""));
        options.push_back(ChoiceOption("greater", ">", ""));
        options.push_back(ChoiceOption("greaterEqual", ">=", ""));
        options.push_back(ChoiceOption("equal", "==", ""));
        options.push_back(ChoiceOption("notEqual", "!=", ""));
        op->populateChoices(options);
    }
    op->setDefaultValue(3);
    op->setAnimationEnabled(false);
    page->addKnob(op);
    _operator = op;

    KnobDoublePtr value = AppManager::createKnob<KnobDouble>(this, tr("Value").toStdString());
    value->setName(kParticleKillParamValue);
    value->setHintToolTip(tr("The value the attribute is compared with.").toStdString());
    value->setDefaultValue(ParticleKillParams().value);
    page->addKnob(value);
    _value = value;

    KnobBoolPtr invert = AppManager::createKnob<KnobBool>(this, tr("Invert").toStdString());
    invert->setName(kParticleKillParamInvert);
    invert->setHintToolTip(tr("Kills the points the mode does not select, keeping the ones it does.").toStdString());
    invert->setDefaultValue(false);
    invert->setAnimationEnabled(false);
    page->addKnob(invert);
    _invert = invert;

    updateVisibility();
}

void
ParticleKill::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr shape = _shape.lock();
    if (!mode || !shape) {
        return;
    }
    const int m = mode->getValue();
    const bool region = m == eParticleKillModeRegion;
    const bool box = shape->getValue() == eParticleKillShapeBox;
    const bool attribute = m == eParticleKillModeAttribute;

    if (const KnobStringPtr group = _group.lock()) {
        group->setSecret(m != eParticleKillModeGroup);
    }
    shape->setSecret(!region);
    for (const KnobDoubleWPtr& weak : { _center, _pixelCenter }) {
        if (const KnobDoublePtr center = weak.lock()) {
            center->setSecret(!region);
        }
    }
    for (const KnobDoubleWPtr& weak : { _size, _pixelSize }) {
        if (const KnobDoublePtr size = weak.lock()) {
            size->setSecret(!region || !box);
        }
    }
    for (const KnobDoubleWPtr& weak : { _radius, _pixelRadius }) {
        if (const KnobDoublePtr radius = weak.lock()) {
            radius->setSecret(!region || box);
        }
    }
    if (const KnobStringPtr name = _attribute.lock()) {
        name->setSecret(!attribute);
    }
    if (const KnobChoicePtr op = _operator.lock()) {
        op->setSecret(!attribute);
    }
    if (const KnobDoublePtr value = _value.lock()) {
        value->setSecret(!attribute);
    }
}

void
ParticleKill::onKnobsLoaded()
{
    updateVisibility();
}

bool
ParticleKill::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr shape = _shape.lock();
    if ((mode && k == mode.get()) || (shape && k == shape.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

ParticleKillParams
ParticleKill::readParams(double time,
                         ViewSpec view) const
{
    ParticleKillParams p;
    const int mode = valueAt<int>(_mode, (int)p.mode, time, view);
    if (mode >= eParticleKillModeGroup && mode <= eParticleKillModeAttribute) {
        p.mode = (ParticleKillModeEnum)mode;
    }
    p.group = valueAt<std::string>(_group, p.group, time, view);
    const int shape = valueAt<int>(_shape, (int)p.shape, time, view);
    if (shape >= eParticleKillShapeBox && shape <= eParticleKillShapeSphere) {
        p.shape = (ParticleKillShapeEnum)shape;
    }
    for (int d = 0; d < 3; ++d) {
        p.center[d] = valueAt<double>(_center, p.center[d], time, view, d);
        p.pixelCenter[d] = valueAt<double>(_pixelCenter, p.pixelCenter[d], time, view, d);
        p.size[d] = valueAt<double>(_size, p.size[d], time, view, d);
        p.pixelSize[d] = valueAt<double>(_pixelSize, p.pixelSize[d], time, view, d);
    }
    p.radius = valueAt<double>(_radius, p.radius, time, view);
    p.pixelRadius = valueAt<double>(_pixelRadius, p.pixelRadius, time, view);
    p.planar = solverPlanar();
    p.attribute = valueAt<std::string>(_attribute, p.attribute, time, view);
    const int op = valueAt<int>(_operator, 3, time, view);
    if (op >= 0 && op < kOperatorCount) {
        p.op = kOperators[op];
    }
    p.value = valueAt<double>(_value, p.value, time, view);
    p.invert = valueAt<bool>(_invert, p.invert, time, view);

    return p;
}

ParticleGpuStatusEnum
ParticleKill::recordGpu(ParticleGpuState& state,
                        gpu::GpuRecordContext& context,
                        const ParticleKillParams& params,
                        std::string* error)
{
    if ((params.mode == eParticleKillModeGroup) && (params.group.find_first_not_of(" \t") == std::string::npos)) {
        return eParticleGpuDone;
    }
    ParticleGpuDispatch dispatch;
    dispatch.kernel = eParticleGpuKernelKill;
    dispatch.flags[1] = params.invert ? 1u : 0u;
    switch (params.mode) {
    case eParticleKillModeGroup:
        dispatch.flags[0] = 0u;
        dispatch.selection.group = params.group;
        break;
    case eParticleKillModeRegion: {
        dispatch.flags[0] = params.shape == eParticleKillShapeSphere ? 2u : 1u;
        const std::array<double, 3>& center = params.planar ? params.pixelCenter : params.center;
        const std::array<double, 3>& size = params.planar ? params.pixelSize : params.size;
        const double radius = params.planar ? params.pixelRadius : params.radius;
        for (std::size_t c = 0; c < 3; ++c) {
            dispatch.values[c] = (float)center[c];
            dispatch.values[4 + c] = (float)(size[c] * 0.5);
        }
        dispatch.values[3] = (float)(radius * radius);
        break;
    }
    case eParticleKillModeAttribute: {
        dispatch.flags[0] = 0u;
        dispatch.selection.byCompare = true;
        GeoAttribCompare& compare = dispatch.selection.compare;
        compare.op = params.op;
        if (!geoParseAttribComponent(params.attribute, &compare.attribute, &compare.component)) {
            if (error) {
                *error = "'" + params.attribute + "' is not an attribute name";
            }

            return eParticleGpuFailed;
        }
        char text[40];
        std::snprintf(text, sizeof(text), "%.17g", params.value);
        compare.value = text;
        break;
    }
    }
    const int dead = state.column(kGeoParticleAttrDead);
    if (dead < 0 || state.columns()[(std::size_t)dead].storage != eGeoStorageInt32) {
        if (error) {
            *error = std::string("the point attribute '") + kGeoParticleAttrDead + "' must be an int";
        }

        return eParticleGpuFailed;
    }

    return ParticleGpu::record(state, context, dispatch, error);
}

void
ParticleKill::gpuResidentAttributes(double /*time*/,
                                    ViewSpec /*view*/,
                                    std::vector<GeoAttributeDesc>* attributes) const
{
    GeoAttributeDesc desc;
    desc.name = kGeoParticleAttrDead;
    desc.storage = eGeoStorageInt32;
    desc.tupleSize = 1;
    attributes->push_back(desc);
}

bool
ParticleKill::gpuFormRuns(double time,
                          ViewSpec view,
                          std::string* reason) const
{
    const ParticleKillParams p = readParams(time, view);

    return p.mode != eParticleKillModeGroup || ParticleGpu::patternRunsOnGpu(p.group, reason);
}

ParticleGpuStatusEnum
ParticleKill::recordGpuForm(ParticleGpuState& state,
                            gpu::GpuRecordContext& context,
                            double time,
                            ViewSpec view,
                            bool /*byPassCache*/,
                            std::string* error) const
{
    return recordGpu(state, context, readParams(time, view), error);
}

StatusEnum
ParticleKill::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const ParticleKillParams p = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return kill(detail, p, nullptr, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

bool
ParticleKill::solverPlanar() const
{
    return ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;
}

void
ParticleKill::appendNodeContentHash(ContentHasher& h) const
{
    // The enclosing solver's Space picks between the 3D and the pixel region;
    // ParticleSolverEnd::appendExtraHashDependents() makes this node hash again when it changes.
    h.appendBool(solverPlanar());
}

NATRON_NAMESPACE_EXIT
