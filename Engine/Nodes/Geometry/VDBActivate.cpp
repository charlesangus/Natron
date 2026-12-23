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

#include "VDBActivate.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#include <openvdb/tree/LeafManager.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

using ActivateGridTypes = openvdb::TypeList<openvdb::FloatGrid,
                                            openvdb::DoubleGrid,
                                            openvdb::Int32Grid,
                                            openvdb::Int64Grid,
                                            openvdb::BoolGrid,
                                            openvdb::Vec3SGrid,
                                            openvdb::Vec3DGrid,
                                            openvdb::Vec3IGrid>;

// The largest index a box is clamped to, so that a huge world box still converts to Coord.
constexpr double kIndexLimit = double(1 << 30);

/**
 * The voxels whose centres lie in the box spanned by @p lo and @p hi once @p toIndex maps its
 * corners into the target index space; false when there are none. Centres on the boundary count
 * as inside whichever way the rounding falls.
 */
template <typename MapT>
bool
centredVoxels(const openvdb::Vec3d& lo,
              const openvdb::Vec3d& hi,
              const MapT& toIndex,
              openvdb::CoordBBox* box)
{
    openvdb::Vec3d a(std::numeric_limits<double>::max());
    openvdb::Vec3d b(std::numeric_limits<double>::lowest());
    for (int corner = 0; corner < 8; ++corner) {
        const openvdb::Vec3d p((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
        const openvdb::Vec3d i = toIndex(p);
        for (int d = 0; d < 3; ++d) {
            a[d] = std::min(a[d], i[d]);
            b[d] = std::max(b[d], i[d]);
        }
    }
    constexpr double kOnBoundary = 1e-6;
    openvdb::Coord cmin;
    openvdb::Coord cmax;
    for (int d = 0; d < 3; ++d) {
        const double first = std::ceil(std::clamp(a[d] - kOnBoundary, -kIndexLimit, kIndexLimit));
        const double last = std::floor(std::clamp(b[d] + kOnBoundary, -kIndexLimit, kIndexLimit));
        if (!(first <= last)) {
            return false;
        }
        cmin[d] = openvdb::Int32(first);
        cmax[d] = openvdb::Int32(last);
    }
    *box = openvdb::CoordBBox(cmin, cmax);

    return true;
}

void
fillBox(openvdb::BoolGrid& mask,
        openvdb::BoolGrid::Accessor& acc,
        const openvdb::CoordBBox& box)
{
    if (box.volume() > 512) {
        mask.sparseFill(box, true, true);
        acc.clear();

        return;
    }
    for (int x = box.min().x(); x <= box.max().x(); ++x) {
        for (int y = box.min().y(); y <= box.max().y(); ++y) {
            for (int z = box.min().z(); z <= box.max().z(); ++z) {
                acc.setValueOn(openvdb::Coord(x, y, z), true);
            }
        }
    }
}

/** The region in @p grid's index space: the bounds box, or the active voxels of @p reference. */
openvdb::BoolGrid::Ptr
regionMask(const openvdb::GridBase& grid,
           const VDBActivateParams& params,
           const openvdb::GridBase* reference)
{
    openvdb::BoolGrid::Ptr mask = openvdb::BoolGrid::create(false);
    mask->setTransform(grid.transform().copy());
    openvdb::BoolGrid::Accessor acc = mask->getAccessor();
    const openvdb::math::Transform& to = grid.transform();
    if (params.region == eVDBActivateRegionBounds) {
        const openvdb::Vec3d lo(params.boundsMin[0], params.boundsMin[1], params.boundsMin[2]);
        const openvdb::Vec3d hi(params.boundsMax[0], params.boundsMax[1], params.boundsMax[2]);
        openvdb::CoordBBox box;
        if (centredVoxels(lo, hi, [&](const openvdb::Vec3d& p) { return to.worldToIndex(p); }, &box)) {
            fillBox(*mask, acc, box);
        }

        return mask;
    }
    if (!reference) {
        return mask;
    }
    const openvdb::math::Transform& from = reference->transform();
    const bool same = (from == to);
    reference->apply<ActivateGridTypes>([&](const auto& g) {
        for (auto it = g.cbeginValueOn(); it; ++it) {
            if (same && it.isVoxelValue()) {
                acc.setValueOn(it.getCoord(), true);
                continue;
            }
            openvdb::CoordBBox box;
            it.getBoundingBox(box);
            if (same) {
                fillBox(*mask, acc, box);
                continue;
            }
            const openvdb::Vec3d lo = box.min().asVec3d() - openvdb::Vec3d(0.5);
            const openvdb::Vec3d hi = box.max().asVec3d() + openvdb::Vec3d(0.5);
            openvdb::CoordBBox mapped;
            if (centredVoxels(lo, hi, [&](const openvdb::Vec3d& p) { return to.worldToIndex(from.indexToWorld(p)); }, &mapped)) {
                fillBox(*mask, acc, mapped);
            }
        }
    });

    return mask;
}

template <typename GridT>
bool
isLevelSet(const GridT& grid)
{
    return std::is_floating_point_v<typename GridT::ValueType> && (grid.getGridClass() == openvdb::GRID_LEVEL_SET);
}

/** What an inactive voxel of @p grid holding @p value takes: the background, on the value's side for an SDF. */
template <typename GridT>
typename GridT::ValueType
inactiveValue(const GridT& grid,
              const typename GridT::ValueType& value)
{
    using ValueT = typename GridT::ValueType;
    if constexpr (std::is_floating_point_v<ValueT>) {
        if (isLevelSet(grid) && (value < ValueT(0))) {
            return -grid.background();
        }
    }

    return grid.background();
}

template <typename GridT>
void
clipToRegion(GridT& grid,
             const openvdb::BoolGrid& mask)
{
    // topologyIntersection would replace every branch the mask misses with a +background tile,
    // flipping an SDF's interior outside, so the voxels outside the mask are deactivated in place.
    openvdb::BoolTree clipped(grid.tree(), false, openvdb::TopologyCopy());
    clipped.topologyDifference(mask.tree());
    // Deactivating alone would leave the clipped values behind for samplers that read inactive
    // voxels, so they take the background.
    typename GridT::Accessor acc = grid.getAccessor();
    for (auto it = clipped.cbeginValueOn(); it; ++it) {
        if (it.isVoxelValue()) {
            const openvdb::Coord c = it.getCoord();
            acc.setValueOff(c, inactiveValue(grid, acc.getValue(c)));
            continue;
        }
        openvdb::CoordBBox box;
        it.getBoundingBox(box);
        const typename GridT::ValueType value = inactiveValue(grid, acc.getValue(box.min()));
        grid.tree().fill(box, value, false);
        acc.clear();
    }
}

template <typename ValueT>
double
measure(const ValueT& v)
{
    if constexpr (openvdb::VecTraits<ValueT>::IsVec) {
        return std::sqrt(double(v.lengthSqr()));
    } else {
        return double(v);
    }
}

template <typename ValueT>
ValueT
fromDouble(double v)
{
    using ElementT = typename openvdb::VecTraits<ValueT>::ElementType;
    if constexpr (std::is_integral_v<ElementT>) {
        v = std::floor(v);
    }

    return ValueT(ElementT(v));
}

} // anonymous namespace

bool
VDBActivate::apply(GeoDetailBuilder& builder,
                   const VDBActivateParams& params,
                   const GeoDetail* reference,
                   VDBNotes* notes,
                   std::string* error)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    GeoVDBGridBaseConstPtr target;
    if (params.region == eVDBActivateRegionBounds) {
        for (int d = 0; d < 3; ++d) {
            if (!(params.boundsMin[d] <= params.boundsMax[d])) {
                return vdbFail(error, "Bounds Min must not be above Bounds Max on any axis.");
            }
        }
    } else if (params.region == eVDBActivateRegionReference) {
        if (reference) {
            target = geoFindVDB(*reference, params.referenceVDB);
        }
        if (!target) {
            return vdbFail(error, "Activating by reference needs a VDB primitive on the Reference input that "
                                  "Reference VDB matches.");
        }
        if (!target->apply<ActivateGridTypes>([](const auto&) { })) {
            return vdbFail(error, "The Reference VDB " + geoVDBGridName(*target) + " holds " + target->valueType() + " values, whose active voxels cannot be read.");
        }
    }

    for (const VDBSelected& s : vdbSelect(builder.detail(), params.group)) {
        openvdb::GridBase::Ptr copy;
        bool culled = !params.cull;
        const bool edited = s.grid->apply<ActivateGridTypes>([&](const auto& src) {
            using GridT = std::decay_t<decltype(src)>;
            typename GridT::Ptr gridPtr = src.deepCopy();
            GridT& g = *gridPtr;
            copy = gridPtr;
            const openvdb::BoolGrid::Ptr mask = (params.region == eVDBActivateRegionNone) ? openvdb::BoolGrid::Ptr() : regionMask(src, params, target.get());
            using ValueT = typename GridT::ValueType;
            if (mask) {
                if (params.regionOperation == eVDBActivateRegionOperationActivate) {
                    g.topologyUnion(*mask);
                } else {
                    clipToRegion(g, *mask);
                    if (params.regionOperation == eVDBActivateRegionOperationActivateAndClip) {
                        g.topologyUnion(*mask);
                    }
                }
            }
            if constexpr (!std::is_same_v<ValueT, bool>) {
                if (params.cull && !isLevelSet(g)) {
                    const ValueT background = g.background();
                    using TreeT = typename GridT::TreeType;
                    const double threshold = params.cullThreshold;
                    openvdb::tree::LeafManager<TreeT> leaves(g.tree());
                    leaves.foreach ([&](typename TreeT::LeafNodeType& leaf, size_t) {
                        for (auto it = leaf.beginValueOn(); it; ++it) {
                            if (measure(*it) < threshold) {
                                it.setValue(background);
                                it.setValueOff();
                            }
                        }
                    });
                    auto tiles = g.tree().beginValueOn();
                    tiles.setMaxDepth(TreeT::DEPTH - 2);
                    for (; tiles; ++tiles) {
                        if (measure(*tiles) < threshold) {
                            tiles.setValue(background);
                            tiles.setValueOff();
                        }
                    }
                    culled = true;
                }
                if (params.deactivateBackground) {
                    openvdb::tools::deactivate(g.tree(), g.background(), fromDouble<ValueT>(std::max(0., params.backgroundTolerance)));
                }
            }
            if (params.prune) {
                if constexpr (std::is_floating_point_v<ValueT>) {
                    if (isLevelSet(g)) {
                        // pruneLevelSet signs a whole inactive node by its first value, which is only
                        // safe while every node crossing the surface keeps active voxels; a clip breaks
                        // that, so only nodes holding a single value collapse.
                        openvdb::tools::prune(g.tree());

                        return;
                    }
                }
                openvdb::tools::pruneInactive(g.tree());
            }
        });
        if (!edited) {
            notes->skipped(params.group, s.name, s.name + " holds " + s.grid->valueType() + " values, which cannot be "
                                                                                            "edited, so it was left as it is.");
            continue;
        }
        if (!culled) {
            notes->skipped(params.group, s.name, s.name + (s.grid->isType<openvdb::BoolGrid>() ? " holds bool values" : " is an SDF") + ", so Cull left it as it is.");
        }
        geoReplaceVDBGrid(builder, s.primitive, copy);
    }

    return true;
} // VDBActivate::apply

