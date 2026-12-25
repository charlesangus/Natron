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

#include "USDModifyPointInstances.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <iterator>
#include <list>
#include <locale>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoKernelCook.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/PointInstanceEdit.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace PIE = PointInstanceEdit;

namespace {

constexpr std::size_t kReadCacheEntries = 4;

enum PropertyColumnEnum {
    ePropertyColumnEnable = 0,
    ePropertyColumnName,
    ePropertyColumnType,
    ePropertyColumnModifyUsing,
    ePropertyColumnUseSnippet,
    ePropertyColumnSnippet,
    ePropertyColumnValue,
    ePropertyColumnCount
};

const char* const kModifyUsingIds[] = { "recordedEdits", "externalGeometry", "uniformValues", "snippet" };
const char* const kTransformOrderIds[] = { "srt", "str", "rst", "rts", "tsr", "trs" };

// The Sdf value types the Properties table's Type column offers: every one a per-instance array can hold.
const char* const kPropertyTypes[] = {
    "bool", "uchar", "int", "uint", "int64", "uint64", "half", "float", "double",
    "int2", "int3", "int4", "half2", "half3", "half4", "float2", "float3", "float4", "double2", "double3", "double4",
    "point3h", "point3f", "point3d", "vector3h", "vector3f", "vector3d", "normal3h", "normal3f", "normal3d",
    "color3h", "color3f", "color3d", "color4h", "color4f", "color4d",
    "texCoord2h", "texCoord2f", "texCoord2d", "texCoord3h", "texCoord3f", "texCoord3d",
    "quath", "quatf", "quatd", "matrix2d", "matrix3d", "matrix4d", "frame4d",
    "string", "token", "asset"
};

bool
shouldCheckAbort(std::size_t i)
{
    return (i & 0xFFFF) == 0;
}

// Where an instance of the output came from: copy is -1 for the instance itself, the copy's
// count among those recorded of key, or -2 for a copy the External Geometry placed.
struct OutputSlot {
    std::int64_t key = 0;
    int copy = -1;
};

struct ModifyPlan {
    std::vector<PIE::InstancerEdit> instancers;
    // Each edited instancer's output instances at the first edit time, in order.
    std::map<std::string, std::vector<OutputSlot>> slots;
    std::vector<std::string> warnings;
    bool usesFrames = false;
    U64 digest = 0;
    // What SceneEvaluationContext::reach takes.
    std::vector<std::string> loadReach;
};

typedef std::shared_ptr<const ModifyPlan> ModifyPlanPtr;

bool
isTransformArray(const PXR_NS::TfToken& name)
{
    return (name == PXR_NS::UsdGeomTokens->positions) || (name == PXR_NS::UsdGeomTokens->orientations) || (name == PXR_NS::UsdGeomTokens->orientationsf)
        || (name == PXR_NS::UsdGeomTokens->scales);
}

bool
isBuiltInArray(const PXR_NS::TfToken& name)
{
    return isTransformArray(name) || (name == PXR_NS::UsdGeomTokens->protoIndices) || (name == PXR_NS::UsdGeomTokens->ids)
        || (name == PXR_NS::UsdGeomTokens->velocities) || (name == PXR_NS::UsdGeomTokens->accelerations)
        || (name == PXR_NS::UsdGeomTokens->angularVelocities);
}

std::string
trimmed(const std::string& text)
{
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");

    return text.substr(begin, end - begin + 1);
}

// A bare name such as Cd is a primvar; a namespaced or built-in name is the attribute itself.
PXR_NS::TfToken
getArrayName(const std::string& typed)
{
    const PXR_NS::TfToken token(typed);
    if ((typed.find(':') != std::string::npos) || isBuiltInArray(token)) {
        return token;
    }

    return PXR_NS::TfToken("primvars:" + typed);
}

// The name the Properties table shows for an array, which getArrayName() turns back into it.
std::string
getDisplayName(const PXR_NS::TfToken& arrayName)
{
    static const std::string prefix = "primvars:";
    const std::string& name = arrayName.GetString();
    if ((name.rfind(prefix, 0) == 0) && (name.find(':', prefix.size()) == std::string::npos)) {
        return name.substr(prefix.size());
    }

    return name;
}

// The point attribute an array is bound to in a snippet and read from in External Geometry.
std::string
getPointAttributeName(const PXR_NS::TfToken& arrayName)
{
    static const std::pair<PXR_NS::TfToken, const char*> renames[] = {
        { PXR_NS::UsdGeomTokens->positions, "P" },
        { PXR_NS::UsdGeomTokens->orientations, "orient" },
        { PXR_NS::UsdGeomTokens->orientationsf, "orient" },
        { PXR_NS::UsdGeomTokens->scales, "scale" },
        { PXR_NS::UsdGeomTokens->protoIndices, "protoIndex" },
        { PXR_NS::UsdGeomTokens->ids, "id" },
        { PXR_NS::UsdGeomTokens->velocities, "v" },
        { PXR_NS::UsdGeomTokens->angularVelocities, "w" },
        { PXR_NS::UsdGeomTokens->accelerations, "accel" },
    };
    for (const std::pair<PXR_NS::TfToken, const char*>& rename : renames) {
        if (rename.first == arrayName) {
            return rename.second;
        }
    }
    static const std::string prefix = "primvars:";
    std::string name = arrayName.GetString();
    if (name.rfind(prefix, 0) == 0) {
        name = name.substr(prefix.size());
    }
    // Kernel attribute names cannot hold a colon.
    std::replace(name.begin(), name.end(), ':', '_');

    return name;
}

std::string
getPropertyNameForPointAttribute(const std::string& attribute)
{
    if (attribute == "v") {
        return PXR_NS::UsdGeomTokens->velocities.GetString();
    }
    if (attribute == "w") {
        return PXR_NS::UsdGeomTokens->angularVelocities.GetString();
    }
    if (attribute == "accel") {
        return PXR_NS::UsdGeomTokens->accelerations.GetString();
    }
    if (attribute == "protoIndex") {
        return PXR_NS::UsdGeomTokens->protoIndices.GetString();
    }

    return attribute;
}

bool
parseNumbers(const std::string& text,
             std::vector<double>* out)
{
    std::string cleaned = text;
    for (char& c : cleaned) {
        if ((c == ',') || (c == '(') || (c == ')') || (c == '[') || (c == ']')) {
            c = ' ';
        }
    }
    std::istringstream in(cleaned);
    in.imbue(std::locale::classic());
    out->clear();
    double value = 0.;
    while (in >> value) {
        out->push_back(value);
    }

    return in.eof();
}

int
getModifyUsingFromId(const std::string& id)
{
    for (int i = 0; i < 4; ++i) {
        if (id == kModifyUsingIds[i]) {
            return i;
        }
    }

    return -1;
}

bool
isNumeric(const GeoAttribute& attribute)
{
    const GeoStorageEnum storage = attribute.storage();

    return !attribute.isArray()
        && ((storage == eGeoStorageInt32) || (storage == eGeoStorageInt64) || (storage == eGeoStorageFloat32) || (storage == eGeoStorageFloat64));
}

double
getComponent(const GeoAttribute& attribute,
             std::size_t offset,
             int component)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        return (double)attribute.get<std::int32_t>(offset, component);
    case eGeoStorageInt64:
        return (double)attribute.get<std::int64_t>(offset, component);
    case eGeoStorageFloat32:
        return (double)attribute.get<float>(offset, component);
    case eGeoStorageFloat64:
        return attribute.get<double>(offset, component);
    default:
        return 0.;
    }
}

void
setComponent(GeoAttribute& attribute,
             std::size_t offset,
             int component,
             double value)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        attribute.set<std::int32_t>(offset, (std::int32_t)std::llround(value), component);
        break;
    case eGeoStorageInt64:
        attribute.set<std::int64_t>(offset, (std::int64_t)std::llround(value), component);
        break;
    case eGeoStorageFloat32:
        attribute.set<float>(offset, (float)value, component);
        break;
    case eGeoStorageFloat64:
        attribute.set<double>(offset, value, component);
        break;
    default:
        break;
    }
}

// The values of attribute at points, components doubles each; false when its tuple size differs.
bool
readPointValues(const GeoAttribute& attribute,
                const std::vector<GeoOffset>& points,
                int components,
                std::vector<double>* values)
{
    if (!isNumeric(attribute) || (attribute.tupleSize() != components)) {
        return false;
    }
    values->resize(points.size() * components);
    for (std::size_t k = 0; k < points.size(); ++k) {
        for (int c = 0; c < components; ++c) {
            (*values)[k * components + c] = getComponent(attribute, (std::size_t)points[k], c);
        }
    }

    return true;
}

struct BoundArray {
    PXR_NS::TfToken arrayName;
    std::string attribute;
    int components = 1;
    GeoStorageEnum storage = eGeoStorageFloat64;
};

// The numeric per-instance arrays a snippet sees as point attributes, besides P, orient, scale and id.
std::vector<BoundArray>
getBindableArrays(const PIE::InstanceArrays& arrays)
{
    std::vector<BoundArray> bound;
    std::set<std::string> names = { "P", "orient", "scale", "id" };
    for (const PIE::InstanceArray& array : arrays.arrays) {
        if (isTransformArray(array.name) || (array.name == PXR_NS::UsdGeomTokens->ids) || (array.elementSize != 1) || PIE::isTextType(array.typeName)) {
            continue;
        }
        const int components = PIE::getComponentCount(array.typeName);
        if ((components < 1) || (components > 4)) {
            continue;
        }
        BoundArray b;
        b.arrayName = array.name;
        b.attribute = getPointAttributeName(array.name);
        if (!names.insert(b.attribute).second) {
            continue;
        }
        b.components = components;
        const PXR_NS::SdfValueTypeName scalar = array.typeName.GetScalarType();
        if ((scalar == PXR_NS::SdfValueTypeNames->Int64) || (scalar == PXR_NS::SdfValueTypeNames->UInt64)) {
            b.storage = eGeoStorageInt64;
        } else if ((scalar == PXR_NS::SdfValueTypeNames->Int) || (scalar == PXR_NS::SdfValueTypeNames->UInt) || (scalar == PXR_NS::SdfValueTypeNames->UChar)
                   || (scalar == PXR_NS::SdfValueTypeNames->Bool) || (scalar == PXR_NS::SdfValueTypeNames->Int2) || (scalar == PXR_NS::SdfValueTypeNames->Int3)
                   || (scalar == PXR_NS::SdfValueTypeNames->Int4)) {
            b.storage = eGeoStorageInt32;
        }
        bound.push_back(b);
    }

    return bound;
}

// Position, orientation (x, y, z, w) and scale of some instances, as doubles.
struct InstanceFrames {
    std::vector<double> positions;
    std::vector<double> orientations;
    std::vector<double> scales;
};

InstanceFrames
getInstanceFrames(const PIE::InstanceArrays& arrays,
                  const std::vector<std::size_t>& instances)
{
    InstanceFrames frames;
    const std::size_t n = instances.size();
    frames.positions.assign(n * 3, 0.);
    frames.orientations.resize(n * 4);
    frames.scales.assign(n * 3, 1.);
    for (std::size_t k = 0; k < n; ++k) {
        frames.orientations[k * 4 + 0] = 0.;
        frames.orientations[k * 4 + 1] = 0.;
        frames.orientations[k * 4 + 2] = 0.;
        frames.orientations[k * 4 + 3] = 1.;
    }
    const auto gather = [&instances](const PIE::InstanceArray* array,
                                     std::size_t components,
                                     std::vector<double>* out) {
        if (!array) {
            return;
        }
        const std::vector<double> all = PIE::getComponents(*array);
        for (std::size_t k = 0; k < instances.size(); ++k) {
            const std::size_t at = instances[k] * components;
            if (at + components <= all.size()) {
                std::copy(all.begin() + at, all.begin() + at + components, out->begin() + k * components);
            }
        }
    };
    gather(arrays.find(PXR_NS::UsdGeomTokens->positions), 3, &frames.positions);
    const PIE::InstanceArray* rotations = arrays.find(PXR_NS::UsdGeomTokens->orientationsf);
    if (!rotations) {
        rotations = arrays.find(PXR_NS::UsdGeomTokens->orientations);
    }
    gather(rotations, 4, &frames.orientations);
    gather(arrays.find(PXR_NS::UsdGeomTokens->scales), 3, &frames.scales);

    return frames;
}

GeoDetail
buildPoints(const PIE::InstanceArrays& arrays,
            const std::vector<std::size_t>& instances,
            const std::vector<BoundArray>& bound,
            const std::vector<std::int64_t>& keys)
{
    const InstanceFrames frames = getInstanceFrames(arrays, instances);
    const std::size_t n = instances.size();
    GeoDetailBuilder builder;
    builder.setPointPrecision64(true);
    const GeoOffset first = builder.appendPoints((GeoIndex)n);
    const auto offsetOf = [first](std::size_t k) {
        return (std::size_t)(first + (GeoOffset)k);
    };
    {
        GeoAttribute& position = builder.positionForWriting();
        for (std::size_t k = 0; k < n; ++k) {
            for (int c = 0; c < 3; ++c) {
                position.set<double>(offsetOf(k), frames.positions[k * 3 + c], c);
            }
        }
    }
    {
        GeoAttribute& orient = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "orient", eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion, false });
        for (std::size_t k = 0; k < n; ++k) {
            for (int c = 0; c < 4; ++c) {
                orient.set<float>(offsetOf(k), (float)frames.orientations[k * 4 + c], c);
            }
        }
    }
    {
        GeoAttribute& scale = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "scale", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false });
        for (std::size_t k = 0; k < n; ++k) {
            for (int c = 0; c < 3; ++c) {
                scale.set<float>(offsetOf(k), (float)frames.scales[k * 3 + c], c);
            }
        }
    }
    {
        GeoAttribute& id = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt64, 1, eGeoTypeInfoNone, false });
        for (std::size_t k = 0; k < n; ++k) {
            id.set<std::int64_t>(offsetOf(k), keys[instances[k]], 0);
        }
    }
    for (const BoundArray& b : bound) {
        const PIE::InstanceArray* array = arrays.find(b.arrayName);
        if (!array) {
            continue;
        }
        const std::vector<double> values = PIE::getComponents(*array);
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { b.attribute, b.storage, b.components, eGeoTypeInfoNone, false });
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t at = instances[k] * b.components;
            if (at + b.components > values.size()) {
                continue;
            }
            for (int c = 0; c < b.components; ++c) {
                setComponent(attribute, offsetOf(k), c, values[at + c]);
            }
        }
    }

    return builder.finish();
} // buildPoints

// The values of a point attribute for every point of detail in index order.
bool
readAllPoints(const GeoDetail& detail,
              const std::string& name,
              int components,
              std::vector<double>* values)
{
    const GeoAttribute* attribute = (name == "P") ? &detail.position() : detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        return false;
    }
    std::vector<GeoOffset> points((std::size_t)detail.pointCount());
    for (std::size_t k = 0; k < points.size(); ++k) {
        points[k] = detail.pointMap().offsetFromIndex((GeoIndex)k);
    }

    return readPointValues(*attribute, points, components, values);
}

