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

#include "SceneExpressionQuery.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QObject>
#include <QThread>
#include <QThreadPool>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/gf/matrix2d.h>
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/usd/sdf/timeCode.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/resolveInfo.h>
#include <pxr/usd/usdGeom/primvar.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace Pxr = PXR_NS;

SceneExpressionValue
SceneExpressionValue::missing()
{
    return SceneExpressionValue();
}

SceneExpressionValue
SceneExpressionValue::none()
{
    SceneExpressionValue v;
    v.type = eTypeNone;

    return v;
}

SceneExpressionValue
SceneExpressionValue::fromBool(bool value)
{
    SceneExpressionValue v;
    v.type = eTypeBool;
    v.boolValue = value;

    return v;
}

SceneExpressionValue
SceneExpressionValue::fromInt(long long value)
{
    SceneExpressionValue v;
    v.type = eTypeInt;
    v.intValue = value;

    return v;
}

SceneExpressionValue
SceneExpressionValue::fromUnsignedInt(unsigned long long value)
{
    SceneExpressionValue v;
    v.type = eTypeUnsignedInt;
    v.uintValue = value;

    return v;
}

SceneExpressionValue
SceneExpressionValue::fromDouble(double value)
{
    SceneExpressionValue v;
    v.type = eTypeDouble;
    v.doubleValue = value;

    return v;
}

SceneExpressionValue
SceneExpressionValue::fromString(const std::string& value)
{
    SceneExpressionValue v;
    v.type = eTypeString;
    v.stringValue = value;

    return v;
}

SceneExpressionValue
SceneExpressionValue::tupleOf(const std::vector<double>& values)
{
    SceneExpressionValue v;
    v.type = eTypeTuple;
    v.items.reserve(values.size());
    for (double d : values) {
        v.items.push_back(fromDouble(d));
    }

    return v;
}

SceneExpressionValue
SceneExpressionValue::listOfStrings(const std::vector<std::string>& values)
{
    SceneExpressionValue v;
    v.type = eTypeList;
    v.items.reserve(values.size());
    for (const std::string& s : values) {
        v.items.push_back(fromString(s));
    }

    return v;
}

bool
SceneExpressionValue::operator==(const SceneExpressionValue& other) const
{
    if (type != other.type) {
        return false;
    }
    switch (type) {
    case eTypeMissing:
    case eTypeNone:
        return true;
    case eTypeBool:
        return boolValue == other.boolValue;
    case eTypeInt:
        return intValue == other.intValue;
    case eTypeUnsignedInt:
        return uintValue == other.uintValue;
    case eTypeDouble:
        return doubleValue == other.doubleValue;
    case eTypeString:
        return stringValue == other.stringValue;
    case eTypeTuple:
    case eTypeList:
        return items == other.items;
    }

    return false;
}

namespace SceneExpressionQuery {

bool
LoadPath::operator<(const LoadPath& other) const
{
    if (path != other.path) {
        return path < other.path;
    }

    return descendants < other.descendants;
}

bool
LoadPath::operator==(const LoadPath& other) const
{
    return (path == other.path) && (descendants == other.descendants);
}

void
addLoadPaths(std::vector<LoadPath>* loadPaths,
             const std::vector<std::string>& paths,
             bool descendants)
{
    for (const std::string& path : paths) {
        std::vector<LoadPath>::iterator found = std::find_if(loadPaths->begin(), loadPaths->end(), [&path](const LoadPath& p) { return p.path == path; });
        if (found != loadPaths->end()) {
            found->descendants = found->descendants || descendants;
        } else {
            LoadPath added;
            added.path = path;
            added.descendants = descendants;
            loadPaths->push_back(added);
        }
    }
    std::sort(loadPaths->begin(), loadPaths->end());
}

SceneLoadSetPtr
makeLoadSet(const std::vector<LoadPath>& loadPaths)
{
    const SceneLoadSetPtr nothing = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());

    if (loadPaths.empty()) {
        return nothing;
    }
    std::vector<std::string> paths;
    paths.reserve(loadPaths.size());
    for (const LoadPath& p : loadPaths) {
        paths.push_back(p.path);
    }
    const SceneLoadSetPtr onPaths = SceneLoadSet::withPaths(nothing, paths);
    std::vector<SceneLoadSet::Entry> entries;
    if (onPaths) {
        entries = onPaths->getEntries();
    }
    // Later entries for a path replace earlier ones, so these widen the eRuleOnly withPaths() set.
    for (const LoadPath& p : loadPaths) {
        if (p.descendants) {
            SceneLoadSet::Entry entry;
            entry.path = p.path;
            entry.rule = SceneLoadSet::eRuleAll;
            entries.push_back(entry);
        }
    }

    return SceneLoadSet::minimal(entries);
}

namespace {

    const char* const kGoneMessage = "The node no longer exists.";
    const char* const kAbortedMessage = "The scene query was aborted.";

    U64
    queryContextId()
    {
        static const U64 id = SceneEvaluationContext::makeId();

        return id;
    }

    std::atomic<std::size_t> gNumBorrows { 0 };

    bool
    onMainThread()
    {
        return QCoreApplication::instance() && (QThread::currentThread() == QCoreApplication::instance()->thread());
    }

    thread_local int tNonBlockingDepth = 0;
    thread_local bool tPending = false;
    thread_local const KnobHolder* tReader = nullptr;

    SceneExpressionValue
    identityMatrix()
    {
        std::vector<double> m(16, 0.);
        m[0] = m[5] = m[10] = m[15] = 1.;

        return SceneExpressionValue::tupleOf(m);
    }

    SceneExpressionValue
    triple(double x,
           double y,
           double z)
    {
        return SceneExpressionValue::tupleOf(std::vector<double> { x, y, z });
    }

