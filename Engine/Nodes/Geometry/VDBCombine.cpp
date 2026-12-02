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

#include "VDBCombine.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

using CombinedTypes = openvdb::TypeList<openvdb::FloatGrid,
                                        openvdb::DoubleGrid,
                                        openvdb::Int32Grid,
                                        openvdb::Int64Grid,
                                        openvdb::Vec3SGrid,
                                        openvdb::Vec3DGrid>;

template <typename ValueT>
ValueT
fromScalar(double x)
{
    if constexpr (openvdb::VecTraits<ValueT>::IsVec) {
        return ValueT(typename openvdb::VecTraits<ValueT>::ElementType(x));
    } else {
        return ValueT(x);
    }
}

template <typename ValueT>
ValueT
scaledValue(const ValueT& v,
            double factor)
{
    if constexpr (openvdb::VecTraits<ValueT>::IsVec) {
        return ValueT(v * typename openvdb::VecTraits<ValueT>::ElementType(factor));
    } else {
        return ValueT(double(v) * factor);
    }
}

/** Multiplies every value of @p grid, active or not, and its background, by @p factor. */
template <typename GridT>
void
scaleValues(GridT& grid,
            double factor)
{
    using TreeT = typename GridT::TreeType;
    TreeT& tree = grid.tree();
    openvdb::tree::LeafManager<TreeT> leaves(tree);
    tbb::parallel_for(leaves.leafRange(), [factor](const typename openvdb::tree::LeafManager<TreeT>::LeafRange& range) {
        for (auto leaf = range.begin(); leaf; ++leaf) {
            for (auto it = leaf->beginValueAll(); it; ++it) {
                it.setValue(scaledValue(*it, factor));
            }
        }
    });
    auto tiles = tree.beginValueAll();
    tiles.setMaxDepth(tiles.getLeafDepth() - 1);
    for (; tiles; ++tiles) {
        tiles.setValue(scaledValue(*tiles, factor));
    }
    tree.root().setBackground(scaledValue(tree.background(), factor), false);
}

bool
isSdfOperation(VDBCombineOperationEnum op)
{
    return (op == eVDBCombineOperationSdfUnion) || (op == eVDBCombineOperationSdfIntersection) || (op == eVDBCombineOperationSdfDifference);
}

bool
needsB(VDBCombineOperationEnum op)
{
    return (op != eVDBCombineOperationCopyA) && (op != eVDBCombineOperationInvertA);
}

