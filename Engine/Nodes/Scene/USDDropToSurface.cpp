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

#include "USDDropToSurface.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/PointInstanceEdit.h"
#include "Engine/Nodes/Scene/SceneDrop.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/quatd.h>

NATRON_NAMESPACE_ENTER

namespace {
namespace PIE = PointInstanceEdit;

const char* const kOpPrefix = "xformOp:transform:";
const char* const kEverything = "//*";

// The op name the node authors on prim: base, or base_2, base_3, ... if prim has an attribute of
// that name already.
std::string
getFreeOpName(const PXR_NS::UsdPrim& prim,
              const std::string& base)
{
    if (!prim || !prim.HasAttribute(PXR_NS::TfToken(base))) {
        return base;
    }
    for (int i = 2;; ++i) {
        const std::string candidate = base + "_" + std::to_string(i);
        if (!prim.HasAttribute(PXR_NS::TfToken(candidate))) {
            return candidate;
        }
    }
}

bool
isEverything(const std::string& expression)
{
    const std::size_t first = expression.find_first_not_of(" \t\r\n");
    const std::size_t last = expression.find_last_not_of(" \t\r\n");

    return (first != std::string::npos) && (expression.substr(first, last - first + 1) == kEverything);
}

// Everything the solve reads of the knobs.
struct DropChoices {
    SceneDrop::Options drop;
    USDDropToSurface::CollisionPurposeEnum purpose = USDDropToSurface::eCollisionPurposeDefault;
    USDDropToSurface::MissActionEnum missAction = USDDropToSurface::eMissActionLeaveInPlace;
};

// One value per solved time, in time codes of the Scene input; a single one is authored as the default.
template <typename T>
using TimedValues = std::vector<std::pair<double, T>>;

// Keeps one value when every time has the same.
template <typename T>
void
collapse(TimedValues<T>* values)
{
    for (std::size_t i = 1; i < values->size(); ++i) {
        if (!((*values)[i].second == values->front().second)) {
            return;
        }
    }
    if (values->size() > 1) {
        values->resize(1);
    }
}

struct PrimEdit {
    PXR_NS::SdfPath path;
    PXR_NS::TfToken opName;
    // Empty when no transform is authored.
    TimedValues<PXR_NS::GfMatrix4d> matrices;
    // Empty when no visibility is authored.
    TimedValues<PXR_NS::TfToken> visibility;
    bool deactivate = false;
};

// What a solve authors. It holds nothing of the stages it was read from.
struct Solve {
    std::vector<PrimEdit> prims;
    std::vector<PIE::InstancerEdit> instancers;
    std::vector<std::string> warnings;
    // What SceneEvaluationContext::reach takes, for the Scene and the Collision Scene inputs.
    std::vector<std::string> loadReach;
    std::vector<std::string> collisionLoadReach;
    U64 digest = 0;

    bool authorsNothing() const
    {
        return prims.empty() && instancers.empty();
    }
};

typedef std::shared_ptr<const Solve> SolvePtr;

PXR_NS::TfTokenVector
purposesOf(USDDropToSurface::CollisionPurposeEnum purpose,
           bool fallback)
{
    // Default, then the render or proxy stand-in when a target has nothing at the first.
    const PXR_NS::TfToken& preferred = (purpose == USDDropToSurface::eCollisionPurposeProxy) ? PXR_NS::UsdGeomTokens->proxy : PXR_NS::UsdGeomTokens->render;
    const PXR_NS::TfToken& other = (purpose == USDDropToSurface::eCollisionPurposeProxy) ? PXR_NS::UsdGeomTokens->render : PXR_NS::UsdGeomTokens->proxy;

    return fallback ? PXR_NS::TfTokenVector { PXR_NS::UsdGeomTokens->default_, other } : PXR_NS::TfTokenVector { PXR_NS::UsdGeomTokens->default_, preferred };
}

SceneCollisionPurposeEnum
casterPurposeOf(USDDropToSurface::CollisionPurposeEnum purpose)
{
    switch (purpose) {
    case USDDropToSurface::eCollisionPurposeRender:
        return eSceneCollisionPurposeRender;
    case USDDropToSurface::eCollisionPurposeProxy:
        return eSceneCollisionPurposeProxy;
    case USDDropToSurface::eCollisionPurposeDefault:
        break;
    }

    return eSceneCollisionPurposeDefault;
}

PXR_NS::GfVec3d
upAxisOf(USDDropToSurface::UpAxisEnum axis)
{
    switch (axis) {
    case USDDropToSurface::eUpAxisPositiveX:
        return PXR_NS::GfVec3d(1., 0., 0.);
    case USDDropToSurface::eUpAxisPositiveY:
        break;
    case USDDropToSurface::eUpAxisPositiveZ:
        return PXR_NS::GfVec3d(0., 0., 1.);
    case USDDropToSurface::eUpAxisNegativeX:
        return PXR_NS::GfVec3d(-1., 0., 0.);
    case USDDropToSurface::eUpAxisNegativeY:
        return PXR_NS::GfVec3d(0., -1., 0.);
    case USDDropToSurface::eUpAxisNegativeZ:
        return PXR_NS::GfVec3d(0., 0., -1.);
    }

    return PXR_NS::GfVec3d(0., 1., 0.);
}

// Finds what may change a drop over the project's frame range, in the subtrees asked about, the
// prototypes of the native instances there and of the point instancers: the shape of a mesh, a
// point instancer's placement of its instances and, for what drops, the shape of any other gprim;
// and the transforms and visibility of those and of every prim above them in the subtree. What
// holds none of them, such as a camera, a light or a rig of them, neither drops nor is landed on,
// whatever it animates.
class VariationScan {
public:
    enum RoleEnum {
        // Only meshes are ground.
        eRoleGround = 0,
        // Any gprim's bounds measure what drops.
        eRoleTarget
    };

    explicit VariationScan(const std::function<bool()>& aborted)
        : _aborted(aborted)
    {
    }

    bool wasAborted() const
    {
        return _wasAborted;
    }

    bool ancestorsMightMove(const PXR_NS::UsdPrim& prim) const
    {
        for (PXR_NS::UsdPrim parent = prim.GetParent(); parent && !parent.IsPseudoRoot(); parent = parent.GetParent()) {
            if (movesOrHides(parent)) {
                return true;
            }
        }

        return false;
    }

    /**
     * @brief Whether root's subtree may vary in role. What drops is placed by root's own
     * transform even when it holds no geometry (an empty locator, or a payload not loaded), so
     * a target root's transform and visibility always count.
     **/
    bool subtreeMightVary(const PXR_NS::UsdPrim& root,
                          RoleEnum role)
    {
        if (!root || _wasAborted) {
            return false;
        }
        if ((role == eRoleTarget) && movesOrHides(root)) {
            return true;
        }

        return scan(root, role).varies;
    }

private:
    struct Facts {
        bool varies = false;
        bool holdsGeometry = false;
    };