    SceneExpressionValue
    matrixValue(const Pxr::GfMatrix4d& m)
    {
        std::vector<double> values;
        values.reserve(16);
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                values.push_back(m[i][j]);
            }
        }

        return SceneExpressionValue::tupleOf(values);
    }

    SceneExpressionValue
    rangeValue(const Pxr::GfRange3d& range)
    {
        SceneExpressionValue v;
        v.type = SceneExpressionValue::eTypeTuple;
        v.items.push_back(triple(range.GetMin()[0], range.GetMin()[1], range.GetMin()[2]));
        v.items.push_back(triple(range.GetMax()[0], range.GetMax()[1], range.GetMax()[2]));

        return v;
    }

    // Value conversion from what an attribute or metadata holds.

    SceneExpressionValue convert(bool v) { return SceneExpressionValue::fromBool(v); }
    SceneExpressionValue convert(unsigned char v) { return SceneExpressionValue::fromInt(v); }
    SceneExpressionValue convert(int v) { return SceneExpressionValue::fromInt(v); }
    SceneExpressionValue convert(unsigned int v) { return SceneExpressionValue::fromInt(v); }
    SceneExpressionValue convert(int64_t v) { return SceneExpressionValue::fromInt((long long)v); }
    SceneExpressionValue convert(uint64_t v) { return SceneExpressionValue::fromUnsignedInt(v); }
    SceneExpressionValue convert(Pxr::GfHalf v) { return SceneExpressionValue::fromDouble((double)(float)v); }
    SceneExpressionValue convert(float v) { return SceneExpressionValue::fromDouble(v); }
    SceneExpressionValue convert(double v) { return SceneExpressionValue::fromDouble(v); }
    SceneExpressionValue convert(const std::string& v) { return SceneExpressionValue::fromString(v); }
    SceneExpressionValue convert(const Pxr::TfToken& v) { return SceneExpressionValue::fromString(v.GetString()); }
    SceneExpressionValue convert(const Pxr::SdfTimeCode& v) { return SceneExpressionValue::fromDouble(v.GetValue()); }

    SceneExpressionValue
    convert(const Pxr::SdfAssetPath& v)
    {
        return SceneExpressionValue::fromString(v.GetResolvedPath().empty() ? v.GetAssetPath() : v.GetResolvedPath());
    }

    template <typename V>
    SceneExpressionValue
    vectorValue(const V& v)
    {
        std::vector<double> values;
        for (std::size_t i = 0; i < V::dimension; ++i) {
            values.push_back((double)v[i]);
        }

        return SceneExpressionValue::tupleOf(values);
    }

    template <typename Q>
    SceneExpressionValue
    quaternionValue(const Q& q)
    {
        return SceneExpressionValue::tupleOf(std::vector<double> { (double)q.GetReal(), (double)q.GetImaginary()[0], (double)q.GetImaginary()[1], (double)q.GetImaginary()[2] });
    }

    template <typename M>
    SceneExpressionValue
    matrixOf(const M& m)
    {
        std::vector<double> values;
        for (std::size_t i = 0; i < M::numRows; ++i) {
            for (std::size_t j = 0; j < M::numColumns; ++j) {
                values.push_back(m[i][j]);
            }
        }

        return SceneExpressionValue::tupleOf(values);
    }

    SceneExpressionValue convert(const Pxr::GfVec2d& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec3d& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec4d& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec2f& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec3f& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec4f& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec2h& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec3h& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec4h& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec2i& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec3i& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfVec4i& v) { return vectorValue(v); }
    SceneExpressionValue convert(const Pxr::GfQuatd& v) { return quaternionValue(v); }
    SceneExpressionValue convert(const Pxr::GfQuatf& v) { return quaternionValue(v); }
    SceneExpressionValue convert(const Pxr::GfQuath& v) { return quaternionValue(v); }
    SceneExpressionValue convert(const Pxr::GfMatrix2d& v) { return matrixOf(v); }
    SceneExpressionValue convert(const Pxr::GfMatrix3d& v) { return matrixOf(v); }
    SceneExpressionValue convert(const Pxr::GfMatrix4d& v) { return matrixOf(v); }

    template <typename T>
    bool
    convertHeld(const Pxr::VtValue& value,
                SceneExpressionValue* out)
    {
        if (value.IsHolding<T>()) {
            *out = convert(value.UncheckedGet<T>());

            return true;
        }
        if (value.IsHolding<Pxr::VtArray<T>>()) {
            const Pxr::VtArray<T>& array = value.UncheckedGet<Pxr::VtArray<T>>();
            out->type = SceneExpressionValue::eTypeList;
            out->items.clear();
            out->items.reserve(array.size());
            for (const T& element : array) {
                out->items.push_back(convert(element));
            }

            return true;
        }

        return false;
    }

    bool
    toValue(const Pxr::VtValue& value,
            SceneExpressionValue* out)
    {
        return convertHeld<bool>(value, out) || convertHeld<unsigned char>(value, out) || convertHeld<int>(value, out) || convertHeld<unsigned int>(value, out) || convertHeld<int64_t>(value, out) || convertHeld<uint64_t>(value, out) || convertHeld<Pxr::GfHalf>(value, out) || convertHeld<float>(value, out) || convertHeld<double>(value, out) || convertHeld<std::string>(value, out) || convertHeld<Pxr::TfToken>(value, out) || convertHeld<Pxr::SdfAssetPath>(value, out) || convertHeld<Pxr::SdfTimeCode>(value, out) || convertHeld<Pxr::GfVec2d>(value, out) || convertHeld<Pxr::GfVec3d>(value, out) || convertHeld<Pxr::GfVec4d>(value, out) || convertHeld<Pxr::GfVec2f>(value, out) || convertHeld<Pxr::GfVec3f>(value, out) || convertHeld<Pxr::GfVec4f>(value, out) || convertHeld<Pxr::GfVec2h>(value, out) || convertHeld<Pxr::GfVec3h>(value, out) || convertHeld<Pxr::GfVec4h>(value, out) || convertHeld<Pxr::GfVec2i>(value, out) || convertHeld<Pxr::GfVec3i>(value, out) || convertHeld<Pxr::GfVec4i>(value, out) || convertHeld<Pxr::GfQuatd>(value, out) || convertHeld<Pxr::GfQuatf>(value, out) || convertHeld<Pxr::GfQuath>(value, out) || convertHeld<Pxr::GfMatrix2d>(value, out) || convertHeld<Pxr::GfMatrix3d>(value, out) || convertHeld<Pxr::GfMatrix4d>(value, out);
    }

    Outcome
    valueOutcome(const SceneExpressionValue& value)
    {
        Outcome outcome;
        outcome.value = value;

        return outcome;
    }

    Outcome
    errorOutcome(ErrorEnum error,
                 const std::string& message)
    {
        Outcome outcome;
        outcome.error = error;
        outcome.message = message;

        return outcome;
    }

    Outcome
    convertedOutcome(const Pxr::VtValue& value,
                     const std::string& typeName)
    {
        SceneExpressionValue converted;

        if (!toValue(value, &converted)) {
            return errorOutcome(eErrorType, "A value of type " + typeName + " has no Python form.");
        }

        return valueOutcome(converted);
    }

    Pxr::SdfPath
    primPathOf(const std::string& text)
    {
        if (text.empty() || (text[0] != '/') || !Pxr::SdfPath::IsValidPathString(text)) {
            return Pxr::SdfPath();
        }
        const Pxr::SdfPath path(text);
        if (!path.IsAbsoluteRootOrPrimPath()) {
            return Pxr::SdfPath();
        }

        return path;
    }

    Pxr::UsdPrim
    existingPrim(const Pxr::UsdStageRefPtr& stage,
                 const std::string& text)
    {
        const Pxr::SdfPath path = primPathOf(text);
        if (!stage || path.IsEmpty()) {
            return Pxr::UsdPrim();
        }
        Pxr::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsDefined()) {
            return Pxr::UsdPrim();
        }

        return prim;
    }

    bool
    eulerAxes(const std::string& order,
              int indices[3])
    {
        if (order.size() != 3) {
            return false;
        }
        bool seen[3] = { false, false, false };
        for (int i = 0; i < 3; ++i) {
            const char c = order[i];
            const int index = (c == 'X' || c == 'x') ? 0 : (c == 'Y' || c == 'y') ? 1
                : (c == 'Z' || c == 'z')                                          ? 2
                                                                                  : -1;
            if ((index < 0) || seen[index]) {
                return false;
            }
            seen[index] = true;
            indices[i] = index;
        }

        return true;
    }

    Pxr::GfVec3d
    axisVector(int index)
    {
        return (index == 0) ? Pxr::GfVec3d::XAxis() : (index == 1) ? Pxr::GfVec3d::YAxis()
                                                                   : Pxr::GfVec3d::ZAxis();
    }

    bool
    purposeTokens(const std::vector<std::string>& purposes,
                  Pxr::TfTokenVector* tokens,
                  std::string* bad)
    {
        if (purposes.empty()) {
            tokens->push_back(Pxr::UsdGeomTokens->default_);

            return true;
        }
        for (const std::string& p : purposes) {
            if ((p != "default") && (p != "render") && (p != "proxy") && (p != "guide")) {
                *bad = p;

                return false;
            }
            tokens->push_back(Pxr::TfToken(p));
        }

        return true;
    }

    const char*
    sourceName(Pxr::UsdResolveInfoSource source)
    {
        switch (source) {
        case Pxr::UsdResolveInfoSourceFallback:
            return "fallback";
        case Pxr::UsdResolveInfoSourceDefault:
            return "default";
        case Pxr::UsdResolveInfoSourceTimeSamples:
            return "timeSamples";
        case Pxr::UsdResolveInfoSourceValueClips:
            return "valueClips";
        case Pxr::UsdResolveInfoSourceSpline:
            return "spline";
        default:
            return "none";
        }
    }

    class Answerer {
    public:
        Answerer(const Request& request,
                 const Pxr::UsdStageRefPtr& stage,
                 double timeCode,
                 double framesPerSecond,
                 double timeCodesPerSecond)
            : _r(request)
            , _stage(stage)
            , _time(timeCode)
            , _fps(framesPerSecond)
            , _tcps(timeCodesPerSecond)
            , _xforms(Pxr::UsdTimeCode(timeCode))
        {
        }

        Outcome answer();

    private:
        // The prim's matrix in the requested space; false when a prim it needs is missing.
        bool spaceMatrix(const Pxr::UsdPrim& prim,
                         const std::string& space,
                         const std::string& relativeTo,
                         Pxr::GfMatrix4d* matrix,
                         std::string* badSpace);

        Outcome attributeAnswer(const Pxr::UsdPrim& prim);

        Outcome cameraAnswer(const Pxr::UsdPrim& prim);

        const Request& _r;
        Pxr::UsdStageRefPtr _stage;
        Pxr::UsdTimeCode _time;
        double _fps;
        double _tcps;
        Pxr::UsdGeomXformCache _xforms;
    };

    bool
    Answerer::spaceMatrix(const Pxr::UsdPrim& prim,
                          const std::string& space,
                          const std::string& relativeTo,
                          Pxr::GfMatrix4d* matrix,
                          std::string* badSpace)
    {
        if (space == "world") {
            *matrix = _xforms.GetLocalToWorldTransform(prim);

            return true;
        }
        if (space == "local") {
            bool resetsXformStack = false;
            *matrix = _xforms.GetLocalTransformation(prim, &resetsXformStack);

            return true;
        }
        if (space == "relative") {
            if (relativeTo.empty()) {
                *badSpace = "space \"relative\" needs relativeTo";

                return false;
            }
            const Pxr::UsdPrim other = existingPrim(_stage, relativeTo);
            if (!other) {
                return false;
            }
            *matrix = _xforms.GetLocalToWorldTransform(prim) * _xforms.GetLocalToWorldTransform(other).GetInverse();

            return true;
        }
        *badSpace = "unknown space \"" + space + "\": use \"world\", \"local\" or \"relative\"";

        return false;
    }

    Outcome
    Answerer::attributeAnswer(const Pxr::UsdPrim& prim)
    {
        if (!prim) {
            return valueOutcome(defaultValue(_r.kind));
        }
        const Pxr::TfToken name(_r.name);
        Pxr::UsdAttribute attribute;
        Pxr::UsdGeomPrimvar primvar;
        if (_r.primvar) {
            const Pxr::UsdGeomPrimvarsAPI primvars(prim);
            primvar = _r.inherit ? primvars.FindPrimvarWithInheritance(name) : primvars.GetPrimvar(name);
            if (primvar.IsDefined()) {
                attribute = primvar.GetAttr();
            }
        } else {
            attribute = prim.GetAttribute(name);
        }
        if (!attribute.IsValid()) {
            return valueOutcome(defaultValue(_r.kind));
        }
        switch (_r.kind) {
        case eKindAttributeExists:
            return valueOutcome(SceneExpressionValue::fromBool(true));
        case eKindAttributeTypeName:
            return valueOutcome(SceneExpressionValue::fromString(attribute.GetTypeName().GetAsToken().GetString()));
        case eKindAttributeIsAuthored:
            return valueOutcome(SceneExpressionValue::fromBool(attribute.HasAuthoredValue()));
        case eKindAttributeSource:
            return valueOutcome(SceneExpressionValue::fromString(sourceName(attribute.GetResolveInfo(_time).GetSource())));
        case eKindAttributeTimeSamples: {
            std::vector<double> samples;
            attribute.GetTimeSamples(&samples);
            SceneExpressionValue list;
            list.type = SceneExpressionValue::eTypeList;
            for (double timeCode : samples) {
                list.items.push_back(SceneExpressionValue::fromDouble(((_tcps > 0.) && (_fps > 0.)) ? timeCode * _fps / _tcps : timeCode));
            }

            return valueOutcome(list);
        }
        case eKindAttributeGet: {
            Pxr::VtValue value;
            const bool found = _r.primvar ? primvar.ComputeFlattened(&value, _time) : attribute.Get(&value, _time);
            if (!found || value.IsEmpty()) {
                return valueOutcome(SceneExpressionValue::missing());
            }

            return convertedOutcome(value, attribute.GetTypeName().GetAsToken().GetString());
        }
        default:
            return valueOutcome(defaultValue(_r.kind));
        }
    }

    Outcome
    Answerer::cameraAnswer(const Pxr::UsdPrim& prim)
    {
        const Pxr::UsdGeomCamera camera(prim);

        if (!prim || !camera) {
            return valueOutcome(defaultValue(_r.kind));
        }
        const Pxr::GfCamera gfCamera = camera.GetCamera(_time);
        switch (_r.kind) {
        case eKindFieldOfView: {
            if ((_r.axis != "horizontal") && (_r.axis != "vertical")) {
                return errorOutcome(eErrorValue, "unknown axis \"" + _r.axis + "\": use \"horizontal\" or \"vertical\"");
            }

            return valueOutcome(SceneExpressionValue::fromDouble(gfCamera.GetFieldOfView(_r.axis == "vertical" ? Pxr::GfCamera::FOVVertical : Pxr::GfCamera::FOVHorizontal)));
        }
        case eKindApertureAspectRatio:
            return valueOutcome(SceneExpressionValue::fromDouble(gfCamera.GetAspectRatio()));
        case eKindFrustum: {
            // GfFrustum's window lies on its reference plane, at distance 1 for a perspective camera.
            const Pxr::GfRange2d window = gfCamera.GetFrustum().GetWindow();

            return valueOutcome(SceneExpressionValue::tupleOf(std::vector<double> { window.GetMin()[0], window.GetMax()[0], window.GetMin()[1], window.GetMax()[1] }));
        }
        case eKindProjectPoint: {
            if (_r.point.size() != 3) {
                return errorOutcome(eErrorValue, "point needs 3 coordinates");
            }
            const Pxr::GfFrustum frustum = gfCamera.GetFrustum();
            const Pxr::GfVec3d inCamera = frustum.ComputeViewMatrix().Transform(Pxr::GfVec3d(_r.point[0], _r.point[1], _r.point[2]));
            // Cameras look down their -Z axis.
            const double depth = -inCamera[2];
            double x = inCamera[0];
            double y = inCamera[1];
            if (frustum.GetProjectionType() == Pxr::GfFrustum::Perspective) {
                x /= depth;
                y /= depth;
            }
            const Pxr::GfRange2d window = frustum.GetWindow();
            const Pxr::GfVec2d size = window.GetSize();

            return valueOutcome(triple((x - window.GetMin()[0]) / size[0], (y - window.GetMin()[1]) / size[1], depth));
        }
        default:
            return valueOutcome(defaultValue(_r.kind));
        }
    }

    Outcome
    Answerer::answer()
    {
        switch (_r.kind) {
        case eKindRenderSettings:
        case eKindRenderCamera: {
            std::string ignored;
            const Pxr::UsdRenderSettings settings = _stage ? RenderSettingsPrim::activePrim(_stage, std::string(), &ignored) : Pxr::UsdRenderSettings();
            if (!settings) {
                return valueOutcome(SceneExpressionValue::none());
            }
            if (_r.kind == eKindRenderSettings) {
                return valueOutcome(SceneExpressionValue::fromString(settings.GetPath().GetString()));
            }
            Pxr::SdfPathVector targets;
            settings.GetCameraRel().GetForwardedTargets(&targets);
            if (targets.empty()) {
                return valueOutcome(SceneExpressionValue::none());
            }

            return valueOutcome(SceneExpressionValue::fromString(targets.front().GetString()));
        }
        default:
            break;
        }

        const Pxr::UsdPrim prim = existingPrim(_stage, _r.path);
        switch (_r.kind) {
        case eKindExists:
            return valueOutcome(SceneExpressionValue::fromBool(bool(prim)));
        case eKindClosestAncestor: {
            Pxr::SdfPath path = primPathOf(_r.path);
            while (!path.IsEmpty()) {
                if (existingPrim(_stage, path.GetString()) || path.IsAbsoluteRootPath()) {
                    return valueOutcome(SceneExpressionValue::fromString(path.GetString()));
                }
                path = path.GetParentPath();
            }

            return valueOutcome(SceneExpressionValue::fromString("/"));
        }
        default:
            break;
        }
        if (!prim) {
            return valueOutcome(defaultValue(_r.kind));
        }

        switch (_r.kind) {
        case eKindTypeName:
            return valueOutcome(SceneExpressionValue::fromString(prim.GetTypeName().GetString()));
        case eKindKind: {
            Pxr::TfToken kind;
            Pxr::UsdModelAPI(prim).GetKind(&kind);

            return valueOutcome(SceneExpressionValue::fromString(kind.GetString()));
        }
        case eKindIsActive:
            return valueOutcome(SceneExpressionValue::fromBool(prim.IsActive()));
        case eKindPurpose: {
            const Pxr::UsdGeomImageable imageable(prim);

            return valueOutcome(SceneExpressionValue::fromString(imageable ? imageable.ComputePurpose().GetString() : Pxr::UsdGeomTokens->default_.GetString()));
        }
        case eKindIsVisible: {
            const Pxr::UsdGeomImageable imageable(prim);

            return valueOutcome(SceneExpressionValue::fromBool(!imageable || (imageable.ComputeVisibility(_time) != Pxr::UsdGeomTokens->invisible)));
        }
        case eKindInvisibleAncestors: {
            std::vector<std::string> paths;
            for (Pxr::UsdPrim parent = prim.GetParent(); parent && !parent.IsPseudoRoot(); parent = parent.GetParent()) {
                const Pxr::UsdGeomImageable imageable(parent);
                Pxr::TfToken visibility;
                if (imageable && imageable.GetVisibilityAttr().Get(&visibility, _time) && (visibility == Pxr::UsdGeomTokens->invisible)) {
                    paths.push_back(parent.GetPath().GetString());
                }
            }
            std::reverse(paths.begin(), paths.end());

            return valueOutcome(SceneExpressionValue::listOfStrings(paths));
        }
        case eKindChildren: {
            std::vector<std::string> paths;
            for (const Pxr::UsdPrim& child : prim.GetFilteredChildren(Pxr::UsdTraverseInstanceProxies())) {
                paths.push_back(child.GetPath().GetString());
            }

            return valueOutcome(SceneExpressionValue::listOfStrings(paths));
        }
        case eKindLocalTransform:
        case eKindWorldTransform:
        case eKindRelativeTransform:
        case eKindTranslate:
        case eKindRotate:
        case eKindScale: {
            const std::string space = (_r.kind == eKindLocalTransform) ? "local" : (_r.kind == eKindWorldTransform) ? "world"
                : (_r.kind == eKindRelativeTransform)                                                               ? "relative"
                                                                                                                    : _r.space;
            Pxr::GfMatrix4d matrix;
            std::string badSpace;
            if (!spaceMatrix(prim, space, _r.relativeTo, &matrix, &badSpace)) {
                return badSpace.empty() ? valueOutcome(defaultValue(_r.kind)) : errorOutcome(eErrorValue, badSpace);
            }
            if (_r.invert) {
                matrix = matrix.GetInverse();
            }
            if ((_r.kind == eKindLocalTransform) || (_r.kind == eKindWorldTransform) || (_r.kind == eKindRelativeTransform)) {
                return valueOutcome(matrixValue(matrix));
            }
            if (_r.kind == eKindTranslate) {
                const Pxr::GfVec3d t = matrix.ExtractTranslation();

                return valueOutcome(triple(t[0], t[1], t[2]));
            }
            int axes[3] = { 0, 1, 2 };
            if ((_r.kind == eKindRotate) && !eulerAxes(_r.order, axes)) {
                return errorOutcome(eErrorValue, "unknown rotation order \"" + _r.order + "\": use a permutation of \"XYZ\"");
            }
            // M = r * s * r^T * u * t: u is the rotation, r * s * r^T the stretch, whose diagonal is
            // the scale once the shear it also holds is dropped.
            Pxr::GfMatrix4d r, u, p;
            Pxr::GfVec3d s, t;
            matrix.Factor(&r, &s, &u, &t, &p);
            if (_r.kind == eKindScale) {
                const Pxr::GfMatrix4d stretch = r * Pxr::GfMatrix4d(1.).SetScale(s) * r.GetTranspose();

                return valueOutcome(triple(stretch[0][0], stretch[1][1], stretch[2][2]));
            }
            const Pxr::GfRotation rotation = u.ExtractRotation();
            // Decompose() takes the axes last applied first, and the order names the axis applied first.
            const Pxr::GfVec3d angles = rotation.Decompose(axisVector(axes[2]), axisVector(axes[1]), axisVector(axes[0]));
            double xyz[3] = { 0., 0., 0. };
            for (int i = 0; i < 3; ++i) {
                xyz[axes[2 - i]] = angles[i];
            }

            return valueOutcome(triple(xyz[0], xyz[1], xyz[2]));
        }
        case eKindBound:
        case eKindBoundCenter:
        case eKindBoundSize: {
            Pxr::TfTokenVector purposes;
            std::string badPurpose;
            if (!purposeTokens(_r.purposes, &purposes, &badPurpose)) {
                return errorOutcome(eErrorValue, "unknown purpose \"" + badPurpose + "\": use \"default\", \"render\", \"proxy\" or \"guide\"");
            }
            Pxr::UsdGeomBBoxCache bounds(_time, purposes, /*useExtentsHint*/ true);
            Pxr::GfRange3d range;
            if (_r.space == "local") {
                range = bounds.ComputeUntransformedBound(prim).ComputeAlignedRange();
            } else if (_r.space == "world") {
                range = bounds.ComputeWorldBound(prim).ComputeAlignedRange();
            } else {
                Pxr::GfMatrix4d toSpace;
                std::string badSpace;
                if (!spaceMatrix(prim, _r.space, _r.relativeTo, &toSpace, &badSpace)) {
                    return badSpace.empty() ? valueOutcome(defaultValue(_r.kind)) : errorOutcome(eErrorValue, badSpace);
                }
                Pxr::GfBBox3d box = bounds.ComputeUntransformedBound(prim);
                box.Transform(toSpace);
                range = box.ComputeAlignedRange();
            }
            if (_r.kind == eKindBound) {
                return valueOutcome(rangeValue(range));
            }
            if (range.IsEmpty()) {
                return valueOutcome(triple(0., 0., 0.));
            }
            const Pxr::GfVec3d v = (_r.kind == eKindBoundCenter) ? range.GetMidpoint() : range.GetSize();

            return valueOutcome(triple(v[0], v[1], v[2]));
        }
        case eKindMaterial: {
            const Pxr::TfToken purpose = _r.name.empty() ? Pxr::UsdShadeTokens->allPurpose : Pxr::TfToken(_r.name);
            const Pxr::UsdShadeMaterial material = Pxr::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose);

            return valueOutcome(SceneExpressionValue::fromString(material ? material.GetPath().GetString() : std::string()));
        }
        case eKindMetadata: {
            Pxr::VtValue value;
            if (!prim.GetMetadata(Pxr::TfToken(_r.name), &value) || value.IsEmpty()) {
                return valueOutcome(SceneExpressionValue::missing());
            }

            return convertedOutcome(value, value.GetTypeName());
        }
        case eKindFieldOfView:
        case eKindApertureAspectRatio:
        case eKindFrustum:
        case eKindProjectPoint:
            return cameraAnswer(prim);
        case eKindAttributeExists:
        case eKindAttributeGet:
        case eKindAttributeTypeName:
        case eKindAttributeIsAuthored:
        case eKindAttributeTimeSamples:
        case eKindAttributeSource:
            return attributeAnswer(prim);
        case eKindRelationshipTargets: {
            Pxr::SdfPathVector targets;
            const Pxr::UsdRelationship relationship = prim.GetRelationship(Pxr::TfToken(_r.name));
            if (relationship) {
                relationship.GetTargets(&targets);
            }
            std::vector<std::string> paths;
            for (const Pxr::SdfPath& target : targets) {
                paths.push_back(target.GetString());
            }

            return valueOutcome(SceneExpressionValue::listOfStrings(paths));
        }
        default:
            return valueOutcome(defaultValue(_r.kind));
        }
    } // Answerer::answer

    void
    appendDouble(std::ostringstream& key,
                 double value)
    {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%a", value);
        key << buffer << '|';
    }

    // Everything of request but the node and the frame, which the callers key differently.
    void
    appendQuery(std::ostringstream& key,
                const Request& r)
    {
        key << r.view << '|' << (int)r.kind << '|' << r.path.size() << ':' << r.path << '|' << r.name.size() << ':' << r.name << '|'
            << r.primvar << r.inherit << r.invert << '|' << r.space << '|' << r.relativeTo.size() << ':' << r.relativeTo << '|' << r.order << '|' << r.axis << '|';
        for (const std::string& p : r.purposes) {
            key << p << ',';
        }
        key << '|';
        for (double v : r.point) {
            appendDouble(key, v);
        }
        key << '|';
    }

    class ResultCache {
    public:
        static ResultCache& instance()
        {
            static ResultCache cache;

            return cache;
        }

        template <typename Compute>
        Outcome findOrCompute(const std::string& key,
                              Compute compute)
        {
            std::unique_lock<std::mutex> lock(_mutex);
            for (;;) {
                std::unordered_map<std::string, Slot>::iterator found = _results.find(key);
                if (found != _results.end()) {
                    _lru.splice(_lru.begin(), _lru, found->second.lru);

                    return found->second.outcome;
                }
                if (_computing.find(key) == _computing.end()) {
                    break;
                }
                _done.wait(lock);
            }
            _computing.insert(key);
            const U64 generation = _generation;
            lock.unlock();

            bool keep = false;
            Outcome outcome;
            try {
                outcome = compute(&keep);
            } catch (...) {
                lock.lock();
                _computing.erase(key);
                _done.notify_all();
                throw;
            }

            lock.lock();
            _computing.erase(key);
            if (keep && (generation == _generation)) {
                _lru.push_front(key);
                Slot slot;
                slot.outcome = outcome;
                slot.lru = _lru.begin();
                _results[key] = slot;
                while (_results.size() > kCapacity) {
                    _results.erase(_lru.back());
                    _lru.pop_back();
                }
            }
            _done.notify_all();

            return outcome;
        }

        void clear()
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _results.clear();
            _lru.clear();
            ++_generation;
        }

        std::size_t size() const
        {
            std::lock_guard<std::mutex> lock(_mutex);

            return _results.size();
        }

    private:
        static const std::size_t kCapacity = 4096;

        struct Slot {
            Outcome outcome;
            std::list<std::string>::iterator lru;
        };

        mutable std::mutex _mutex;
        std::condition_variable _done;
        // Most recently used first.
        std::list<std::string> _lru;
        std::unordered_map<std::string, Slot> _results;
        std::set<std::string> _computing;
        U64 _generation = 0;
    };

    std::string
    nodeLabel(const NodePtr& node)
    {
        return node->getScriptName_mt_safe();
    }

} // anonymous namespace