VDBActivate::VDBActivate(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBActivate::~VDBActivate()
{
}

const NodeSpec*
VDBActivate::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBActivate::initializeKnobs()
{
    const VDBActivateParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVDBActivateParamGroup,
                              tr("The VDB primitives to edit, by name: space-separated globs, ^ in front of one to "
                                 "leave out what it matches.")
                                  .toStdString(),
                              defaults.group);
    {
        std::vector<ChoiceOption> regions;
        regions.push_back(ChoiceOption("none", tr("None").toStdString(), tr("No region: only the cull, background and "
                                                                            "prune steps run.")
                                                                             .toStdString()));
        regions.push_back(ChoiceOption("bounds", tr("Bounds").toStdString(),
                                       tr("The voxels whose centres lie in the world-space box from Bounds Min to "
                                          "Bounds Max.")
                                           .toStdString()));
        regions.push_back(ChoiceOption("reference", tr("Reference").toStdString(),
                                       tr("The active voxels of the Reference VDB, taken voxel for voxel when the grids "
                                          "share their voxels and through each voxel's box otherwise.")
                                           .toStdString()));
        _region = geoAddChoiceKnob(this, page, tr("Region").toStdString(), kVDBActivateParamRegion,
                                   tr("The region whose voxels Region Operation activates or keeps.").toStdString(),
                                   regions, int(defaults.region));
    }
    {
        std::vector<ChoiceOption> operations;
        operations.push_back(ChoiceOption("activate", tr("Activate").toStdString(),
                                          tr("Voxels in the region become active; the others keep their state.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("clip", tr("Clip").toStdString(),
                                          tr("Voxels outside the region become inactive and take the background.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("activateAndClip", tr("Activate And Clip").toStdString(),
                                          tr("The active voxels become exactly the region.").toStdString()));
        _regionOperation = geoAddChoiceKnob(this, page, tr("Region Operation").toStdString(), kVDBActivateParamRegionOperation,
                                            tr("What the region does to the active voxels. Newly active voxels keep "
                                               "the value they held, usually the background.")
                                                .toStdString(),
                                            operations, int(defaults.regionOperation));
    }
    const auto addVector = [&](const QString& label, const char* name, const QString& toolTip, double value) {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(this, label.toStdString(), 3);
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        for (int d = 0; d < 3; ++d) {
            knob->setDefaultValue(value, d);
            knob->setDisplayMinimum(-10., d);
            knob->setDisplayMaximum(10., d);
        }
        page->addKnob(knob);

        return knob;
    };
    _boundsMin = addVector(tr("Bounds Min"), kVDBActivateParamBoundsMin,
                           tr("The lowest corner of the Bounds box, in world units."), defaults.boundsMin[0]);
    _boundsMax = addVector(tr("Bounds Max"), kVDBActivateParamBoundsMax,
                           tr("The highest corner of the Bounds box, in world units. Not below Bounds Min on any axis."),
                           defaults.boundsMax[0]);
    _referenceVDB = geoAddStringKnob(this, page, tr("Reference VDB").toStdString(), kVDBActivateParamReferenceVDB,
                                     tr("In Reference mode, the VDB of the Reference input, by name pattern, whose "
                                        "active voxels are the region; the first that matches is used.")
                                         .toStdString(),
                                     defaults.referenceVDB);
    _cull = geoAddBoolKnob(this, page, tr("Cull").toStdString(), kVDBActivateParamCull,
                           tr("Make the active voxels whose value, or vector length, is below Cull Threshold inactive, "
                              "taking the background. SDFs and bool grids are left as they are.")
                               .toStdString(),
                           defaults.cull);
    _cullThreshold = geoAddDoubleKnob(this, page, tr("Cull Threshold").toStdString(), kVDBActivateParamCullThreshold,
                                      tr("Voxels below this are culled.").toStdString(), defaults.cullThreshold,
                                      std::numeric_limits<double>::lowest(), 1.);
    _cullThreshold.lock()->setDisplayMinimum(0.);
    _deactivateBackground = geoAddBoolKnob(this, page, tr("Deactivate Background").toStdString(), kVDBActivateParamDeactivateBackground,
                                           tr("Make the active voxels within Background Tolerance of the background "
                                              "inactive.")
                                               .toStdString(),
                                           defaults.deactivateBackground);
    _backgroundTolerance = geoAddDoubleKnob(this, page, tr("Background Tolerance").toStdString(), kVDBActivateParamBackgroundTolerance,
                                            tr("How far from the background, per component for vectors, a value may be "
                                               "and still count as background.")
                                                .toStdString(),
                                            defaults.backgroundTolerance, 0., 1.);
    _prune = geoAddBoolKnob(this, page, tr("Prune").toStdString(), kVDBActivateParamPrune,
                            tr("Collapse inactive regions into background tiles, freeing their memory. An SDF's "
                               "inactive regions take the inside or outside background.")
                                .toStdString(),
                            defaults.prune);

    updateVisibility();
} // VDBActivate::initializeKnobs

void
VDBActivate::updateVisibility()
{
    const KnobChoicePtr region = _region.lock();
    const int r = region ? region->getValue() : int(eVDBActivateRegionNone);
    geoSetKnobVisible(_regionOperation, r != eVDBActivateRegionNone);
    geoSetKnobVisible(_boundsMin, r == eVDBActivateRegionBounds);
    geoSetKnobVisible(_boundsMax, r == eVDBActivateRegionBounds);
    geoSetKnobVisible(_referenceVDB, r == eVDBActivateRegionReference);
    const KnobBoolPtr cull = _cull.lock();
    geoSetKnobVisible(_cullThreshold, cull && cull->getValue());
    const KnobBoolPtr background = _deactivateBackground.lock();
    geoSetKnobVisible(_backgroundTolerance, background && background->getValue());
}

void
VDBActivate::onKnobsLoaded()
{
    updateVisibility();
}

bool
VDBActivate::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr region = _region.lock();
    const KnobBoolPtr cull = _cull.lock();
    const KnobBoolPtr background = _deactivateBackground.lock();
    if ((region && (k == region.get())) || (cull && (k == cull.get())) || (background && (k == background.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

VDBActivateParams
VDBActivate::readParams(double time,
                        ViewSpec view) const
{
    VDBActivateParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    const int region = geoKnobValueAt<int>(_region, int(p.region), time, view);
    if ((region >= eVDBActivateRegionNone) && (region <= eVDBActivateRegionReference)) {
        p.region = VDBActivateRegionEnum(region);
    }
    const int operation = geoKnobValueAt<int>(_regionOperation, int(p.regionOperation), time, view);
    if ((operation >= eVDBActivateRegionOperationActivate) && (operation <= eVDBActivateRegionOperationActivateAndClip)) {
        p.regionOperation = VDBActivateRegionOperationEnum(operation);
    }
    for (int d = 0; d < 3; ++d) {
        p.boundsMin[d] = geoKnobValueAt<double>(_boundsMin, p.boundsMin[d], time, view, d);
        p.boundsMax[d] = geoKnobValueAt<double>(_boundsMax, p.boundsMax[d], time, view, d);
    }
    p.referenceVDB = geoKnobValueAt<std::string>(_referenceVDB, p.referenceVDB, time, view);
    p.cull = geoKnobValueAt<bool>(_cull, p.cull, time, view);
    p.cullThreshold = geoKnobValueAt<double>(_cullThreshold, p.cullThreshold, time, view);
    p.deactivateBackground = geoKnobValueAt<bool>(_deactivateBackground, p.deactivateBackground, time, view);
    p.backgroundTolerance = geoKnobValueAt<double>(_backgroundTolerance, p.backgroundTolerance, time, view);
    p.prune = geoKnobValueAt<bool>(_prune, p.prune, time, view);

    return p;
}

StatusEnum
VDBActivate::renderGeometry(const GeoRenderActionArgs& args,
                            GeoDetailConstPtr* outputDetail,
                            std::string* errorMessage)
{
    const VDBActivateParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr reference = args.getInputDetail(1);
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return apply(detail, params, reference.get(), &notes, error) ? eStatusOK : eStatusFailed;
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