    static bool movesOrHides(const PXR_NS::UsdPrim& prim)
    {
        const PXR_NS::UsdGeomXformable xformable(prim);
        if (xformable && xformable.TransformMightBeTimeVarying()) {
            return true;
        }
        const PXR_NS::UsdGeomImageable imageable(prim);

        return imageable && imageable.GetVisibilityAttr().ValueMightBeTimeVarying();
    }

    static bool anyMightVary(const PXR_NS::UsdPrim& prim,
                             const PXR_NS::TfTokenVector& names)
    {
        for (const PXR_NS::TfToken& name : names) {
            const PXR_NS::UsdAttribute attribute = prim.GetAttribute(name);
            if (attribute && attribute.ValueMightBeTimeVarying()) {
                return true;
            }
        }

        return false;
    }

    static bool isGeometry(const PXR_NS::UsdPrim& prim,
                           RoleEnum role)
    {
        return prim.IsA<PXR_NS::UsdGeomPointInstancer>() || ((role == eRoleGround) ? prim.IsA<PXR_NS::UsdGeomMesh>() : prim.IsA<PXR_NS::UsdGeomGprim>());
    }

    // Whether geometry's own shape may vary, the prototypes of an instancer's included.
    bool shapeMightVary(const PXR_NS::UsdPrim& geometry,
                        const PXR_NS::UsdPrim& root,
                        RoleEnum role)
    {
        if (geometry.IsA<PXR_NS::UsdGeomPointInstancer>()) {
            static const PXR_NS::TfTokenVector placement { PXR_NS::UsdGeomTokens->positions, PXR_NS::UsdGeomTokens->orientations,
                                                           PXR_NS::UsdGeomTokens->orientationsf, PXR_NS::UsdGeomTokens->scales,
                                                           PXR_NS::UsdGeomTokens->protoIndices, PXR_NS::UsdGeomTokens->ids,
                                                           PXR_NS::UsdGeomTokens->invisibleIds, PXR_NS::UsdGeomTokens->velocities,
                                                           PXR_NS::UsdGeomTokens->accelerations, PXR_NS::UsdGeomTokens->angularVelocities,
                                                           PXR_NS::UsdGeomTokens->extent };
            if (anyMightVary(geometry, placement)) {
                return true;
            }
            // Prototypes under root are scanned with the rest of it.
            PXR_NS::SdfPathVector prototypes;
            PXR_NS::UsdGeomPointInstancer(geometry).GetPrototypesRel().GetForwardedTargets(&prototypes);
            for (const PXR_NS::SdfPath& path : prototypes) {
                if (path.HasPrefix(root.GetPath())) {
                    continue;
                }
                const PXR_NS::UsdPrim prototype = geometry.GetStage()->GetPrimAtPath(path);
                if (prototype && cachedScan(prototype, role).varies) {
                    return true;
                }
            }

            return false;
        }
        if (geometry.IsA<PXR_NS::UsdGeomMesh>()) {
            // A hit takes its normal from authored normals, so they turn what Align To Normal aligns.
            static const PXR_NS::TfTokenVector shape { PXR_NS::UsdGeomTokens->points, PXR_NS::UsdGeomTokens->faceVertexCounts, PXR_NS::UsdGeomTokens->faceVertexIndices,
                                                       PXR_NS::UsdGeomTokens->orientation, PXR_NS::UsdGeomTokens->extent, PXR_NS::UsdGeomTokens->normals,
                                                       PXR_NS::TfToken("primvars:normals"), PXR_NS::TfToken("primvars:normals:indices") };

            return anyMightVary(geometry, shape);
        }
        static const std::string primvars("primvars:");
        for (const PXR_NS::UsdAttribute& attribute : geometry.GetAttributes()) {
            if (attribute.GetName().GetString().compare(0, primvars.size(), primvars) == 0) {
                continue;
            }
            if (attribute.ValueMightBeTimeVarying()) {
                return true;
            }
        }

        return false;
    }

    // scan() of a prototype, once per prototype and role however many prims use it.
    Facts cachedScan(const PXR_NS::UsdPrim& prototype,
                     RoleEnum role)
    {
        std::unordered_map<PXR_NS::SdfPath, Facts, PXR_NS::SdfPath::Hash>& cache = _prototypes[role];
        const auto found = cache.find(prototype.GetPath());
        if (found != cache.end()) {
            return found->second;
        }
        // Held while it is scanned, so that a prototype reached from its own subtree ends there.
        cache.emplace(prototype.GetPath(), Facts());
        const Facts facts = scan(prototype, role);
        if (!_wasAborted) {
            cache[prototype.GetPath()] = facts;
        }

        return facts;
    }

    /**
     * @brief Whether root's subtree may vary and whether it holds geometry. Visited before and
     * after its children, a prim's transform and visibility are checked once its subtree is known
     * to hold geometry, which keeps the scan's memory to the depth of the tree.
     **/
    Facts scan(const PXR_NS::UsdPrim& root,
               RoleEnum role)
    {
        Facts facts;
        // Per open prim, whether its subtree so far holds geometry.
        std::vector<char> holds;
        const PXR_NS::UsdPrimRange range = PXR_NS::UsdPrimRange::PreAndPostVisit(root);
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            if (((++_visited % 256) == 0) && _aborted && _aborted()) {
                _wasAborted = true;

                return Facts();
            }
            const PXR_NS::UsdPrim& prim = *it;
            if (!it.IsPostVisit()) {
                bool own = false;
                if (isGeometry(prim, role)) {
                    if (shapeMightVary(prim, root, role)) {
                        facts.varies = true;

                        return facts;
                    }
                    own = true;
                } else if (prim.IsInstance()) {
                    const PXR_NS::UsdPrim prototype = prim.GetPrototype();
                    if (prototype) {
                        const Facts inner = cachedScan(prototype, role);
                        if (_wasAborted) {
                            return Facts();
                        }
                        if (inner.varies) {
                            facts.varies = true;

                            return facts;
                        }
                        own = inner.holdsGeometry;
                    }
                }
                if (_wasAborted) {
                    return Facts();
                }
                holds.push_back(own ? 1 : 0);
                continue;
            }
            const bool held = !holds.empty() && holds.back();
            if (!holds.empty()) {
                holds.pop_back();
            }
            if (!held) {
                continue;
            }
            facts.holdsGeometry = true;
            if (movesOrHides(prim)) {
                facts.varies = true;

                return facts;
            }
            if (!holds.empty()) {
                holds.back() = 1;
            }
        }

        return facts;
    }

    std::function<bool()> _aborted;
    std::unordered_map<PXR_NS::SdfPath, Facts, PXR_NS::SdfPath::Hash> _prototypes[2];
    std::size_t _visited = 0;
    bool _wasAborted = false;
};

// The paths of which no ancestor is in paths too, in order.
std::vector<PXR_NS::SdfPath>
topmostOf(std::vector<PXR_NS::SdfPath> paths)
{
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    std::vector<PXR_NS::SdfPath> topmost;
    for (const PXR_NS::SdfPath& path : paths) {
        if (topmost.empty() || !path.HasPrefix(topmost.back())) {
            topmost.push_back(path);
        }
    }

    return topmost;
}