// The points of an External Geometry detail matched to selected instances. A second point on
// an instance already matched is a copy of it, for Add Duplicates.
struct GeometryMatch {
    std::vector<std::size_t> instances;
    std::vector<GeoOffset> points;
    std::vector<std::size_t> extraInstances;
    std::vector<GeoOffset> extraPoints;
    std::size_t unmatched = 0;
};

PXR_NS::GfQuatd
getFrameRotation(const PXR_NS::GfVec3d& normal,
                 const PXR_NS::GfVec3d& up)
{
    PXR_NS::GfVec3d z = normal;
    if (z.Normalize() < 1e-12) {
        return PXR_NS::GfQuatd(1.);
    }
    PXR_NS::GfVec3d x = PXR_NS::GfCross(up, z);
    if (x.Normalize() < 1e-12) {
        x = PXR_NS::GfCross(std::fabs(z[0]) < 0.9 ? PXR_NS::GfVec3d(1., 0., 0.) : PXR_NS::GfVec3d(0., 1., 0.), z);
        x.Normalize();
    }
    const PXR_NS::GfVec3d y = PXR_NS::GfCross(z, x);
    PXR_NS::GfMatrix4d m(1.);
    m.SetRow3(0, x);
    m.SetRow3(1, y);
    m.SetRow3(2, z);

    return m.ExtractRotationQuat();
}

// P, orient (or N and up), scale and pscale of points, as instance transforms.
std::vector<PIE::InstanceTransform>
readTransforms(const GeoDetail& detail,
               const std::vector<GeoOffset>& points)
{
    const GeoAttribute& position = detail.position();
    const auto numericOf = [&detail](const char* name,
                                     int components) -> const GeoAttribute* {
        const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
        return (attribute && isNumeric(*attribute) && (attribute->tupleSize() == components)) ? attribute : nullptr;
    };
    const GeoAttribute* orient = numericOf("orient", 4);
    const GeoAttribute* normal = numericOf("N", 3);
    const GeoAttribute* up = numericOf("up", 3);
    const GeoAttribute* scale3 = numericOf("scale", 3);
    const GeoAttribute* scale1 = scale3 ? nullptr : numericOf("scale", 1);
    const GeoAttribute* pscale = numericOf("pscale", 1);
    std::vector<PIE::InstanceTransform> transforms(points.size());
    for (std::size_t k = 0; k < points.size(); ++k) {
        const std::size_t offset = (std::size_t)points[k];
        PIE::InstanceTransform& t = transforms[k];
        t.position = PXR_NS::GfVec3d(getComponent(position, offset, 0), getComponent(position, offset, 1), getComponent(position, offset, 2));
        if (orient) {
            t.orientation = PXR_NS::GfQuatd(getComponent(*orient, offset, 3), getComponent(*orient, offset, 0), getComponent(*orient, offset, 1), getComponent(*orient, offset, 2));
        } else if (normal) {
            const PXR_NS::GfVec3d upVector = up ? PXR_NS::GfVec3d(getComponent(*up, offset, 0), getComponent(*up, offset, 1), getComponent(*up, offset, 2)) : PXR_NS::GfVec3d(0., 1., 0.);
            t.orientation = getFrameRotation(PXR_NS::GfVec3d(getComponent(*normal, offset, 0), getComponent(*normal, offset, 1), getComponent(*normal, offset, 2)), upVector);
        }
        if (scale3 || scale1 || pscale) {
            PXR_NS::GfVec3d s(1.);
            if (scale3) {
                s = PXR_NS::GfVec3d(getComponent(*scale3, offset, 0), getComponent(*scale3, offset, 1), getComponent(*scale3, offset, 2));
            } else if (scale1) {
                s *= getComponent(*scale1, offset, 0);
            }
            if (pscale) {
                s *= getComponent(*pscale, offset, 0);
            }
            t.scale = s;
        }
    }

    return transforms;
}

struct PropertyRow {
    std::string name;
    PXR_NS::TfToken arrayName;
    PXR_NS::SdfValueTypeName typeName;
    USDModifyPointInstances::ModifyUsingEnum mode = USDModifyPointInstances::eModifyUsingUniformValues;
    bool useSnippet = false;
    std::string snippet;
    std::string value;
    std::shared_ptr<GeoKernelCook> cook;
    std::shared_ptr<const GeoKernelCook::Compiled> program;
};

struct ReadCache {
    std::mutex mutex;
    // Most recently used first.
    std::list<std::pair<U64, ModifyPlanPtr>> entries;
    U64 readCount = 0;

    ModifyPlanPtr find(U64 key)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<std::pair<U64, ModifyPlanPtr>>::iterator it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key) {
                entries.splice(entries.begin(), entries, it);

                return entries.front().second;
            }
        }
        ++readCount;

        return ModifyPlanPtr();
    }

    void store(U64 key,
               const ModifyPlanPtr& plan)
    {
        std::lock_guard<std::mutex> lock(mutex);

        entries.push_front(std::make_pair(key, plan));
        if (entries.size() > kReadCacheEntries) {
            entries.pop_back();
        }
    }
};

U64
computeDigest(const ModifyPlan& plan)
{
    ContentHasher hasher;
    hasher.appendU64((U64)plan.instancers.size());
    for (const PIE::InstancerEdit& edit : plan.instancers) {
        hasher.appendU64(PIE::computeDigest(edit));
    }

    return hasher.finalize();
}
} // anonymous namespace

struct USDModifyPointInstances::Implementation {
    ReadCache readCache;
    GeoKernelCook cook;

    // The Recorded Edits as last parsed, which each cook would otherwise parse again.
    mutable std::mutex editsMutex;
    std::string editsText;
    std::vector<RecordedEdit> edits;
    std::size_t unreadableEdits = 0;

    mutable std::mutex planMutex;
    ModifyPlanPtr lastPlan;

    std::atomic<bool> propertyMenuRefreshPending { false };
    SceneMenuRefresh propertyMenuRefresh;
    // The Sdf type of each attribute the Name menu lists, by attribute name (primvars:Cd).
    std::map<std::string, std::string> menuTypes;
    // The Names of the Properties rows as syncPickedPropertyTypes() last saw them.
    std::vector<std::string> rowNames;

    // One per button, so that a press supersedes only the same button's run still going.
    SceneMenuRefresh actionRefreshes[eSelectionActionCount];

    // The instances Instances and Instancer select on the Scene input, for the buttons.
    struct SelectedInstancer {
        std::string path;
        PIE::InstanceArrays arrays;
        std::vector<std::size_t> instances;
    };

    /**
     * @brief The instances the expressions select on input's scene evaluated at frame, with their
     * arrays read at readFrame. For a button's worker.
     **/
    static bool collectSelection(const SceneMenuJob& job,
                                 const EffectInstanceWPtr& input,
                                 const std::string& instancesExpression,
                                 const std::string& instancerExpression,
                                 double frame,
                                 double readFrame,
                                 double framesPerSecond,
                                 std::vector<SelectedInstancer>* out,
                                 std::string* errorMessage);
};

bool
USDModifyPointInstances::Implementation::collectSelection(const SceneMenuJob& job,
                                                          const EffectInstanceWPtr& input,
                                                          const std::string& instancesExpression,
                                                          const std::string& instancerExpression,
                                                          double frame,
                                                          double readFrame,
                                                          double framesPerSecond,
                                                          std::vector<SelectedInstancer>* out,
                                                          std::string* errorMessage)
{
    ScenePayload scene;
    SceneQueryPool::Lease lease;
    // The buttons read what the cook reads, which is every payload, whatever a viewer loads.
    if (!SceneNodeAuthoring::borrowMenuScene(input, frame, SceneEvaluationContext(), job, &scene, &lease)) {
        *errorMessage = USDModifyPointInstances::tr("The Scene input has no scene.").toStdString();

        return false;
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        *errorMessage = USDModifyPointInstances::tr("USD could not compose the input scene.").toStdString();

        return false;
    }
    const PXR_NS::UsdTimeCode code(SceneOps::frameToTimeCode(scene, readFrame, framesPerSecond));

    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    if (!InstanceSelector::split(instancesExpression, &pattern, &bracketed, errorMessage)) {
        return false;
    }
    std::map<std::string, InstanceSelector::Entry> entries;
    for (const InstanceSelector::Entry& entry : bracketed) {
        entries[entry.path] = entry;
    }
    for (const std::string& expression : { pattern, instancerExpression }) {
        if (PrimSelector::isBlank(expression)) {
            continue;
        }
        std::vector<PXR_NS::SdfPath> paths;
        if (!SceneOps::selectPrims(stage, expression, &paths, errorMessage)) {
            return false;
        }
        for (const PXR_NS::SdfPath& path : paths) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (prim && prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                InstanceSelector::Entry& entry = entries[path.GetString()];
                entry.path = path.GetString();
                entry.all = true;
            }
        }
    }
    for (const std::pair<const std::string, InstanceSelector::Entry>& named : entries) {
        if (job.isCancelled()) {
            return false;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(named.first));
        if (!prim || !prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
            continue;
        }
        SelectedInstancer selected;
        selected.path = named.first;
        std::vector<std::string> warnings;
        PIE::read(prim, code, &selected.arrays, &warnings);
        if (named.second.all) {
            for (std::size_t i = 0; i < selected.arrays.count; ++i) {
                selected.instances.push_back(i);
            }
        } else {
            InstanceSelector::Selection selection;
            if (!InstanceSelector::resolve(stage, named.second, code, &selection, errorMessage)) {
                return false;
            }
            for (const InstanceSelector::IndexRange& range : selection.indices) {
                for (std::int64_t i = std::max<std::int64_t>(range.first, 0); (i <= range.last) && (i < (std::int64_t)selected.arrays.count); ++i) {
                    selected.instances.push_back((std::size_t)i);
                }
            }
        }
        if (!selected.instances.empty()) {
            out->push_back(std::move(selected));
        }
    }

    return true;
} // USDModifyPointInstances::Implementation::collectSelection

USDModifyPointInstances::USDModifyPointInstances(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
    _imp->propertyMenuRefresh.setRerun([this]() { return refreshPropertyMenu(); });
}

USDModifyPointInstances::~USDModifyPointInstances()
{
}

U64
USDModifyPointInstances::getReadCount() const
{
    std::lock_guard<std::mutex> lock(_imp->readCache.mutex);

    return _imp->readCache.readCount;
}

const NodeSpec*
USDModifyPointInstances::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {
typedef std::array<double, 16> Matrix16;

const Matrix16 kIdentity16 = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };

Matrix16
multiply(const Matrix16& a,
         const Matrix16& b)
{
    Matrix16 out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = 0.;
            for (int k = 0; k < 4; ++k) {
                sum += a[r * 4 + k] * b[k * 4 + c];
            }
            out[r * 4 + c] = sum;
        }
    }

    return out;
}

bool
isIdentityMatrix(const Matrix16& m)
{
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(m[i] - kIdentity16[i]) > 1e-12) {
            return false;
        }
    }

    return true;
}

void
appendNumber(std::string* out,
             double value)
{
    char buffer[32];
    // Shortest text that reads back as the same double, whatever the locale.
    const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), (value == 0.) ? 0. : value);
    out->append(buffer, result.ptr);
}

bool
readRow(const std::string& text,
        USDModifyPointInstances::RecordedEdit* edit)
{
    std::vector<std::string> tokens;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t begin = text.find_first_not_of(" \t\r\n", at);
        if (begin == std::string::npos) {
            break;
        }
        const std::size_t end = std::min(text.find_first_of(" \t\r\n", begin), text.size());
        tokens.push_back(text.substr(begin, end - begin));
        at = end;
    }
    if ((tokens.size() != 16) || (tokens[0].empty()) || (tokens[0][0] != '/')) {
        return false;
    }
    edit->instancer = tokens[0];
    const std::from_chars_result key = std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), edit->key);
    if ((key.ec != std::errc()) || (key.ptr != tokens[1].data() + tokens[1].size())) {
        return false;
    }
    if ((tokens[2] != "m") && (tokens[2] != "c")) {
        return false;
    }
    edit->duplicate = tokens[2] == "c";
    if (tokens[3] == "-") {
        edit->prune = USDModifyPointInstances::eRecordedPruneNone;
    } else if (tokens[3] == "h") {
        edit->prune = USDModifyPointInstances::eRecordedPruneHide;
    } else if (tokens[3] == "x") {
        edit->prune = USDModifyPointInstances::eRecordedPruneDelete;
    } else {
        return false;
    }
    edit->delta = kIdentity16;
    for (int i = 0; i < 12; ++i) {
        const std::string& token = tokens[4 + i];
        double value = 0.;
        const std::from_chars_result read = std::from_chars(token.data(), token.data() + token.size(), value);
        if ((read.ec != std::errc()) || (read.ptr != token.data() + token.size()) || !std::isfinite(value)) {
            return false;
        }
        edit->delta[(i / 3) * 4 + (i % 3)] = value;
    }

    return true;
}
} // anonymous namespace

std::string
USDModifyPointInstances::encodeRecordedEdits(const std::vector<RecordedEdit>& edits)
{
    std::string out;
    for (const RecordedEdit& edit : edits) {
        if (!out.empty()) {
            out += ';';
        }
        out += edit.instancer;
        out += ' ';
        out += std::to_string(edit.key);
        out += edit.duplicate ? " c " : " m ";
        out += (edit.prune == eRecordedPruneHide) ? 'h' : (edit.prune == eRecordedPruneDelete) ? 'x'
                                                                                               : '-';
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 3; ++c) {
                out += ' ';
                appendNumber(&out, edit.delta[r * 4 + c]);
            }
        }
    }

    return out;
}

std::vector<USDModifyPointInstances::RecordedEdit>
USDModifyPointInstances::decodeRecordedEdits(const std::string& text,
                                             std::size_t* unreadable)
{
    std::vector<RecordedEdit> edits;
    std::size_t bad = 0;
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t end = text.find(';', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string row = text.substr(at, end - at);
        if (row.find_first_not_of(" \t\r\n") != std::string::npos) {
            RecordedEdit edit;
            if (readRow(row, &edit)) {
                edits.push_back(std::move(edit));
            } else {
                ++bad;
            }
        }
        at = end + 1;
    }
    if (unreadable) {
        *unreadable = bad;
    }

    return edits;
}