SceneExpressionValue
defaultValue(KindEnum kind)
{
    switch (kind) {
    case eKindUpAxis:
        return SceneExpressionValue::fromString("Y");
    case eKindMetersPerUnit:
        return SceneExpressionValue::fromDouble(0.01);
    case eKindTimeCodesPerSecond:
        return SceneExpressionValue::fromDouble(24.);
    case eKindDefaultPrim:
    case eKindTypeName:
    case eKindKind:
    case eKindPurpose:
    case eKindMaterial:
    case eKindAttributeTypeName:
        return SceneExpressionValue::fromString(std::string());
    case eKindAttributeSource:
        return SceneExpressionValue::fromString("none");
    case eKindRenderSettings:
    case eKindRenderCamera:
    case eKindClosestAncestor:
        return SceneExpressionValue::none();
    case eKindExists:
    case eKindIsActive:
    case eKindIsVisible:
    case eKindAttributeExists:
    case eKindAttributeIsAuthored:
        return SceneExpressionValue::fromBool(false);
    case eKindInvisibleAncestors:
    case eKindChildren:
    case eKindAttributeTimeSamples:
    case eKindRelationshipTargets:
        return SceneExpressionValue::listOfStrings(std::vector<std::string>());
    case eKindLocalTransform:
    case eKindWorldTransform:
    case eKindRelativeTransform:
        return identityMatrix();
    case eKindTranslate:
    case eKindRotate:
    case eKindBoundCenter:
    case eKindBoundSize:
    case eKindProjectPoint:
        return triple(0., 0., 0.);
    case eKindScale:
        return triple(1., 1., 1.);
    case eKindBound:
        return rangeValue(Pxr::GfRange3d());
    case eKindFieldOfView:
    case eKindApertureAspectRatio:
        return SceneExpressionValue::fromDouble(0.);
    case eKindFrustum:
        return SceneExpressionValue::tupleOf(std::vector<double>(4, 0.));
    case eKindAttributeGet:
    case eKindMetadata:
        return SceneExpressionValue::missing();
    }

    return SceneExpressionValue::missing();
}