bool
hasAncestorIn(const PXR_NS::SdfPath& path,
              const std::set<PXR_NS::SdfPath>& paths)
{
    for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
        if (paths.count(parent)) {
            return true;
        }
    }

    return false;
}

// The rotation of an instance whose transform became local, keeping its scales along its axes.
PXR_NS::GfQuatd
orientationOf(const PXR_NS::GfMatrix4d& local,
              const PIE::InstanceArrays& arrays,
              std::size_t index)
{
    PXR_NS::GfVec3d scale(1.);
    if (const PIE::InstanceArray* scales = arrays.find(PXR_NS::UsdGeomTokens->scales)) {
        const std::vector<double> components = PIE::getComponents(*scales, index);
        if (components.size() == 3) {
            scale = PXR_NS::GfVec3d(components[0], components[1], components[2]);
        }
    }
    PXR_NS::GfMatrix4d unscale(1.);
    unscale.SetScale(PXR_NS::GfVec3d(scale[0] != 0. ? 1. / scale[0] : 1., scale[1] != 0. ? 1. / scale[1] : 1., scale[2] != 0. ? 1. / scale[2] : 1.));
    PXR_NS::GfMatrix4d rotation = unscale * local;
    rotation.SetTranslateOnly(PXR_NS::GfVec3d(0.));
    rotation.Orthonormalize(false);
    PXR_NS::GfQuatd turned = rotation.ExtractRotationQuat();

    // The same turn as the input's sign keeps interpolation between samples the short way.
    const PIE::InstanceArray* before = arrays.find(PXR_NS::UsdGeomTokens->orientations);
    if (!before) {
        before = arrays.find(PXR_NS::UsdGeomTokens->orientationsf);
    }
    if (before) {
        const std::vector<double> q = PIE::getComponents(*before, index);
        if (q.size() == 4) {
            const double dot = turned.GetImaginary()[0] * q[0] + turned.GetImaginary()[1] * q[1] + turned.GetImaginary()[2] * q[2] + turned.GetReal() * q[3];
            if (dot < 0.) {
                turned = PXR_NS::GfQuatd(-turned.GetReal(), -turned.GetImaginary());
            }
        }
    }

    return turned;
}

U64
digestOf(const Solve& solve)
{
    ContentHasher hasher;
    hasher.appendU64(solve.prims.size());
    for (const PrimEdit& edit : solve.prims) {
        hasher.appendString(edit.path.GetString());
        hasher.appendString(edit.opName.GetString());
        hasher.appendBool(edit.deactivate);
        hasher.appendU64(edit.matrices.size());
        for (const std::pair<double, PXR_NS::GfMatrix4d>& sample : edit.matrices) {
            hasher.appendDouble(sample.first);
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    hasher.appendDouble(sample.second[r][c]);
                }
            }
        }
        hasher.appendU64(edit.visibility.size());
        for (const std::pair<double, PXR_NS::TfToken>& sample : edit.visibility) {
            hasher.appendDouble(sample.first);
            hasher.appendString(sample.second.GetString());
        }
    }
    hasher.appendU64(solve.instancers.size());
    for (const PIE::InstancerEdit& edit : solve.instancers) {
        hasher.appendU64(PIE::computeDigest(edit));
    }

    return hasher.finalize();
}

template <typename T>
void
writeTimed(const PXR_NS::SdfLayerHandle& layer,
           const PXR_NS::SdfAttributeSpecHandle& spec,
           const TimedValues<T>& values)
{
    if (values.size() == 1) {
        spec->SetDefaultValue(PXR_NS::VtValue(values.front().second));

        return;
    }
    for (const std::pair<double, T>& sample : values) {
        layer->SetTimeSample(spec->GetPath(), sample.first, PXR_NS::VtValue(sample.second));
    }
}

PXR_NS::SdfAttributeSpecHandle
attributeSpecOf(const PXR_NS::SdfLayerHandle& layer,
                const PXR_NS::SdfPrimSpecHandle& prim,
                const PXR_NS::TfToken& name,
                const PXR_NS::SdfValueTypeName& typeName,
                PXR_NS::SdfVariability variability)
{
    PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(prim->GetPath().AppendProperty(name));
    if (!spec) {
        spec = PXR_NS::SdfAttributeSpec::New(prim, name.GetString(), typeName, variability, false);
    }

    return spec;
}

bool
authorSolve(const SceneLayerEdit& edit,
            const Solve& solve,
            std::string* errorMessage)
{
    if (!edit.layer) {
        *errorMessage = EffectInstance::tr("USD could not open the node's layer.").toStdString();

        return false;
    }
    SceneNodeAuthoring::authorLayerMetadata(edit);
    const PXR_NS::SdfLayerHandle layer = edit.layer;
    // One notice for the whole solve: thousands of dropped prims would otherwise send several each.
    PXR_NS::SdfChangeBlock changes;
    for (const PrimEdit& primEdit : solve.prims) {
        const QString path = QString::fromStdString(primEdit.path.GetString());
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(layer, primEdit.path);
        if (!prim) {
            *errorMessage = EffectInstance::tr("USD could not author over %1.").arg(path).toStdString();

            return false;
        }
        if (primEdit.deactivate) {
            prim->SetActive(false);
            continue;
        }
        if (!primEdit.matrices.empty()) {
            const PXR_NS::SdfAttributeSpecHandle op = attributeSpecOf(layer, prim, primEdit.opName, PXR_NS::SdfValueTypeNames->Matrix4d, PXR_NS::SdfVariabilityVarying);
            if (!op) {
                *errorMessage = EffectInstance::tr("USD could not author the transform of %1.").arg(path).toStdString();

                return false;
            }
            writeTimed(layer, op, primEdit.matrices);
            const PXR_NS::SdfAttributeSpecHandle order = attributeSpecOf(layer, prim, PXR_NS::UsdGeomTokens->xformOpOrder, PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform);
            if (!order) {
                *errorMessage = EffectInstance::tr("USD could not author the op order of %1.").arg(path).toStdString();

                return false;
            }
            order->SetDefaultValue(PXR_NS::VtValue(PXR_NS::VtTokenArray { PXR_NS::UsdGeomXformOpTypes->resetXformStack, primEdit.opName }));
        }
        if (!primEdit.visibility.empty()) {
            const PXR_NS::SdfAttributeSpecHandle visibility = attributeSpecOf(layer, prim, PXR_NS::UsdGeomTokens->visibility, PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityVarying);
            if (!visibility) {
                *errorMessage = EffectInstance::tr("USD could not author the visibility of %1.").arg(path).toStdString();

                return false;
            }
            writeTimed(layer, visibility, primEdit.visibility);
        }
    }
    for (const PIE::InstancerEdit& instancerEdit : solve.instancers) {
        if (!PIE::author(edit.layer, instancerEdit, errorMessage)) {
            return false;
        }
    }

    return true;
} // authorSolve