std::vector<USDModifyPointInstances::RecordedEdit>
USDModifyPointInstances::mergeInstanceDeltas(const std::vector<RecordedEdit>& edits,
                                             const std::string& instancer,
                                             const std::vector<InstanceDelta>& deltas)
{
    std::vector<RecordedEdit> out = edits;
    std::map<std::int64_t, std::size_t> moveRows;
    std::map<std::int64_t, std::vector<std::size_t>> copyRows;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i].instancer != instancer) {
            continue;
        }
        if (out[i].duplicate) {
            copyRows[out[i].key].push_back(i);
        } else {
            moveRows.emplace(out[i].key, i);
        }
    }
    std::vector<char> dropped(out.size(), 0);
    const auto copyRow = [&copyRows, &dropped](std::int64_t key,
                                               int copy) {
        const std::map<std::int64_t, std::vector<std::size_t>>::const_iterator found = copyRows.find(key);
        if ((copy < 0) || (found == copyRows.end()) || ((std::size_t)copy >= found->second.size()) || dropped[found->second[(std::size_t)copy]]) {
            return std::string::npos;
        }

        return found->second[(std::size_t)copy];
    };
    const auto moveRow = [&](std::int64_t key) {
        std::map<std::int64_t, std::size_t>::const_iterator found = moveRows.find(key);
        if (found != moveRows.end()) {
            return found->second;
        }
        RecordedEdit edit;
        edit.instancer = instancer;
        edit.key = key;
        out.push_back(edit);
        dropped.push_back(0);
        moveRows.emplace(key, out.size() - 1);

        return out.size() - 1;
    };
    for (const InstanceDelta& delta : deltas) {
        switch (delta.kind) {
        case eInstanceDeltaMove: {
            const std::size_t row = (delta.copy >= 0) ? copyRow(delta.key, delta.copy) : moveRow(delta.key);
            if (row != std::string::npos) {
                out[row].delta = multiply(out[row].delta, delta.delta);
            }
            break;
        }
        case eInstanceDeltaDuplicate: {
            Matrix16 placed = delta.delta;
            if (delta.copy >= 0) {
                const std::size_t row = copyRow(delta.key, delta.copy);
                if (row == std::string::npos) {
                    break;
                }
                placed = multiply(out[row].delta, delta.delta);
            }
            RecordedEdit edit;
            edit.instancer = instancer;
            edit.key = delta.key;
            edit.duplicate = true;
            edit.delta = placed;
            out.push_back(edit);
            dropped.push_back(0);
            copyRows[delta.key].push_back(out.size() - 1);
            break;
        }
        case eInstanceDeltaPrune:
            if (delta.copy >= 0) {
                const std::size_t row = copyRow(delta.key, delta.copy);
                if (row != std::string::npos) {
                    dropped[row] = 1;
                }
            } else {
                out[moveRow(delta.key)].prune = delta.prune;
            }
            break;
        }
    }
    std::vector<RecordedEdit> kept;
    kept.reserve(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (dropped[i] || ((out[i].instancer == instancer) && !out[i].duplicate && (out[i].prune == eRecordedPruneNone) && isIdentityMatrix(out[i].delta))) {
            continue;
        }
        kept.push_back(std::move(out[i]));
    }

    return kept;
} // USDModifyPointInstances::mergeInstanceDeltas

bool
USDModifyPointInstances::applyInstanceDeltas(const std::string& instancer,
                                             const std::vector<InstanceDelta>& deltas,
                                             const std::string& undoText)
{
    KnobStringPtr knob = _recordedEdits.lock();
    if (!knob || deltas.empty()) {
        return false;
    }
    const std::string before = knob->getValue();
    const std::string after = encodeRecordedEdits(mergeInstanceDeltas(decodeRecordedEdits(before), instancer, deltas));
    if (after == before) {
        return false;
    }
    commitRecordedEdits(before, after, undoText);

    return true;
}

bool
USDModifyPointInstances::applyInstanceDeltas(const std::string& instancer,
                                             const std::vector<std::int64_t>& keys,
                                             const std::vector<std::array<double, 16>>& deltas,
                                             const std::string& undoText)
{
    std::vector<InstanceDelta> changes;
    for (std::size_t i = 0; (i < keys.size()) && (i < deltas.size()); ++i) {
        InstanceDelta change;
        change.key = keys[i];
        change.delta = deltas[i];
        changes.push_back(change);
    }

    return applyInstanceDeltas(instancer, changes, undoText);
}

void
USDModifyPointInstances::commitRecordedEdits(const std::string& before,
                                             const std::string& after,
                                             const std::string& undoText)
{
    KnobStringPtr knob = _recordedEdits.lock();
    KnobBoolPtr addDuplicates = _addDuplicates.lock();
    KnobChoicePtr pruneMethod = _pruneMethod.lock();
    KnobChoicePtr deleteKeyPrune = _deleteKeyPrune.lock();
    if (!knob || !addDuplicates || !pruneMethod || !deleteKeyPrune) {
        return;
    }
    const auto count = [](const std::string& text,
                          std::size_t* copies,
                          std::size_t* prunes) {
        *copies = 0;
        *prunes = 0;
        for (const RecordedEdit& edit : decodeRecordedEdits(text)) {
            *copies += edit.duplicate ? 1 : 0;
            *prunes += (edit.prune != eRecordedPruneNone) ? 1 : 0;
        }
    };
    std::size_t copiesBefore = 0, prunesBefore = 0, copiesAfter = 0, prunesAfter = 0;
    count(before, &copiesBefore, &prunesBefore);
    count(after, &copiesAfter, &prunesAfter);
    // One evaluation for the restore below and the step's edits, not one per value set.
    beginChanges();
    {
        // Outside the step, so that its undo goes back to before rather than to what a drag wrote.
        if (knob->getValue() != before) {
            knob->setValue(before);
        }
        const std::string text = undoText.empty() ? tr("Edit instances of %1").arg(QString::fromStdString(getNode()->getLabel())).toStdString() : undoText;
        UndoStepGuard step(getApp(), text, true);
        recordKnobEdit(knob);
        knob->setValue(after);
        if ((copiesAfter > copiesBefore) && !addDuplicates->getValue()) {
            recordKnobEdit(addDuplicates);
            addDuplicates->setValue(true);
        }
        const int method = pruneMethod->getValue();
        if ((prunesAfter > prunesBefore) && (method != (int)ePruneMethodRecordedEdits)) {
            // Recorded Edits no longer says whether the user hides or deletes; the Delete key's
            // later prunes still follow the method chosen before.
            const int kind = (method == (int)ePruneMethodDelete) ? 1 : 0;
            if (deleteKeyPrune->getValue() != kind) {
                recordKnobEdit(deleteKeyPrune);
                deleteKeyPrune->setValue(kind);
            }
            recordKnobEdit(pruneMethod);
            pruneMethod->setValue((int)ePruneMethodRecordedEdits);
        }
    }
    endChanges();
} // USDModifyPointInstances::commitRecordedEdits

KnobStringPtr
USDModifyPointInstances::getRecordedEditsKnob() const
{
    return _recordedEdits.lock();
}

std::vector<USDModifyPointInstances::RecordedEdit>
USDModifyPointInstances::getRecordedEdits() const
{
    KnobStringPtr knob = _recordedEdits.lock();
    const std::string text = knob ? knob->getValue() : std::string();
    std::lock_guard<std::mutex> lock(_imp->editsMutex);
    if (text != _imp->editsText) {
        _imp->edits = decodeRecordedEdits(text, &_imp->unreadableEdits);
        _imp->editsText = text;
    }

    return _imp->edits;
}

bool
USDModifyPointInstances::resolveOutputInstance(const std::string& instancer,
                                               std::int64_t index,
                                               std::int64_t* key,
                                               int* copy) const
{
    std::lock_guard<std::mutex> lock(_imp->planMutex);
    if (!_imp->lastPlan) {
        return false;
    }
    const std::map<std::string, std::vector<OutputSlot>>::const_iterator found = _imp->lastPlan->slots.find(instancer);
    if ((found == _imp->lastPlan->slots.end()) || (index < 0) || ((std::size_t)index >= found->second.size()) || (found->second[(std::size_t)index].copy < -1)) {
        return false;
    }
    *key = found->second[(std::size_t)index].key;
    *copy = found->second[(std::size_t)index].copy;

    return true;
}

bool
USDModifyPointInstances::recordsTransforms() const
{
    KnobBoolPtr enableTransform = _enableTransform.lock();
    KnobChoicePtr modifyUsing = _modifyUsing.lock();
    KnobChoicePtr transformModifyUsing = _transformModifyUsing.lock();
    if (!enableTransform || !modifyUsing || !transformModifyUsing || !enableTransform->getValue()) {
        return false;
    }
    const int tabValue = transformModifyUsing->getValue();
    const int mode = (tabValue <= 0) ? modifyUsing->getValue() : (tabValue - 1);

    return mode == (int)eModifyUsingRecordedEdits;
}

USDModifyPointInstances::PruneMethodEnum
USDModifyPointInstances::getPruneMethod() const
{
    KnobChoicePtr knob = _pruneMethod.lock();

    return knob ? (PruneMethodEnum)knob->getValue() : ePruneMethodDoNothing;
}

USDModifyPointInstances::RecordedPruneEnum
USDModifyPointInstances::getDeleteKeyPrune() const
{
    switch (getPruneMethod()) {
    case ePruneMethodDelete:
        return eRecordedPruneDelete;
    case ePruneMethodRecordedEdits: {
        KnobChoicePtr kind = _deleteKeyPrune.lock();

        return (kind && (kind->getValue() == 1)) ? eRecordedPruneDelete : eRecordedPruneHide;
    }
    default:
        return eRecordedPruneHide;
    }
}