/** A combined with B (null when the operation does not read it), as new grids. */
template <typename GridT>
typename GridT::Ptr
combineTyped(const GridT& aIn,
             const GridT* bIn,
             const VDBCombineParams& params)
{
    using ValueT = typename GridT::ValueType;
    typename GridT::Ptr a = aIn.deepCopy();
    typename GridT::Ptr b = bIn ? bIn->deepCopy() : typename GridT::Ptr();
    if (params.aMultiplier != 1.) {
        scaleValues(*a, params.aMultiplier);
    }
    if (b && (params.bMultiplier != 1.)) {
        scaleValues(*b, params.bMultiplier);
    }

    const ValueT one = fromScalar<ValueT>(1.);
    typename GridT::Ptr result = a;
    switch (params.operation) {
    case eVDBCombineOperationCopyA:
        break;
    case eVDBCombineOperationCopyB:
        result = b;
        break;
    case eVDBCombineOperationInvertA:
        scaleValues(*a, -1.);
        break;
    case eVDBCombineOperationAdd:
        openvdb::tools::compSum(*a, *b);
        break;
    case eVDBCombineOperationSubtract:
        scaleValues(*b, -1.);
        openvdb::tools::compSum(*a, *b);
        break;
    case eVDBCombineOperationMultiply:
        openvdb::tools::compMul(*a, *b);
        break;
    case eVDBCombineOperationDivide:
        openvdb::tools::compDiv(*a, *b);
        break;
    case eVDBCombineOperationMaximum:
        openvdb::tools::compMax(*a, *b);
        break;
    case eVDBCombineOperationMinimum:
        openvdb::tools::compMin(*a, *b);
        break;
    case eVDBCombineOperationBlendOneMinusAB: {
        auto op = [one](openvdb::CombineArgs<ValueT>& args) {
            args.setResult((one - args.a()) * args.b());
        };
        a->tree().combineExtended(b->tree(), op, false);
        break;
    }
    case eVDBCombineOperationBlendAPlusOneMinusAB: {
        auto op = [one](openvdb::CombineArgs<ValueT>& args) {
            args.setResult(args.a() + (one - args.a()) * args.b());
        };
        a->tree().combineExtended(b->tree(), op, false);
        break;
    }
    case eVDBCombineOperationSdfUnion:
    case eVDBCombineOperationSdfIntersection:
    case eVDBCombineOperationSdfDifference:
        if constexpr (std::is_floating_point_v<ValueT>) {
            if (params.operation == eVDBCombineOperationSdfUnion) {
                openvdb::tools::csgUnion(*a, *b, params.prune, params.pruneDegenerateTiles);
            } else if (params.operation == eVDBCombineOperationSdfIntersection) {
                openvdb::tools::csgIntersection(*a, *b, params.prune, params.pruneDegenerateTiles);
            } else {
                openvdb::tools::csgDifference(*a, *b, params.prune, params.pruneDegenerateTiles);
            }
        }
        break;
    case eVDBCombineOperationReplace:
        openvdb::tools::compReplace(*a, *b);
        break;
    case eVDBCombineOperationActivityUnion:
        a->tree().topologyUnion(b->tree());
        break;
    case eVDBCombineOperationActivityIntersection:
        a->tree().topologyIntersection(b->tree());
        break;
    case eVDBCombineOperationActivityDifference:
        a->tree().topologyDifference(b->tree());
        break;
    }

    if (params.deactivateBackground) {
        openvdb::tools::deactivate(*result, result->background(), fromScalar<ValueT>(params.deactivateTolerance));
    }
    if constexpr (std::is_floating_point_v<ValueT>) {
        if (params.signedFloodFill && (result->getGridClass() == openvdb::GRID_LEVEL_SET)) {
            openvdb::tools::signedFloodFill(result->tree());
        }
    }
    if (params.prune) {
        openvdb::tools::prune(result->tree(), fromScalar<ValueT>(params.pruneTolerance));
    }
    result->setName(aIn.getName());

    return result;
} // combineTyped

double
voxelVolume(const openvdb::GridBase& grid)
{
    const openvdb::Vec3d size = grid.voxelSize();

    return size[0] * size[1] * size[2];
}

bool
valueTypeOf(const openvdb::GridBase& grid,
            GeoVDBValueTypeEnum* type,
            GeoVDBPrecisionEnum* precision)
{
    if (grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>()) {
        *type = eGeoVDBValueTypeFloat;
        *precision = grid.isType<openvdb::FloatGrid>() ? eGeoVDBPrecision32 : eGeoVDBPrecision64;
    } else if (grid.isType<openvdb::Int32Grid>() || grid.isType<openvdb::Int64Grid>()) {
        *type = eGeoVDBValueTypeInteger;
        *precision = grid.isType<openvdb::Int32Grid>() ? eGeoVDBPrecision32 : eGeoVDBPrecision64;
    } else if (grid.isType<openvdb::Vec3SGrid>() || grid.isType<openvdb::Vec3DGrid>()) {
        *type = eGeoVDBValueTypeVector;
        *precision = grid.isType<openvdb::Vec3SGrid>() ? eGeoVDBPrecision32 : eGeoVDBPrecision64;
    } else {
        return false;
    }

    return true;
}

/**
 * @p a combined with @p b (null when the operation does not read it), or null with a note, or null
 * with @p error set when an SDF operation is given a float grid that is not a level set.
 */