template <typename E>
E
choiceOf(const KnobChoicePtr& knob,
         E fallback,
         int last)
{
    if (!knob) {
        return fallback;
    }
    const int value = knob->getValue();

    return ((value >= 0) && (value <= last)) ? (E)value : fallback;
}
} // anonymous namespace

struct USDDropToSurface::SolveCache {
    mutable std::mutex mutex;
    U64 key = 0;
    SolvePtr solve;
    U64 solveCount = 0;
    std::size_t solvedFrames = 0;
};

USDDropToSurface::USDDropToSurface(NodePtr node)
    : NativeEffectBase(node)
    , _solveCache(new SolveCache)
{
}

USDDropToSurface::~USDDropToSurface()
{
}

U64
USDDropToSurface::getSolveCount() const
{
    std::lock_guard<std::mutex> lock(_solveCache->mutex);

    return _solveCache->solveCount;
}

std::size_t
USDDropToSurface::getSolvedFrameCount() const
{
    std::lock_guard<std::mutex> lock(_solveCache->mutex);

    return _solveCache->solvedFrames;
}

std::string
USDDropToSurface::getBaseOpName() const
{
    return kOpPrefix + getScriptName_mt_safe();
}

const NodeSpec*
USDDropToSurface::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDDropToSurface::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    // The op name is the node's name: the layer must be authored again under the new one.
    invalidateSceneLayer();
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
}

void
USDDropToSurface::appendNodeContentHash(ContentHasher& h) const
{
    h.appendString(getBaseOpName());
}

void
USDDropToSurface::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto addChoice = [this, &page](const QString& label,
                                         const char* name,
                                         const std::vector<ChoiceOption>& options,
                                         int defaultValue,
                                         const QString& toolTip) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto option = [](const char* id,
                           const QString& label,
                           const QString& toolTip) {
        return ChoiceOption(id, label.toStdString(), toolTip.toStdString());
    };
    const auto addBool = [this, &page](const QString& label,
                                       const char* name,
                                       bool defaultValue,
                                       const QString& toolTip) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addDouble = [this, &page](const QString& label,
                                         const char* name,
                                         double defaultValue,
                                         double minimum,
                                         double maximum,
                                         double displayMaximum,
                                         const QString& toolTip) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(minimum);
        knob->setMaximum(maximum);
        knob->setDisplayMinimum(std::max(minimum, 0.));
        knob->setDisplayMaximum(displayMaximum);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _primPattern.create(this, page, kUSDDropToSurfaceParamPrimPattern, tr("Prim Pattern"),
                        tr("The prims to drop. A point instancer drops all its instances; the path of a point instancer followed "
                           "by indices in angle brackets drops some of them: /World/inst<3> is one instance, /World/inst<0 2-5> "
                           "several, and /World/inst<*> every one. Of a prim and the prims under it that both match, only the "
                           "prim drops, and those under it move with it."));

    _collisionPattern.create(this, page, kUSDDropToSurfaceParamCollisionPattern, tr("Collision Pattern"),
                             tr("The prims of the Collision Scene, or of the Scene input when the Collision Scene is not connected, "
                                "whose meshes count as ground. The default, //*, is every prim. Blank leaves nothing to land on. What "
                                "drops is never ground."));
    if (const KnobStringPtr collision = _collisionPattern.getKnob()) {
        collision->setDefaultValue(kEverything);
    }

    _collisionPurpose = addChoice(tr("Collision Purpose"), kUSDDropToSurfaceParamCollisionPurpose,
                                  { option("default", tr("Default"), tr("Default and render geometry.")),
                                    option("render", tr("Render"), tr("Render geometry, and proxy geometry where there is no render "
                                                                      "geometry.")),
                                    option("proxy", tr("Proxy"), tr("Proxy geometry, and render geometry where there is no proxy "
                                                                    "geometry.")) },
                                  (int)eCollisionPurposeDefault,
                                  tr("Which geometry is ground, and gives the bounds of what drops. Default-purpose geometry is always "
                                     "used; guides never are."));

    _direction = addChoice(tr("Direction"), kUSDDropToSurfaceParamDirection,
                           { option("negativeYWorld", tr("-Y World"), tr("Down the world Y axis.")),
                             option("negativeZWorld", tr("-Z World"), tr("Down the world Z axis.")),
                             option("negativeXWorld", tr("-X World"), tr("Down the world X axis.")),
                             option("downLocalAxis", tr("Down Local Axis"), tr("Opposite each prim's or instance's own Up Axis.")),
                             option("custom", tr("Custom"), tr("Along Custom Direction.")) },
                           (int)SceneDrop::eDirectionNegativeYWorld,
                           tr("The direction prims and instances move in to reach the surface."));

    KnobDoublePtr customDirection = createKnob<KnobDouble>(tr("Custom Direction"), 3);
    customDirection->setName(kUSDDropToSurfaceParamCustomDirection);
    customDirection->setHintToolTip(tr("With Direction set to Custom: the world direction to move in. Its length does not matter."));
    customDirection->setDefaultValue(0., 0);
    customDirection->setDefaultValue(-1., 1);
    customDirection->setDefaultValue(0., 2);
    customDirection->setAnimationEnabled(false);
    page->addKnob(customDirection);
    _customDirection = customDirection;

    _contact = addChoice(tr("Contact"), kUSDDropToSurfaceParamContact,
                         { option("boundsBottom", tr("Bounds Bottom"), tr("The first point of the bounding box to reach the surface "
                                                                          "touches it. Without bounds the pivot does.")),
                           option("pivot", tr("Pivot"), tr("The origin of the prim's or instance's own space lands on the surface.")) },
                         (int)SceneDrop::eContactBoundsBottom,
                         tr("What touches the surface."));

    _alignToNormal = addBool(tr("Align To Normal"), kUSDDropToSurfaceParamAlignToNormal, false,
                             tr("Turns what drops so that its Up Axis follows the surface normal where it lands, by Align Amount."));

    _upAxis = addChoice(tr("Up Axis"), kUSDDropToSurfaceParamUpAxis,
                        { option("positiveX", tr("+X"), tr("+X is up.")),
                          option("positiveY", tr("+Y"), tr("+Y is up.")),
                          option("positiveZ", tr("+Z"), tr("+Z is up.")),
                          option("negativeX", tr("-X"), tr("-X is up.")),
                          option("negativeY", tr("-Y"), tr("-Y is up.")),
                          option("negativeZ", tr("-Z"), tr("-Z is up.")) },
                        (int)eUpAxisPositiveY,
                        tr("The axis of each prim's or instance's own space that Align To Normal turns onto the surface normal, and "
                           "that Down Local Axis moves against."));

    _alignAmount = addDouble(tr("Align Amount"), kUSDDropToSurfaceParamAlignAmount, 1., 0., 1., 1.,
                             tr("With Align To Normal: 0 keeps the orientation, 1 turns the Up Axis fully onto the normal, and values "
                                "between blend the two."));

    _offset = addDouble(tr("Offset"), kUSDDropToSurfaceParamOffset, 0., -std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), 1.,
                        tr("How far above the surface to stop, along its normal, in world units. Negative values sink into it."));
    if (const KnobDoublePtr offset = _offset.lock()) {
        offset->setDisplayMinimum(-1.);
    }

    _searchFromAbove = addBool(tr("Search From Above"), kUSDDropToSurfaceParamSearchFromAbove, true,
                               tr("Looks for the surface from the top of the bounds rather than from the contact point, so that what "
                                  "has already sunk into the surface rises back onto it."));

    _maxDistance = addDouble(tr("Max Distance"), kUSDDropToSurfaceParamMaxDistance, 0., 0., std::numeric_limits<double>::max(), 100.,
                             tr("How far a prim or instance may move to reach the surface, in world units; one that would move "
                                "further misses. 0 sets no limit."));

    _missAction = addChoice(tr("Miss Action"), kUSDDropToSurfaceParamMissAction,
                            { option("leaveInPlace", tr("Leave In Place"), tr("Leaves it where it is.")),
                              option("hide", tr("Hide"), tr("Makes it invisible at the frames it misses.")),
                              option("deactivate", tr("Deactivate"), tr("Deactivates a prim that misses at every frame, and hides it "
                                                                        "at the frames it misses otherwise. Instances are hidden.")) },
                            (int)eMissActionLeaveInPlace,
                            tr("What happens to a prim or instance that finds no surface."));

    updateVisibility();
} // USDDropToSurface::initializeKnobs

