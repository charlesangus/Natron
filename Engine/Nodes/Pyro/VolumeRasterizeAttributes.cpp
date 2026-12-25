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

#include "VolumeRasterizeAttributes.h"

#include <climits>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

std::vector<ChoiceOption>
methodOptions()
{
    std::vector<ChoiceOption> o;
    o.push_back(ChoiceOption("weightedAverage", QObject::tr("Weighted Average").toStdString(),
                             QObject::tr("The values of the overlapping points averaged by coverage times filter "
                                         "weight.")
                                 .toStdString()));
    o.push_back(ChoiceOption("coveredAverage", QObject::tr("Covered Average").toStdString(),
                             QObject::tr("The weighted average, faded towards 0 where the total coverage times "
                                         "filter weight is below 1.")
                                 .toStdString()));
    o.push_back(ChoiceOption("accumulated", QObject::tr("Accumulated").toStdString(),
                             QObject::tr("The sum of the values times filter weight, as for density.").toStdString()));
    o.push_back(ChoiceOption("stochastic", QObject::tr("Stochastic").toStdString(),
                             QObject::tr("The value of one overlapping point, picked at random with odds by "
                                         "coverage times filter weight, for values that must not blend, such as "
                                         "ids.")
                                 .toStdString()));
    o.push_back(ChoiceOption("maximum", QObject::tr("Maximum").toStdString(),
                             QObject::tr("The largest value of the overlapping points, per component.").toStdString()));

    return o;
}

PyroRasterizeMethodEnum
methodFromIndex(int index)
{
    switch (index) {
    case 1:
        return ePyroRasterizeMethodCoveredAverage;
    case 2:
        return ePyroRasterizeMethodAccumulated;
    case 3:
        return ePyroRasterizeMethodStochastic;
    case 4:
        return ePyroRasterizeMethodMaximum;
    default:
        return ePyroRasterizeMethodWeightedAverage;
    }
}

PyroRasterizeFilterEnum
filterFromIndex(int index)
{
    switch (index) {
    case 0:
        return ePyroRasterizeFilterBox;
    case 2:
        return ePyroRasterizeFilterCubicSpline;
    default:
        return ePyroRasterizeFilterGaussian;
    }
}

} // anonymous namespace

VolumeRasterizeAttributes::VolumeRasterizeAttributes(NodePtr node)
    : NativeEffectBase(node)
    , _rules(ruleSpec())
{
}

VolumeRasterizeAttributes::~VolumeRasterizeAttributes()
{
}

const NodeSpec*
VolumeRasterizeAttributes::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

RepeatedBlockSpec
VolumeRasterizeAttributes::ruleSpec()
{
    const PyroRasterizeRule defaults;
    RepeatedBlockSpec spec;
    spec.countName = kVolumeRasterizeParamAttributeRules;
    spec.countLabel = tr("Attribute Rules").toStdString();
    spec.countHint = tr("How many rules pick the method of the volumes they name. A volume takes the method of "
                        "the first rule that names it; volumes no rule names are Weighted Average, or Covered "
                        "Average with Normalize By Clamped Coverage on. The coverage volume is always Accumulated.")
                         .toStdString();
    spec.countDefault = 0;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kVolumeRasterizeRuleGroup;
    spec.groupLabel = tr("Rule").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec attributes;
    attributes.type = RepeatedKnobSpec::Type::String;
    attributes.stem = kVolumeRasterizeRuleAttributes;
    attributes.label = tr("Rule Attributes").toStdString();
    attributes.hint = tr("The volumes this rule applies to: space-separated name globs, ^ in front of one to leave "
                         "out what it matches.")
                          .toStdString();
    attributes.defaultString = defaults.attributes;
    attributes.animates = false;
    spec.knobs.push_back(attributes);

    RepeatedKnobSpec method;
    method.type = RepeatedKnobSpec::Type::Choice;
    method.stem = kVolumeRasterizeRuleMethod;
    method.label = tr("Rule Method").toStdString();
    method.hint = tr("How the points overlapping a voxel combine into its value.").toStdString();
    method.choices = methodOptions();
    method.defaults = { double(defaults.method) };
    method.animates = false;
    spec.knobs.push_back(method);

    return spec;
}