GeoVDBGridBaseConstPtr
combinePair(GeoVDBGridBaseConstPtr a,
            const std::string& aName,
            GeoVDBGridBaseConstPtr b,
            const std::string& bName,
            const std::string& groupA,
            const VDBCombineParams& params,
            VDBNotes* notes,
            std::string* error)
{
    const auto skip = [&](const std::string& why) {
        notes->skipped(groupA, aName, why + " " + aName + " was left as it is.");

        return GeoVDBGridBaseConstPtr();
    };
    GeoVDBValueTypeEnum type = eGeoVDBValueTypeFloat;
    GeoVDBPrecisionEnum precision = eGeoVDBPrecision32;
    if (!valueTypeOf(*a, &type, &precision)) {
        return skip(aName + " holds " + a->valueType() + " values, which cannot be combined.");
    }
    if (isSdfOperation(params.operation)) {
        if (type != eGeoVDBValueTypeFloat) {
            return skip(aName + " is not an SDF of float or double values.");
        }
        if (b && !b->isType<openvdb::FloatGrid>() && !b->isType<openvdb::DoubleGrid>()) {
            return skip(bName + " is not an SDF of float or double values.");
        }
        for (const auto& [grid, name] : { std::pair(a.get(), &aName), std::pair(b.get(), &bName) }) {
            if (grid && (grid->getGridClass() != openvdb::GRID_LEVEL_SET)) {
                *error = *name + " is not marked as a level set, so it cannot be combined as an SDF.";

                return GeoVDBGridBaseConstPtr();
            }
        }
    }

    if (b && (a->transform() != b->transform())) {
        bool resampleA = false;
        bool resample = true;
        switch (params.resample) {
        case eVDBCombineResampleOff:
            resample = false;
            notes->warn(aName + " and " + bName + " lie on different voxels and were combined voxel by voxel, as "
                                                  "Resample is off.");
            break;
        case eVDBCombineResampleBToMatchA:
            break;
        case eVDBCombineResampleAToMatchB:
            resampleA = true;
            break;
        case eVDBCombineResampleHigherToMatchLower:
            resampleA = voxelVolume(*a) < voxelVolume(*b);
            break;
        case eVDBCombineResampleLowerToMatchHigher:
            resampleA = voxelVolume(*a) > voxelVolume(*b);
            break;
        }
        if (resample) {
            GeoVDBResampleParams resampleParams;
            resampleParams.interpolation = params.interpolation;
            std::string why;
            const GeoVDBGridBaseConstPtr& target = resampleA ? b : a;
            GeoVDBGridBaseConstPtr moved = geoResampleVDB(resampleA ? *a : *b, target->transform(), resampleParams, &why);
            if (!moved) {
                return skip(why);
            }
            (resampleA ? a : b) = moved;
        }
    }

    if (b && (b->type() != a->type())) {
        std::string why;
        b = geoVDBConvertValues(b, type, precision, &why);
        if (!b) {
            return skip(why);
        }
    }

    GeoVDBGridBaseConstPtr out;
    const bool combined = a->apply<CombinedTypes>([&](const auto& ga) {
        using GridT = std::decay_t<decltype(ga)>;
        const typename GridT::ConstPtr gb = b ? openvdb::gridConstPtrCast<GridT>(b) : typename GridT::ConstPtr();
        out = combineTyped(ga, gb.get(), params);
    });
    if (!combined) {
        return skip(aName + " holds " + a->valueType() + " values, which cannot be combined.");
    }

    return out;
} // combinePair

} // anonymous namespace