void
USDModifyPointInstances::initializeKnobs()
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
    const auto addString = [this, &page](const QString& label,
                                         const char* name,
                                         const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addDouble = [this, &page](const QString& label,
                                         const char* name,
                                         int dimensions,
                                         double defaultValue,
                                         double displayMinimum,
                                         double displayMaximum,
                                         const QString& toolTip) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label, dimensions);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        for (int d = 0; d < dimensions; ++d) {
            knob->setDefaultValue(defaultValue, d);
            knob->setDisplayMinimum(displayMinimum, d);
            knob->setDisplayMaximum(displayMaximum, d);
        }
        page->addKnob(knob);

        return knob;
    };
    const auto addButton = [this, &page](const QString& label,
                                         const char* name,
                                         const QString& toolTip) {
        KnobButtonPtr knob = createKnob<KnobButton>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setEvaluateOnChange(false);
        page->addKnob(knob);

        return knob;
    };
    const std::vector<ChoiceOption> modes = {
        ChoiceOption(kModifyUsingIds[0], tr("Recorded Edits").toStdString(),
                     tr("Edits recorded on the node, such as handle drags on picked instances in the viewer.").toStdString()),
        ChoiceOption(kModifyUsingIds[1], tr("External Geometry").toStdString(),
                     tr("The points of the External Geometry input, one per instance.").toStdString()),
        ChoiceOption(kModifyUsingIds[2], tr("Uniform Values").toStdString(), tr("The node's own values, the same for every instance.").toStdString()),
        ChoiceOption(kModifyUsingIds[3], tr("Snippet").toStdString(), tr("Snippet, run once per instance with the instance's attributes bound.").toStdString()),
    };
    std::vector<ChoiceOption> tabModes = { ChoiceOption("global", tr("Global Setting").toStdString(), tr("What Modify Using says.").toStdString()) };
    tabModes.insert(tabModes.end(), modes.begin(), modes.end());

    _instances.create(this, page, kUSDModifyPointInstancesParamInstances, tr("Instances"),
                      tr("The instances to change: the path of a point instancer, then the indices of its instances in angle "
                         "brackets. /World/inst<3> is one instance, /World/inst<0 2-5> several, and /World/inst<*> every one. "
                         "The first instance is 0, counted at the first frame of the project's frame range and followed by "
                         "its id at other frames. An instancer without angle brackets gives all of its instances."));
    _instances.getKnob()->setInstanceSelectorHint(true);
    _instancer.create(this, page, kUSDModifyPointInstancesParamInstancer, tr("Instancer"),
                      tr("Point instancers whose every instance changes, such as /World/trees, several separated by spaces, "
                         "or a pattern such as /World/*; other prims a pattern matches are skipped."));
    _modifyUsing = addChoice(tr("Modify Using"), kUSDModifyPointInstancesParamModifyUsing, modes, (int)eModifyUsingRecordedEdits,
                             tr("Where the changes come from, for the transform and for each property left at Global Setting."));
    _group = addString(tr("Group"), kUSDModifyPointInstancesParamGroup,
                       tr("With External Geometry, the point group whose points are used for the properties. Empty uses every point."));
    _useImportFrame = addBool(tr("Use Import Frame"), kUSDModifyPointInstancesParamUseImportFrame, false,
                              tr("Reads the instancer at Import Frame only and writes the result at every frame."));
    _importFrame = addDouble(tr("Import Frame"), kUSDModifyPointInstancesParamImportFrame, 1, 1., 0., 100.,
                             tr("The frame the instancer is read at when Use Import Frame is on."));
    _importFrame.lock()->setAnimationEnabled(false);
    {
        KnobStringPtr snippet = addString(tr("Snippet"), kUSDModifyPointInstancesParamSnippet,
                                          tr("With Snippet, a wrangle snippet run once per selected instance. Each instance is a point with "
                                             "@P, @orient, @scale, @protoIndex, @id, @v, @w, @accel and its primvars by name (Cd for "
                                             "primvars:Cd), all of which it can read. What it writes is written back only to @P, @orient "
                                             "and @scale, and to @protoIndex, @v, @w and @accel where the instancer has them, when the "
                                             "transform's Modify Using is Snippet, and to the attributes of Properties rows whose Modify "
                                             "Using is Snippet; other writes, @id among them, are ignored with a warning. @Frame and @Time make it change over "
                                             "time. It must neither add nor remove points."));
        snippet->setAsMultiLine();
        _snippet = snippet;
    }
    _addDuplicates = addBool(tr("Add Duplicates"), kUSDModifyPointInstancesParamAddDuplicates, false,
                             tr("Adds a copy of an instance for each further External Geometry point matched to it, placed at that "
                                "point, and for each duplicate among the recorded edits. Copies are added after deletion and get new "
                                "ids."));
    _skipValidation = addBool(tr("Skip Validation"), kUSDModifyPointInstancesParamSkipValidation, false,
                              tr("Skips the check that warns about instancers nested inside the prototypes of another instancer, "
                                 "which are left unchanged. Saves time with very many instancers."));

    page = createKnob<KnobPage>(tr("Transform"));
    _enableTransform = addBool(tr("Enable Transform"), kUSDModifyPointInstancesParamEnableTransform, true,
                               tr("Changes the transforms of the selected instances. Off, they keep their transforms."));
    _transformModifyUsing = addChoice(tr("Transform Modify Using"), kUSDModifyPointInstancesParamTransformModifyUsing, tabModes, 0,
                                      tr("Where the new transforms come from."));
    _matchByID = addBool(tr("Match By ID"), kUSDModifyPointInstancesParamMatchByID, false,
                         tr("With External Geometry, matches each point to the instance whose id (its index when the instancer "
                            "authors no ids) is the point's id attribute. Off, point numbers match instance indices."));
    _transformGroup = addString(tr("Transform Group"), kUSDModifyPointInstancesParamTransformGroup,
                                tr("With External Geometry, the point group whose points set transforms. Empty uses every point."));
    {
        std::vector<ChoiceOption> orders;
        const char* const labels[] = { "Scale Rotate Translate", "Scale Translate Rotate", "Rotate Scale Translate",
                                       "Rotate Translate Scale", "Translate Scale Rotate", "Translate Rotate Scale" };
        for (int i = 0; i < 6; ++i) {
            orders.push_back(ChoiceOption(kTransformOrderIds[i], labels[i], ""));
        }
        _transformOrder = addChoice(tr("Transform Order"), kUSDModifyPointInstancesParamTransformOrder, orders, 0,
                                    tr("The order scale, rotate and translate are applied in."));
    }
    {
        std::vector<ChoiceOption> orders;
        for (const char* order : { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" }) {
            orders.push_back(ChoiceOption(order, order, ""));
        }
        _rotateOrder = addChoice(tr("Rotate Order"), kUSDModifyPointInstancesParamRotateOrder, orders, (int)eSceneRotateOrderXYZ,
                                 tr("The order the three rotations are applied in: XYZ turns about X first, then Y, then Z."));
    }
    _translate = addDouble(tr("Translate"), kUSDModifyPointInstancesParamTranslate, 3, 0., -10., 10.,
                           tr("Moves the selected instances, in the instancer's space."));
    _rotate = addDouble(tr("Rotate"), kUSDModifyPointInstancesParamRotate, 3, 0., -180., 180.,
                        tr("Turns the selected instances about the pivot, in degrees about X, Y and Z."));
    _scale = addDouble(tr("Scale"), kUSDModifyPointInstancesParamScale, 3, 1., 0., 10.,
                       tr("Scales the selected instances about the pivot along X, Y and Z, multiplied by Uniform Scale."));
    _shear = addDouble(tr("Shear"), kUSDModifyPointInstancesParamShear, 3, 0., -1., 1.,
                       tr("Shears the selected instances about the pivot: X along Y, X along Z and Y along Z."));
    _uniformScale = addDouble(tr("Uniform Scale"), kUSDModifyPointInstancesParamUniformScale, 1, 1., 0., 10.,
                              tr("Scales the selected instances about the pivot along every axis."));
    _pivotTranslate = addDouble(tr("Pivot Translate"), kUSDModifyPointInstancesParamPivotTranslate, 3, 0., -10., 10.,
                                tr("The position of the pivot that rotate, scale and shear are about."));
    _pivotRotate = addDouble(tr("Pivot Rotate"), kUSDModifyPointInstancesParamPivotRotate, 3, 0., -180., 180.,
                             tr("The orientation of the pivot's axes, in degrees in Rotate Order, turned after Pivot Translate."));
    _moveCentroidToOrigin = addButton(tr("Move Centroid To Origin"), kUSDModifyPointInstancesParamMoveCentroidToOrigin,
                                      tr("Puts the pivot at the centroid of the selected instances and sets Translate to move it to the origin."));
    _movePivotToCentroid = addButton(tr("Move Pivot To Centroid"), kUSDModifyPointInstancesParamMovePivotToCentroid,
                                     tr("Puts the pivot at the centroid of the selected instances."));
    _matchPivotToInstance = addButton(tr("Match Pivot To Instance"), kUSDModifyPointInstancesParamMatchPivotToInstance,
                                      tr("Puts the pivot at the first selected instance, turned as it is."));

    page = createKnob<KnobPage>(tr("Properties"));
    _getProperties = addButton(tr("Get Properties"), kUSDModifyPointInstancesParamGetProperties,
                               tr("Adds a row for each per-instance attribute of the first selected instancer that the table lacks."));
    _getPropertiesFromGeometry = addButton(tr("Get Properties From Geometry"), kUSDModifyPointInstancesParamGetPropertiesFromGeometry,
                                           tr("Adds a row for each point attribute of the External Geometry input that the table lacks."));
    {
        KnobRowTablePtr knob = createKnob<KnobRowTable>(tr("Properties").toStdString());
        const std::vector<ChoiceOption> onOff = { ChoiceOption("on", tr("On").toStdString(), ""), ChoiceOption("off", tr("Off").toStdString(), "") };
        std::vector<ChoiceOption> types;
        for (const char* type : kPropertyTypes) {
            types.push_back(ChoiceOption(type, type, ""));
        }
        knob->setColumns({ KnobRowTable::Column("Enable", kUSDModifyPointInstancesPropertyEnable, "on", onOff),
                           KnobRowTable::Column("Name", kUSDModifyPointInstancesPropertyName, "", std::vector<ChoiceOption>(), true),
                           KnobRowTable::Column("Type", kUSDModifyPointInstancesPropertyType, "float", types),
                           KnobRowTable::Column("Modify Using", kUSDModifyPointInstancesPropertyModifyUsing, "global", tabModes),
                           KnobRowTable::Column("Use Snippet", kUSDModifyPointInstancesPropertyUseSnippet, "off", onOff),
                           KnobRowTable::Column("Snippet", kUSDModifyPointInstancesPropertySnippet, ""),
                           KnobRowTable::Column("Value", kUSDModifyPointInstancesPropertyValue, "0") });
        knob->setName(kUSDModifyPointInstancesParamProperties);
        knob->setHintToolTip(tr("Per-instance attributes to set. Name is the attribute: a bare name such as Cd is the primvar "
                                "primvars:Cd. Its menu lists the per-instance attributes of the selected instancers; picking "
                                "one sets Type to that attribute's type. Type is used when the attribute is new. With Uniform "
                                "Values, Value is the value, numbers separated by spaces (one number fills every component), or "
                                "with Use Snippet the row's Snippet, run once per instance, writes @value (v@value for three "
                                "components). With External Geometry the point attribute of the same name is used (Cd for "
                                "primvars:Cd, v for velocities). With Snippet the Snippet's value of the attribute is used."));
        page->addKnob(knob);
        _properties = knob;
    }
    _pruneMethod = addChoice(tr("Prune Method"), kUSDModifyPointInstancesParamPruneMethod,
                             { ChoiceOption("doNothing", tr("Do Nothing").toStdString(), tr("Keeps every instance.").toStdString()),
                               ChoiceOption("hide", tr("Hide").toStdString(), tr("Hides the selected instances while Prune is not 0, and shows them while it is.").toStdString()),
                               ChoiceOption("delete", tr("Delete").toStdString(), tr("Removes the selected instances while Prune is not 0.").toStdString()),
                               ChoiceOption("recordedEdits", tr("Recorded Edits").toStdString(), tr("Hides or removes the instances the recorded edits prune.").toStdString()) },
                             (int)ePruneMethodDoNothing, tr("What happens to the selected instances besides their changes."));
    {
        KnobIntPtr knob = createKnob<KnobInt>(tr("Prune"));
        knob->setName(kUSDModifyPointInstancesParamPrune);
        knob->setHintToolTip(tr("Not 0 hides or removes the selected instances, as Prune Method says; 0 shows them again with "
                                "Hide. Animate it to hide instances at some frames only."));
        knob->setDefaultValue(1);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(1);
        page->addKnob(knob);
        _prune = knob;
    }
    {
        KnobStringPtr knob = createKnob<KnobString>(tr("Recorded Edits"));
        knob->setName(kUSDModifyPointInstancesParamRecordedEdits);
        knob->setHintToolTip(tr("The moves, copies and prunes recorded on picked instances in the viewer's Edit mode, "
                                "one row per instance keyed by its id, or by its index when the instancer has no ids."));
        knob->setAnimationEnabled(false);
        knob->setSecret(true);
        page->addKnob(knob);
        _recordedEdits = knob;
    }
    {
        KnobChoicePtr knob = addChoice(tr("Delete Key Prune"), kUSDModifyPointInstancesParamDeleteKeyPrune,
                                       { ChoiceOption("hide", tr("Hide").toStdString(), ""),
                                         ChoiceOption("delete", tr("Delete").toStdString(), "") },
                                       0, tr("Whether the viewer's Delete key hides or deletes picked instances once Prune Method is "
                                             "Recorded Edits: what Prune Method was when it was switched there."));
        knob->setSecret(true);
        _deleteKeyPrune = knob;
    }

    refreshEnabledKnobs();
} // USDModifyPointInstances::initializeKnobs

void
USDModifyPointInstances::refreshEnabledKnobs()
{
    KnobChoicePtr modifyUsing = _modifyUsing.lock();
    KnobChoicePtr transformModifyUsing = _transformModifyUsing.lock();
    KnobBoolPtr enableTransform = _enableTransform.lock();
    KnobBoolPtr useImportFrame = _useImportFrame.lock();
    KnobChoicePtr pruneMethod = _pruneMethod.lock();
    KnobRowTablePtr properties = _properties.lock();
    const int globalMode = modifyUsing ? modifyUsing->getValue() : (int)eModifyUsingRecordedEdits;
    const int transformValue = transformModifyUsing ? transformModifyUsing->getValue() : 0;
    const int transformMode = (transformValue == 0) ? globalMode : (transformValue - 1);
    const bool transforms = enableTransform && enableTransform->getValue();
    bool rowSnippet = false;
    if (properties) {
        std::list<std::vector<std::string>> table;
        properties->getTable(&table);
        for (const std::vector<std::string>& row : table) {
            if (row.size() > (std::size_t)ePropertyColumnUseSnippet) {
                const int mode = getModifyUsingFromId(row[ePropertyColumnModifyUsing]);
                rowSnippet = rowSnippet || (mode == (int)eModifyUsingSnippet) || ((mode < 0) && (globalMode == (int)eModifyUsingSnippet));
            }
        }
    }
    const bool uniform = transforms && (transformMode == (int)eModifyUsingUniformValues);
    const int prune = pruneMethod ? pruneMethod->getValue() : (int)ePruneMethodDoNothing;
    const std::pair<KnobIPtr, bool> states[] = {
        { _group.lock(), globalMode == (int)eModifyUsingExternalGeometry },
        { _importFrame.lock(), useImportFrame && useImportFrame->getValue() },
        { _snippet.lock(), (globalMode == (int)eModifyUsingSnippet) || (transforms && (transformMode == (int)eModifyUsingSnippet)) || rowSnippet },
        { _addDuplicates.lock(), (transforms && ((transformMode == (int)eModifyUsingExternalGeometry) || (transformMode == (int)eModifyUsingRecordedEdits))) },
        { _transformModifyUsing.lock(), transforms },
        { _matchByID.lock(), (transforms && (transformMode == (int)eModifyUsingExternalGeometry)) || (globalMode == (int)eModifyUsingExternalGeometry) },
        { _transformGroup.lock(), transforms && (transformMode == (int)eModifyUsingExternalGeometry) },
        { _transformOrder.lock(), uniform },
        { _rotateOrder.lock(), uniform },
        { _translate.lock(), uniform },
        { _rotate.lock(), uniform },
        { _scale.lock(), uniform },
        { _shear.lock(), uniform },
        { _uniformScale.lock(), uniform },
        { _pivotTranslate.lock(), uniform },
        { _pivotRotate.lock(), uniform },
        { _moveCentroidToOrigin.lock(), uniform },
        { _movePivotToCentroid.lock(), uniform },
        { _matchPivotToInstance.lock(), uniform },
        { _prune.lock(), (prune == (int)ePruneMethodHide) || (prune == (int)ePruneMethodDelete) },
    };

    for (const std::pair<KnobIPtr, bool>& state : states) {
        if (state.first) {
            state.first->setAllDimensionsEnabled(state.second);
        }
    }
} // USDModifyPointInstances::refreshEnabledKnobs

void
USDModifyPointInstances::quitBackgroundWork(bool blocking)
{
    _imp->propertyMenuRefresh.quit(blocking);
    for (SceneMenuRefresh& refresh : _imp->actionRefreshes) {
        refresh.quit(blocking);
    }
}

void
USDModifyPointInstances::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    _imp->rowNames.clear();
    if (KnobRowTablePtr properties = _properties.lock()) {
        std::list<std::vector<std::string>> table;
        properties->getTable(&table);
        for (const std::vector<std::string>& row : table) {
            _imp->rowNames.push_back((row.size() > (std::size_t)ePropertyColumnName) ? trimmed(row[ePropertyColumnName]) : std::string());
        }
    }
    refreshEnabledKnobs();
    schedulePropertyMenuRefresh();
}

void
USDModifyPointInstances::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    schedulePropertyMenuRefresh();
}

void
USDModifyPointInstances::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    schedulePropertyMenuRefresh();
}

void
USDModifyPointInstances::schedulePropertyMenuRefresh()
{
    if (_imp->propertyMenuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _imp->propertyMenuRefreshPending = false;
        refreshPropertyMenu(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDModifyPointInstances::refreshPropertyMenu()
{
    bool noViewer = false;
    const SceneEvaluationContext context = _imp->propertyMenuRefresh.getContext(this, &noViewer);
    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    std::string ignored;
    std::vector<std::string> expressions;
    std::vector<std::string> literals;
    if (InstanceSelector::split(_instances.getExpression(), &pattern, &bracketed, &ignored)) {
        expressions.push_back(pattern);
        for (const InstanceSelector::Entry& entry : bracketed) {
            literals.push_back(entry.path);
        }
    }
    expressions.push_back(_instancer.getExpression());
    double frame = getCurrentTime();
    KnobBoolPtr useImportFrame = _useImportFrame.lock();
    KnobDoublePtr importFrame = _importFrame.lock();
    if (useImportFrame && importFrame && useImportFrame->getValue()) {
        frame = importFrame->getValue();
    }
    const double framesPerSecond = getApp() ? getApp()->getProjectFrameRate() : 24.;
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(getInput(0)), expressions, literals, frame, framesPerSecond, context](const SceneMenuJob& job,
                                                                                                                                            SceneMenuJob::Result* result) {
        result->lists.resize(2);
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, frame, context, job, &scene, &lease)) {
            return;
        }
        std::vector<PXR_NS::SdfPath> paths;
        for (const std::string& literal : literals) {
            if (PXR_NS::SdfPath::IsValidPathString(literal)) {
                paths.push_back(PXR_NS::SdfPath(literal));
            }
        }
        if (context.reach && !literals.empty()) {
            context.reach->add(literals);
        }
        // Not the node's caches: a menu's search must not evict what an evaluation remembers.
        PrimPatternCache cache;
        const SceneNodeAuthoring::PatternFilter filter = [](const PXR_NS::UsdPrim& prim) {
            return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
        };
        for (const std::string& expression : expressions) {
            std::string error;
            if (PrimSelector::isBlank(expression) || !PrimSelector::validate(expression, &error)) {
                continue;
            }
            SceneNodeAuthoring::PatternMatches found;
            if (!SceneNodeAuthoring::matchPattern(&cache, scene, expression, context, 0, filter, &lease, &found, &error)) {
                continue;
            }
            result->unsearched += found.unsearched;
            paths.insert(paths.end(), found.paths.begin(), found.paths.end());
        }
        if (paths.empty() || job.isCancelled() || !lease.isValid()) {
            return;
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        const PXR_NS::UsdTimeCode code(SceneOps::frameToTimeCode(scene, frame, framesPerSecond));
        std::set<std::string> listed;
        for (const PXR_NS::SdfPath& path : paths) {
            if (job.isCancelled()) {
                return;
            }
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim || !prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                continue;
            }
            PIE::InstanceArrays arrays;
            std::vector<std::string> warnings;
            PIE::read(prim, code, &arrays, &warnings);
            for (const PIE::InstanceArray& array : arrays.arrays) {
                if (isTransformArray(array.name) || (array.name == PXR_NS::UsdGeomTokens->ids) || !listed.insert(array.name.GetString()).second) {
                    continue;
                }
                result->lists[0].push_back(getDisplayName(array.name));
                result->lists[1].push_back(array.typeName.GetScalarType().GetAsToken().GetString());
            }
        }
    };

    return _imp->propertyMenuRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) {
        if (!_imp->propertyMenuRefresh.take(job)) {
            return;
        }
        KnobRowTablePtr properties = _properties.lock();
        if (!properties) {
            return;
        }
        const SceneMenuJob::Result result = job->getResult();
        std::vector<ChoiceOption> options;
        _imp->menuTypes.clear();
        if (result.lists.size() == 2) {
            for (std::size_t i = 0; (i < result.lists[0].size()) && (i < result.lists[1].size()); ++i) {
                options.push_back(ChoiceOption(result.lists[0][i], result.lists[0][i], result.lists[1][i]));
                _imp->menuTypes[getArrayName(result.lists[0][i]).GetString()] = result.lists[1][i];
            }
        }
        properties->setColumnSuggestions(ePropertyColumnName, options);
    });
} // USDModifyPointInstances::refreshPropertyMenu