namespace {

    // Whether the answer of kind depends on the time it is read at, the scene being the same.
    bool
    readsAtTime(KindEnum kind)
    {
        switch (kind) {
        case eKindTypeName:
        case eKindKind:
        case eKindIsActive:
        case eKindPurpose:
        case eKindMaterial:
        case eKindMetadata:
        case eKindAttributeTypeName:
        case eKindAttributeIsAuthored:
        case eKindAttributeTimeSamples:
        case eKindRelationshipTargets:
            return false;
        default:
            return true;
        }
    }

} // anonymous namespace

Outcome
run(const Request& request,
    const AbortableRenderInfoPtr& abortInfo)
{
    const NodePtr node = request.node.lock();

    if (!node) {
        return errorOutcome(eErrorRuntime, kGoneMessage);
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    if (!effect || !effect->producesSceneData()) {
        return errorOutcome(eErrorValue, nodeLabel(node) + " outputs no scene.");
    }
    const SceneLoadSetPtr loadSet = makeLoadSet(request.loadPaths);
    ScenePayload payload;
    std::string error;
    const EffectInstance::EvaluateSceneArgs args(request.frame, ViewIdx(request.view), SceneEvaluationContext(queryContextId(), loadSet), abortInfo);
    if (effect->evaluateScene(args, &payload, &error) != EffectInstance::eRenderRoIRetCodeOk) {
        if (abortInfo && abortInfo->isAborted()) {
            return errorOutcome(eErrorRuntime, kAbortedMessage);
        }

        return errorOutcome(eErrorRuntime, error.empty() ? "The scene of " + nodeLabel(node) + " could not be evaluated." : error);
    }

    const auto aborted = [&abortInfo]() { return abortInfo && abortInfo->isAborted(); };
    if (aborted()) {
        return errorOutcome(eErrorRuntime, kAbortedMessage);
    }

    const SceneMetadata& metadata = payload.getMetadata();
    switch (request.kind) {
    case eKindUpAxis:
        return valueOutcome(SceneExpressionValue::fromString(metadata.upAxis == SceneMetadata::eUpAxisZ ? "Z" : "Y"));
    case eKindMetersPerUnit:
        return valueOutcome(SceneExpressionValue::fromDouble(metadata.metersPerUnit));
    case eKindTimeCodesPerSecond:
        return valueOutcome(SceneExpressionValue::fromDouble(metadata.timeCodesPerSecond));
    case eKindDefaultPrim:
        return valueOutcome(SceneExpressionValue::fromString(metadata.defaultPrim));
    default:
        break;
    }

    const AppInstancePtr app = node->getApp();
    const double framesPerSecond = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    // An answer that reads no value at a time is shared by every frame of the same payload.
    const double timeCode = readsAtTime(request.kind) ? SceneOps::frameToTimeCode(payload, request.frame, framesPerSecond) : 0.;

    std::ostringstream key;
    key << payload.getStackHash() << '|' << (loadSet ? loadSet->getHash() : 0) << '|';
    appendDouble(key, timeCode);
    appendDouble(key, framesPerSecond);
    appendQuery(key, request);

    return ResultCache::instance().findOrCompute(key.str(), [&](bool* keep) -> Outcome {
        Pxr::UsdStageRefPtr stage;
        SceneQueryPool::Lease lease;
        if (aborted()) {
            return errorOutcome(eErrorRuntime, kAbortedMessage);
        }
        if (!payload.isEmpty()) {
            std::string borrowError;
            ++gNumBorrows;
            lease = SceneQueryPool::instance().borrow(payload, loadSet, &borrowError);
            stage = lease.getStage();
            if (!stage) {
                return errorOutcome(eErrorRuntime, borrowError.empty() ? "USD could not compose the scene of " + nodeLabel(node) + "." : borrowError);
            }
        }
        if (aborted()) {
            return errorOutcome(eErrorRuntime, kAbortedMessage);
        }
        Answerer answerer(request, stage, timeCode, framesPerSecond, metadata.timeCodesPerSecond);
        const Outcome outcome = answerer.answer();
        *keep = (outcome.error != eErrorRuntime);

        return outcome;
    });
} // run

bool
mayNotBlock()
{
    if (!onMainThread()) {
        return false;
    }
    double time;

    return (tNonBlockingDepth > 0) || KnobHelper::getExpressionEvaluationTime(&time);
}

namespace {

    struct PendingQuery {
        U64 id = 0;
        const Node* node = nullptr;
        U64 nodeHash = 0;
        AbortableRenderInfoPtr abortInfo;
        // The holders of the knobs whose expressions wait for it. A wait from outside of any
        // knob's expression keeps the query running until it ends.
        std::vector<const KnobHolder*> readers;
        bool unknownReader = false;
        unsigned reruns = 0;
    };

    // Bounds the reruns of a node whose hash moves on every evaluation. Once they are used up the
    // last outcome is filed under the hash read after it, which a main-thread edit made during
    // that run may also have moved: a possibly stale answer until the next edit is preferred to
    // waiters that never settle.
    const unsigned kMaxReruns = 2;

    struct FinishedQuery {
        const Node* node = nullptr;
        U64 nodeHash = 0;
        Outcome outcome;
        // Its node's hash still moved after the last rerun. The next query of the key, once that
        // hash moves again, then runs once only, so that a source that never settles costs one
        // run per change rather than kMaxReruns more.
        bool hashKeptMoving = false;
        std::list<std::string>::iterator recency;
    };

    struct AsyncState {
        std::mutex mutex;
        std::map<std::string, PendingQuery> pending;
        std::unordered_map<std::string, FinishedQuery> finished;
        // The keys of finished, most recently used first.
        std::list<std::string> recency;
        U64 nextId = 0;
        // The nodes already reported for a hash that kept moving under their queries.
        std::set<const Node*> reportedKeptMoving;
        // Taken by a worker while it posts to the main thread, so that shutDown() is never
        // passed by a post.
        std::mutex postMutex;
        bool shutDown = false;
    };

    AsyncState&
    asyncState()
    {
        // Never destroyed: a worker shutDown() gave up on may still reach it while the process exits.
        static AsyncState* state = new AsyncState;

        return *state;
    }

    const std::size_t kMaxFinished = 4096;

    std::atomic<std::size_t> gNumRunning(0);

    std::mutex gRunHookMutex;
    std::function<void()> gRunHook;

    QThreadPool*
    workerPool()
    {
        // Never destroyed: a worker still composing at exit must not find its pool gone.
        static QThreadPool* pool = []() {
            QThreadPool* p = new QThreadPool();
            p->setMaxThreadCount(2);

            return p;
        }();

        return pool;
    }

    // The main thread's object the workers post their ends to, apart from the application so that
    // only those can be delivered while a project closes. Made by the first findOrStart(), on the
    // main thread, and never destroyed.
    QObject*
    mainThreadReceiver()
    {
        static QObject* receiver = new QObject();

        return receiver;
    }

    // Runs the ends the workers posted, so that the nodes they held are let go of now. Main thread only.
    void
    deliverWorkerEnds()
    {
        QCoreApplication::sendPostedEvents(mainThreadReceiver(), QEvent::MetaCall);
    }

    std::string
    asyncKey(const Request& request,
             const NodePtr& node)
    {
        std::ostringstream key;
        key << (const void*)node.get() << '|';
        for (const LoadPath& p : request.loadPaths) {
            key << p.path.size() << ':' << p.path << (p.descendants ? '+' : '-');
        }
        key << '|';
        appendDouble(key, request.frame);
        appendQuery(key, request);

        return key.str();
    }

    // Under the state's mutex.
    void
    eraseFinished(AsyncState& state,
                  std::unordered_map<std::string, FinishedQuery>::iterator it)
    {
        state.recency.erase(it->second.recency);
        state.finished.erase(it);
    }

    // Under the state's mutex. The least recently used outcomes make room.
    void
    storeFinished(AsyncState& state,
                  const std::string& key,
                  FinishedQuery finished)
    {
        std::unordered_map<std::string, FinishedQuery>::iterator existing = state.finished.find(key);
        if (existing != state.finished.end()) {
            eraseFinished(state, existing);
        }
        while (!state.finished.empty() && (state.finished.size() >= kMaxFinished)) {
            eraseFinished(state, state.finished.find(state.recency.back()));
        }
        state.recency.push_front(key);
        finished.recency = state.recency.begin();
        state.finished.emplace(key, std::move(finished));
    }

    // Forgets the pending query id of key, if it was not replaced or forgotten already.
    void
    forgetPending(const std::string& key,
                  U64 id)
    {
        AsyncState& state = asyncState();
        std::lock_guard<std::mutex> lock(state.mutex);
        std::map<std::string, PendingQuery>::iterator found = state.pending.find(key);
        if ((found != state.pending.end()) && (found->second.id == id)) {
            state.pending.erase(found);
        }
    }

    void startWorker(const Request& request,
                     const std::string& key,
                     U64 id,
                     const AbortableRenderInfoPtr& abortInfo);

    // Under the state's mutex. Gives query a new id, hash and abort for its next run; false once
    // shutDown() ran.
    bool
    renewForRerun(AsyncState& state,
                  PendingQuery* query,
                  U64 nodeHash,
                  U64* id,
                  AbortableRenderInfoPtr* abortInfo)
    {
        std::lock_guard<std::mutex> postLock(state.postMutex);
        if (state.shutDown) {
            return false;
        }
        query->id = ++state.nextId;
        query->nodeHash = nodeHash;
        query->abortInfo = AbortableRenderInfo::create(true, 0);
        *id = query->id;
        *abortInfo = query->abortInfo;

        return true;
    }

    // Main thread. Runs again the query id of key, which waited for the teardown to be idle.
    void
    rerunAfterTeardown(const Request& request,
                       const std::string& key,
                       U64 id)
    {
        const NodePtr node = request.node.lock();
        if (!node) {
            forgetPending(key, id);

            return;
        }
        const U64 nodeHash = node->getHashValue();
        AsyncState& state = asyncState();
        U64 rerunId = 0;
        AbortableRenderInfoPtr rerunAbortInfo;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            std::map<std::string, PendingQuery>::iterator found = state.pending.find(key);
            if ((found == state.pending.end()) || (found->second.id != id)) {
                return;
            }
            if (!renewForRerun(state, &found->second, nodeHash, &rerunId, &rerunAbortInfo)) {
                state.pending.erase(found);

                return;
            }
        }
        startWorker(request, key, rerunId, rerunAbortInfo);
    }

    // Main thread. deferred tells that a walk deferred its files' read while the query ran.
    void
    reportFinished(const Request& request,
                   const std::string& key,
                   U64 id,
                   const Outcome& outcome,
                   bool deferred)
    {
        AsyncState& state = asyncState();
        {
            // A released or replaced query reports nothing, so a closing project's node is not hashed.
            std::lock_guard<std::mutex> lock(state.mutex);
            std::map<std::string, PendingQuery>::iterator found = state.pending.find(key);
            if ((found == state.pending.end()) || (found->second.id != id)) {
                return;
            }
        }
        const NodePtr node = request.node.lock();
        // The evaluation can move the node's hash itself, as the first walk of a file's layers
        // does. An outcome filed under the hash the query started with is then never found again,
        // and with nothing pending a waiter would take the placeholder for the answer.
        const U64 nodeHash = node ? node->getHashValue() : 0;
        AbortableRenderInfoPtr rerunAbortInfo;
        U64 rerunId = 0;
        bool waitForTeardown = false;
        bool reportKeptMoving = false;
        unsigned runs = 0;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            std::map<std::string, PendingQuery>::iterator found = state.pending.find(key);
            if ((found == state.pending.end()) || (found->second.id != id)) {
                return;
            }
            PendingQuery& query = found->second;
            const bool moved = node && (query.nodeHash != nodeHash);
            const bool again = node && (moved || deferred) && (query.reruns < kMaxReruns);
            if (again && deferred) {
                // The deferred walk produced an empty scene, and its source re-keys only once the
                // teardown is idle, which may be after a waiter has already taken this outcome.
                ++query.reruns;
                waitForTeardown = true;
            } else if (again && renewForRerun(state, &query, nodeHash, &rerunId, &rerunAbortInfo)) {
                ++query.reruns;
            } else {
                FinishedQuery finished;
                finished.node = query.node;
                finished.nodeHash = node ? nodeHash : query.nodeHash;
                finished.outcome = outcome;
                finished.hashKeptMoving = moved && (query.reruns >= kMaxReruns);
                if (finished.hashKeptMoving) {
                    reportKeptMoving = state.reportedKeptMoving.insert(query.node).second;
                    runs = query.reruns + 1;
                }
                state.pending.erase(found);
                storeFinished(state, key, std::move(finished));
            }
        }
        if (waitForTeardown) {
            SceneTeardown::notifyWhenIdle([request, key, id]() { rerunAfterTeardown(request, key, id); });

            return;
        }
        if (rerunAbortInfo) {
            startWorker(request, key, rerunId, rerunAbortInfo);

            return;
        }
        if (reportKeptMoving) {
            qWarning("%s: its hash moved during each of %u consecutive runs of a scene expression query; the last "
                     "answer is kept until the node changes again.",
                     nodeLabel(node).c_str(),
                     runs);
        }
        if (node) {
            node->onMetadataMayHaveChanged();
        }
    }

    void
    addReader(PendingQuery* query,
              const KnobHolder* reader)
    {
        if (!reader) {
            query->unknownReader = true;
        } else if (std::find(query->readers.begin(), query->readers.end(), reader) == query->readers.end()) {
            query->readers.push_back(reader);
        }
    }

    // Main thread, the receiver made.
    bool
    waitForWorkers(int timeoutMs)
    {
        // A worker's evaluation can run upstream expressions, which need the Python lock.
        PythonUnlockedWhileWaiting unlocked;

        return workerPool()->waitForDone(timeoutMs);
    }

    // Main thread.
    void
    startWorker(const Request& request,
                const std::string& key,
                U64 id,
                const AbortableRenderInfoPtr& abortInfo)
    {
        QObject* receiver = mainThreadReceiver();
        const NodeWPtr weakNode = request.node;
        ++gNumRunning;
        workerPool()->start([request, key, id, abortInfo, weakNode, receiver]() {
            NodePtr held = weakNode.lock();
            Outcome result;
            bool deferred = false;
            if (held && !abortInfo->isAborted()) {
                // Counts every source's deferrals, so another evaluation's can cost a rerun, never an answer.
                const std::uint64_t deferredWalks = SceneFileSource::getDeferredWalkCount();
                result = run(request, abortInfo);
                deferred = (SceneFileSource::getDeferredWalkCount() != deferredWalks);
                std::function<void()> hook;
                {
                    std::lock_guard<std::mutex> hookLock(gRunHookMutex);
                    hook = gRunHook;
                }
                if (hook) {
                    hook();
                }
            }
            const bool report = held && !abortInfo->isAborted();
            bool posted = false;
            if (held) {
                AsyncState& state = asyncState();
                std::lock_guard<std::mutex> postLock(state.postMutex);
                if (!state.shutDown && QCoreApplication::instance()) {
                    // The node of a reset project or a deleted node may be held only here: its last
                    // owner must let go of it on the main thread, which its destruction expects.
                    QMetaObject::invokeMethod(receiver, [request, key, id, result, deferred, report, owner = std::move(held)]() mutable {
                        if (report) {
                            reportFinished(request, key, id, result, deferred);
                        } else {
                            forgetPending(key, id);
                        }
                        owner.reset(); }, Qt::QueuedConnection);
                    posted = true;
                }
            }
            if (!posted) {
                forgetPending(key, id);
                if (held) {
                    // Past shutDown() nothing runs the main thread's events any more, and a node must
                    // not be destroyed on a worker while the process tears down: it is left to the exit.
                    new NodePtr(std::move(held));
                }
            }
            --gNumRunning;
        });
    }

} // anonymous namespace