bool
VDBCombine::apply(GeoDetailBuilder& builder,
                  const VDBCombineParams& params,
                  const GeoDetail* b,
                  VDBNotes* notes,
                  std::string* error)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    const std::vector<VDBSelected> aSelected = vdbSelect(builder.detail(), params.groupA);
    std::vector<VDBSelected> bSelected = vdbSelect(b ? *b : builder.detail(), params.groupB);
    if (!b) {
        bSelected.erase(std::remove_if(bSelected.begin(), bSelected.end(), [&](const VDBSelected& s) {
                            return std::any_of(aSelected.begin(), aSelected.end(), [&](const VDBSelected& a) {
                                return a.primitive == s.primitive;
                            });
                        }),
                        bSelected.end());
    }
    if (aSelected.empty()) {
        notes->warn("Group A matches no VDB primitive, so nothing was combined.");

        return true;
    }
    const bool readsB = needsB(params.operation);
    if (readsB && bSelected.empty()) {
        notes->warn(b ? "Group B matches no VDB primitive on the B input, so nothing was combined."
                      : "Group B matches no VDB primitive of the A input outside Group A, so nothing was combined.");

        return true;
    }

    std::vector<GeoOffset> consumed;
    std::string failure;
    const auto combineInto = [&](const VDBSelected& a, GeoVDBGridBaseConstPtr grid, const VDBSelected* with) {
        GeoVDBGridBaseConstPtr out = combinePair(grid, a.name, with ? with->grid : GeoVDBGridBaseConstPtr(),
                                                 with ? with->name : std::string(), params.groupA, params, notes, &failure);
        if (out && with) {
            consumed.push_back(with->primitive);
        }

        return out;
    };

    if (params.flattenBIntoA) {
        const VDBSelected& target = aSelected.front();
        if (aSelected.size() > 1) {
            notes->warn("Flatten B Into A combines into the first VDB Group A matches, " + target.name + "; the other " + std::to_string(aSelected.size() - 1) + " were left as they are.");
        }
        GeoVDBGridBaseConstPtr grid = target.grid;
        if (readsB) {
            for (const VDBSelected& with : bSelected) {
                if (GeoVDBGridBaseConstPtr out = combineInto(target, grid, &with)) {
                    grid = out;
                } else if (!failure.empty()) {
                    return vdbFail(error, failure);
                }
            }
        } else if (GeoVDBGridBaseConstPtr out = combineInto(target, grid, nullptr)) {
            grid = out;
        }
        if (grid != target.grid) {
            geoReplaceVDBGrid(builder, target.primitive, grid);
        }
    } else {
        for (const VDBSelected& a : aSelected) {
            const VDBSelected* with = nullptr;
            if (readsB) {
                if (params.combinePairs) {
                    const auto match = std::find_if(bSelected.begin(), bSelected.end(), [&](const VDBSelected& s) {
                        return s.name == a.name;
                    });
                    if (match == bSelected.end()) {
                        notes->skipped(params.groupA, a.name, "Group B has no VDB named " + a.name + ", so it was left as it is.");
                        continue;
                    }
                    with = &*match;
                } else {
                    with = &bSelected.front();
                }
            }
            if (GeoVDBGridBaseConstPtr out = combineInto(a, a.grid, with)) {
                geoReplaceVDBGrid(builder, a.primitive, out);
            } else if (!failure.empty()) {
                return vdbFail(error, failure);
            }
        }
    }

    if (!b && !consumed.empty()) {
        std::sort(consumed.begin(), consumed.end());
        consumed.erase(std::unique(consumed.begin(), consumed.end()), consumed.end());
        builder.deletePrimitives(std::span<const GeoOffset>(consumed), true);
    }

    return true;
} // VDBCombine::apply