void
VolumeRasterizeAttributes::initializeKnobs()
{
    using namespace GeoAttribOps;

    const PyroRasterizeParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kVolumeRasterizeParamGroup,
                                 tr("The points to splat: a group pattern over the points (group names, globs, point "
                                    "numbers, ^ to leave out). Blank splats every point."),
                                 defaults.group);
    _attributes = geoOpsAddStringKnob(this, page, tr("Attributes"), kVolumeRasterizeParamAttributes,
                                      tr("The point attributes to splat, each into a volume of its own name: "
                                         "space-separated globs, ^ in front of one to leave out what it matches. Float "
                                         "attributes of one or three components convert; the others are skipped and "
                                         "named in the node's info."),
                                      defaults.attributes);
    const KnobBoolPtr useSource = geoOpsAddBoolKnob(this, page, tr("Use Source Attribute"), kVolumeRasterizeParamUseSourceAttribute,
                                                    tr("Let each point say which volumes it feeds, through Source "
                                                       "Attribute."),
                                                    defaults.useSourceAttribute);
    _useSourceAttribute = useSource;
    const KnobStringPtr sourceAttribute = geoOpsAddStringKnob(
        this, page, tr("Source Attribute"), kVolumeRasterizeParamSourceAttribute,
        tr("A string point attribute whose value, read as a name pattern, lists the volumes the point feeds. Without "
           "such an attribute every point feeds every volume."),
        defaults.sourceAttribute);
    _sourceAttribute = sourceAttribute;
    geoOpsEnableWhen(useSource, sourceAttribute);
    _visibleVolumes = geoOpsAddStringKnob(this, page, tr("Visible Volumes"), kVolumeRasterizeParamVisibleVolumes,
                                          tr("The float volumes the viewer draws as fog, by name pattern. The others "
                                             "are still output, but not drawn."),
                                          defaults.visibleVolumes);

    const KnobGroupPtr filterGroup = geoOpsAddGroup(this, page, tr("Filter Group"), kVolumeRasterizeParamFilterGroup, true);
    {
        std::vector<ChoiceOption> filters;
        filters.push_back(ChoiceOption("box", tr("Box").toStdString(),
                                       tr("A sphere of even weight.").toStdString()));
        filters.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(),
                                       tr("A sphere whose weight falls off smoothly from the centre to 0 at its "
                                          "edge.")
                                           .toStdString()));
        filters.push_back(ChoiceOption("cubicSpline", tr("Cubic Spline").toStdString(),
                                       tr("Each point spread over the 4x4x4 voxels around it by a cubic B-spline, "
                                          "whatever its radius, so its value reads back at voxel centres.")
                                           .toStdString()));
        _filter = geoOpsAddChoiceKnob(this, filterGroup, tr("Filter"), kVolumeRasterizeParamFilter,
                                      tr("The shape each point is splatted with."), filters, int(defaults.filter));
    }
    _voxelSize = geoOpsAddDoubleKnob(this, filterGroup, tr("Voxel Size"), kVolumeRasterizeParamVoxelSize,
                                     tr("The edge length of a voxel in world units."), 1, defaults.voxelSize, 0.01, 1.);
    _particleScale = geoOpsAddDoubleKnob(this, filterGroup, tr("Particle Scale"), kVolumeRasterizeParamParticleScale,
                                         tr("Multiplies pscale, or 1 for points without one, to give each point's "
                                            "radius in world units."),
                                         1, defaults.particleScale, 0., 10.);
    _minimumFilterSize = geoOpsAddDoubleKnob(this, filterGroup, tr("Minimum Filter Size"), kVolumeRasterizeParamMinimumFilterSize,
                                             tr("Box and Gaussian points smaller than this many voxels are spread "
                                                "over a sphere this size, keeping their total, so they do not alias "
                                                "or vanish between voxels."),
                                             1, defaults.minimumFilterSize, 0., 4.);

    const KnobGroupPtr velocityBlurGroup = geoOpsAddGroup(this, page, tr("Velocity Blur Group"), kVolumeRasterizeParamVelocityBlurGroup, false);
    const KnobBoolPtr velocityBlur = geoOpsAddBoolKnob(this, velocityBlurGroup, tr("Velocity Blur"), kVolumeRasterizeParamVelocityBlur,
                                                       tr("Smear each point with v, in units per second, over the "
                                                          "shutter interval. Points without v are not blurred."),
                                                       defaults.velocityBlur);
    _velocityBlur = velocityBlur;
    const KnobDoublePtr shutter = geoOpsAddDoubleKnob(this, velocityBlurGroup, tr("Shutter"), kVolumeRasterizeParamShutter,
                                                      tr("How long the shutter is open, in frames."), 1, defaults.shutter,
                                                      0., 1.);
    _shutter = shutter;
    const KnobDoublePtr shutterOffset = geoOpsAddDoubleKnob(
        this, velocityBlurGroup, tr("Shutter Offset"), kVolumeRasterizeParamShutterOffset,
        tr("Where the shutter interval sits around the frame: -1 ends at the frame, 0 centres on it, 1 starts at it."),
        1, defaults.shutterOffset, -1., 1.);
    _shutterOffset = shutterOffset;
    const KnobIntPtr blurSamples = geoOpsAddIntKnob(this, velocityBlurGroup, tr("Blur Samples"), kVolumeRasterizeParamBlurSamples,
                                                    tr("How many copies of each point are splatted along the "
                                                       "interval, sharing its weight. More is smoother and slower."),
                                                    defaults.blurSamples, 1, INT_MAX, 20);
    _blurSamples = blurSamples;
    geoOpsEnableWhen(velocityBlur, shutter);
    geoOpsEnableWhen(velocityBlur, shutterOffset);
    geoOpsEnableWhen(velocityBlur, blurSamples);

    const KnobGroupPtr coverage = geoOpsAddGroup(this, page, tr("Coverage"), kVolumeRasterizeParamCoverageGroup, false);
    _coverageAttribute = geoOpsAddStringKnob(this, coverage, tr("Coverage Attribute"), kVolumeRasterizeParamCoverageAttribute,
                                             tr("The point attribute that weighs each point in the averages, its "
                                                "first component; points without it weigh 1. Its own volume is "
                                                "always accumulated."),
                                             defaults.coverageAttribute);
    _coverageScale = geoOpsAddDoubleKnob(this, coverage, tr("Coverage Scale"), kVolumeRasterizeParamCoverageScale,
                                         tr("Multiplies each point's coverage, and the values of the coverage attribute's own volume."), 1, defaults.coverageScale, 0., 10.);
    _normalizeByClampedCoverage = geoOpsAddBoolKnob(this, coverage, tr("Normalize By Clamped Coverage"),
                                                    kVolumeRasterizeParamNormalizeByClampedCoverage,
                                                    tr("Make Covered Average the method of the volumes no rule names, "
                                                       "so they fade out where the points thin out."),
                                                    defaults.normalizeByClampedCoverage);
    _rules.create(this, coverage);
}