bool
findOrStart(const Request& request,
            Outcome* outcome)
{
    const NodePtr node = request.node.lock();

    if (!node) {
        *outcome = errorOutcome(eErrorRuntime, kGoneMessage);

        return true;
    }
    const U64 nodeHash = node->getHashValue();
    const std::string key = asyncKey(request, node);
    AsyncState& state = asyncState();
    PendingQuery started;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        std::unordered_map<std::string, FinishedQuery>::iterator finished = state.finished.find(key);
        if ((finished != state.finished.end()) && (finished->second.nodeHash == nodeHash)) {
            state.recency.splice(state.recency.begin(), state.recency, finished->second.recency);
            *outcome = finished->second.outcome;

            return true;
        }
        const bool hashKeptMoving = (finished != state.finished.end()) && finished->second.hashKeptMoving;
        std::map<std::string, PendingQuery>::iterator pending = state.pending.find(key);
        if ((pending != state.pending.end()) && (pending->second.nodeHash == nodeHash)) {
            addReader(&pending->second, tReader);
            tPending = true;

            return false;
        }
        {
            std::lock_guard<std::mutex> postLock(state.postMutex);
            if (state.shutDown) {
                *outcome = errorOutcome(eErrorRuntime, kAbortedMessage);

                return true;
            }
        }
        if (pending != state.pending.end()) {
            pending->second.abortInfo->setAborted();
        }
        started.id = ++state.nextId;
        started.node = node.get();
        started.nodeHash = nodeHash;
        started.abortInfo = AbortableRenderInfo::create(true, 0);
        started.reruns = hashKeptMoving ? kMaxReruns : 0;
        addReader(&started, tReader);
        state.pending[key] = started;
    }
    tPending = true;

    startWorker(request, key, started.id, started.abortInfo);

    return false;
} // findOrStart