VDBCombine::VDBCombine(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBCombine::~VDBCombine()
{
}

const NodeSpec*
VDBCombine::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBCombine::initializeKnobs()
{
    const VDBCombineParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _groupA = geoAddStringKnob(this, page, tr("Group A").toStdString(), kVDBCombineParamGroupA,
                               tr("The VDB primitives of the A input to combine into, by name: space-separated globs, "
                                  "^ in front of one to leave out what it matches.")
                                   .toStdString(),
                               defaults.groupA);
    _groupB = geoAddStringKnob(this, page, tr("Group B").toStdString(), kVDBCombineParamGroupB,
                               tr("The VDB primitives combined into them, by name, from the B input; when B is not "
                                  "connected, from the A input outside Group A, and those combined are removed.")
                                   .toStdString(),
                               defaults.groupB);
    _flattenBIntoA = geoAddBoolKnob(this, page, tr("Flatten B Into A").toStdString(), kVDBCombineParamFlattenBIntoA,
                                    tr("Combine every VDB of Group B in turn into the first VDB of Group A, flattening "
                                       "many grids into one.")
                                        .toStdString(),
                                    defaults.flattenBIntoA);
    _combinePairs = geoAddBoolKnob(this, page, tr("Combine Pairs").toStdString(), kVDBCombineParamCombinePairs,
                                   tr("Combine each VDB of Group A with the VDB of Group B of the same name. Off, each "
                                      "is combined with the first VDB of Group B.")
                                       .toStdString(),
                                   defaults.combinePairs);
    {
        struct Op {
            const char* id;
            QString label;
            QString toolTip;
        };
        const Op ops[] = {
            { "copyA", tr("Copy A"), tr("A, ignoring B.") },
            { "copyB", tr("Copy B"), tr("B, ignoring A.") },
            { "invertA", tr("Invert A"), tr("0 - A.") },
            { "add", tr("Add"), tr("A + B. Fog volumes can go above 1 where they overlap.") },
            { "subtract", tr("Subtract"), tr("A - B.") },
            { "multiply", tr("Multiply"), tr("A * B.") },
            { "divide", tr("Divide"), tr("A / B.") },
            { "maximum", tr("Maximum"), tr("The larger of A and B.") },
            { "minimum", tr("Minimum"), tr("The smaller of A and B.") },
            { "oneMinusATimesB", tr("(1 - A) * B"), tr("B cut out softly where A is dense, for fog volumes.") },
            { "aPlusOneMinusATimesB", tr("A + (1 - A) * B"),
              tr("A merged softly over B, for fog volumes: a union that stays within 0 to 1.") },
            { "sdfUnion", tr("SDF Union"), tr("The union of the signed distance fields A and B.") },
            { "sdfIntersection", tr("SDF Intersection"), tr("The intersection of the signed distance fields A and B.") },
            { "sdfDifference", tr("SDF Difference"), tr("The signed distance field A with B removed from it.") },
            { "replace", tr("Replace A With Active B"), tr("A, with the active voxels of B copied over it.") },
            { "activityUnion", tr("Activity Union"), tr("A, active where A or B is active.") },
            { "activityIntersection", tr("Activity Intersection"),
              tr("A, active only where both A and B are active. Prune afterwards to free the voxels it turns off.") },
            { "activityDifference", tr("Activity Difference"),
              tr("A, active only where A is active and B is not. Prune afterwards to free the voxels it turns off.") },
        };
        std::vector<ChoiceOption> options;
        for (const Op& op : ops) {
            options.push_back(ChoiceOption(op.id, op.label.toStdString(), op.toolTip.toStdString()));
        }
        _operation = geoAddChoiceKnob(this, page, tr("Operation").toStdString(), kVDBCombineParamOperation,
                                      tr("How each voxel active in either grid is combined.").toStdString(), options,
                                      int(defaults.operation));
    }
    const auto addMultiplier = [&](const QString& label, const char* name, const QString& toolTip, double value) {
        KnobDoublePtr knob = geoAddDoubleKnob(this, page, label.toStdString(), name, toolTip.toStdString(), value,
                                              std::numeric_limits<double>::lowest(), 2.);
        knob->setDisplayMinimum(-2.);

        return knob;
    };
    _aMultiplier = addMultiplier(tr("A Multiplier"), kVDBCombineParamAMultiplier,
                                 tr("Scales the values of A, and its background, before the operation."),
                                 defaults.aMultiplier);
    _bMultiplier = addMultiplier(tr("B Multiplier"), kVDBCombineParamBMultiplier,
                                 tr("Scales the values of B, and its background, before the operation."),
                                 defaults.bMultiplier);
    {
        std::vector<ChoiceOption> modes;
        modes.push_back(ChoiceOption("off", tr("Off").toStdString(),
                                     tr("Combine voxel by voxel whatever the grids' transforms.").toStdString()));
        modes.push_back(ChoiceOption("bToMatchA", tr("B To Match A").toStdString(),
                                     tr("Resample B onto A's voxels.").toStdString()));
        modes.push_back(ChoiceOption("aToMatchB", tr("A To Match B").toStdString(),
                                     tr("Resample A onto B's voxels.").toStdString()));
        modes.push_back(ChoiceOption("higherToMatchLower", tr("Higher Res To Match Lower Res").toStdString(),
                                     tr("Resample the grid with the smaller voxels onto the other's.").toStdString()));
        modes.push_back(ChoiceOption("lowerToMatchHigher", tr("Lower Res To Match Higher Res").toStdString(),
                                     tr("Resample the grid with the larger voxels onto the other's.").toStdString()));
        _resample = geoAddChoiceKnob(this, page, tr("Resample").toStdString(), kVDBCombineParamResample,
                                     tr("Which grid is resampled when A and B lie on different voxels. SDFs are "
                                        "rebuilt with the same band width in voxels; other grids are sampled.")
                                         .toStdString(),
                                     modes, int(defaults.resample));
    }
    {
        std::vector<ChoiceOption> filters;
        filters.push_back(ChoiceOption("point", tr("Point").toStdString(),
                                       tr("The closest voxel's value: fastest, blocky.").toStdString()));
        filters.push_back(ChoiceOption("linear", tr("Linear").toStdString(),
                                       tr("Trilinear between the eight closest voxels.").toStdString()));
        filters.push_back(ChoiceOption("quadratic", tr("Quadratic").toStdString(),
                                       tr("Triquadratic over the 27 closest voxels: smoother, slower.").toStdString()));
        _interpolation = geoAddChoiceKnob(this, page, tr("Interpolation").toStdString(), kVDBCombineParamInterpolation,
                                          tr("How a resampled grid that is not an SDF is sampled. Integer grids "
                                             "always take the closest voxel's value.")
                                              .toStdString(),
                                          filters, int(defaults.interpolation));
    }
    _pruneDegenerateTiles = geoAddBoolKnob(this, page, tr("Prune Degenerate Tiles").toStdString(),
                                           kVDBCombineParamPruneDegenerateTiles,
                                           tr("SDF operations leave ghost bands of tiles where the two surfaces "
                                              "coincide exactly; turn them inactive. Needs Prune.")
                                               .toStdString(),
                                           defaults.pruneDegenerateTiles);
    _deactivateBackground = geoAddBoolKnob(this, page, tr("Deactivate Background").toStdString(),
                                           kVDBCombineParamDeactivateBackground,
                                           tr("Make active voxels of the result whose values equal its background, "
                                              "within Deactivate Tolerance, inactive.")
                                               .toStdString(),
                                           defaults.deactivateBackground);
    _deactivateTolerance = geoAddDoubleKnob(this, page, tr("Deactivate Tolerance").toStdString(),
                                            kVDBCombineParamDeactivateTolerance,
                                            tr("How close to the background a value counts as equal to it.").toStdString(),
                                            defaults.deactivateTolerance, 0., 1.);
    _prune = geoAddBoolKnob(this, page, tr("Prune").toStdString(), kVDBCombineParamPrune,
                            tr("Collapse regions of the result whose values agree within Prune Tolerance into tiles. "
                               "For the SDF operations, the inactive regions of the result are also reset to the "
                               "background, outside or inside.")
                                .toStdString(),
                            defaults.prune);
    _pruneTolerance = geoAddDoubleKnob(this, page, tr("Prune Tolerance").toStdString(), kVDBCombineParamPruneTolerance,
                                       tr("How far apart values in a region may be and still collapse into a tile.")
                                           .toStdString(),
                                       defaults.pruneTolerance, 0., 1.);
    _signedFloodFill = geoAddBoolKnob(this, page, tr("Signed Flood Fill").toStdString(), kVDBCombineParamSignedFloodFill,
                                      tr("Give the inactive values of an SDF result the sign of the side of the "
                                         "surface they are on.")
                                          .toStdString(),
                                      defaults.signedFloodFill);

    updateVisibility();
} // VDBCombine::initializeKnobs

void
VDBCombine::updateVisibility()
{
    const KnobBoolPtr flatten = _flattenBIntoA.lock();
    geoSetKnobVisible(_combinePairs, !(flatten && flatten->getValue()));
    const KnobChoicePtr operation = _operation.lock();
    const int op = operation ? operation->getValue() : int(eVDBCombineOperationSdfUnion);
    const KnobBoolPtr prune = _prune.lock();
    const bool pruning = prune && prune->getValue();
    geoSetKnobVisible(_pruneDegenerateTiles, pruning && isSdfOperation(VDBCombineOperationEnum(op)));
    const KnobChoicePtr resample = _resample.lock();
    geoSetKnobVisible(_interpolation, !resample || (resample->getValue() != eVDBCombineResampleOff));
    const KnobBoolPtr deactivate = _deactivateBackground.lock();
    geoSetKnobVisible(_deactivateTolerance, deactivate && deactivate->getValue());
    geoSetKnobVisible(_pruneTolerance, pruning);
}

void
VDBCombine::onKnobsLoaded()
{
    updateVisibility();
}

bool
VDBCombine::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobI* drivers[] = { _flattenBIntoA.lock().get(), _operation.lock().get(), _resample.lock().get(),
                               _deactivateBackground.lock().get(), _prune.lock().get() };
    if (k && (std::find(std::begin(drivers), std::end(drivers), k) != std::end(drivers))) {
        updateVisibility();

        return true;
    }

    return false;
}