void
VolumeRasterizeAttributes::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _rules.onKnobsAboutToBeLoaded(serialization);
}

void
VolumeRasterizeAttributes::onKnobsLoaded()
{
    _rules.onKnobsLoaded();
}

bool
VolumeRasterizeAttributes::knobChanged(KnobI* k,
                                       ValueChangedReasonEnum /*reason*/,
                                       ViewSpec /*view*/,
                                       double /*time*/,
                                       bool /*originatedFromMainThread*/)
{
    return _rules.onKnobChanged(k);
}

PyroRasterizeParams
VolumeRasterizeAttributes::readParams(double time,
                                      ViewSpec view) const
{
    PyroRasterizeParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    p.attributes = geoKnobValueAt<std::string>(_attributes, p.attributes, time, view);
    p.useSourceAttribute = geoKnobValueAt<bool>(_useSourceAttribute, p.useSourceAttribute, time, view);
    p.sourceAttribute = geoKnobValueAt<std::string>(_sourceAttribute, p.sourceAttribute, time, view);
    p.visibleVolumes = geoKnobValueAt<std::string>(_visibleVolumes, p.visibleVolumes, time, view);
    p.filter = filterFromIndex(geoKnobValueAt<int>(_filter, int(p.filter), time, view));
    p.voxelSize = geoKnobValueAt<double>(_voxelSize, p.voxelSize, time, view);
    p.particleScale = geoKnobValueAt<double>(_particleScale, p.particleScale, time, view);
    p.minimumFilterSize = geoKnobValueAt<double>(_minimumFilterSize, p.minimumFilterSize, time, view);
    p.velocityBlur = geoKnobValueAt<bool>(_velocityBlur, p.velocityBlur, time, view);
    p.shutter = geoKnobValueAt<double>(_shutter, p.shutter, time, view);
    p.shutterOffset = geoKnobValueAt<double>(_shutterOffset, p.shutterOffset, time, view);
    p.blurSamples = geoKnobValueAt<int>(_blurSamples, p.blurSamples, time, view);
    p.coverageAttribute = geoKnobValueAt<std::string>(_coverageAttribute, p.coverageAttribute, time, view);
    p.coverageScale = geoKnobValueAt<double>(_coverageScale, p.coverageScale, time, view);
    p.normalizeByClampedCoverage = geoKnobValueAt<bool>(_normalizeByClampedCoverage, p.normalizeByClampedCoverage, time, view);
    const int count = _rules.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        PyroRasterizeRule rule;
        if (const KnobStringPtr k = _rules.getKnob<KnobString>(block, kVolumeRasterizeRuleAttributes)) {
            rule.attributes = k->getValueAtTime(time, 0, view);
        }
        if (const KnobChoicePtr k = _rules.getKnob<KnobChoice>(block, kVolumeRasterizeRuleMethod)) {
            rule.method = methodFromIndex(k->getValueAtTime(time, 0, view));
        }
        p.rules.push_back(rule);
    }

    return p;
}