std::size_t
getNumPending()
{
    AsyncState& state = asyncState();
    std::lock_guard<std::mutex> lock(state.mutex);

    return state.pending.size();
}

bool
waitForPending(int timeoutMs)
{
    QElapsedTimer timer;

    timer.start();
    // The knob refreshes a completion queues can read further scenes, so the queue is run once
    // more after the last query is done.
    bool flushed = false;
    for (;;) {
        if (getNumPending() == 0) {
            if (flushed || !onMainThread()) {
                return true;
            }
            flushed = true;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            continue;
        }
        flushed = false;
        if (!onMainThread() || ((timeoutMs >= 0) && (timer.elapsed() >= timeoutMs))) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        {
            PythonUnlockedWhileWaiting unlocked;
            QThread::msleep(2);
        }
    }
}

void
releaseAll()
{
    AsyncState& state = asyncState();
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        for (std::map<std::string, PendingQuery>::iterator it = state.pending.begin(); it != state.pending.end(); ++it) {
            it->second.abortInfo->setAborted();
        }
        state.pending.clear();
        state.finished.clear();
        state.recency.clear();
        state.reportedKeptMoving.clear();
    }
    ResultCache::instance().clear();
}

bool
releaseAllAndWait(int timeoutMs)
{
    releaseAll();
    const bool ended = waitForWorkers(timeoutMs);
    deliverWorkerEnds();

    return ended;
}