VDBCombineParams
VDBCombine::readParams(double time,
                       ViewSpec view) const
{
    VDBCombineParams p;
    p.groupA = geoKnobValueAt<std::string>(_groupA, p.groupA, time, view);
    p.groupB = geoKnobValueAt<std::string>(_groupB, p.groupB, time, view);
    p.flattenBIntoA = geoKnobValueAt<bool>(_flattenBIntoA, p.flattenBIntoA, time, view);
    p.combinePairs = geoKnobValueAt<bool>(_combinePairs, p.combinePairs, time, view);
    const int operation = geoKnobValueAt<int>(_operation, int(p.operation), time, view);
    if ((operation >= eVDBCombineOperationCopyA) && (operation <= eVDBCombineOperationActivityDifference)) {
        p.operation = VDBCombineOperationEnum(operation);
    }
    p.aMultiplier = geoKnobValueAt<double>(_aMultiplier, p.aMultiplier, time, view);
    p.bMultiplier = geoKnobValueAt<double>(_bMultiplier, p.bMultiplier, time, view);
    const int resample = geoKnobValueAt<int>(_resample, int(p.resample), time, view);
    if ((resample >= eVDBCombineResampleOff) && (resample <= eVDBCombineResampleLowerToMatchHigher)) {
        p.resample = VDBCombineResampleEnum(resample);
    }
    const int interpolation = geoKnobValueAt<int>(_interpolation, int(p.interpolation), time, view);
    if ((interpolation >= eGeoVDBInterpolationPoint) && (interpolation <= eGeoVDBInterpolationQuadratic)) {
        p.interpolation = GeoVDBInterpolationEnum(interpolation);
    }
    p.pruneDegenerateTiles = geoKnobValueAt<bool>(_pruneDegenerateTiles, p.pruneDegenerateTiles, time, view);
    p.deactivateBackground = geoKnobValueAt<bool>(_deactivateBackground, p.deactivateBackground, time, view);
    p.deactivateTolerance = geoKnobValueAt<double>(_deactivateTolerance, p.deactivateTolerance, time, view);
    p.prune = geoKnobValueAt<bool>(_prune, p.prune, time, view);
    p.pruneTolerance = geoKnobValueAt<double>(_pruneTolerance, p.pruneTolerance, time, view);
    p.signedFloodFill = geoKnobValueAt<bool>(_signedFloodFill, p.signedFloodFill, time, view);

    return p;
} // VDBCombine::readParams

StatusEnum
VDBCombine::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const VDBCombineParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr b = args.getInputDetail(1);
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return apply(detail, params, b.get(), &notes, error) ? eStatusOK : eStatusFailed;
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