void
USDModifyPointInstances::syncPickedPropertyTypes()
{
    KnobRowTablePtr properties = _properties.lock();
    if (!properties) {
        return;
    }
    std::list<std::vector<std::string>> table;
    properties->getTable(&table);
    std::vector<std::string> names;
    for (const std::vector<std::string>& row : table) {
        names.push_back((row.size() > (std::size_t)ePropertyColumnName) ? trimmed(row[ePropertyColumnName]) : std::string());
    }
    // Rows carry no identity, so only one differing Name among the same number of rows counts as
    // a rename; any other difference leaves every Type as it is.
    std::size_t renamed = names.size();
    if (names.size() == _imp->rowNames.size()) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] != _imp->rowNames[i]) {
                renamed = (renamed == names.size()) ? i : names.size() + 1;
            }
        }
    }
    _imp->rowNames = names;
    if ((renamed >= names.size()) || names[renamed].empty()) {
        return;
    }
    const std::map<std::string, std::string>::const_iterator found = _imp->menuTypes.find(getArrayName(names[renamed]).GetString());
    if (found == _imp->menuTypes.end()) {
        return;
    }
    std::list<std::vector<std::string>>::iterator row = table.begin();
    std::advance(row, renamed);
    row->resize(std::max(row->size(), (std::size_t)ePropertyColumnCount));
    if ((*row)[ePropertyColumnType] != found->second) {
        (*row)[ePropertyColumnType] = found->second;
        properties->setTable(table);
    }
} // USDModifyPointInstances::syncPickedPropertyTypes

bool
USDModifyPointInstances::knobChanged(KnobI* k,
                                     ValueChangedReasonEnum /*reason*/,
                                     ViewSpec /*view*/,
                                     double /*time*/,
                                     bool /*originatedFromMainThread*/)
{
    if ((k == _modifyUsing.lock().get()) || (k == _transformModifyUsing.lock().get()) || (k == _enableTransform.lock().get())
        || (k == _useImportFrame.lock().get()) || (k == _pruneMethod.lock().get()) || (k == _properties.lock().get())) {
        if (k == _properties.lock().get()) {
            syncPickedPropertyTypes();
        }
        refreshEnabledKnobs();

        return true;
    }
    const std::pair<KnobButtonPtr, SelectionActionEnum> buttons[] = {
        { _moveCentroidToOrigin.lock(), eSelectionActionMoveCentroidToOrigin },
        { _movePivotToCentroid.lock(), eSelectionActionMovePivotToCentroid },
        { _matchPivotToInstance.lock(), eSelectionActionMatchPivotToInstance },
        { _getProperties.lock(), eSelectionActionGetProperties },
        { _getPropertiesFromGeometry.lock(), eSelectionActionGetPropertiesFromGeometry },
    };
    for (const std::pair<KnobButtonPtr, SelectionActionEnum>& button : buttons) {
        if (button.first && (k == button.first.get())) {
            startSelectionAction(button.second);

            return true;
        }
    }

    return false;
}

namespace {
std::string
formatNumber(double value)
{
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.precision(17);
    text << value;

    return text.str();
}

// The Properties Type of a point attribute, or empty when no Type holds it.
std::string
getGeometryPropertyType(const GeoAttribute& attribute)
{
    const int n = attribute.tupleSize();
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        if ((n < 1) || (n > 4)) {
            return std::string();
        }

        return (n == 1) ? "int" : ("int" + std::to_string(n));
    case eGeoStorageInt64:
        return (n == 1) ? "int64" : std::string();
    case eGeoStorageFloat32:
    case eGeoStorageFloat64:
        switch (n) {
        case 1:
            return "float";
        case 2:
            return "float2";
        case 3:
            switch (attribute.typeInfo()) {
            case eGeoTypeInfoColour:
                return "color3f";
            case eGeoTypeInfoNormal:
                return "normal3f";
            case eGeoTypeInfoPoint:
                return "point3f";
            case eGeoTypeInfoVector:
                return "vector3f";
            default:
                return "float3";
            }
        case 4:
            return (attribute.typeInfo() == eGeoTypeInfoQuaternion) ? "quatf" : "float4";
        default:
            return std::string();
        }
    default:
        return std::string();
    }
}

/*
 * A button's result: lists[0] holds the warning when there is nothing to apply. Otherwise the
 * centroid actions put the centroid in lists[1], Match Pivot To Instance the position and the
 * rotation quaternion (real part first), and the property buttons the names, types and values.
 */
enum SelectionResultListEnum {
    eSelectionResultWarning = 0,
    eSelectionResultNumbers,
    eSelectionResultNames = eSelectionResultNumbers,
    eSelectionResultTypes,
    eSelectionResultValues,
    eSelectionResultCount
};
} // anonymous namespace

std::shared_ptr<SceneMenuJob>
USDModifyPointInstances::startSelectionAction(SelectionActionEnum action)
{
    if ((action < 0) || (action >= eSelectionActionCount)) {
        return std::shared_ptr<SceneMenuJob>();
    }
    const double frame = getCurrentTime();
    double readFrame = frame;
    KnobBoolPtr useImportFrame = _useImportFrame.lock();
    KnobDoublePtr importFrame = _importFrame.lock();
    if (useImportFrame && importFrame && useImportFrame->getValue()) {
        readFrame = importFrame->getValue();
    }
    const double framesPerSecond = getApp() ? getApp()->getProjectFrameRate() : 24.;
    SceneMenuRefresh::WorkFunc work;
    if (action == eSelectionActionGetPropertiesFromGeometry) {
        work = [weakGeometry = EffectInstanceWPtr(getInput(1)), frame](const SceneMenuJob& job,
                                                                       SceneMenuJob::Result* result) {
            result->lists.resize(eSelectionResultCount);
            GeoDetailConstPtr detail;
            std::string error;
            {
                SceneNodeAuthoring::EffectReleasedOnMainThread held(weakGeometry.lock());
                if (held.get() && held.get()->producesGeometryData() && !job.isCancelled()) {
                    if (held.get()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0)), &detail, &error) != EffectInstance::eRenderRoIRetCodeOk) {
                        detail.reset();
                    }
                }
            }
            if (!detail) {
                result->lists[eSelectionResultWarning].push_back(error.empty() ? USDModifyPointInstances::tr("The External Geometry input has no geometry.").toStdString() : error);

                return;
            }
            static const std::set<std::string> transformNames = { "P", "orient", "N", "up", "scale", "pscale", "id" };
            for (std::size_t i = 0; i < detail->attributeCount(eGeoAttribClassPoint); ++i) {
                const GeoAttribute& attribute = detail->attribute(eGeoAttribClassPoint, i);
                if (transformNames.count(attribute.name()) || attribute.isArray()) {
                    continue;
                }
                const std::string type = getGeometryPropertyType(attribute);
                if (type.empty()) {
                    continue;
                }
                result->lists[eSelectionResultNames].push_back(getPropertyNameForPointAttribute(attribute.name()));
                result->lists[eSelectionResultTypes].push_back(type);
                result->lists[eSelectionResultValues].push_back("0");
            }
        };
    } else {
        work = [weakInput = EffectInstanceWPtr(getInput(0)), instances = _instances.getExpression(), instancer = _instancer.getExpression(),
                frame, readFrame, framesPerSecond, action](const SceneMenuJob& job,
                                                           SceneMenuJob::Result* result) {
            result->lists.resize(eSelectionResultCount);
            std::vector<Implementation::SelectedInstancer> selection;
            std::string error;
            if (!Implementation::collectSelection(job, weakInput, instances, instancer, frame, readFrame, framesPerSecond, &selection, &error) || selection.empty()) {
                result->lists[eSelectionResultWarning].push_back(error.empty() ? USDModifyPointInstances::tr("Instances and Instancer select no instance.").toStdString() : error);

                return;
            }
            const Implementation::SelectedInstancer& first = selection.front();
            std::vector<std::string>& numbers = result->lists[eSelectionResultNumbers];
            if (action == eSelectionActionMatchPivotToInstance) {
                const PXR_NS::GfMatrix4d transform = PIE::getTransform(first.arrays, first.instances.front());
                const PXR_NS::GfVec3d position = transform.ExtractTranslation();
                const PXR_NS::GfQuatd rotation = transform.RemoveScaleShear().ExtractRotationQuat();
                for (double value : { position[0], position[1], position[2], rotation.GetReal(), rotation.GetImaginary()[0], rotation.GetImaginary()[1], rotation.GetImaginary()[2] }) {
                    numbers.push_back(formatNumber(value));
                }

                return;
            }
            if (action == eSelectionActionGetProperties) {
                for (const PIE::InstanceArray& array : first.arrays.arrays) {
                    if (isTransformArray(array.name) || (array.name == PXR_NS::UsdGeomTokens->ids)) {
                        continue;
                    }
                    std::string value;
                    if (!PIE::isTextType(array.typeName)) {
                        const std::vector<double> components = PIE::getComponents(array, first.instances.front());
                        for (std::size_t c = 0; c < components.size(); ++c) {
                            value += (c ? " " : "") + formatNumber(components[c]);
                        }
                    }
                    result->lists[eSelectionResultNames].push_back(getDisplayName(array.name));
                    result->lists[eSelectionResultTypes].push_back(array.typeName.GetScalarType().GetAsToken().GetString());
                    result->lists[eSelectionResultValues].push_back(value);
                }

                return;
            }
            PXR_NS::GfVec3d sum(0.);
            std::size_t count = 0;
            for (const Implementation::SelectedInstancer& selected : selection) {
                const PIE::InstanceArray* positions = selected.arrays.find(PXR_NS::UsdGeomTokens->positions);
                for (std::size_t index : selected.instances) {
                    if (job.isCancelled()) {
                        return;
                    }
                    // An instance's transform ends in its position, which is all a centroid needs.
                    const std::vector<double> p = positions ? PIE::getComponents(*positions, index) : std::vector<double>();
                    if (p.size() >= 3) {
                        sum += PXR_NS::GfVec3d(p[0], p[1], p[2]);
                    }
                    ++count;
                }
            }
            const PXR_NS::GfVec3d centroid = sum / (double)std::max<std::size_t>(count, 1);
            for (int c = 0; c < 3; ++c) {
                numbers.push_back(formatNumber(centroid[c]));
            }
        };
    }

    return _imp->actionRefreshes[action].start(this, SceneEvaluationContext(), false, work, [this, action](const std::shared_ptr<SceneMenuJob>& job) {
        (void)applySelectionAction(action, job);
    });
} // USDModifyPointInstances::startSelectionAction

bool
USDModifyPointInstances::applySelectionAction(SelectionActionEnum action,
                                              const std::shared_ptr<SceneMenuJob>& job)
{
    if ((action < 0) || (action >= eSelectionActionCount) || !_imp->actionRefreshes[action].take(job)) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    if (result.lists.size() != (std::size_t)eSelectionResultCount) {
        return false;
    }
    if (!result.lists[eSelectionResultWarning].empty()) {
        setPersistentMessage(eMessageTypeWarning, result.lists[eSelectionResultWarning].front());

        return true;
    }
    if ((action == eSelectionActionGetProperties) || (action == eSelectionActionGetPropertiesFromGeometry)) {
        KnobRowTablePtr properties = _properties.lock();
        if (!properties) {
            return false;
        }
        std::list<std::vector<std::string>> table;
        properties->getTable(&table);
        std::set<std::string> present;
        for (const std::vector<std::string>& row : table) {
            if (row.size() > (std::size_t)ePropertyColumnName) {
                present.insert(getArrayName(trimmed(row[ePropertyColumnName])).GetString());
            }
        }
        const std::vector<std::string>& names = result.lists[eSelectionResultNames];
        const std::vector<std::string>& types = result.lists[eSelectionResultTypes];
        const std::vector<std::string>& values = result.lists[eSelectionResultValues];
        const std::string mode = (action == eSelectionActionGetProperties) ? "global" : kModifyUsingIds[eModifyUsingExternalGeometry];
        for (std::size_t i = 0; (i < names.size()) && (i < types.size()) && (i < values.size()); ++i) {
            if (present.insert(getArrayName(names[i]).GetString()).second) {
                table.push_back({ "on", names[i], types[i], mode, "off", "", values[i] });
            }
        }
        properties->setTable(table);

        return true;
    }
    std::vector<double> numbers;
    for (const std::string& text : result.lists[eSelectionResultNumbers]) {
        std::vector<double> parsed;
        if (!parseNumbers(text, &parsed) || (parsed.size() != 1)) {
            return false;
        }
        numbers.push_back(parsed.front());
    }
    KnobDoublePtr translate = _translate.lock();
    KnobDoublePtr pivotTranslate = _pivotTranslate.lock();
    KnobDoublePtr pivotRotate = _pivotRotate.lock();
    KnobChoicePtr rotateOrder = _rotateOrder.lock();
    if (!translate || !pivotTranslate || !pivotRotate || !rotateOrder) {
        return false;
    }
    if (action == eSelectionActionMatchPivotToInstance) {
        if (numbers.size() != 7) {
            return false;
        }
        PXR_NS::GfMatrix4d rotation(1.);
        rotation.SetRotate(PXR_NS::GfQuatd(numbers[3], numbers[4], numbers[5], numbers[6]));
        const PXR_NS::GfVec3d hint(pivotRotate->getValue(0), pivotRotate->getValue(1), pivotRotate->getValue(2));
        const PXR_NS::GfVec3d angles = SceneNodeAuthoring::decomposeRotationMatrix(rotation, (SceneRotateOrderEnum)rotateOrder->getValue(), hint);
        pivotTranslate->setValues(numbers[0], numbers[1], numbers[2], ViewSpec::all(), eValueChangedReasonUserEdited);
        pivotRotate->setValues(angles[0], angles[1], angles[2], ViewSpec::all(), eValueChangedReasonUserEdited);

        return true;
    }
    if (numbers.size() != 3) {
        return false;
    }
    pivotTranslate->setValues(numbers[0], numbers[1], numbers[2], ViewSpec::all(), eValueChangedReasonUserEdited);
    if (action == eSelectionActionMoveCentroidToOrigin) {
        translate->setValues(-numbers[0], -numbers[1], -numbers[2], ViewSpec::all(), eValueChangedReasonUserEdited);
    }

    return true;
} // USDModifyPointInstances::applySelectionAction