bool
shutDown(int timeoutMs)
{
    releaseAll();
    const bool ended = waitForWorkers(timeoutMs);
    AsyncState& state = asyncState();
    {
        std::lock_guard<std::mutex> postLock(state.postMutex);
        state.shutDown = true;
    }
    deliverWorkerEnds();

    return ended;
}

void
abortReading(const Node* node)
{
    if (!node) {
        return;
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    const KnobHolder* holder = effect.get();
    AsyncState& state = asyncState();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (std::map<std::string, PendingQuery>::iterator it = state.pending.begin(); it != state.pending.end();) {
        PendingQuery& query = it->second;
        bool abort = (query.node == node);
        if (!abort && holder) {
            const std::vector<const KnobHolder*>::iterator reader = std::find(query.readers.begin(), query.readers.end(), holder);
            if (reader != query.readers.end()) {
                query.readers.erase(reader);
                abort = query.readers.empty() && !query.unknownReader;
            }
        }
        if (abort) {
            query.abortInfo->setAborted();
            it = state.pending.erase(it);
        } else {
            ++it;
        }
    }
    state.reportedKeptMoving.erase(node);
    for (std::unordered_map<std::string, FinishedQuery>::iterator it = state.finished.begin(); it != state.finished.end();) {
        if (it->second.node == node) {
            state.recency.erase(it->second.recency);
            it = state.finished.erase(it);
        } else {
            ++it;
        }
    }
}

std::size_t
getNumRunning()
{
    return gNumRunning.load();
}

void
setRunHookForTesting(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(gRunHookMutex);
    gRunHook = hook;
}

NonBlockingScope::NonBlockingScope()
{
    ++tNonBlockingDepth;
}

NonBlockingScope::~NonBlockingScope()
{
    --tNonBlockingDepth;
}

PendingScope::PendingScope(const KnobHolder* reader)
    : _outer(tPending)
    , _outerReader(tReader)
{
    tPending = false;
    if (reader) {
        tReader = reader;
    }
}

PendingScope::~PendingScope()
{
    tPending = _outer || tPending;
    tReader = _outerReader;
}

bool
PendingScope::isPending() const
{
    return tPending;
}

std::size_t
getNumBorrows()
{
    return gNumBorrows.load();
}

std::size_t
getCacheSize()
{
    return ResultCache::instance().size();
}

} // namespace SceneExpressionQuery

namespace SceneCaches {
void
releaseExpressionQueries()
{
    SceneExpressionQuery::releaseAll();
}

bool
releaseExpressionQueriesAndWait(int timeoutMs)
{
    return SceneExpressionQuery::releaseAllAndWait(timeoutMs);
}

bool
shutDownExpressionQueries(int timeoutMs)
{
    return SceneExpressionQuery::shutDown(timeoutMs);
}

void
abortExpressionQueriesReading(const Node* node)
{
    SceneExpressionQuery::abortReading(node);
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