void
USDDropToSurface::updateVisibility()
{
    const KnobChoicePtr direction = _direction.lock();
    const KnobBoolPtr align = _alignToNormal.lock();
    if (!direction || !align) {
        return;
    }
    const bool aligns = align->getValue();
    if (const KnobDoublePtr custom = _customDirection.lock()) {
        custom->setSecret(direction->getValue() != (int)SceneDrop::eDirectionCustom);
    }
    if (const KnobChoicePtr upAxis = _upAxis.lock()) {
        upAxis->setSecret(!aligns && (direction->getValue() != (int)SceneDrop::eDirectionDownLocalAxis));
    }
    if (const KnobDoublePtr amount = _alignAmount.lock()) {
        amount->setSecret(!aligns);
    }
}

void
USDDropToSurface::onKnobsLoaded()
{
    updateVisibility();
}

bool
USDDropToSurface::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr direction = _direction.lock();
    const KnobBoolPtr align = _alignToNormal.lock();
    if ((direction && (k == direction.get())) || (align && (k == align.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
USDDropToSurface::renderScene(const SceneRenderActionArgs& args,
                              ScenePayload* outputScene,
                              std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const ScenePayload collisionUpstream = args.getInputScene(1);
    const bool separateCollision = !collisionUpstream.isEmpty();
    const auto fail = [this, errorMessage]() {
        // Aborted solves leave it empty.
        if (!errorMessage->empty()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    };
    const auto abortedFail = [errorMessage, &fail]() {
        errorMessage->clear();

        return fail();
    };
    const auto joined = [](const std::vector<std::string>& sentences) {
        std::string text;
        for (const std::string& sentence : sentences) {
            if (!text.empty()) {
                text += '\n';
            }
            text += sentence;
        }

        return text;
    };
    const auto passThrough = [this, &upstream, outputScene](const std::string& warning) {
        *outputScene = upstream;
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }

        return eStatusOK;
    };

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return fail();
    }
    const KnobDoublePtr customDirectionKnob = _customDirection.lock();
    const KnobBoolPtr alignKnob = _alignToNormal.lock();
    const KnobDoublePtr alignAmountKnob = _alignAmount.lock();
    const KnobDoublePtr offsetKnob = _offset.lock();
    const KnobBoolPtr searchFromAboveKnob = _searchFromAbove.lock();
    const KnobDoublePtr maxDistanceKnob = _maxDistance.lock();
    if (!customDirectionKnob || !alignKnob || !alignAmountKnob || !offsetKnob || !searchFromAboveKnob || !maxDistanceKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    DropChoices choices;
    choices.purpose = choiceOf(_collisionPurpose.lock(), choices.purpose, (int)eCollisionPurposeProxy);
    choices.missAction = choiceOf(_missAction.lock(), choices.missAction, (int)eMissActionDeactivate);
    choices.drop.direction = choiceOf(_direction.lock(), choices.drop.direction, (int)SceneDrop::eDirectionCustom);
    choices.drop.customDirection = PXR_NS::GfVec3d(customDirectionKnob->getValue(0), customDirectionKnob->getValue(1), customDirectionKnob->getValue(2));
    choices.drop.contact = choiceOf(_contact.lock(), choices.drop.contact, (int)SceneDrop::eContactPivot);
    choices.drop.alignToNormal = alignKnob->getValue();
    choices.drop.upAxis = upAxisOf(choiceOf(_upAxis.lock(), eUpAxisPositiveY, (int)eUpAxisNegativeZ));
    choices.drop.alignAmount = std::max(0., std::min(1., alignAmountKnob->getValue()));
    choices.drop.offset = offsetKnob->getValue();
    choices.drop.searchFromAbove = searchFromAboveKnob->getValue();
    const double maxDistance = maxDistanceKnob->getValue();
    choices.drop.maxDistance = (maxDistance > 0.) ? maxDistance : std::numeric_limits<double>::infinity();
    if ((choices.drop.direction == SceneDrop::eDirectionCustom) && !(choices.drop.customDirection.GetLength() > 0.)) {
        *errorMessage = tr("Custom Direction is zero. Give it a length, or pick another Direction.").toStdString();

        return fail();
    }
    const bool turns = choices.drop.alignToNormal && (choices.drop.alignAmount > 0.);

    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    if (!InstanceSelector::split(_primPattern.getExpression(), &pattern, &bracketed, errorMessage)) {
        return fail();
    }
    const std::string collisionPattern = _collisionPattern.getExpression();
    const bool collidesWithEverything = isEverything(collisionPattern);
    const bool collides = !PrimSelector::isBlank(collisionPattern);
    PrimSelector::Reach patternReach;
    PrimSelector::Reach collisionReach;
    const bool matchesPrims = !PrimSelector::isBlank(pattern);
    if (matchesPrims && !PrimSelector::getReach(pattern, &patternReach, errorMessage)) {
        return fail();
    }
    if (collides && !PrimSelector::getReach(collisionPattern, &collisionReach, errorMessage)) {
        return fail();
    }
    if (upstream.isEmpty() || (!matchesPrims && bracketed.empty())) {
        return passThrough(std::string());
    }

    const SceneEvaluationContext& collisionContext = separateCollision ? args.getInputContext(1) : args.context;
    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(layerKey.framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(upstream.getMetadata().timeCodesPerSecond);
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    keyHasher.appendBool(separateCollision);
    if (separateCollision) {
        keyHasher.appendU64(collisionUpstream.getContentHash());
        keyHasher.appendDouble(collisionUpstream.getMetadata().timeCodesPerSecond);
        keyHasher.appendBool(collisionContext.includesEverything());
        if (!collisionContext.includesEverything()) {
            keyHasher.appendU64(collisionContext.loadSet->getHash());
        }
    }
    const U64 solveKey = keyHasher.finalize();
    SolvePtr solve;
    {
        std::lock_guard<std::mutex> lock(_solveCache->mutex);
        if (_solveCache->solve && (_solveCache->key == solveKey)) {
            solve = _solveCache->solve;
        }
    }
    if (solve) {
        if (args.context.reach) {
            args.context.reach->add(solve->loadReach);
        }
        if (separateCollision && collisionContext.reach) {
            collisionContext.reach->add(solve->collisionLoadReach);
        }
    } else {
        {
            std::lock_guard<std::mutex> lock(_solveCache->mutex);
            ++_solveCache->solveCount;
        }
        std::shared_ptr<Solve> fresh = std::make_shared<Solve>();
        std::set<std::string> warningSet;
        const auto warn = [&fresh, &warningSet](const std::string& sentence) {
            if (warningSet.insert(sentence).second) {
                fresh->warnings.push_back(sentence);
            }
        };
        const std::function<bool()> abortedFunc = [this]() {
            return aborted();
        };

        SceneQueryPool::Lease lease;
        SceneNodeAuthoring::PatternMatches found;
        if (matchesPrims) {
            const SceneNodeAuthoring::PatternFilter xformable = [](const PXR_NS::UsdPrim& prim) {
                return prim.IsA<PXR_NS::UsdGeomXformable>();
            };
            if (!SceneNodeAuthoring::matchPattern(&_primMatches, upstream, pattern, args.context, 0, xformable, &lease, &found, errorMessage)) {
                return fail();
            }
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }

            return fail();
        }

        SceneQueryPool::Lease collisionLease;
        PXR_NS::UsdStageRefPtr collisionStage = stage;
        SceneNodeAuthoring::PatternMatches collisionFound;
        if (collides && !collidesWithEverything) {
            if (!SceneNodeAuthoring::matchPattern(&_collisionMatches, separateCollision ? collisionUpstream : upstream, collisionPattern, collisionContext, 0,
                                                  SceneNodeAuthoring::PatternFilter(), separateCollision ? &collisionLease : &lease, &collisionFound, errorMessage)) {
                return fail();
            }
        }
        if (separateCollision) {
            if (!collisionLease.isValid()) {
                collisionLease = SceneQueryPool::instance().borrow(collisionUpstream, collisionContext.loadSet, errorMessage);
            }
            collisionStage = collisionLease.getStage();
            if (!collisionStage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the Collision Scene input.").toStdString();
                }

                return fail();
            }
        }

        // Of a matched prim and matched prims under it, only the topmost drops.
        std::vector<PXR_NS::SdfPath> primTargets;
        std::map<std::string, InstanceSelector::Entry> entries;
        {
            std::set<PXR_NS::SdfPath> dropped;
            for (const PXR_NS::SdfPath& path : found.paths) {
                dropped.insert(path);
            }
            for (const PXR_NS::SdfPath& path : found.paths) {
                if (hasAncestorIn(path, dropped)) {
                    continue;
                }
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                if (prim && prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                    InstanceSelector::Entry& entry = entries[path.GetString()];
                    entry.path = path.GetString();
                    entry.all = true;
                } else if (prim) {
                    primTargets.push_back(path);
                }
            }
            for (const InstanceSelector::Entry& entry : bracketed) {
                const PXR_NS::SdfPath path(entry.path);
                if (hasAncestorIn(path, dropped)) {
                    continue;
                }
                InstanceSelector::Entry& merged = entries[entry.path];
                if (!merged.all) {
                    merged.path = entry.path;
                    merged.all = entry.all;
                    merged.ranges.insert(merged.ranges.end(), entry.ranges.begin(), entry.ranges.end());
                }
            }
        }
        if (matchesPrims && found.paths.empty()) {
            warn(SceneNodeAuthoring::describeNoMatch(pattern, found, tr("nothing is dropped from it").toStdString()));
        }

        std::vector<std::string> readPaths;
        std::vector<std::string> collisionReadPaths;
        for (const PXR_NS::SdfPath& path : primTargets) {
            readPaths.push_back(path.GetString());
        }
        readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());

        // The instancers that drop, with nested ones and those inside native instances left out.
        std::vector<std::pair<PXR_NS::UsdPrim, const InstanceSelector::Entry*>> instancerTargets;
        for (const std::pair<const std::string, InstanceSelector::Entry>& named : entries) {
            readPaths.push_back(named.first);
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(named.first));
            if (!prim) {
                warn(tr("No loaded prim is at %1.").arg(QString::fromStdString(named.first)).toStdString());
                continue;
            }
            if (!prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                *errorMessage = tr("%1 is not a point instancer.").arg(QString::fromStdString(named.first)).toStdString();

                return fail();
            }
            bool nested = false;
            for (PXR_NS::UsdPrim parent = prim.GetParent(); parent && !parent.IsPseudoRoot() && !nested; parent = parent.GetParent()) {
                nested = parent.IsA<PXR_NS::UsdGeomPointInstancer>();
            }
            if (nested || prim.IsInstanceProxy() || prim.IsInPrototype()) {
                warn(tr("%1 is nested inside another instancer's prototypes or a native instance, and is left unchanged.")
                         .arg(QString::fromStdString(named.first))
                         .toStdString());
                continue;
            }
            instancerTargets.emplace_back(prim, &named.second);
            PXR_NS::SdfPathVector prototypes;
            PXR_NS::UsdGeomPointInstancer(prim).GetPrototypesRel().GetForwardedTargets(&prototypes);
            for (const PXR_NS::SdfPath& prototype : prototypes) {
                readPaths.push_back(prototype.GetString());
            }
        }

        // Without the Collision Scene, what drops is no ground.
        SceneRayCaster::Filter filter;
        if (collides && !collidesWithEverything) {
            filter.include = topmostOf(collisionFound.paths);
        }
        if (!separateCollision) {
            filter.exclude = primTargets;
            for (const std::pair<PXR_NS::UsdPrim, const InstanceSelector::Entry*>& target : instancerTargets) {
                filter.skipInstancesOf.push_back(target.first.GetPath());
            }
        }
        if (collides) {
            std::vector<std::string>& paths = separateCollision ? collisionReadPaths : readPaths;
            if (collidesWithEverything) {
                paths.push_back("/");
            } else {
                paths.insert(paths.end(), collisionReach.prefixes.begin(), collisionReach.prefixes.end());
            }
            if (!collidesWithEverything && collisionFound.paths.empty()) {
                warn(SceneNodeAuthoring::describeNoMatch(collisionPattern, collisionFound, tr("there is nothing to land on").toStdString()));
            }
        } else {
            warn(tr("Collision Pattern is blank, so there is nothing to land on.").toStdString());
        }

        const double framesPerSecond = layerKey.framesPerSecond;
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);
        if (frames.empty()) {
            frames.push_back(layerKey.firstFrame);
        }

        // Solved at every frame only when what drops or what it lands on may move.
        VariationScan scan(abortedFunc);
        bool targetsVary = false;
        for (const PXR_NS::SdfPath& path : primTargets) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (scan.ancestorsMightMove(prim) || scan.subtreeMightVary(prim, VariationScan::eRoleTarget)) {
                targetsVary = true;
                break;
            }
        }
        for (std::size_t i = 0; !targetsVary && (i < instancerTargets.size()); ++i) {
            const PXR_NS::UsdPrim& prim = instancerTargets[i].first;
            targetsVary = scan.ancestorsMightMove(prim) || scan.subtreeMightVary(prim, VariationScan::eRoleTarget);
        }
        bool collisionVaries = false;
        if (collides) {
            if (collidesWithEverything) {
                collisionVaries = scan.subtreeMightVary(collisionStage->GetPseudoRoot(), VariationScan::eRoleGround);
            } else {
                for (const PXR_NS::SdfPath& path : filter.include) {
                    const PXR_NS::UsdPrim prim = collisionStage->GetPrimAtPath(path);
                    if (prim && (scan.ancestorsMightMove(prim) || scan.subtreeMightVary(prim, VariationScan::eRoleGround))) {
                        collisionVaries = true;
                        break;
                    }
                }
            }
        }
        if (scan.wasAborted() || aborted()) {
            return abortedFail();
        }
        if (!targetsVary && !collisionVaries) {
            frames.resize(1);
        }
        std::vector<double> times;
        for (double frame : frames) {
            times.push_back(SceneOps::frameToTimeCode(upstream, frame, framesPerSecond));
        }
        {
            std::lock_guard<std::mutex> lock(_solveCache->mutex);
            _solveCache->solvedFrames = times.size();
        }
        filter.index();

        std::size_t dropCount = 0;
        std::size_t missCount = 0;
        const std::string baseOpName = getBaseOpName();
        std::vector<PXR_NS::UsdPrim> primTargetPrims;
        for (const PXR_NS::SdfPath& path : primTargets) {
            primTargetPrims.push_back(stage->GetPrimAtPath(path));
        }
        std::vector<std::vector<SceneDrop::Result>> primResults(primTargets.size(), std::vector<SceneDrop::Result>(times.size()));
        std::vector<std::vector<PXR_NS::GfMatrix4d>> primWorlds(primTargets.size(), std::vector<PXR_NS::GfMatrix4d>(times.size()));

        struct InstancerDrop {
            PXR_NS::UsdPrim prim;
            const InstanceSelector::Entry* entry = nullptr;
            InstanceSelector::TimedIds ids;
            PXR_NS::SdfPathVector prototypePaths;
            PIE::EditCollector collector;
            std::set<std::int64_t> droppedKeys;
            std::set<std::int64_t> missedKeys;
        };
        std::vector<InstancerDrop> instancerDrops(instancerTargets.size());
        for (std::size_t n = 0; n < instancerTargets.size(); ++n) {
            InstancerDrop& job = instancerDrops[n];
            job.prim = instancerTargets[n].first;
            job.entry = instancerTargets[n].second;
            if (!job.entry->all) {
                std::vector<PXR_NS::UsdTimeCode> codes;
                for (double time : times) {
                    codes.push_back(PXR_NS::UsdTimeCode(time));
                }
                InstanceSelector::Selection selection;
                if (!InstanceSelector::resolveOverTime(stage, *job.entry, InstanceSelector::eInstanceSetSelected, codes, true, abortedFunc, &selection, &job.ids, errorMessage)) {
                    return errorMessage->empty() ? abortedFail() : fail();
                }
                for (const std::string& sentence : selection.warnings) {
                    warn(sentence);
                }
            }
            PXR_NS::UsdGeomPointInstancer(job.prim).GetPrototypesRel().GetForwardedTargets(&job.prototypePaths);
        }

        // Frame by frame, so that a moving ground keeps one frame's caster, and its meshes, alive
        // at a time.
        std::shared_ptr<const SceneRayCaster> caster;
        for (std::size_t t = 0; t < times.size(); ++t) {
            if (aborted()) {
                return abortedFail();
            }
            if (collides && (!caster || collisionVaries)) {
                caster.reset();
                const double collisionTime = separateCollision ? SceneOps::frameToTimeCode(collisionUpstream, frames[t], framesPerSecond) : times[t];
                caster = SceneRayCaster::get(collisionStage, PXR_NS::UsdTimeCode(collisionTime), casterPurposeOf(choices.purpose));
            }
            const PXR_NS::UsdTimeCode time(times[t]);
            PXR_NS::UsdGeomXformCache xforms(time);
            PXR_NS::UsdGeomBBoxCache preferredBounds(time, purposesOf(choices.purpose, false), true);
            PXR_NS::UsdGeomBBoxCache fallbackBounds(time, purposesOf(choices.purpose, true), true);

            // The caches are not safe to share between threads: what drops is measured first.
            std::vector<SceneDrop::Shape> primShapes(primTargets.size());
            for (std::size_t i = 0; i < primTargets.size(); ++i) {
                if (((i % 256) == 0) && aborted()) {
                    return abortedFail();
                }
                primWorlds[i][t] = xforms.GetLocalToWorldTransform(primTargetPrims[i]);
                primShapes[i] = SceneDrop::measure(primTargetPrims[i], preferredBounds, fallbackBounds);
            }
            if (caster) {
                const bool done = SceneDrop::dropEach(
                    *caster,
                    primTargets.size(),
                    choices.drop,
                    [&](std::size_t i, SceneDrop::Target* target) {
                        target->world = primWorlds[i][t];
                        target->bounds = primShapes[i].bounds;
                        target->parts = &primShapes[i].parts;
                        target->filter = &filter;

                        return true;
                    },
                    [&](std::size_t i, const SceneDrop::Result& result) { primResults[i][t] = result; },
                    abortedFunc);
                if (!done) {
                    return abortedFail();
                }
            }

            for (InstancerDrop& job : instancerDrops) {
                if (aborted()) {
                    return abortedFail();
                }
                const PXR_NS::UsdPrim& prim = job.prim;
                PIE::InstanceArrays arrays;
                std::vector<std::string> readWarnings;
                PIE::read(prim, time, &arrays, &readWarnings);
                for (const std::string& sentence : readWarnings) {
                    warn(sentence);
                }
                const std::vector<std::int64_t> keys = arrays.getKeys();
                const PXR_NS::GfMatrix4d instancerWorld = xforms.GetLocalToWorldTransform(prim);
                const PXR_NS::GfMatrix4d toInstancer = instancerWorld.GetInverse();

                // Each prototype's bounds in instance space, its own transform included.
                std::vector<SceneDrop::Shape> prototypeShapes;
                for (const PXR_NS::SdfPath& path : job.prototypePaths) {
                    const PXR_NS::UsdPrim prototype = stage->GetPrimAtPath(path);
                    bool resets = false;
                    const PXR_NS::GfMatrix4d placement = prototype ? xforms.GetLocalTransformation(prototype, &resets) : PXR_NS::GfMatrix4d(1.);
                    prototypeShapes.push_back(SceneDrop::measure(prototype, preferredBounds, fallbackBounds, placement));
                }
                PXR_NS::VtIntArray protoIndices;
                if (const PIE::InstanceArray* indices = arrays.find(PXR_NS::UsdGeomTokens->protoIndices)) {
                    if (indices->values.IsHolding<PXR_NS::VtIntArray>()) {
                        protoIndices = indices->values.UncheckedGet<PXR_NS::VtIntArray>();
                    }
                }

                const PXR_NS::VtInt64Array* perTime = job.ids.perTime.empty() ? nullptr : &job.ids.perTime[t];
                std::vector<std::size_t> selected;
                for (std::size_t i = 0; i < arrays.count; ++i) {
                    if (!job.entry->all) {
                        const bool chosen = perTime ? std::binary_search(perTime->cbegin(), perTime->cend(), keys[i])
                                                    : std::binary_search(job.ids.all.begin(), job.ids.all.end(), keys[i]);
                        if (!chosen) {
                            continue;
                        }
                    }
                    selected.push_back(i);
                }
                std::vector<char> hits(selected.size(), 0);
                std::vector<PIE::InstanceTransform> moves(selected.size());
                if (caster) {
                    const bool done = SceneDrop::dropEach(
                        *caster,
                        selected.size(),
                        choices.drop,
                        [&](std::size_t k, SceneDrop::Target* target) {
                            const std::size_t i = selected[k];
                            target->world = PIE::getTransform(arrays, i) * instancerWorld;
                            const int protoIndex = (i < protoIndices.size()) ? protoIndices.cdata()[i] : -1;
                            if ((protoIndex >= 0) && ((std::size_t)protoIndex < prototypeShapes.size())) {
                                target->bounds = prototypeShapes[protoIndex].bounds;
                                target->parts = &prototypeShapes[protoIndex].parts;
                            }
                            target->filter = &filter;

                            return true;
                        },
                        [&](std::size_t k, const SceneDrop::Result& result) {
                            if (!result.hit) {
                                return;
                            }
                            const PXR_NS::GfMatrix4d moved = result.world * toInstancer;
                            PIE::InstanceTransform& transform = moves[k];
                            transform.position = moved.ExtractTranslation();
                            if (turns) {
                                transform.orientation = orientationOf(moved, arrays, selected[k]);
                            }
                            hits[k] = 1;
                        },
                        abortedFunc);
                    if (!done) {
                        return abortedFail();
                    }
                }
                std::vector<std::size_t> landed;
                std::vector<PIE::InstanceTransform> transforms;
                std::vector<std::size_t> missed;
                for (std::size_t k = 0; k < selected.size(); ++k) {
                    const std::size_t i = selected[k];
                    job.droppedKeys.insert(keys[i]);
                    if (!hits[k]) {
                        missed.push_back(i);
                        job.missedKeys.insert(keys[i]);
                        continue;
                    }
                    landed.push_back(i);
                    transforms.push_back(moves[k]);
                }
                PIE::setTransforms(&arrays, landed, transforms);
                if (!missed.empty() && (choices.missAction != eMissActionLeaveInPlace)) {
                    PIE::setHidden(&arrays, missed, true);
                }
                job.collector.add(times[t], arrays);
            }
        }
        caster.reset();

        for (std::size_t i = 0; i < primTargets.size(); ++i) {
            PrimEdit edit;
            edit.path = primTargets[i];
            bool anyHit = false;
            bool anyMiss = false;
            for (const SceneDrop::Result& result : primResults[i]) {
                anyHit = anyHit || result.hit;
                anyMiss = anyMiss || !result.hit;
            }
            ++dropCount;
            missCount += anyMiss ? 1 : 0;
            if (anyMiss && !anyHit && (choices.missAction == eMissActionDeactivate)) {
                edit.deactivate = true;
                fresh->prims.push_back(edit);
                continue;
            }
            if (anyHit) {
                edit.opName = PXR_NS::TfToken(getFreeOpName(primTargetPrims[i], baseOpName));
                for (std::size_t t = 0; t < times.size(); ++t) {
                    edit.matrices.emplace_back(times[t], primResults[i][t].hit ? primResults[i][t].world : primWorlds[i][t]);
                }
                collapse(&edit.matrices);
            }
            if (anyMiss && (choices.missAction != eMissActionLeaveInPlace)) {
                const PXR_NS::UsdAttribute visibility = PXR_NS::UsdGeomImageable(primTargetPrims[i]).GetVisibilityAttr();
                for (std::size_t t = 0; t < times.size(); ++t) {
                    PXR_NS::TfToken value = PXR_NS::UsdGeomTokens->inherited;
                    if (!primResults[i][t].hit) {
                        value = PXR_NS::UsdGeomTokens->invisible;
                    } else if (visibility) {
                        visibility.Get(&value, PXR_NS::UsdTimeCode(times[t]));
                    }
                    edit.visibility.emplace_back(times[t], value);
                }
                collapse(&edit.visibility);
            }
            if (!edit.matrices.empty() || !edit.visibility.empty()) {
                fresh->prims.push_back(edit);
            }
        }

        for (InstancerDrop& job : instancerDrops) {
            dropCount += job.droppedKeys.size();
            missCount += job.missedKeys.size();
            const bool hasExtent = PXR_NS::UsdGeomPointInstancer(job.prim).GetExtentAttr().HasAuthoredValue();
            PIE::InstancerEdit edit = job.collector.finish(job.prim.GetPath(), hasExtent);
            if (!edit.attributes.empty() || edit.authorsInvisibleIds) {
                fresh->instancers.push_back(std::move(edit));
            }
        }

        if (missCount > 0) {
            warn(tr("%1 of the %2 prims and instances dropped found no surface.").arg((qulonglong)missCount).arg((qulonglong)dropCount).toStdString());
        }

        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        if (separateCollision) {
            std::sort(collisionReadPaths.begin(), collisionReadPaths.end());
            collisionReadPaths.erase(std::unique(collisionReadPaths.begin(), collisionReadPaths.end()), collisionReadPaths.end());
            fresh->collisionLoadReach = SceneOps::getLoadReach(collisionStage, collisionReadPaths);
            if (collisionContext.reach) {
                collisionContext.reach->add(fresh->collisionLoadReach);
            }
        }
        fresh->digest = digestOf(*fresh);
        solve = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            std::lock_guard<std::mutex> lock(_solveCache->mutex);
            _solveCache->key = solveKey;
            _solveCache->solve = solve;
        }
    }

    const std::string warning = joined(solve->warnings);
    if (solve->authorsNothing()) {
        return passThrough(warning);
    }
    const SceneLayerMemo::AuthorFunc author = [solve](const SceneLayerEdit& edit,
                                                      std::string* error) {
        return authorSolve(edit, *solve, error);
    };
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(solve->digest);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = true;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return fail();
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDDropToSurface::renderScene

NATRON_NAMESPACE_EXIT