StatusEnum
USDModifyPointInstances::renderScene(const SceneRenderActionArgs& args,
                                     ScenePayload* outputScene,
                                     std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto fail = [this, errorMessage]() {
        // Aborted reads and authoring leave it empty.
        if (!errorMessage->empty()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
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
    const auto failWith = [errorMessage, &fail](const QString& message) {
        *errorMessage = message.toStdString();

        return fail();
    };
    const std::function<bool()> abortedFunc = [this]() {
        return aborted();
    };
    const auto abortedFail = [errorMessage]() {
        errorMessage->clear();

        return eStatusFailed;
    };

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return fail();
    }
    KnobChoicePtr modifyUsingKnob = _modifyUsing.lock();
    KnobStringPtr groupKnob = _group.lock();
    KnobBoolPtr useImportFrameKnob = _useImportFrame.lock();
    KnobDoublePtr importFrameKnob = _importFrame.lock();
    KnobStringPtr snippetKnob = _snippet.lock();
    KnobBoolPtr addDuplicatesKnob = _addDuplicates.lock();
    KnobBoolPtr skipValidationKnob = _skipValidation.lock();
    KnobBoolPtr enableTransformKnob = _enableTransform.lock();
    KnobChoicePtr transformModifyUsingKnob = _transformModifyUsing.lock();
    KnobBoolPtr matchByIDKnob = _matchByID.lock();
    KnobStringPtr transformGroupKnob = _transformGroup.lock();
    KnobChoicePtr transformOrderKnob = _transformOrder.lock();
    KnobChoicePtr rotateOrderKnob = _rotateOrder.lock();
    KnobDoublePtr translateKnob = _translate.lock();
    KnobDoublePtr rotateKnob = _rotate.lock();
    KnobDoublePtr scaleKnob = _scale.lock();
    KnobDoublePtr shearKnob = _shear.lock();
    KnobDoublePtr uniformScaleKnob = _uniformScale.lock();
    KnobDoublePtr pivotTranslateKnob = _pivotTranslate.lock();
    KnobDoublePtr pivotRotateKnob = _pivotRotate.lock();
    KnobRowTablePtr propertiesKnob = _properties.lock();
    KnobChoicePtr pruneMethodKnob = _pruneMethod.lock();
    KnobIntPtr pruneKnob = _prune.lock();
    if (!modifyUsingKnob || !groupKnob || !useImportFrameKnob || !importFrameKnob || !snippetKnob || !addDuplicatesKnob || !skipValidationKnob
        || !enableTransformKnob || !transformModifyUsingKnob || !matchByIDKnob || !transformGroupKnob || !transformOrderKnob || !rotateOrderKnob
        || !translateKnob || !rotateKnob || !scaleKnob || !shearKnob || !uniformScaleKnob || !pivotTranslateKnob || !pivotRotateKnob || !propertiesKnob
        || !pruneMethodKnob || !pruneKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    const ModifyUsingEnum globalMode = (ModifyUsingEnum)modifyUsingKnob->getValue();
    const auto effectiveMode = [globalMode](int tabValue) {
        return (tabValue <= 0) ? globalMode : (ModifyUsingEnum)(tabValue - 1);
    };
    const bool transforms = enableTransformKnob->getValue();
    const ModifyUsingEnum transformMode = effectiveMode(transformModifyUsingKnob->getValue());
    const PruneMethodEnum pruneMethod = (PruneMethodEnum)pruneMethodKnob->getValue();
    const bool addDuplicates = addDuplicatesKnob->getValue();
    const bool skipValidation = skipValidationKnob->getValue();
    const bool matchByID = matchByIDKnob->getValue();
    const bool useImportFrame = useImportFrameKnob->getValue();
    const double importFrame = importFrameKnob->getValue();
    const std::string group = groupKnob->getValue();
    const std::string transformGroup = transformGroupKnob->getValue();
    const std::string snippet = snippetKnob->getValue();
    const SceneRotateOrderEnum rotateOrder = (SceneRotateOrderEnum)rotateOrderKnob->getValue();
    const int transformOrderIndex = std::max(0, std::min(5, transformOrderKnob->getValue()));
    const std::string transformOrder = kTransformOrderIds[transformOrderIndex];
    const std::vector<RecordedEdit> recorded = getRecordedEdits();
    std::size_t unreadableEdits = 0;
    {
        std::lock_guard<std::mutex> lock(_imp->editsMutex);
        unreadableEdits = _imp->unreadableEdits;
    }

    std::vector<PropertyRow> rows;
    {
        std::list<std::vector<std::string>> table;
        propertiesKnob->getTable(&table);
        for (std::vector<std::string> cells : table) {
            cells.resize(ePropertyColumnCount);
            const std::string name = trimmed(cells[ePropertyColumnName]);
            if ((cells[ePropertyColumnEnable] == "off") || name.empty()) {
                continue;
            }
            PropertyRow row;
            row.name = name;
            row.arrayName = getArrayName(name);
            if (isTransformArray(row.arrayName) || (row.arrayName == PXR_NS::UsdGeomTokens->ids)) {
                return failWith(tr("The property %1 is part of the transform or the ids; change it with the Transform controls.").arg(QString::fromStdString(name)));
            }
            const std::string typeText = trimmed(cells[ePropertyColumnType]);
            row.typeName = PXR_NS::SdfSchema::GetInstance().FindType(typeText.empty() ? std::string("float") : typeText);
            if (!row.typeName) {
                return failWith(tr("The property %1 has the type \"%2\", which is not a USD type name such as float, color3f or int.")
                                    .arg(QString::fromStdString(name))
                                    .arg(QString::fromStdString(typeText)));
            }
            row.mode = effectiveMode(getModifyUsingFromId(cells[ePropertyColumnModifyUsing]) + 1);
            row.useSnippet = cells[ePropertyColumnUseSnippet] == "on";
            row.snippet = cells[ePropertyColumnSnippet];
            row.value = cells[ePropertyColumnValue];
            rows.push_back(row);
        }
    }

    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    if (!InstanceSelector::split(_instances.getExpression(), &pattern, &bracketed, errorMessage)) {
        return fail();
    }
    const std::string instancerPattern = _instancer.getExpression();
    PrimSelector::Reach patternReach;
    PrimSelector::Reach instancerReach;
    if (!PrimSelector::getReach(pattern, &patternReach, errorMessage) || !PrimSelector::getReach(instancerPattern, &instancerReach, errorMessage)) {
        return fail();
    }
    const bool hasPattern = !PrimSelector::isBlank(pattern);
    const bool hasInstancerPattern = !PrimSelector::isBlank(instancerPattern);
    if (upstream.isEmpty() || (!hasPattern && !hasInstancerPattern && bracketed.empty() && recorded.empty())) {
        {
            std::lock_guard<std::mutex> lock(_imp->planMutex);
            _imp->lastPlan.reset();
        }

        return passThrough(std::string());
    }

    bool geometryRows = false;
    bool snippetRows = false;
    for (const PropertyRow& row : rows) {
        geometryRows = geometryRows || (row.mode == eModifyUsingExternalGeometry);
        snippetRows = snippetRows || (row.mode == eModifyUsingSnippet);
    }
    const bool geometryTransforms = transforms && (transformMode == eModifyUsingExternalGeometry);
    const bool usesGeometry = geometryTransforms || geometryRows;
    const bool snippetTransforms = transforms && (transformMode == eModifyUsingSnippet);
    const bool usesSnippet = (snippetTransforms || snippetRows) && !trimmed(snippet).empty();

    // Snippets compile once per cook, against the parameters at the first frame.
    const double framesPerSecond = layerKey.framesPerSecond;
    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);
    const double firstFrame = frames.empty() ? layerKey.firstFrame : frames.front();
    bool snippetReadsTime = false;
    std::shared_ptr<const GeoKernelCook::Compiled> program;
    // The point attributes the snippet writes, which are written back only where they are taken.
    std::set<std::string> snippetWrites;
    {
        const GeoKernelParameters parameters = geoWrangleReadParameters(*this, firstFrame, args.view);
        if (usesSnippet) {
            program = _imp->cook.compile(this, snippet, eGeoAttribClassPoint, parameters);
            if (!program || !program->program) {
                return failWith(tr("The snippet does not compile: %1").arg(QString::fromStdString(program ? GeoKernelCook::compileErrorText(program->error) : std::string())));
            }
            snippetReadsTime = geoKernelReadsTime(*program->program);
            for (const KernelProgramBinding& binding : program->program->bindings) {
                if (binding.written && (binding.input == 0) && (binding.variable.kind == KernelVariableKind::eAttribute)) {
                    snippetWrites.insert(binding.name);
                }
            }
        }
        for (PropertyRow& row : rows) {
            if ((row.mode != eModifyUsingUniformValues) || !row.useSnippet) {
                continue;
            }
            row.cook = std::make_shared<GeoKernelCook>();
            row.program = row.cook->compile(this, row.snippet, eGeoAttribClassPoint, parameters);
            if (!row.program || !row.program->program) {
                return failWith(tr("The snippet of the property %1 does not compile: %2")
                                    .arg(QString::fromStdString(row.name))
                                    .arg(QString::fromStdString(row.program ? GeoKernelCook::compileErrorText(row.program->error) : std::string())));
            }
            snippetReadsTime = snippetReadsTime || geoKernelReadsTime(*row.program->program);
        }
    }

    EffectInstancePtr geometryInput = usesGeometry ? getInput(1) : EffectInstancePtr();
    if (usesGeometry && (!geometryInput || !geometryInput->producesGeometryData())) {
        return failWith(tr("Modify Using is External Geometry, but the External Geometry input has no geometry. Connect a geometry node to it."));
    }
    const bool geometryVaries = geometryInput && geometryInput->isFrameVaryingOrAnimated_Recursive();
    const bool knobsAnimate = (transforms && (transformMode == eModifyUsingUniformValues)
                               && (translateKnob->hasAnimation() || rotateKnob->hasAnimation() || scaleKnob->hasAnimation() || shearKnob->hasAnimation()
                                   || uniformScaleKnob->hasAnimation() || pivotTranslateKnob->hasAnimation() || pivotRotateKnob->hasAnimation()))
        || (((pruneMethod == ePruneMethodHide) || (pruneMethod == ePruneMethodDelete)) && pruneKnob->hasAnimation());
    const bool everyFrame = !useImportFrame && (knobsAnimate || geometryVaries || snippetReadsTime);

    std::vector<double> times;
    for (double frame : frames) {
        times.push_back(SceneOps::frameToTimeCode(upstream, frame, framesPerSecond));
    }
    if (times.empty()) {
        times.push_back(SceneOps::frameToTimeCode(upstream, firstFrame, framesPerSecond));
    }
    const double timeAtZero = SceneOps::frameToTimeCode(upstream, 0., framesPerSecond);
    const double timePerFrame = SceneOps::frameToTimeCode(upstream, 1., framesPerSecond) - timeAtZero;
    const auto frameOf = [timeAtZero, timePerFrame](double time) {
        return (timePerFrame != 0.) ? (time - timeAtZero) / timePerFrame : time;
    };
    const double importTime = SceneOps::frameToTimeCode(upstream, importFrame, framesPerSecond);

    std::map<double, GeoDetailConstPtr> geometry;
    const auto getGeometry = [&](double frame,
                                 GeoDetailConstPtr* detail) {
        const double at = geometryVaries ? frame : (useImportFrame ? importFrame : firstFrame);
        std::map<double, GeoDetailConstPtr>::const_iterator found = geometry.find(at);
        if (found != geometry.end()) {
            *detail = found->second;

            return true;
        }
        GeoDetailConstPtr evaluated;
        if ((geometryInput->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(at, args.view), &evaluated, errorMessage) != EffectInstance::eRenderRoIRetCodeOk) || !evaluated) {
            if (errorMessage->empty() && !aborted()) {
                *errorMessage = tr("The External Geometry input could not be evaluated.").toStdString();
            }

            return false;
        }
        geometry[at] = evaluated;
        *detail = evaluated;

        return true;
    };

    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(upstream.getMetadata().timeCodesPerSecond);
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    if (usesGeometry) {
        std::vector<double> geometryFrames;
        if (useImportFrame) {
            geometryFrames.push_back(importFrame);
        } else if (geometryVaries) {
            geometryFrames = frames;
        } else {
            geometryFrames.push_back(firstFrame);
        }
        for (double frame : geometryFrames) {
            GeoDetailConstPtr detail;
            if (!getGeometry(frame, &detail)) {
                return aborted() ? abortedFail() : fail();
            }
            keyHasher.appendU64(detail->contentHash());
        }
    }
    const U64 readKey = keyHasher.finalize();

    ModifyPlanPtr plan = _imp->readCache.find(readKey);
    if (plan) {
        if (args.context.reach) {
            args.context.reach->add(plan->loadReach);
        }
    } else {
        std::shared_ptr<ModifyPlan> fresh = std::make_shared<ModifyPlan>();
        std::vector<std::string> readPaths;
        std::set<std::string> warningSet;
        const auto warn = [&fresh, &warningSet](const std::string& sentence) {
            if (warningSet.insert(sentence).second) {
                fresh->warnings.push_back(sentence);
            }
        };

        SceneQueryPool::Lease lease;
        std::map<std::string, InstanceSelector::Entry> entries;
        std::set<std::string> literal;
        for (const InstanceSelector::Entry& entry : bracketed) {
            entries[entry.path] = entry;
            literal.insert(entry.path);
        }
        const SceneNodeAuthoring::PatternFilter filter = [](const PXR_NS::UsdPrim& prim) {
            return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
        };
        const auto addWhole = [&entries](const std::string& path) {
            InstanceSelector::Entry& entry = entries[path];
            entry.path = path;
            entry.all = true;
        };
        const std::pair<const PrimSelector::Reach*, std::pair<const std::string*, PrimPatternCache*>> selectors[] = {
            { &patternReach, { &pattern, &_instanceMatches } },
            { &instancerReach, { &instancerPattern, &_instancerMatches } },
        };
        for (const auto& selector : selectors) {
            const std::string& expression = *selector.second.first;
            if (PrimSelector::isBlank(expression)) {
                continue;
            }
            if (selector.first->literalOnly) {
                // Not matched as a pattern, so that a path to what is not an instancer is reported.
                for (const std::string& path : selector.first->literals) {
                    addWhole(path);
                    literal.insert(path);
                }
                continue;
            }
            SceneNodeAuthoring::PatternMatches found;
            if (!SceneNodeAuthoring::matchPattern(selector.second.second, upstream, expression, args.context, 0, filter, &lease, &found, errorMessage)) {
                return fail();
            }
            if (found.paths.empty()) {
                warn(tr("The pattern \"%1\" selects no loaded point instancer.").arg(QString::fromStdString(expression)).toStdString());
            }
            for (const PXR_NS::SdfPath& path : found.paths) {
                addWhole(path.GetString());
            }
            readPaths.insert(readPaths.end(), selector.first->prefixes.begin(), selector.first->prefixes.end());
        }
        // An instancer with recorded edits is edited whether or not it is selected.
        std::set<std::string> recordedOnly;
        for (const RecordedEdit& edit : recorded) {
            if (!entries.count(edit.instancer)) {
                entries[edit.instancer].path = edit.instancer;
                recordedOnly.insert(edit.instancer);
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

        const auto uniformDelta = [&](double frame) {
            const auto vec = [frame](const KnobDoublePtr& knob) {
                return PXR_NS::GfVec3d(knob->getValueAtTime(frame, 0), knob->getValueAtTime(frame, 1), knob->getValueAtTime(frame, 2));
            };
            const PXR_NS::GfVec3d scale = vec(scaleKnob) * uniformScaleKnob->getValueAtTime(frame);
            const PXR_NS::GfVec3d shear = vec(shearKnob);
            PXR_NS::GfMatrix4d scaleMatrix(1.);
            scaleMatrix.SetScale(scale);
            PXR_NS::GfMatrix4d shearMatrix(1.);
            shearMatrix[1][0] = shear[0];
            shearMatrix[2][0] = shear[1];
            shearMatrix[2][1] = shear[2];
            const PXR_NS::GfMatrix4d rotation = SceneNodeAuthoring::composeRotationMatrix(vec(rotateKnob), rotateOrder);
            PXR_NS::GfMatrix4d translation(1.);
            translation.SetTranslate(vec(translateKnob));
            // Row vectors: the step named first applies first.
            PXR_NS::GfMatrix4d change(1.);
            for (char step : transformOrder) {
                change = change * ((step == 's') ? shearMatrix * scaleMatrix : (step == 'r') ? rotation
                                                                                             : translation);
            }
            PXR_NS::GfMatrix4d pivotPosition(1.);
            pivotPosition.SetTranslate(vec(pivotTranslateKnob));
            const PXR_NS::GfMatrix4d pivot = SceneNodeAuthoring::composeRotationMatrix(vec(pivotRotateKnob), rotateOrder) * pivotPosition;

            return pivot.GetInverse() * change * pivot;
        };

        for (const std::pair<const std::string, InstanceSelector::Entry>& named : entries) {
            const InstanceSelector::Entry& entry = named.second;
            const PXR_NS::SdfPath instancerPath(entry.path);
            readPaths.push_back(entry.path);
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(instancerPath);
            if (!prim) {
                warn(tr("No loaded prim is at %1.").arg(QString::fromStdString(entry.path)).toStdString());
                continue;
            }
            if (!prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                if (literal.count(entry.path)) {
                    return failWith(tr("%1 is not a point instancer.").arg(QString::fromStdString(entry.path)));
                }
                continue;
            }
            if (!skipValidation) {
                bool nested = false;
                for (PXR_NS::UsdPrim parent = prim.GetParent(); parent && !parent.IsPseudoRoot() && !nested; parent = parent.GetParent()) {
                    nested = parent.IsA<PXR_NS::UsdGeomPointInstancer>();
                }
                if (nested || prim.IsInstanceProxy() || prim.IsInPrototype()) {
                    warn(tr("%1 is nested inside another instancer's prototypes or a native instance, and is left unchanged.")
                             .arg(QString::fromStdString(entry.path))
                             .toStdString());
                    continue;
                }
            }

            std::vector<double> editTimes;
            if (useImportFrame) {
                editTimes.push_back(importTime);
            } else {
                editTimes.push_back(times.front());
                if (times.size() > 1) {
                    // Arrays hold between their samples, so edits that do not vary themselves only
                    // change where the input has its own samples.
                    const std::vector<double> authored = PIE::getAuthoredTimes(prim, PXR_NS::GfInterval(times.front(), times.back()));
                    editTimes.insert(editTimes.end(), authored.begin(), authored.end());
                    if (everyFrame) {
                        editTimes.insert(editTimes.end(), times.begin(), times.end());
                    }
                }
                std::sort(editTimes.begin(), editTimes.end());
                editTimes.erase(std::unique(editTimes.begin(), editTimes.end()), editTimes.end());
            }
            fresh->usesFrames = fresh->usesFrames || (editTimes.size() > 1);

            InstanceSelector::TimedIds ids;
            if (!entry.all && !recordedOnly.count(entry.path)) {
                std::vector<PXR_NS::UsdTimeCode> codes;
                for (double time : editTimes) {
                    codes.push_back(PXR_NS::UsdTimeCode(time));
                }
                InstanceSelector::Selection selection;
                if (!InstanceSelector::resolveOverTime(stage, entry, InstanceSelector::eInstanceSetSelected, codes, true, abortedFunc, &selection, &ids, errorMessage)) {
                    return fail();
                }
                for (const std::string& sentence : selection.warnings) {
                    warn(sentence);
                }
            }

            std::vector<const RecordedEdit*> recordedHere;
            for (const RecordedEdit& edit : recorded) {
                if (edit.instancer == entry.path) {
                    recordedHere.push_back(&edit);
                }
            }
            std::size_t missingRecorded = 0;
            std::vector<OutputSlot> firstSlots;

            PIE::EditCollector collector;
            for (std::size_t timeIndex = 0; timeIndex < editTimes.size(); ++timeIndex) {
                if (abortedFunc()) {
                    return abortedFail();
                }
                const double time = editTimes[timeIndex];
                const double frame = frameOf(time);
                PIE::InstanceArrays arrays;
                std::vector<std::string> readWarnings;
                PIE::read(prim, PXR_NS::UsdTimeCode(time), &arrays, &readWarnings);
                for (const std::string& sentence : readWarnings) {
                    warn(sentence);
                }
                const std::vector<std::int64_t> keys = arrays.getKeys();
                std::vector<char> selected(arrays.count, entry.all ? 1 : 0);
                if (!entry.all) {
                    const PXR_NS::VtInt64Array* perTime = ids.perTime.empty() ? nullptr : &ids.perTime[timeIndex];
                    for (std::size_t i = 0; i < arrays.count; ++i) {
                        if (shouldCheckAbort(i) && abortedFunc()) {
                            return abortedFail();
                        }
                        selected[i] = perTime ? std::binary_search(perTime->cbegin(), perTime->cend(), keys[i])
                                              : std::binary_search(ids.all.begin(), ids.all.end(), keys[i]);
                    }
                }
                std::vector<std::size_t> instances;
                for (std::size_t i = 0; i < arrays.count; ++i) {
                    if (selected[i]) {
                        instances.push_back(i);
                    }
                }
                const PIE::KeyIndex keyIndex(arrays);
                {
                    std::size_t missing = 0;
                    for (const RecordedEdit* edit : recordedHere) {
                        missing += (keyIndex.find(edit->key) == PIE::KeyIndex::npos) ? 1 : 0;
                    }
                    missingRecorded = std::max(missingRecorded, missing);
                }

                GeoDetailConstPtr detail;
                if (usesGeometry && !getGeometry(frame, &detail)) {
                    return aborted() ? abortedFail() : fail();
                }
                // Points matched for the transform and for the properties, each through its own group.
                const auto matchPoints = [&](const std::string& groupName,
                                             GeometryMatch* match) {
                    const GeoElementGroup* members = nullptr;
                    if (!groupName.empty()) {
                        members = detail->findGroup(eGeoAttribClassPoint, groupName);
                        if (!members) {
                            *errorMessage = tr("The External Geometry has no point group named %1.").arg(QString::fromStdString(groupName)).toStdString();

                            return false;
                        }
                    }
                    const GeoAttribute* idAttribute = nullptr;
                    if (matchByID) {
                        idAttribute = detail->findAttribute(eGeoAttribClassPoint, "id");
                        if (!idAttribute || !isNumeric(*idAttribute) || (idAttribute->tupleSize() != 1)) {
                            *errorMessage = tr("Match By ID is on, but the External Geometry has no integer point attribute named id.").toStdString();

                            return false;
                        }
                    }
                    std::vector<char> taken(arrays.count, 0);
                    const GeoIndex count = detail->pointCount();
                    for (GeoIndex i = 0; i < count; ++i) {
                        if (shouldCheckAbort((std::size_t)i) && abortedFunc()) {
                            errorMessage->clear();

                            return false;
                        }
                        const GeoOffset offset = detail->pointMap().offsetFromIndex(i);
                        if (members && !members->contains(offset)) {
                            continue;
                        }
                        std::size_t instance = PIE::KeyIndex::npos;
                        if (idAttribute) {
                            instance = keyIndex.find((std::int64_t)std::llround(getComponent(*idAttribute, (std::size_t)offset, 0)));
                        } else if ((std::size_t)i < arrays.count) {
                            instance = (std::size_t)i;
                        }
                        if (instance == PIE::KeyIndex::npos) {
                            ++match->unmatched;
                            continue;
                        }
                        if (!selected[instance]) {
                            continue;
                        }
                        if (taken[instance]) {
                            match->extraInstances.push_back(instance);
                            match->extraPoints.push_back(offset);
                        } else {
                            taken[instance] = 1;
                            match->instances.push_back(instance);
                            match->points.push_back(offset);
                        }
                    }

                    return true;
                };
                GeometryMatch transformMatch;
                GeometryMatch propertyMatch;
                if (detail) {
                    if ((geometryTransforms && !matchPoints(transformGroup, &transformMatch)) || (geometryRows && !matchPoints(group, &propertyMatch))) {
                        return errorMessage->empty() ? abortedFail() : fail();
                    }
                    const std::size_t unmatched = std::max(transformMatch.unmatched, propertyMatch.unmatched);
                    if (unmatched) {
                        warn(tr("%1 points of the External Geometry match no instance of %2.").arg((qulonglong)unmatched).arg(QString::fromStdString(entry.path)).toStdString());
                    }
                }

                const auto findArray = [&](const PropertyRow& row) -> PIE::InstanceArray* {
                    PIE::InstanceArray* array = arrays.find(row.arrayName);
                    if (!array) {
                        array = PIE::findOrAdd(&arrays, row.arrayName, row.typeName, errorMessage);
                    }

                    return array;
                };
                const auto applyGeometryTransforms = [&](const std::vector<std::size_t>& targets,
                                                         const std::vector<GeoOffset>& points) {
                    if (targets.empty()) {
                        return true;
                    }
                    const std::vector<PIE::InstanceTransform> placed = readTransforms(*detail, points);
                    PIE::setTransforms(&arrays, targets, placed);
                    static const std::pair<const char*, PXR_NS::TfToken> motions[] = {
                        { "v", PXR_NS::UsdGeomTokens->velocities },
                        { "w", PXR_NS::UsdGeomTokens->angularVelocities },
                        { "accel", PXR_NS::UsdGeomTokens->accelerations },
                    };
                    for (const std::pair<const char*, PXR_NS::TfToken>& motion : motions) {
                        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPoint, motion.first);
                        std::vector<double> values;
                        if (!attribute || !readPointValues(*attribute, points, 3, &values)) {
                            continue;
                        }
                        PIE::InstanceArray* array = arrays.find(motion.second);
                        if (!array) {
                            array = PIE::findOrAdd(&arrays, motion.second, PXR_NS::SdfValueTypeNames->Vector3fArray, errorMessage);
                        }
                        if (!array) {
                            return false;
                        }
                        PIE::setComponents(array, targets, values, false);
                    }

                    return true;
                };
                const auto applyGeometryRows = [&](const std::vector<std::size_t>& targets,
                                                   const std::vector<GeoOffset>& points) {
                    if (targets.empty()) {
                        return true;
                    }
                    for (const PropertyRow& row : rows) {
                        if (row.mode != eModifyUsingExternalGeometry) {
                            continue;
                        }
                        const std::string attributeName = getPointAttributeName(row.arrayName);
                        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPoint, attributeName);
                        if (!attribute) {
                            warn(tr("The External Geometry has no point attribute %1 for the property %2.")
                                     .arg(QString::fromStdString(attributeName))
                                     .arg(QString::fromStdString(row.name))
                                     .toStdString());
                            continue;
                        }
                        PIE::InstanceArray* array = findArray(row);
                        if (!array) {
                            return false;
                        }
                        const int components = PIE::getComponentCount(array->typeName) * array->elementSize;
                        std::vector<double> values;
                        if (PIE::isTextType(array->typeName) || !readPointValues(*attribute, points, components, &values)) {
                            *errorMessage = tr("The point attribute %1 does not hold %2 numbers per point, as the property %3 needs.")
                                                .arg(QString::fromStdString(attributeName))
                                                .arg(components)
                                                .arg(QString::fromStdString(row.name))
                                                .toStdString();

                            return false;
                        }
                        PIE::setComponents(array, targets, values, false);
                    }

                    return true;
                };
                // Runs a compiled snippet over the instances as points; out holds them after.
                const auto runSnippet = [&](const GeoKernelCook::Compiled& compiled,
                                            const GeoDetail& points,
                                            GeoDetail* out) {
                    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, frame, args.view);
                    GeoKernelRunOptions options;
                    GeoKernelCook::fillRunOptions(*this, frame, eGeoAttribClassPoint, std::string(), parameters, &options);
                    options.aborted = abortedFunc;
                    const GeoDetail* inputs[1] = { &points };
                    GeoKernelRunResult result = geoKernelRun(*compiled.program, eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs, 1), options);
                    if (result.status == KernelRunStatus::eAborted) {
                        errorMessage->clear();

                        return false;
                    }
                    if (result.status != KernelRunStatus::eDone) {
                        *errorMessage = tr("The snippet failed: %1").arg(QString::fromStdString(result.error)).toStdString();

                        return false;
                    }
                    if (result.detail.pointCount() != points.pointCount()) {
                        *errorMessage = tr("The snippet added or removed points; it must keep one point per instance.").toStdString();

                        return false;
                    }
                    *out = std::move(result.detail);

                    return true;
                };

                if (transforms && (transformMode == eModifyUsingRecordedEdits)) {
                    std::vector<std::size_t> targets;
                    std::vector<PXR_NS::GfMatrix4d> deltas;
                    for (const RecordedEdit* edit : recordedHere) {
                        if (edit->duplicate) {
                            continue;
                        }
                        const std::size_t index = keyIndex.find(edit->key);
                        if (index == PIE::KeyIndex::npos) {
                            continue;
                        }
                        PXR_NS::GfMatrix4d delta;
                        for (int r = 0; r < 4; ++r) {
                            for (int c = 0; c < 4; ++c) {
                                delta[r][c] = edit->delta[r * 4 + c];
                            }
                        }
                        targets.push_back(index);
                        deltas.push_back(delta);
                    }
                    PIE::transformInstances(&arrays, targets, deltas);
                } else if (geometryTransforms) {
                    if (!applyGeometryTransforms(transformMatch.instances, transformMatch.points)) {
                        return fail();
                    }
                } else if (transforms && (transformMode == eModifyUsingUniformValues) && !instances.empty()) {
                    const PXR_NS::GfMatrix4d delta = uniformDelta(frame);
                    if (delta != PXR_NS::GfMatrix4d(1.)) {
                        PIE::transformInstances(&arrays, instances, delta);
                    }
                }

                if (usesSnippet && !instances.empty()) {
                    std::vector<PXR_NS::TfToken> written;
                    for (const PropertyRow& row : rows) {
                        if (row.mode != eModifyUsingSnippet) {
                            continue;
                        }
                        PIE::InstanceArray* array = findArray(row);
                        if (!array) {
                            return fail();
                        }
                        written.push_back(row.arrayName);
                    }
                    if (snippetTransforms) {
                        written.insert(written.end(), { PXR_NS::UsdGeomTokens->protoIndices, PXR_NS::UsdGeomTokens->velocities, PXR_NS::UsdGeomTokens->angularVelocities, PXR_NS::UsdGeomTokens->accelerations });
                    }
                    const std::vector<BoundArray> bound = getBindableArrays(arrays);
                    const GeoDetail points = buildPoints(arrays, instances, bound, keys);
                    GeoDetail out;
                    if (!runSnippet(*program, points, &out)) {
                        return errorMessage->empty() ? abortedFail() : fail();
                    }
                    if (snippetTransforms) {
                        const InstanceFrames before = getInstanceFrames(arrays, instances);
                        std::vector<double> positions;
                        std::vector<double> orientations;
                        std::vector<double> scales;
                        const bool hasPositions = readAllPoints(out, "P", 3, &positions);
                        const bool hasOrientations = readAllPoints(out, "orient", 4, &orientations);
                        const bool hasScales = readAllPoints(out, "scale", 3, &scales);
                        std::vector<std::size_t> changed;
                        std::vector<PIE::InstanceTransform> placed;
                        for (std::size_t k = 0; k < instances.size(); ++k) {
                            PIE::InstanceTransform t;
                            const auto differs = [](const std::vector<double>& a,
                                                    const std::vector<double>& b,
                                                    std::size_t at,
                                                    std::size_t n) {
                                for (std::size_t c = 0; c < n; ++c) {
                                    // The kernel's float storage rounds what it did not write.
                                    if (std::fabs(a[at + c] - b[at + c]) > 1e-6 * std::max(1., std::fabs(b[at + c]))) {
                                        return true;
                                    }
                                }

                                return false;
                            };
                            if (hasPositions && differs(positions, before.positions, k * 3, 3)) {
                                t.position = PXR_NS::GfVec3d(positions[k * 3], positions[k * 3 + 1], positions[k * 3 + 2]);
                            }
                            if (hasOrientations && differs(orientations, before.orientations, k * 4, 4)) {
                                t.orientation = PXR_NS::GfQuatd(orientations[k * 4 + 3], orientations[k * 4], orientations[k * 4 + 1], orientations[k * 4 + 2]);
                            }
                            if (hasScales && differs(scales, before.scales, k * 3, 3)) {
                                t.scale = PXR_NS::GfVec3d(scales[k * 3], scales[k * 3 + 1], scales[k * 3 + 2]);
                            }
                            if (t.position || t.orientation || t.scale) {
                                changed.push_back(instances[k]);
                                placed.push_back(t);
                            }
                        }
                        PIE::setTransforms(&arrays, changed, placed);
                    }
                    std::set<std::string> taken;
                    if (snippetTransforms) {
                        taken = { "P", "orient", "scale" };
                    }
                    for (const PXR_NS::TfToken& name : written) {
                        PIE::InstanceArray* array = arrays.find(name);
                        if (!array || PIE::isTextType(array->typeName) || (array->elementSize != 1)) {
                            continue;
                        }
                        taken.insert(getPointAttributeName(name));
                        std::vector<double> values;
                        if (readAllPoints(out, getPointAttributeName(name), PIE::getComponentCount(array->typeName), &values)) {
                            PIE::setComponents(array, instances, values, false);
                        }
                    }
                    QStringList ignored;
                    for (const std::string& name : snippetWrites) {
                        if (!taken.count(name)) {
                            ignored.push_back(QString::fromUtf8("@") + QString::fromStdString(name));
                        }
                    }
                    if (!ignored.isEmpty()) {
                        warn(tr("The snippet writes %1 on %2, which is not written back: only the transform with the "
                                "transform's Modify Using at Snippet, and Properties rows whose Modify Using is Snippet, are.")
                                 .arg(ignored.join(QString::fromUtf8(", ")))
                                 .arg(QString::fromStdString(entry.path))
                                 .toStdString());
                    }
                }

                if (geometryRows && !applyGeometryRows(propertyMatch.instances, propertyMatch.points)) {
                    return fail();
                }
                for (const PropertyRow& row : rows) {
                    if ((row.mode != eModifyUsingUniformValues) || instances.empty()) {
                        continue;
                    }
                    PIE::InstanceArray* array = findArray(row);
                    if (!array) {
                        return fail();
                    }
                    if (PIE::isTextType(array->typeName)) {
                        PIE::setText(array, instances, row.value);
                        continue;
                    }
                    const int components = PIE::getComponentCount(array->typeName);
                    if (row.useSnippet) {
                        if (array->elementSize != 1) {
                            return failWith(tr("The property %1 holds several values per instance, which a snippet cannot set.").arg(QString::fromStdString(row.name)));
                        }
                        BoundArray value;
                        value.arrayName = row.arrayName;
                        value.attribute = "value";
                        value.components = components;
                        std::vector<BoundArray> bound = getBindableArrays(arrays);
                        bound.erase(std::remove_if(bound.begin(), bound.end(), [](const BoundArray& b) { return b.attribute == "value"; }), bound.end());
                        bound.push_back(value);
                        const GeoDetail points = buildPoints(arrays, instances, bound, keys);
                        GeoDetail out;
                        if (!runSnippet(*row.program, points, &out)) {
                            return errorMessage->empty() ? abortedFail() : fail();
                        }
                        std::vector<double> values;
                        if (readAllPoints(out, "value", components, &values)) {
                            PIE::setComponents(array, instances, values, false);
                        }
                        continue;
                    }
                    std::vector<double> values;
                    if (!parseNumbers(row.value, &values) || values.empty()) {
                        return failWith(tr("The value \"%1\" of the property %2 is not a list of numbers.")
                                            .arg(QString::fromStdString(row.value))
                                            .arg(QString::fromStdString(row.name)));
                    }
                    if (values.size() == 1) {
                        values.assign((std::size_t)components, values.front());
                    }
                    if ((int)values.size() != components) {
                        return failWith(tr("The value of the property %1 has %2 numbers; its type holds %3.")
                                            .arg(QString::fromStdString(row.name))
                                            .arg((int)values.size())
                                            .arg(components));
                    }
                    PIE::setComponents(array, instances, values, true);
                }

                std::vector<char> erased;
                const double pruneValue = ((pruneMethod == ePruneMethodHide) || (pruneMethod == ePruneMethodDelete)) ? pruneKnob->getValueAtTime(frame) : 0.;
                if (pruneMethod == ePruneMethodHide) {
                    PIE::setHidden(&arrays, instances, pruneValue != 0.);
                } else if ((pruneMethod == ePruneMethodDelete) && (pruneValue != 0.) && !instances.empty()) {
                    erased = selected;
                } else if (pruneMethod == ePruneMethodRecordedEdits) {
                    std::vector<std::size_t> hidden;
                    for (const RecordedEdit* edit : recordedHere) {
                        const std::size_t index = (edit->prune == eRecordedPruneNone) ? PIE::KeyIndex::npos : keyIndex.find(edit->key);
                        if (index == PIE::KeyIndex::npos) {
                            continue;
                        }
                        if (edit->prune == eRecordedPruneHide) {
                            hidden.push_back(index);
                        } else {
                            erased.resize(arrays.count, 0);
                            erased[index] = 1;
                        }
                    }
                    PIE::setHidden(&arrays, hidden, true);
                }

                std::vector<std::size_t> geometrySources;
                std::vector<GeoOffset> geometryPoints;
                std::vector<std::size_t> recordedSources;
                struct RecordedCopy {
                    PXR_NS::GfMatrix4d delta;
                    std::int64_t key = 0;
                    int ordinal = 0;
                };
                std::vector<RecordedCopy> recordedCopies;
                if (addDuplicates && geometryTransforms) {
                    geometrySources = transformMatch.extraInstances;
                    geometryPoints = transformMatch.extraPoints;
                }
                if (addDuplicates) {
                    std::map<std::int64_t, int> ordinals;
                    for (const RecordedEdit* edit : recordedHere) {
                        if (!edit->duplicate) {
                            continue;
                        }
                        const int ordinal = ordinals[edit->key]++;
                        const std::size_t index = keyIndex.find(edit->key);
                        if (index == PIE::KeyIndex::npos) {
                            continue;
                        }
                        PXR_NS::GfMatrix4d delta;
                        for (int r = 0; r < 4; ++r) {
                            for (int c = 0; c < 4; ++c) {
                                delta[r][c] = edit->delta[r * 4 + c];
                            }
                        }
                        recordedSources.push_back(index);
                        recordedCopies.push_back(RecordedCopy { delta, edit->key, ordinal });
                    }
                }

                // Deletions first, then the copies of what is left.
                if (std::find(erased.begin(), erased.end(), (char)1) != erased.end()) {
                    std::vector<std::size_t> remap(arrays.count, PIE::KeyIndex::npos);
                    std::size_t next = 0;
                    for (std::size_t i = 0; i < arrays.count; ++i) {
                        if (!erased[i]) {
                            remap[i] = next++;
                        }
                    }
                    PIE::erase(&arrays, erased);
                    const auto keepLive = [&remap](std::vector<std::size_t>* sources,
                                                   auto* paired) {
                        std::size_t kept = 0;
                        for (std::size_t k = 0; k < sources->size(); ++k) {
                            const std::size_t now = remap[(*sources)[k]];
                            if (now == PIE::KeyIndex::npos) {
                                continue;
                            }
                            (*sources)[kept] = now;
                            (*paired)[kept] = (*paired)[k];
                            ++kept;
                        }
                        sources->resize(kept);
                        paired->resize(kept);
                    };
                    keepLive(&geometrySources, &geometryPoints);
                    keepLive(&recordedSources, &recordedCopies);
                }
                if (timeIndex == 0) {
                    for (std::size_t i = 0; i < keys.size(); ++i) {
                        if (erased.empty() || !erased[i]) {
                            firstSlots.push_back(OutputSlot { keys[i], -1 });
                        }
                    }
                    for (std::size_t source : geometrySources) {
                        firstSlots.push_back(OutputSlot { (std::int64_t)source, -2 });
                    }
                    for (const RecordedCopy& copy : recordedCopies) {
                        firstSlots.push_back(OutputSlot { copy.key, copy.ordinal });
                    }
                }
                if (!geometrySources.empty()) {
                    const std::size_t first = PIE::duplicate(&arrays, geometrySources);
                    std::vector<std::size_t> copies(geometrySources.size());
                    for (std::size_t k = 0; k < copies.size(); ++k) {
                        copies[k] = first + k;
                    }
                    if (!applyGeometryTransforms(copies, geometryPoints)) {
                        return fail();
                    }
                    // A copy takes the properties of the point that placed it.
                    if (geometryRows && !applyGeometryRows(copies, geometryPoints)) {
                        return fail();
                    }
                }
                if (!recordedSources.empty()) {
                    const std::size_t first = PIE::duplicate(&arrays, recordedSources);
                    std::vector<std::size_t> copies(recordedSources.size());
                    for (std::size_t k = 0; k < copies.size(); ++k) {
                        copies[k] = first + k;
                    }
                    std::vector<PXR_NS::GfMatrix4d> recordedDeltas;
                    recordedDeltas.reserve(recordedCopies.size());
                    for (const RecordedCopy& copy : recordedCopies) {
                        recordedDeltas.push_back(copy.delta);
                    }
                    PIE::transformInstances(&arrays, copies, recordedDeltas);
                }

                collector.add(time, arrays);
            }
            if (missingRecorded) {
                warn(tr("%1 recorded edits on %2 name instances it does not have; they are kept.")
                         .arg((qulonglong)missingRecorded)
                         .arg(QString::fromStdString(entry.path))
                         .toStdString());
            }
            fresh->slots[entry.path] = std::move(firstSlots);
            const bool hasExtent = PXR_NS::UsdGeomPointInstancer(prim).GetExtentAttr().HasAuthoredValue();
            PIE::InstancerEdit edit = collector.finish(instancerPath, hasExtent);
            if (!edit.attributes.empty() || edit.authorsInvisibleIds) {
                fresh->instancers.push_back(std::move(edit));
            }
        }

        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        fresh->digest = computeDigest(*fresh);
        plan = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            _imp->readCache.store(readKey, plan);
        }
    }
    {
        std::lock_guard<std::mutex> lock(_imp->planMutex);
        _imp->lastPlan = plan;
    }

    std::string warning;
    if (unreadableEdits) {
        warning = tr("%1 recorded edit rows could not be read and are ignored.").arg((qulonglong)unreadableEdits).toStdString();
    }
    for (const std::string& sentence : plan->warnings) {
        if (!warning.empty()) {
            warning += '\n';
        }
        warning += sentence;
    }
    if (plan->instancers.empty()) {
        return passThrough(warning);
    }

    const SceneLayerMemo::AuthorFunc author = [plan](const SceneLayerEdit& edit,
                                                     std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        PXR_NS::SdfChangeBlock changes;
        for (const PIE::InstancerEdit& instancerEdit : plan->instancers) {
            if (!PIE::author(edit.layer, instancerEdit, error)) {
                return false;
            }
        }

        return true;
    };

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(plan->digest);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = plan->usesFrames;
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
} // USDModifyPointInstances::renderScene

NATRON_NAMESPACE_EXIT