StatusEnum
VolumeRasterizeAttributes::renderGeometry(const GeoRenderActionArgs& args,
                                          GeoDetailConstPtr* outputDetail,
                                          std::string* errorMessage)
{
    PyroRasterizeParams params = readParams(args.time, args.view);
    if (const AppInstancePtr app = getApp()) {
        params.framesPerSecond = app->getProjectFrameRate();
    }
    const GeoDetailConstPtr input = args.getInputDetail(0);
    const GeoDetail empty;
    const GeoDetail& source = input ? *input : empty;
    const NodePtr node = getNode();
    const GeoVDBAbortFunc stop = [this]() {
        return aborted();
    };
    std::vector<std::string> notes;
    const StatusEnum status = renderGeometryGenerator([&](GeoDetailBuilder& detail, std::string* error) {
        try {
            GeoVDBConvertResult result;
            if (!pyroRasterize(source, params, &result, error, stop)) {
                return eStatusFailed;
            }
            geoAppendVDBGrids(detail, result);
            notes = result.notes;

            return eStatusOK;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        }
    },
                                                      outputDetail, errorMessage);
    if ((status == eStatusOK) && node) {
        node->setQuietInfoMessage(geoJoinNotes(notes));
    }

    return status;
}

NATRON_NAMESPACE_EXIT
