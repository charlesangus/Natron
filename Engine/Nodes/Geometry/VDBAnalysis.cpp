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

#include "VDBAnalysis.h"

#include <array>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
scalarOperator(VDBAnalysisOperatorEnum op)
{
    return op <= eVDBAnalysisOperatorClosestPoint;
}

template <typename GridT>
GeoVDBGridBaseConstPtr
analyseScalar(const GridT& grid,
              VDBAnalysisOperatorEnum op,
              const openvdb::BoolGrid* mask)
{
    namespace vt = openvdb::tools;
    switch (op) {
    case eVDBAnalysisOperatorGradient:
        return mask ? GeoVDBGridBaseConstPtr(vt::gradient(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::gradient(grid));
    case eVDBAnalysisOperatorCurvature:
        return mask ? GeoVDBGridBaseConstPtr(vt::meanCurvature(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::meanCurvature(grid));
    case eVDBAnalysisOperatorLaplacian:
        return mask ? GeoVDBGridBaseConstPtr(vt::laplacian(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::laplacian(grid));
    case eVDBAnalysisOperatorClosestPoint:
        return mask ? GeoVDBGridBaseConstPtr(vt::cpt(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::cpt(grid));
    default:
        return GeoVDBGridBaseConstPtr();
    }
}

template <typename GridT>
GeoVDBGridBaseConstPtr
analyseVector(const GridT& grid,
              VDBAnalysisOperatorEnum op,
              const openvdb::BoolGrid* mask)
{
    namespace vt = openvdb::tools;
    switch (op) {
    case eVDBAnalysisOperatorDivergence:
        return mask ? GeoVDBGridBaseConstPtr(vt::divergence(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::divergence(grid));
    case eVDBAnalysisOperatorCurl:
        return mask ? GeoVDBGridBaseConstPtr(vt::curl(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::curl(grid));
    case eVDBAnalysisOperatorMagnitude:
        return mask ? GeoVDBGridBaseConstPtr(vt::magnitude(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::magnitude(grid));
    case eVDBAnalysisOperatorNormalize:
        return mask ? GeoVDBGridBaseConstPtr(vt::normalize(grid, *mask)) : GeoVDBGridBaseConstPtr(vt::normalize(grid));
    default:
        return GeoVDBGridBaseConstPtr();
    }
}

using MaskSourceGridTypes = openvdb::TypeList<openvdb::FloatGrid,
                                              openvdb::DoubleGrid,
                                              openvdb::Int32Grid,
                                              openvdb::Int64Grid,
                                              openvdb::BoolGrid,
                                              openvdb::MaskGrid,
                                              openvdb::Vec3SGrid,
                                              openvdb::Vec3DGrid,
                                              openvdb::Vec3IGrid>;

/**
 * The active voxels of @p mask, moved into @p target's index space. Only the topology counts, so
 * it is turned into ones before resampling: resampling drops voxels holding the background, which
 * would lose active zeros. Null with a note on failure.
 */
openvdb::BoolGrid::Ptr
maskTopology(const GeoVDBGridBaseConstPtr& mask,
             const openvdb::math::Transform& target,
             VDBNotes* notes)
{
    openvdb::FloatGrid::Ptr ones = openvdb::FloatGrid::create(0.f);
    ones->setTransform(mask->transform().copy());
    const bool known = mask->apply<MaskSourceGridTypes>([&](const auto& g) {
        ones->tree().topologyUnion(g.tree());
    });
    if (!known) {
        notes->warn("The mask VDB holds " + mask->valueType() + " values, so the whole grid was analysed.");

        return openvdb::BoolGrid::Ptr();
    }
    for (openvdb::FloatTree::ValueOnIter it = ones->tree().beginValueOn(); it; ++it) {
        it.setValue(1.f);
    }

    GeoVDBGridBaseConstPtr values = ones;
    if (ones->transform() != target) {
        std::string why;
        GeoVDBResampleParams resample;
        resample.interpolation = eGeoVDBInterpolationPoint;
        resample.rebuildSdf = false;
        values = geoResampleVDB(*ones, target, resample, &why);
        if (!values) {
            notes->warn("The mask VDB could not be used, so the whole grid was analysed: " + why);

            return openvdb::BoolGrid::Ptr();
        }
    }
    const openvdb::FloatGrid::ConstPtr resampled = openvdb::gridConstPtrCast<openvdb::FloatGrid>(values);
    openvdb::BoolGrid::Ptr topology = openvdb::BoolGrid::create(false);
    topology->setTransform(target.copy());
    if (resampled) {
        topology->tree().topologyUnion(resampled->tree());
    }

    return topology;
}

using RangedGridTypes = openvdb::TypeList<openvdb::FloatGrid,
                                          openvdb::DoubleGrid,
                                          openvdb::HalfGrid,
                                          openvdb::Int32Grid,
                                          openvdb::Int64Grid,
                                          openvdb::Vec3SGrid,
                                          openvdb::Vec3DGrid>;

GeoAttribute&
rangeAttribute(GeoDetailBuilder& builder,
               const std::string& name)
{
    const GeoAttribute* existing = builder.detail().findAttribute(eGeoAttribClassPrimitive, name);
    if (!existing || (existing->storage() != eGeoStorageFloat32) || (existing->tupleSize() != 1) || existing->isArray()) {
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageFloat32;
        desc.tupleSize = 1;
        builder.addAttribute(eGeoAttribClassPrimitive, desc);
    }

    return *builder.attributeForWriting(eGeoAttribClassPrimitive, name);
}

// The range of grid's values within the active voxels of topology, or of the whole grid when it
// is null.
bool
maskedValueRange(const openvdb::GridBase& grid,
                 const openvdb::BoolGrid* topology,
                 std::array<double, 2>* range)
{
    if (!topology) {
        return geoVDBValueRange(grid, range);
    }
    bool found = false;
    (void)grid.apply<RangedGridTypes>([&](const auto& typed) {
        using GridT = std::decay_t<decltype(typed)>;
        typename GridT::Ptr within = typed.deepCopy();
        within->tree().topologyIntersection(topology->tree());
        found = geoVDBValueRange(*within, range);
    });

    return found;
}

void
writeMinMax(GeoDetailBuilder& builder,
            const VDBSelected& s,
            const openvdb::BoolGrid* topology,
            VDBNotes* notes)
{
    std::array<double, 2> range = { 0., 0. };
    if (!maskedValueRange(*s.grid, topology, &range)) {
        notes->info.push_back(s.name + " has no finite active values, so it has no range.");

        return;
    }
    rangeAttribute(builder, VDBAnalysis::minMaxAttributeName(s.name, "_min")).set<float>(std::size_t(s.primitive), float(range[0]));
    rangeAttribute(builder, VDBAnalysis::minMaxAttributeName(s.name, "_max")).set<float>(std::size_t(s.primitive), float(range[1]));
}

} // anonymous namespace

std::string
VDBAnalysis::minMaxAttributeName(const std::string& gridName,
                                 const char* suffix)
{
    return geoEncodeAttribName(gridName.empty() ? std::string("volume") : gridName) + suffix;
}

const char*
VDBAnalysis::operatorSuffix(VDBAnalysisOperatorEnum op)
{
    switch (op) {
    case eVDBAnalysisOperatorGradient:
        return "_gradient";
    case eVDBAnalysisOperatorCurvature:
        return "_curvature";
    case eVDBAnalysisOperatorLaplacian:
        return "_laplacian";
    case eVDBAnalysisOperatorClosestPoint:
        return "_cpt";
    case eVDBAnalysisOperatorDivergence:
        return "_divergence";
    case eVDBAnalysisOperatorCurl:
        return "_curl";
    case eVDBAnalysisOperatorMagnitude:
        return "_magnitude";
    case eVDBAnalysisOperatorNormalize:
        return "_normalize";
    case eVDBAnalysisOperatorMinMax:
        return "";
    }

    return "";
}

bool
VDBAnalysis::apply(GeoDetailBuilder& builder,
                   const VDBAnalysisParams& params,
                   const GeoDetail* mask,
                   VDBNotes* notes,
                   std::string* /*error*/)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    GeoVDBGridBaseConstPtr maskGrid;
    if (mask) {
        maskGrid = geoFindVDB(*mask, params.maskVdb.empty() ? std::string("*") : params.maskVdb);
        if (!maskGrid) {
            notes->warn("Mask VDB matches no VDB primitive on the mask input, so the whole grids were analysed.");
        }
    }

    const bool scalar = scalarOperator(params.op);
    const bool keepName = (params.outputName == eVDBAnalysisOutputNameKeep) || ((params.outputName == eVDBAnalysisOutputNameCustom) && params.customName.empty());
    const std::vector<VDBSelected> selected = vdbSelect(builder.detail(), params.group);
    for (const VDBSelected& s : selected) {
        const openvdb::GridBase& grid = *s.grid;
        if (params.op == eVDBAnalysisOperatorMinMax) {
            if (grid.isType<openvdb::BoolGrid>() || grid.isType<openvdb::MaskGrid>() || grid.isType<openvdb::Vec3IGrid>()) {
                notes->skipped(params.group, s.name,
                               s.name + " holds " + grid.valueType() + " values, which have no range, so it was left as it is.");
                continue;
            }
            openvdb::BoolGrid::Ptr topology;
            if (maskGrid) {
                topology = maskTopology(maskGrid, grid.transform(), notes);
            }
            writeMinMax(builder, s, topology.get(), notes);
            continue;
        }
        const bool isScalar = grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>();
        const bool isVector = grid.isType<openvdb::Vec3SGrid>() || grid.isType<openvdb::Vec3DGrid>();
        if (scalar ? !isScalar : !isVector) {
            notes->skipped(params.group, s.name,
                           s.name + " holds " + grid.valueType() + " values; the operator needs " + (scalar ? "float or double" : "float or double vector") + " values, so it was left as it is.");
            continue;
        }

        openvdb::BoolGrid::Ptr topology;
        if (maskGrid) {
            topology = maskTopology(maskGrid, grid.transform(), notes);
        }
        GeoVDBGridBaseConstPtr result;
        if (grid.isType<openvdb::FloatGrid>()) {
            result = analyseScalar(static_cast<const openvdb::FloatGrid&>(grid), params.op, topology.get());
        } else if (grid.isType<openvdb::DoubleGrid>()) {
            result = analyseScalar(static_cast<const openvdb::DoubleGrid&>(grid), params.op, topology.get());
        } else if (grid.isType<openvdb::Vec3SGrid>()) {
            result = analyseVector(static_cast<const openvdb::Vec3SGrid&>(grid), params.op, topology.get());
        } else {
            result = analyseVector(static_cast<const openvdb::Vec3DGrid&>(grid), params.op, topology.get());
        }
        if (!result) {
            continue;
        }

        const std::string name = keepName                         ? s.name
            : (params.outputName == eVDBAnalysisOutputNameAppend) ? s.name + operatorSuffix(params.op)
                                                                  : params.customName;
        std::const_pointer_cast<openvdb::GridBase>(result)->setName(name);
        if (keepName) {
            geoReplaceVDBGrid(builder, s.primitive, result);
        } else {
            geoAppendVDB(builder, result, name);
        }
    }

    return true;
} // VDBAnalysis::apply

VDBAnalysis::VDBAnalysis(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBAnalysis::~VDBAnalysis()
{
}

const NodeSpec*
VDBAnalysis::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBAnalysis::initializeKnobs()
{
    const VDBAnalysisParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVDBAnalysisParamGroup,
                              tr("The VDB primitives to analyse, by name: space-separated globs, ^ in front of one to "
                                 "leave out what it matches.")
                                  .toStdString(),
                              defaults.group);
    {
        std::vector<ChoiceOption> ops;
        ops.push_back(ChoiceOption("gradient", tr("Gradient (scalar -> vector)").toStdString(),
                                   tr("The direction and rate of fastest increase of a scalar grid; for an SDF, the "
                                      "outward surface normal.")
                                       .toStdString()));
        ops.push_back(ChoiceOption("curvature", tr("Curvature (scalar -> scalar)").toStdString(),
                                   tr("The mean curvature of the level sets of a scalar grid.").toStdString()));
        ops.push_back(ChoiceOption("laplacian", tr("Laplacian (scalar -> scalar)").toStdString(),
                                   tr("The Laplacian of a scalar grid.").toStdString()));
        ops.push_back(ChoiceOption("closestPoint", tr("Closest Point (scalar -> vector)").toStdString(),
                                   tr("The world position of the closest point on the surface of an SDF, for sticking "
                                      "points to it.")
                                       .toStdString()));
        ops.push_back(ChoiceOption("divergence", tr("Divergence (vector -> scalar)").toStdString(),
                                   tr("The divergence of a vector grid.").toStdString()));
        ops.push_back(ChoiceOption("curl", tr("Curl (vector -> vector)").toStdString(),
                                   tr("The curl of a vector grid.").toStdString()));
        ops.push_back(ChoiceOption("magnitude", tr("Magnitude (vector -> scalar)").toStdString(),
                                   tr("The length of each vector.").toStdString()));
        ops.push_back(ChoiceOption("normalize", tr("Normalize (vector -> vector)").toStdString(),
                                   tr("Each vector divided by its length.").toStdString()));
        ops.push_back(ChoiceOption("minMax", tr("Min Max (any -> attributes)").toStdString(),
                                   tr("The smallest and largest active value of each grid, the lengths for a vector "
                                      "grid, stored as the float primitive attributes <grid>_min and <grid>_max, such "
                                      "as density_min and density_max. The grids are left as they are.")
                                       .toStdString()));
        _operator = geoAddChoiceKnob(this, page, tr("Operator").toStdString(), kVDBAnalysisParamOperator,
                                     tr("What to compute. Each label gives the value type the grid must hold and "
                                        "the one the result holds; other grids are left as they are.")
                                         .toStdString(),
                                     ops, int(defaults.op));
    }
    _maskVdb = geoAddStringKnob(this, page, tr("Mask VDB").toStdString(), kVDBAnalysisParamMaskVdb,
                                tr("The VDB of the mask input, by name, whose active voxels bound where the result is "
                                   "computed. Empty takes the first VDB; with the mask input unconnected, the whole "
                                   "grid is analysed.")
                                    .toStdString(),
                                defaults.maskVdb);
    {
        std::vector<ChoiceOption> names;
        names.push_back(ChoiceOption("keep", tr("Keep Incoming Names").toStdString(),
                                     tr("The result replaces the grid it was computed from.").toStdString()));
        names.push_back(ChoiceOption("append", tr("Append Operation Name").toStdString(),
                                     tr("The result is added beside its grid, named after it with the operation, "
                                        "such as density_gradient.")
                                         .toStdString()));
        names.push_back(ChoiceOption("custom", tr("Custom").toStdString(),
                                     tr("The result is added beside its grid, named Custom Name.").toStdString()));
        _outputName = geoAddChoiceKnob(this, page, tr("Output Name").toStdString(), kVDBAnalysisParamOutputName,
                                       tr("How the results are named, and whether they replace their grids.").toStdString(),
                                       names, int(defaults.outputName));
    }
    _customName = geoAddStringKnob(this, page, tr("Custom Name").toStdString(), kVDBAnalysisParamCustomName,
                                   tr("The name of the results. Empty keeps the incoming names, replacing the grids.")
                                       .toStdString(),
                                   defaults.customName);

    updateVisibility();
} // VDBAnalysis::initializeKnobs

void
VDBAnalysis::updateVisibility()
{
    const KnobChoicePtr op = _operator.lock();
    const bool makesGrids = !op || (op->getValue() != eVDBAnalysisOperatorMinMax);
    const KnobChoicePtr outputName = _outputName.lock();
    geoSetKnobVisible(_outputName, makesGrids);
    geoSetKnobVisible(_customName, makesGrids && outputName && (outputName->getValue() == eVDBAnalysisOutputNameCustom));
}

void
VDBAnalysis::onKnobsLoaded()
{
    updateVisibility();
}

bool
VDBAnalysis::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (k && ((k == _outputName.lock().get()) || (k == _operator.lock().get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

VDBAnalysisParams
VDBAnalysis::readParams(double time,
                        ViewSpec view) const
{
    VDBAnalysisParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    const int op = geoKnobValueAt<int>(_operator, int(p.op), time, view);
    if ((op >= eVDBAnalysisOperatorGradient) && (op <= eVDBAnalysisOperatorMinMax)) {
        p.op = VDBAnalysisOperatorEnum(op);
    }
    p.maskVdb = geoKnobValueAt<std::string>(_maskVdb, p.maskVdb, time, view);
    const int outputName = geoKnobValueAt<int>(_outputName, int(p.outputName), time, view);
    if ((outputName >= eVDBAnalysisOutputNameKeep) && (outputName <= eVDBAnalysisOutputNameCustom)) {
        p.outputName = VDBAnalysisOutputNameEnum(outputName);
    }
    p.customName = geoKnobValueAt<std::string>(_customName, p.customName, time, view);

    return p;
}

StatusEnum
VDBAnalysis::renderGeometry(const GeoRenderActionArgs& args,
                            GeoDetailConstPtr* outputDetail,
                            std::string* errorMessage)
{
    const VDBAnalysisParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr mask = args.getInputDetail(1);
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return apply(detail, params, mask.get(), &notes, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        const NodePtr node = getNode();
        if (!notes.warnings.empty()) {
            notes.warnings.insert(notes.warnings.end(), notes.info.begin(), notes.info.end());
            setPersistentMessage(eMessageTypeWarning, geoJoinNotes(notes.warnings));
        } else if (!notes.info.empty() && node) {
            node->setQuietInfoMessage(geoJoinNotes(notes.info));
        } else {
            clearPersistentMessage(false);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
