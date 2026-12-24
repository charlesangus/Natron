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

#include "USDRetimeInstances.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/base/vt/typeHeaders.h>
#include <pxr/base/vt/visitValue.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kRetimedPrototypes = "RetimedPrototypes";
const double kPi = 3.14159265358979323846;

enum ChannelEnum {
    eChannelFrameOffset = 0,
    eChannelTimeScale,
    eChannelExplicitFrame
};

QString
toQString(const PXR_NS::SdfPath& path)
{
    return QString::fromStdString(path.GetString());
}

bool
fail(const QString& message,
     std::string* errorMessage)
{
    *errorMessage = message.toStdString();

    return false;
}

U64
mixBits(U64 x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;

    return x ^ (x >> 31);
}

// In [0, 1), the same for the same seed, key and salt on every run.
double
unitRandom(int seed,
           U64 key,
           U64 salt)
{
    const U64 bits = mixBits(key ^ mixBits(((U64)(std::int64_t)seed << 2) + salt));

    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

struct RandomRange {
    int variations = 1;
    double min = 0.;
    double max = 0.;
    int seed = 0;
    USDRetimeInstances::DistributionEnum distribution = USDRetimeInstances::eDistributionUniform;
};

// One of range.variations values evenly spread from min to max, picked for key.
double
randomValue(const RandomRange& range,
            U64 key)
{
    double u = unitRandom(range.seed, key, 0);
    if (range.distribution == USDRetimeInstances::eDistributionNormal) {
        const double v = unitRandom(range.seed, key, 1);
        const double gauss = std::sqrt(-2. * std::log(std::max(1. - u, 1e-300))) * std::cos(2. * kPi * v);
        // Three standard deviations either side of the middle reach min and max.
        u = std::clamp(0.5 + gauss / 6., 0., std::nextafter(1., 0.));
    }
    const int variations = std::max(1, range.variations);
    if (variations == 1) {
        return range.min;
    }
    const int level = std::min(variations - 1, (int)std::floor(u * variations));

    return range.min + (range.max - range.min) * level / (variations - 1);
}

struct RetimeSettings {
    bool native = false;
    USDRetimeInstances::RetimeUsingEnum retimeUsing = USDRetimeInstances::eRetimeUsingInternal;
    bool explicitFrame = false;
    bool matchById = false;
    std::string group;
    bool retimePrototypes = true;
    bool retimeTransforms = false;
    bool retimePrimvars = false;
    bool onlyAffectRetimed = true;
    double evaluationFrame = 1.;
    double quantize = 1.;
    bool useFrameOffset = true;
    bool useTimeScale = false;
    // Attribute or primvar names, as Retime Using reads them.
    std::string channelNames[3];
    double globalFrameOffset = 0.;
    double globalTimeScale = 1.;
    RandomRange frameOffsetRange;
    RandomRange timeScaleRange;
    std::string table;
};

double
quantized(const RetimeSettings& settings,
          double value)
{
    return (settings.quantize > 0.) ? std::round(value / settings.quantize) * settings.quantize : value;
}

// One line of Instance Values: what it selects, and its values by name.
struct TableRow {
    std::string path;
    bool all = true;
    std::vector<InstanceSelector::IndexRange> ranges;
    std::map<std::string, double> values;
};

bool
parseTable(const std::string& text,
           bool native,
           std::vector<TableRow>* rows,
           std::string* errorMessage)
{
    std::size_t lineStart = 0;
    int lineNumber = 0;
    while (lineStart <= text.size()) {
        std::size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = text.size();
        }
        const std::string line = text.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;
        ++lineNumber;
        const auto lineError = [lineNumber, errorMessage](const QString& what) {
            return fail(EffectInstance::tr("Line %1 of Instance Values: %2").arg(lineNumber).arg(what), errorMessage);
        };

        const std::size_t begin = line.find_first_not_of(" \t\r");
        if ((begin == std::string::npos) || (line[begin] == '#')) {
            continue;
        }
        std::size_t end = line.find_first_of(" \t\r", begin);
        const std::size_t open = line.find('<', begin);
        if ((open != std::string::npos) && (open < end)) {
            // Indices in angle brackets can be separated by spaces.
            const std::size_t close = line.find('>', open);
            if (close == std::string::npos) {
                return lineError(EffectInstance::tr("the angle brackets are not closed."));
            }
            end = close + 1;
        }
        const std::string target = line.substr(begin, (end == std::string::npos) ? std::string::npos : end - begin);
        TableRow row;
        if (native) {
            row.path = target;
        } else {
            std::string plain;
            std::vector<InstanceSelector::Entry> entries;
            std::string splitError;
            if (!InstanceSelector::split(target, &plain, &entries, &splitError)) {
                return lineError(QString::fromStdString(splitError));
            }
            if ((entries.size() == 1) && PrimSelector::isBlank(plain)) {
                row.path = entries.front().path;
                row.all = entries.front().all;
                row.ranges = entries.front().ranges;
            } else if (entries.empty()) {
                row.path = plain;
            } else {
                return lineError(EffectInstance::tr("it names more than one instancer."));
            }
        }
        if (!PXR_NS::SdfPath::IsValidPathString(row.path) || !PXR_NS::SdfPath(row.path).IsAbsoluteRootOrPrimPath()) {
            return lineError(EffectInstance::tr("it does not start with an absolute prim path."));
        }
        std::size_t position = (end == std::string::npos) ? line.size() : end;
        while (position < line.size()) {
            const std::size_t wordBegin = line.find_first_not_of(" \t\r", position);
            if (wordBegin == std::string::npos) {
                break;
            }
            std::size_t wordEnd = line.find_first_of(" \t\r", wordBegin);
            if (wordEnd == std::string::npos) {
                wordEnd = line.size();
            }
            const std::string word = line.substr(wordBegin, wordEnd - wordBegin);
            position = wordEnd;
            const std::size_t equals = word.find('=');
            if ((equals == std::string::npos) || (equals == 0) || (equals + 1 == word.size())) {
                return lineError(EffectInstance::tr("\"%1\" is not a name=value pair.").arg(QString::fromStdString(word)));
            }
            const std::string valueText = word.substr(equals + 1);
            char* parsedEnd = nullptr;
            const double value = std::strtod(valueText.c_str(), &parsedEnd);
            if ((parsedEnd == valueText.c_str()) || (*parsedEnd != '\0') || !std::isfinite(value)) {
                return lineError(EffectInstance::tr("\"%1\" is not a number.").arg(QString::fromStdString(valueText)));
            }
            row.values[word.substr(0, equals)] = value;
        }
        rows->push_back(row);
    }

    return true;
} // parseTable

bool
inRanges(const std::vector<InstanceSelector::IndexRange>& ranges,
         std::int64_t index)
{
    for (const InstanceSelector::IndexRange& range : ranges) {
        if ((index >= range.first) && (index <= range.last)) {
            return true;
        }
    }

    return false;
}

double
readNumber(const GeoAttribute& attribute,
           GeoOffset offset)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        return (double)attribute.get<std::int32_t>((std::size_t)offset);
    case eGeoStorageInt64:
        return (double)attribute.get<std::int64_t>((std::size_t)offset);
    case eGeoStorageFloat32:
        return (double)attribute.get<float>((std::size_t)offset);
    case eGeoStorageFloat64:
        return attribute.get<double>((std::size_t)offset);
    default:
        return 0.;
    }
}

bool
isNumber(const GeoAttribute* attribute)
{
    return attribute && (attribute->storage() != eGeoStorageString) && (attribute->storage() != eGeoStorageDict);
}

// The values one point attribute gives, by the path of the points and by instance index.
struct PointTable {
    bool hasPath = false;
    std::map<std::string, std::map<std::int64_t, double>> values;
};

template <typename T>
bool
appendArray(const PXR_NS::VtValue& value,
            std::vector<double>* out)
{
    if (!value.IsHolding<PXR_NS::VtArray<T>>()) {
        return false;
    }
    for (const T& element : value.UncheckedGet<PXR_NS::VtArray<T>>()) {
        out->push_back(static_cast<double>(element));
    }

    return true;
}

template <typename T>
bool
appendScalar(const PXR_NS::VtValue& value,
             std::vector<double>* out)
{
    if (!value.IsHolding<T>()) {
        return false;
    }
    out->push_back(static_cast<double>(value.UncheckedGet<T>()));

    return true;
}

// The numbers of a float or int primvar value; false for any other type.
bool
toNumbers(const PXR_NS::VtValue& value,
          std::vector<double>* out)
{
    return appendArray<float>(value, out) || appendArray<double>(value, out) || appendArray<PXR_NS::GfHalf>(value, out)
        || appendArray<int>(value, out) || appendArray<std::int64_t>(value, out) || appendArray<unsigned int>(value, out)
        || appendArray<std::uint64_t>(value, out) || appendArray<unsigned char>(value, out) || appendScalar<float>(value, out)
        || appendScalar<double>(value, out) || appendScalar<PXR_NS::GfHalf>(value, out) || appendScalar<int>(value, out)
        || appendScalar<std::int64_t>(value, out) || appendScalar<unsigned int>(value, out) || appendScalar<std::uint64_t>(value, out)
        || appendScalar<unsigned char>(value, out);
}

typedef std::function<bool(double frame, GeoDetailConstPtr* detail, std::string* errorMessage)> GeometryAt;

/**
 * @brief Where Retime Using takes the values of each instance from: the Instance Values table, the
 * points of the External Geometry input or primvars. Reads are kept, since the same frame is asked
 * for again for every instancer.
 **/
class ValueSource {
public:
    ValueSource(const RetimeSettings& settings,
                const PXR_NS::UsdStageRefPtr& stage,
                const std::function<double(double)>& frameToTime,
                const GeometryAt& geometryAt,
                const std::vector<TableRow>& rows)
        : _settings(settings)
        , _stage(stage)
        , _frameToTime(frameToTime)
        , _geometryAt(geometryAt)
        , _rows(rows)
    {
    }

    /**
     * @brief The value of channel for the instance at index of what is at path, or of the prim at
     * path itself for native instances, at frame. *found is false when there is none. Returns false
     * with *errorMessage set when a read fails, and with it empty when aborted.
     **/
    bool get(ChannelEnum channel,
             const PXR_NS::SdfPath& path,
             std::int64_t index,
             double frame,
             bool* found,
             double* value,
             std::string* errorMessage)
    {
        *found = false;
        const std::string& name = _settings.channelNames[channel];
        if (name.empty()) {
            return true;
        }
        switch (_settings.retimeUsing) {
        case USDRetimeInstances::eRetimeUsingInternal:
            for (const TableRow& row : _rows) {
                if ((row.path != path.GetString()) || (!_settings.native && !row.all && !inRanges(row.ranges, index))) {
                    continue;
                }
                const std::map<std::string, double>::const_iterator it = row.values.find(name);
                if (it != row.values.end()) {
                    *found = true;
                    *value = it->second;
                }
            }

            return true;
        case USDRetimeInstances::eRetimeUsingExternalGeometry: {
            const PointTable* table = nullptr;
            if (!getPoints(channel, frame, &table, errorMessage)) {
                return false;
            }
            const std::map<std::string, std::map<std::int64_t, double>>::const_iterator points = table->values.find(table->hasPath ? path.GetString() : std::string());
            if (points == table->values.end()) {
                return true;
            }
            // A native instance is named by the path attribute alone, and takes its first point.
            const std::map<std::int64_t, double>::const_iterator point = (_settings.native && table->hasPath) ? points->second.begin() : points->second.find(index);
            if (point != points->second.end()) {
                *found = true;
                *value = point->second;
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingPrimitiveProperties: {
            const std::vector<double>& values = getPrimvar(channel, path, frame);
            if ((values.size() == 1) || (_settings.native && !values.empty())) {
                *found = true;
                *value = values.front();
            } else if ((index >= 0) && ((std::size_t)index < values.size())) {
                *found = true;
                *value = values[(std::size_t)index];
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingRandomValues:
            return true;
        }

        return true;
    } // get

    std::vector<std::string> warnings;

private:
    bool getPoints(ChannelEnum channel,
                   double frame,
                   const PointTable** table,
                   std::string* errorMessage)
    {
        const std::pair<int, double> key((int)channel, frame);
        std::map<std::pair<int, double>, PointTable>::iterator it = _points.find(key);
        if (it != _points.end()) {
            *table = &it->second;

            return true;
        }
        PointTable read;
        GeoDetailConstPtr detail;
        if (!_geometryAt(frame, &detail, errorMessage)) {
            return false;
        }
        if (!detail) {
            warnOnce(EffectInstance::tr("Retime Using is External Geometry, but no geometry is connected to the External Geometry input."));
        } else if (!readPoints(*detail, _settings.channelNames[channel], &read, errorMessage)) {
            return false;
        }
        *table = &(_points[key] = read);

        return true;
    }

    bool readPoints(const GeoDetail& detail,
                    const std::string& name,
                    PointTable* table,
                    std::string* errorMessage)
    {
        GeoElementMask mask;
        if (!geoSelectGroupAs(detail, _settings.group, eGeoSelectionClassPoints, &mask, errorMessage)) {
            if (errorMessage->empty()) {
                *errorMessage = EffectInstance::tr("Group could not be read.").toStdString();
            }

            return false;
        }
        const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
        if (!isNumber(attribute)) {
            warnOnce(EffectInstance::tr("The External Geometry points have no number attribute named %1.").arg(QString::fromStdString(name)));

            return true;
        }
        const GeoAttribute* ids = _settings.matchById ? detail.findAttribute(eGeoAttribClassPoint, "id") : nullptr;
        if (_settings.matchById && !isNumber(ids)) {
            warnOnce(EffectInstance::tr("Match By ID is on, but the External Geometry points have no number attribute named id."));

            return true;
        }
        const GeoAttribute* paths = detail.findAttribute(eGeoAttribClassPoint, "path");
        if (paths && (paths->storage() != eGeoStorageString)) {
            paths = nullptr;
        }
        table->hasPath = paths != nullptr;
        detail.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
            if (((std::size_t)offset >= mask.size()) || !mask[(std::size_t)offset]) {
                return;
            }
            const std::int64_t key = ids ? (std::int64_t)std::llround(readNumber(*ids, offset)) : (std::int64_t)index;
            const std::string path = paths ? std::string(paths->getString((std::size_t)offset)) : std::string();
            table->values[path][key] = readNumber(*attribute, offset);
        });

        return true;
    }

    const std::vector<double>& getPrimvar(ChannelEnum channel,
                                          const PXR_NS::SdfPath& path,
                                          double frame)
    {
        const std::tuple<std::string, int, double> key(path.GetString(), (int)channel, frame);
        std::map<std::tuple<std::string, int, double>, std::vector<double>>::iterator it = _primvars.find(key);
        if (it != _primvars.end()) {
            return it->second;
        }
        std::vector<double>& values = _primvars[key];
        const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(path);
        const PXR_NS::UsdGeomPrimvar primvar = prim ? PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(_settings.channelNames[channel])) : PXR_NS::UsdGeomPrimvar();
        PXR_NS::VtValue value;
        if (primvar && primvar.HasValue() && primvar.ComputeFlattened(&value, PXR_NS::UsdTimeCode(_frameToTime(frame))) && !toNumbers(value, &values)) {
            warnOnce(EffectInstance::tr("The primvar %1 of %2 holds no numbers.").arg(QString::fromStdString(_settings.channelNames[channel])).arg(toQString(path)));
        }

        return values;
    }

    void warnOnce(const QString& warning)
    {
        const std::string text = warning.toStdString();
        if (std::find(warnings.begin(), warnings.end(), text) == warnings.end()) {
            warnings.push_back(text);
        }
    }

    const RetimeSettings& _settings;
    PXR_NS::UsdStageRefPtr _stage;
    std::function<double(double)> _frameToTime;
    GeometryAt _geometryAt;
    const std::vector<TableRow>& _rows;
    std::map<std::pair<int, double>, PointTable> _points;
    std::map<std::tuple<std::string, int, double>, std::vector<double>> _primvars;
};

// The timing of one instance: its prototype is shown at (frame - offset) / scale.
struct Timing {
    bool set = false;
    double offset = 0.;
    double scale = 1.;

    bool isIdentity() const
    {
        return (offset == 0.) && (scale == 1.);
    }

    double retimedFrame(double frame) const
    {
        return (frame - offset) / scale;
    }
};

// What an attribute is authored with: a default, or time samples.
struct AuthoredValues {
    PXR_NS::VtValue defaultValue;
    PXR_NS::SdfTimeSampleMap samples;
};

struct AuthoredAttribute {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
    AuthoredValues values;
    // The indices attribute of an indexed primvar, blocked since the values are authored flattened.
    PXR_NS::TfToken blockedIndices;
};

struct RetimedPrototype {
    PXR_NS::SdfPath path;
    PXR_NS::SdfPath prototype;
    PXR_NS::SdfLayerOffset offset;
};

struct InstancerEdit {
    PXR_NS::SdfPath path;
    // The whole new prototypes list, empty when it is left as it is.
    PXR_NS::SdfPathVector prototypes;
    std::vector<RetimedPrototype> retimed;
    bool authorsProtoIndices = false;
    AuthoredValues protoIndices;
    std::vector<AuthoredAttribute> attributes;
};

struct NativeEdit {
    PXR_NS::SdfPath path;
    // The prim's whole new references list, empty when it is left as it is.
    std::vector<PXR_NS::SdfReference> references;
    bool authorsTransform = false;
    bool resetsXformStack = false;
    AuthoredValues transform;
    std::vector<AuthoredAttribute> attributes;
};

// Everything the layer is authored from, holding nothing of the stage it was read from.
struct Plan {
    std::vector<InstancerEdit> instancers;
    std::vector<NativeEdit> natives;
    std::vector<std::string> warnings;
    std::vector<std::string> readPaths;
    std::size_t invalidScales = 0;

    bool isEmpty() const
    {
        return instancers.empty() && natives.empty();
    }
};

void
appendValues(const AuthoredValues& values,
             ContentHasher* hasher)
{
    hasher->appendU64((U64)values.defaultValue.GetHash());
    hasher->appendU64(values.samples.size());
    for (const std::pair<const double, PXR_NS::VtValue>& sample : values.samples) {
        hasher->appendDouble(sample.first);
        hasher->appendU64((U64)sample.second.GetHash());
    }
}

void
appendAttributes(const std::vector<AuthoredAttribute>& attributes,
                 ContentHasher* hasher)
{
    hasher->appendU64(attributes.size());
    for (const AuthoredAttribute& attribute : attributes) {
        hasher->appendString(attribute.name.GetString());
        hasher->appendString(attribute.typeName.GetAsToken().GetString());
        hasher->appendString(attribute.blockedIndices.GetString());
        appendValues(attribute.values, hasher);
    }
}

void
appendOffset(const PXR_NS::SdfLayerOffset& offset,
             ContentHasher* hasher)
{
    hasher->appendDouble(offset.GetOffset());
    hasher->appendDouble(offset.GetScale());
}

U64
digestOf(const Plan& plan)
{
    ContentHasher hasher;
    hasher.appendU64(plan.instancers.size());
    for (const InstancerEdit& edit : plan.instancers) {
        hasher.appendString(edit.path.GetString());
        hasher.appendU64(edit.prototypes.size());
        for (const PXR_NS::SdfPath& path : edit.prototypes) {
            hasher.appendString(path.GetString());
        }
        hasher.appendU64(edit.retimed.size());
        for (const RetimedPrototype& retimed : edit.retimed) {
            hasher.appendString(retimed.path.GetString());
            hasher.appendString(retimed.prototype.GetString());
            appendOffset(retimed.offset, &hasher);
        }
        hasher.appendBool(edit.authorsProtoIndices);
        appendValues(edit.protoIndices, &hasher);
        appendAttributes(edit.attributes, &hasher);
    }
    hasher.appendU64(plan.natives.size());
    for (const NativeEdit& edit : plan.natives) {
        hasher.appendString(edit.path.GetString());
        hasher.appendU64(edit.references.size());
        for (const PXR_NS::SdfReference& reference : edit.references) {
            hasher.appendString(reference.GetAssetPath());
            hasher.appendString(reference.GetPrimPath().GetString());
            appendOffset(reference.GetLayerOffset(), &hasher);
            hasher.appendU64((U64)PXR_NS::VtValue(reference.GetCustomData()).GetHash());
        }
        hasher.appendBool(edit.authorsTransform);
        hasher.appendBool(edit.resetsXformStack);
        appendValues(edit.transform, &hasher);
        appendAttributes(edit.attributes, &hasher);
    }

    return hasher.finalize();
}

// Instances moved to one retimed time at one frame: their positions then, and at that time.
struct Group {
    double time = 0.;
    std::vector<std::int64_t> targets;
    std::vector<std::int64_t> sources;
};

// Copies into an array value, element by element, those of the same array type at other times.
struct Resampler {
    const std::vector<Group>* groups;
    const std::vector<PXR_NS::VtValue>* sources;
    std::size_t elementSize;

    template <typename T>
    PXR_NS::VtValue operator()(const PXR_NS::VtArray<T>& base) const
    {
        PXR_NS::VtArray<T> out(base);
        T* data = nullptr;
        for (std::size_t g = 0; g < groups->size(); ++g) {
            const PXR_NS::VtValue& source = (*sources)[g];
            if (!source.IsHolding<PXR_NS::VtArray<T>>()) {
                continue;
            }
            const PXR_NS::VtArray<T>& from = source.UncheckedGet<PXR_NS::VtArray<T>>();
            const Group& group = (*groups)[g];
            for (std::size_t i = 0; i < group.targets.size(); ++i) {
                const std::int64_t target = group.targets[i];
                const std::int64_t element = group.sources[i];
                if ((target < 0) || (element < 0) || ((std::size_t)(target + 1) * elementSize > out.size())
                    || ((std::size_t)(element + 1) * elementSize > from.size())) {
                    continue;
                }
                if (!data) {
                    data = out.data();
                }
                const T* first = from.cdata() + (std::size_t)element * elementSize;
                std::copy(first, first + elementSize, data + (std::size_t)target * elementSize);
            }
        }

        return PXR_NS::VtValue::Take(out);
    }

    PXR_NS::VtValue operator()(const PXR_NS::VtValue& value) const
    {
        return value;
    }
};

// An attribute retimed per instance, read flattened when it is a primvar.
struct Resampled {
    PXR_NS::UsdAttribute attribute;
    PXR_NS::UsdGeomPrimvar primvar;
    std::size_t elementSize = 1;
    AuthoredAttribute authored;

    PXR_NS::VtValue read(double time) const
    {
        PXR_NS::VtValue value;
        const bool ok = primvar ? primvar.ComputeFlattened(&value, PXR_NS::UsdTimeCode(time)) : attribute.Get(&value, PXR_NS::UsdTimeCode(time));

        return ok ? value : PXR_NS::VtValue();
    }
};

// The animated primvars of prim, with interpolation one of interpolations or any when it is empty.
void
addPrimvars(const PXR_NS::UsdPrim& prim,
            const std::vector<PXR_NS::TfToken>& interpolations,
            std::vector<Resampled>* resampled)
{
    for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvars()) {
        if (!interpolations.empty() && (std::find(interpolations.begin(), interpolations.end(), primvar.GetInterpolation()) == interpolations.end())) {
            continue;
        }
        if (!primvar.HasAuthoredValue() || !primvar.ValueMightBeTimeVarying()) {
            continue;
        }
        Resampled entry;
        entry.primvar = primvar;
        entry.elementSize = (std::size_t)std::max(1, primvar.GetElementSize());
        entry.authored.name = primvar.GetName();
        entry.authored.typeName = primvar.GetTypeName();
        if (primvar.IsIndexed()) {
            entry.authored.blockedIndices = primvar.GetIndicesAttr().GetName();
        }
        resampled->push_back(entry);
    }
}

// Whether anything at or under prim can change over time.
bool
isAnimated(const PXR_NS::UsdPrim& prim)
{
    for (const PXR_NS::UsdPrim& descendant : PXR_NS::UsdPrimRange(prim, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimAllPrimsPredicate))) {
        for (const PXR_NS::UsdAttribute& attribute : descendant.GetAttributes()) {
            if (attribute.ValueMightBeTimeVarying()) {
                return true;
            }
        }
    }

    return false;
}

// What reading one instancer or native instance needs.
struct ReadContext {
    const RetimeSettings* settings = nullptr;
    PXR_NS::UsdStageRefPtr stage;
    ValueSource* source = nullptr;
    // The project's whole frames, which time-dependent values are sampled at.
    std::vector<double> frames;
    std::function<double(double)> frameToTime;
    std::function<bool()> aborted;
    std::map<PXR_NS::SdfPath, bool> animatedPrototypes;
    Plan* plan = nullptr;
};

// The timing at the Evaluation Frame of the instance at index of path, or of the prim at path.
bool
getTiming(ReadContext* context,
          const PXR_NS::SdfPath& path,
          std::int64_t index,
          U64 randomKey,
          Timing* timing,
          std::string* errorMessage)
{
    const RetimeSettings& settings = *context->settings;
    const double frame = settings.evaluationFrame;
    *timing = Timing();
    if (settings.explicitFrame) {
        bool found = false;
        double value = 0.;
        if (!context->source->get(eChannelExplicitFrame, path, index, frame, &found, &value, errorMessage)) {
            return false;
        }
        if (found) {
            timing->set = true;
            timing->offset = frame - quantized(settings, value);
        }

        return true;
    }
    if (!settings.useFrameOffset && !settings.useTimeScale) {
        return true;
    }
    double offset = 0.;
    double scale = 1.;
    bool any = false;
    if (settings.retimeUsing == USDRetimeInstances::eRetimeUsingRandomValues) {
        any = true;
        if (settings.useFrameOffset) {
            offset = randomValue(settings.frameOffsetRange, randomKey) + settings.globalFrameOffset;
        }
        if (settings.useTimeScale) {
            scale = randomValue(settings.timeScaleRange, randomKey);
        }
    } else {
        bool found = false;
        double value = 0.;
        if (settings.useFrameOffset) {
            if (!context->source->get(eChannelFrameOffset, path, index, frame, &found, &value, errorMessage)) {
                return false;
            }
            if (found) {
                offset = value;
                any = true;
            }
        }
        if (settings.useTimeScale) {
            if (!context->source->get(eChannelTimeScale, path, index, frame, &found, &value, errorMessage)) {
                return false;
            }
            if (found) {
                scale = value;
                any = true;
            }
        }
        if (settings.retimeUsing == USDRetimeInstances::eRetimeUsingPrimitiveProperties) {
            any = true;
            if (settings.useFrameOffset) {
                offset += settings.globalFrameOffset;
            }
        }
    }
    if (!any) {
        return true;
    }
    if (settings.useTimeScale) {
        scale *= settings.globalTimeScale;
    }
    offset = quantized(settings, offset);
    if (!std::isfinite(offset) || !std::isfinite(scale) || (scale == 0.)) {
        ++context->plan->invalidScales;

        return true;
    }
    timing->set = true;
    timing->offset = offset;
    timing->scale = scale;

    return true;
} // getTiming

U64
randomKeyOf(const PXR_NS::SdfPath& path,
            std::int64_t id)
{
    ContentHasher hasher;
    hasher.appendString(path.GetString());
    hasher.appendI64(id);

    return hasher.finalize();
}

bool
isAnimatedPrototype(ReadContext* context,
                    const PXR_NS::SdfPath& path)
{
    const std::map<PXR_NS::SdfPath, bool>::const_iterator it = context->animatedPrototypes.find(path);
    if (it != context->animatedPrototypes.end()) {
        return it->second;
    }
    const PXR_NS::UsdPrim prim = context->stage->GetPrimAtPath(path);
    const bool animated = prim && isAnimated(prim);
    context->animatedPrototypes[path] = animated;

    return animated;
}

void
setValues(const std::vector<double>& times,
          const std::vector<PXR_NS::VtValue>& values,
          bool sampled,
          AuthoredValues* authored)
{
    if (!sampled) {
        authored->defaultValue = values.empty() ? PXR_NS::VtValue() : values.front();

        return;
    }
    for (std::size_t f = 0; (f < times.size()) && (f < values.size()); ++f) {
        if (!values[f].IsEmpty()) {
            authored->samples[times[f]] = values[f];
        }
    }
}

/**
 * @brief Reads one point instancer into an InstancerEdit: retimed prototypes for the distinct
 * timings of its animated prototypes, its protoIndices pointing at them, and its per-instance
 * arrays resampled when asked.
 **/
class InstancerReader {
public:
    InstancerReader(ReadContext* context,
                    const InstanceSelector::Selection& selection)
        : _context(context)
        , _settings(*context->settings)
        , _selection(selection)
        , _instancer(context->stage->GetPrimAtPath(selection.path))
    {
    }

    bool read(InstancerEdit* edit,
              std::string* errorMessage)
    {
        edit->path = _selection.path;
        _selected.assign((std::size_t)_selection.instanceCount, 0);
        for (const InstanceSelector::IndexRange& range : _selection.indices) {
            for (std::int64_t index = std::max<std::int64_t>(0, range.first); (index <= range.last) && (index < _selection.instanceCount); ++index) {
                _selected[(std::size_t)index] = 1;
            }
        }
        if (!_settings.explicitFrame) {
            _timings.resize((std::size_t)_selection.instanceCount);
            for (std::int64_t index = 0; index < _selection.instanceCount; ++index) {
                if (_selected[(std::size_t)index]
                    && !getTiming(_context, _selection.path, index, randomKeyOf(_selection.path, _selection.getId(index)), &_timings[(std::size_t)index], errorMessage)) {
                    return false;
                }
            }
        }
        _instancer.GetPrototypesRel().GetTargets(&_prototypes);

        return readPrototypes(edit, errorMessage) && readResampled(edit, errorMessage);
    }

private:
    // The timing of each instance at frame, by its position then, and the protoIndices then.
    bool timingsAt(double frame,
                   std::vector<Timing>* timings,
                   PXR_NS::VtIntArray* protoIndices,
                   std::string* errorMessage)
    {
        const double time = _context->frameToTime(frame);
        const double evaluationTime = _context->frameToTime(_settings.evaluationFrame);
        protoIndices->clear();
        _instancer.GetProtoIndicesAttr().Get(protoIndices, PXR_NS::UsdTimeCode(time));
        timings->assign(protoIndices->size(), Timing());
        std::vector<std::int64_t> positions((std::size_t)_selection.instanceCount);
        std::iota(positions.begin(), positions.end(), std::int64_t(0));
        if ((time != evaluationTime)
            && !InstanceSelector::mapPositions(_context->stage, _selection.path, PXR_NS::UsdTimeCode(evaluationTime), PXR_NS::UsdTimeCode(time), &positions, errorMessage)) {
            return false;
        }
        for (std::size_t k = 0; k < positions.size(); ++k) {
            const std::int64_t position = positions[k];
            if ((position < 0) || ((std::size_t)position >= timings->size()) || !_selected[k]) {
                continue;
            }
            Timing& timing = (*timings)[(std::size_t)position];
            if (!_settings.explicitFrame) {
                timing = _timings[k];
                continue;
            }
            // The table names instances by their index at the Evaluation Frame; the other sources
            // are read at each frame.
            const bool fromTable = _settings.retimeUsing == USDRetimeInstances::eRetimeUsingInternal;
            bool found = false;
            double value = 0.;
            if (!_context->source->get(eChannelExplicitFrame, _selection.path, fromTable ? (std::int64_t)k : position,
                                       fromTable ? _settings.evaluationFrame : frame, &found, &value, errorMessage)) {
                return false;
            }
            if (found) {
                timing.set = true;
                timing.offset = frame - quantized(_settings, value);
            }
        }

        return true;
    }

    bool isRetimedPrototype(const Timing& timing,
                            int prototype)
    {
        return timing.set && (prototype >= 0) && ((std::size_t)prototype < _prototypes.size()) && !(_settings.onlyAffectRetimed && timing.isIdentity())
            && isAnimatedPrototype(_context, _prototypes[(std::size_t)prototype]);
    }

    std::string nameFor(int prototype,
                        int bucket,
                        const std::set<std::string>& taken)
    {
        const std::string name = _prototypes[(std::size_t)prototype].GetName();
        bool shared = false;
        for (std::size_t p = 0; p < _prototypes.size(); ++p) {
            shared = shared || (((int)p != prototype) && (_prototypes[p].GetName() == name));
        }
        const std::string base = (shared ? name + std::to_string(prototype) : name) + "_" + std::to_string(bucket);
        const PXR_NS::SdfPath container = _selection.path.AppendChild(PXR_NS::TfToken(kRetimedPrototypes));
        std::string candidate = base;
        // An upstream retime of the same instancer can hold the name already.
        for (int suffix = 1; taken.count(candidate) || _context->stage->GetPrimAtPath(container.AppendChild(PXR_NS::TfToken(candidate))); ++suffix) {
            candidate = base + "_" + std::to_string(suffix);
        }

        return candidate;
    }

    bool readPrototypes(InstancerEdit* edit,
                        std::string* errorMessage)
    {
        if (!_settings.retimePrototypes || _prototypes.empty()) {
            return true;
        }
        const bool sampled = _settings.explicitFrame || _instancer.GetProtoIndicesAttr().ValueMightBeTimeVarying() || _instancer.GetIdsAttr().ValueMightBeTimeVarying();
        const std::vector<double> frames = sampled ? _context->frames : std::vector<double>(1, _settings.evaluationFrame);
        typedef std::pair<double, double> Key;
        std::set<std::pair<int, Key>> used;
        std::vector<Timing> timings;
        PXR_NS::VtIntArray protoIndices;
        for (double frame : frames) {
            if (_context->aborted && _context->aborted()) {
                errorMessage->clear();

                return false;
            }
            if (!timingsAt(frame, &timings, &protoIndices, errorMessage)) {
                return false;
            }
            for (std::size_t j = 0; j < timings.size(); ++j) {
                if (isRetimedPrototype(timings[j], protoIndices[j])) {
                    used.insert(std::make_pair(protoIndices[j], Key(timings[j].offset, timings[j].scale)));
                }
            }
        }
        if (used.empty()) {
            return true;
        }
        std::map<Key, int> buckets;
        for (const std::pair<int, Key>& entry : used) {
            buckets[entry.second] = 0;
        }
        int bucket = 0;
        for (std::pair<const Key, int>& entry : buckets) {
            entry.second = bucket++;
        }
        std::map<std::pair<int, Key>, int> newIndices;
        std::set<std::string> taken;
        const PXR_NS::SdfPath container = _selection.path.AppendChild(PXR_NS::TfToken(kRetimedPrototypes));
        edit->prototypes = _prototypes;
        for (const std::pair<int, Key>& entry : used) {
            const std::string name = nameFor(entry.first, buckets[entry.second], taken);
            taken.insert(name);
            RetimedPrototype retimed;
            retimed.path = container.AppendChild(PXR_NS::TfToken(name));
            retimed.prototype = _prototypes[(std::size_t)entry.first];
            retimed.offset = PXR_NS::SdfLayerOffset(_context->frameToTime(entry.second.first), entry.second.second);
            newIndices[entry] = (int)edit->prototypes.size();
            edit->prototypes.push_back(retimed.path);
            edit->retimed.push_back(retimed);
        }

        std::vector<double> times;
        std::vector<PXR_NS::VtValue> values;
        for (double frame : frames) {
            if (!timingsAt(frame, &timings, &protoIndices, errorMessage)) {
                return false;
            }
            for (std::size_t j = 0; j < timings.size(); ++j) {
                if (isRetimedPrototype(timings[j], protoIndices[j])) {
                    protoIndices[j] = newIndices[std::make_pair(protoIndices[j], Key(timings[j].offset, timings[j].scale))];
                }
            }
            times.push_back(_context->frameToTime(frame));
            values.push_back(PXR_NS::VtValue(protoIndices));
        }
        edit->authorsProtoIndices = true;
        setValues(times, values, sampled, &edit->protoIndices);

        return true;
    } // readPrototypes

    bool readResampled(InstancerEdit* edit,
                       std::string* errorMessage)
    {
        std::vector<Resampled> resampled;
        if (_settings.retimeTransforms) {
            const char* const names[] = { "positions", "orientations", "orientationsf", "scales", "velocities", "accelerations", "angularVelocities" };
            for (const char* name : names) {
                const PXR_NS::UsdAttribute attribute = _instancer.GetPrim().GetAttribute(PXR_NS::TfToken(name));
                if (attribute && attribute.HasAuthoredValue() && attribute.ValueMightBeTimeVarying()) {
                    Resampled entry;
                    entry.attribute = attribute;
                    entry.authored.name = attribute.GetName();
                    entry.authored.typeName = attribute.GetTypeName();
                    resampled.push_back(entry);
                }
            }
        }
        if (_settings.retimePrimvars) {
            addPrimvars(_instancer.GetPrim(), { PXR_NS::UsdGeomTokens->vertex, PXR_NS::UsdGeomTokens->varying }, &resampled);
        }
        if (resampled.empty()) {
            return true;
        }
        std::vector<Timing> timings;
        PXR_NS::VtIntArray protoIndices;
        bool retimesAny = false;
        for (double frame : _context->frames) {
            if (_context->aborted && _context->aborted()) {
                errorMessage->clear();

                return false;
            }
            if (!timingsAt(frame, &timings, &protoIndices, errorMessage)) {
                return false;
            }
            const double time = _context->frameToTime(frame);
            std::map<double, Group> byTime;
            for (std::size_t j = 0; j < timings.size(); ++j) {
                if (!timings[j].set) {
                    continue;
                }
                const double retimed = _context->frameToTime(timings[j].retimedFrame(frame));
                if (retimed != time) {
                    byTime[retimed].targets.push_back((std::int64_t)j);
                }
            }
            std::vector<Group> groups;
            for (std::pair<const double, Group>& entry : byTime) {
                entry.second.time = entry.first;
                entry.second.sources = entry.second.targets;
                if (!InstanceSelector::mapPositions(_context->stage, _selection.path, PXR_NS::UsdTimeCode(time), PXR_NS::UsdTimeCode(entry.first), &entry.second.sources, errorMessage)) {
                    return false;
                }
                groups.push_back(entry.second);
            }
            retimesAny = retimesAny || !groups.empty();
            for (Resampled& entry : resampled) {
                const PXR_NS::VtValue base = entry.read(time);
                if (base.IsEmpty()) {
                    continue;
                }
                std::vector<PXR_NS::VtValue> sources;
                sources.reserve(groups.size());
                for (const Group& group : groups) {
                    sources.push_back(entry.read(group.time));
                }
                const Resampler resampler = { &groups, &sources, entry.elementSize };
                entry.authored.values.samples[time] = PXR_NS::VtVisitValue(base, resampler);
            }
        }
        if (!retimesAny) {
            return true;
        }
        for (const Resampled& entry : resampled) {
            if (!entry.authored.values.samples.empty()) {
                edit->attributes.push_back(entry.authored);
            }
        }

        return true;
    } // readResampled

    ReadContext* _context;
    const RetimeSettings& _settings;
    const InstanceSelector::Selection& _selection;
    PXR_NS::UsdGeomPointInstancer _instancer;
    std::vector<char> _selected;
    // By instance index at the Evaluation Frame.
    std::vector<Timing> _timings;
    PXR_NS::SdfPathVector _prototypes;
};

/**
 * @brief The references of the native instance prim, each with timing's layer offset applied over
 * the one it composes with. False with *why set when one cannot be rewritten in the node's layer.
 **/
bool
retimeReferences(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::UsdPrim& prim,
                 const PXR_NS::SdfLayerOffset& retime,
                 std::vector<PXR_NS::SdfReference>* references,
                 QString* why)
{
    PXR_NS::UsdPrimCompositionQuery query = PXR_NS::UsdPrimCompositionQuery::GetDirectReferences(prim);
    for (const PXR_NS::UsdPrimCompositionQueryArc& arc : query.GetCompositionArcs()) {
        PXR_NS::SdfReferenceEditorProxy editor;
        PXR_NS::SdfReference reference;
        if (!arc.GetIntroducingNode().IsRootNode() || !arc.GetIntroducingListEditor(&editor, &reference)) {
            *why = EffectInstance::tr("%1 has a reference from outside its own opinions, such as from a variant.").arg(toQString(prim.GetPath()));

            return false;
        }
        std::string assetPath = reference.GetAssetPath();
        if (!assetPath.empty()) {
            assetPath = PXR_NS::SdfComputeAssetPathRelativeToLayer(arc.GetIntroducingLayer(), assetPath);
        } else if (!stage->HasLocalLayer(arc.GetIntroducingLayer())) {
            *why = EffectInstance::tr("%1 has an internal reference to a layer outside the scene's own layers.").arg(toQString(prim.GetPath()));

            return false;
        }
        // The arc's offset to the root already holds the reference's own and its layer's.
        const PXR_NS::SdfLayerOffset offset = retime * arc.GetTargetNode().GetMapToRoot().GetTimeOffset();
        references->push_back(PXR_NS::SdfReference(assetPath, reference.GetPrimPath(), offset, reference.GetCustomData()));
    }
    if (references->empty()) {
        *why = EffectInstance::tr("%1 has no reference to retime.").arg(toQString(prim.GetPath()));

        return false;
    }

    return true;
}

bool
readNative(ReadContext* context,
           const PXR_NS::UsdPrim& prim,
           std::int64_t index,
           NativeEdit* edit,
           std::string* errorMessage)
{
    const RetimeSettings& settings = *context->settings;
    Timing timing;
    if (!getTiming(context, prim.GetPath(), index, randomKeyOf(prim.GetPath(), 0), &timing, errorMessage)) {
        return false;
    }
    if (!timing.set) {
        return true;
    }
    edit->path = prim.GetPath();
    if (settings.retimePrototypes && !(settings.onlyAffectRetimed && timing.isIdentity()) && isAnimated(prim)) {
        QString why;
        const PXR_NS::SdfLayerOffset retime(context->frameToTime(timing.offset), timing.scale);
        if (!retimeReferences(context->stage, prim, retime, &edit->references, &why)) {
            edit->references.clear();
            context->plan->warnings.push_back(why.toStdString());
        }
    }
    if (timing.isIdentity()) {
        return true;
    }
    const PXR_NS::UsdGeomXformable xformable(prim);
    if (settings.retimeTransforms && xformable && xformable.TransformMightBeTimeVarying()) {
        edit->authorsTransform = true;
        for (double frame : context->frames) {
            PXR_NS::GfMatrix4d transform(1.);
            bool resets = false;
            xformable.GetLocalTransformation(&transform, &resets, PXR_NS::UsdTimeCode(context->frameToTime(timing.retimedFrame(frame))));
            edit->transform.samples[context->frameToTime(frame)] = PXR_NS::VtValue(transform);
            edit->resetsXformStack = edit->resetsXformStack || resets;
        }
    }
    if (settings.retimePrimvars) {
        std::vector<Resampled> resampled;
        addPrimvars(prim, std::vector<PXR_NS::TfToken>(), &resampled);
        for (Resampled& entry : resampled) {
            for (double frame : context->frames) {
                const PXR_NS::VtValue value = entry.read(context->frameToTime(timing.retimedFrame(frame)));
                if (!value.IsEmpty()) {
                    entry.authored.values.samples[context->frameToTime(frame)] = value;
                }
            }
            if (!entry.authored.values.samples.empty()) {
                edit->attributes.push_back(entry.authored);
            }
        }
    }

    return true;
} // readNative

bool
authorValues(const PXR_NS::SdfAttributeSpecHandle& attribute,
             const AuthoredValues& values)
{
    if (!attribute) {
        return false;
    }
    if (values.samples.empty()) {
        return values.defaultValue.IsEmpty() || attribute->SetDefaultValue(values.defaultValue);
    }

    return attribute->SetField(PXR_NS::SdfFieldKeys->TimeSamples, PXR_NS::VtValue(values.samples));
}

bool
authorAttributes(const PXR_NS::SdfPrimSpecHandle& prim,
                 const std::vector<AuthoredAttribute>& attributes)
{
    for (const AuthoredAttribute& attribute : attributes) {
        if (!authorValues(PXR_NS::SdfAttributeSpec::New(prim, attribute.name.GetString(), attribute.typeName), attribute.values)) {
            return false;
        }
        if (!attribute.blockedIndices.IsEmpty()) {
            const PXR_NS::SdfAttributeSpecHandle indices = PXR_NS::SdfAttributeSpec::New(prim, attribute.blockedIndices.GetString(), PXR_NS::SdfValueTypeNames->IntArray);
            if (!indices || !indices->SetDefaultValue(PXR_NS::VtValue(PXR_NS::SdfValueBlock()))) {
                return false;
            }
        }
    }

    return true;
}

bool
authorPlan(const SceneLayerEdit& edit,
           const Plan& plan,
           std::string* errorMessage)
{
    errorMessage->clear();
    if (!edit.layer) {
        return fail(EffectInstance::tr("No layer to author."), errorMessage);
    }
    PXR_NS::SdfChangeBlock block;
    PXR_NS::TfErrorMark mark;
    const auto failAt = [&mark, errorMessage](const PXR_NS::SdfPath& path) {
        mark.Clear();

        return fail(EffectInstance::tr("USD could not author %1.").arg(toQString(path)), errorMessage);
    };
    for (const InstancerEdit& instancer : plan.instancers) {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, instancer.path);
        if (!prim) {
            return failAt(instancer.path);
        }
        if (!instancer.retimed.empty()) {
            const PXR_NS::SdfPath containerPath = instancer.path.AppendChild(PXR_NS::TfToken(kRetimedPrototypes));
            const PXR_NS::SdfPrimSpecHandle container = PXR_NS::SdfCreatePrimInLayer(edit.layer, containerPath);
            if (!container) {
                return failAt(containerPath);
            }
            container->SetSpecifier(PXR_NS::SdfSpecifierDef);
            container->SetTypeName(std::string("Scope"));
            for (const RetimedPrototype& retimed : instancer.retimed) {
                const PXR_NS::SdfPrimSpecHandle child = PXR_NS::SdfPrimSpec::New(container, retimed.path.GetName(), PXR_NS::SdfSpecifierDef, std::string());
                if (!child) {
                    return failAt(retimed.path);
                }
                PXR_NS::SdfReferenceListOp references;
                references.SetPrependedItems({ PXR_NS::SdfReference(std::string(), retimed.prototype, retimed.offset) });
                child->SetInfo(PXR_NS::SdfFieldKeys->References, PXR_NS::VtValue(references));
            }
        }
        if (!instancer.prototypes.empty()) {
            const PXR_NS::SdfRelationshipSpecHandle relationship = PXR_NS::SdfRelationshipSpec::New(prim, PXR_NS::UsdGeomTokens->prototypes.GetString(), false);
            if (!relationship) {
                return failAt(instancer.path);
            }
            for (const PXR_NS::SdfPath& target : instancer.prototypes) {
                relationship->GetTargetPathList().GetExplicitItems().push_back(target);
            }
        }
        if (instancer.authorsProtoIndices
            && !authorValues(PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->protoIndices.GetString(), PXR_NS::SdfValueTypeNames->IntArray), instancer.protoIndices)) {
            return failAt(instancer.path);
        }
        if (!authorAttributes(prim, instancer.attributes)) {
            return failAt(instancer.path);
        }
    }
    const PXR_NS::TfToken opName("xformOp:transform");
    for (const NativeEdit& native : plan.natives) {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, native.path);
        if (!prim) {
            return failAt(native.path);
        }
        if (!native.references.empty()) {
            prim->SetInfo(PXR_NS::SdfFieldKeys->References, PXR_NS::VtValue(PXR_NS::SdfReferenceListOp::CreateExplicit(native.references)));
        }
        if (native.authorsTransform) {
            PXR_NS::VtTokenArray order;
            if (native.resetsXformStack) {
                order.push_back(PXR_NS::UsdGeomXformOpTypes->resetXformStack);
            }
            order.push_back(opName);
            const PXR_NS::SdfAttributeSpecHandle opOrder = PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->xformOpOrder.GetString(), PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform);
            if (!authorValues(PXR_NS::SdfAttributeSpec::New(prim, opName.GetString(), PXR_NS::SdfValueTypeNames->Matrix4d), native.transform) || !opOrder
                || !opOrder->SetDefaultValue(PXR_NS::VtValue(order))) {
                return failAt(native.path);
            }
        }
        if (!authorAttributes(prim, native.attributes)) {
            return failAt(native.path);
        }
    }
    if (!mark.IsClean()) {
        mark.Clear();

        return fail(EffectInstance::tr("USD could not author the retimed instances."), errorMessage);
    }

    return true;
} // authorPlan
} // anonymous namespace

USDRetimeInstances::USDRetimeInstances(NodePtr node)
    : NativeEffectBase(node)
{
}

USDRetimeInstances::~USDRetimeInstances()
{
}

const NodeSpec*
USDRetimeInstances::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDRetimeInstances::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobGroupPtr currentGroup;

    const auto place = [&page, &currentGroup](const KnobIPtr& knob) {
        page->addKnob(knob);
        if (currentGroup) {
            currentGroup->addKnob(knob);
        }
    };
    const auto addChoice = [this, &place](const QString& label,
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
        place(knob);

        return knob;
    };
    const auto addBool = [this, &place](const QString& label,
                                        const char* name,
                                        bool defaultValue,
                                        const QString& toolTip) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        place(knob);

        return knob;
    };
    const auto addString = [this, &place](const QString& label,
                                          const char* name,
                                          const std::string& defaultValue,
                                          const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        place(knob);

        return knob;
    };
    const auto addDouble = [this, &place](const QString& label,
                                          const char* name,
                                          double defaultValue,
                                          const QString& toolTip) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        place(knob);

        return knob;
    };
    const auto addInt = [this, &place](const QString& label,
                                       const char* name,
                                       int defaultValue,
                                       const QString& toolTip) {
        KnobIntPtr knob = createKnob<KnobInt>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        place(knob);

        return knob;
    };
    const auto beginGroup = [this, &page, &currentGroup](const QString& label,
                                                         const char* name) {
        currentGroup.reset();
        KnobGroupPtr group = createKnob<KnobGroup>(label);
        group->setName(name);
        group->setDefaultValue(true);
        page->addKnob(group);
        currentGroup = group;
    };
    const std::vector<ChoiceOption> distributions = {
        ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Every value is as likely as any other.").toStdString()),
        ChoiceOption("normal", tr("Normal").toStdString(), tr("Values near the middle of the range are the most likely.").toStdString())
    };

    _type = addChoice(tr("Type"), kUSDRetimeInstancesParamType,
                      { ChoiceOption("pointInstancer", tr("Point Instancer").toStdString(),
                                     tr("Retimes the instances of point instancers.").toStdString()),
                        ChoiceOption("nativeInstances", tr("Native Instances").toStdString(),
                                     tr("Retimes prims through their references, such as instanceable prims.").toStdString()) },
                      (int)eTypePointInstancer,
                      tr("The kind of instances to retime."));
    _instances.create(this, page, kUSDRetimeInstancesParamInstances, tr("Instances"),
                      tr("The instances to retime. For point instances, write the path of the instancer, then their indices in "
                         "angle brackets: /World/inst<3> is one instance, /World/inst<0 2-5> several. The first instance is 0, "
                         "counted at Evaluation Frame. An instancer without angle brackets gives all of its instances. For native "
                         "instances, write the paths of the prims, or a pattern such as /World/tree*."));
    _instances.getKnob()->setInstanceSelectorHint(true);
    _retimeUsing = addChoice(tr("Retime Using"), kUSDRetimeInstancesParamRetimeUsing,
                             { ChoiceOption("internal", tr("Internal").toStdString(),
                                            tr("Values written in Instance Values.").toStdString()),
                               ChoiceOption("externalGeometry", tr("External Geometry").toStdString(),
                                            tr("Point attributes of the geometry connected to the External Geometry input.").toStdString()),
                               ChoiceOption("primitiveProperties", tr("Primitive Properties").toStdString(),
                                            tr("Primvars of the instancer, one value per instance, or of each native instance.").toStdString()),
                               ChoiceOption("randomValues", tr("Random Values").toStdString(),
                                            tr("Random frame offsets and time scales, picked per instance from a range.").toStdString()) },
                             (int)eRetimeUsingInternal,
                             tr("Where the frame offset, time scale or frame of each instance comes from."));
    KnobStringPtr instanceValues = addString(tr("Instance Values"), kUSDRetimeInstancesParamInstanceValues, std::string(),
                                             tr("The values of instances when Retime Using is Internal, one line each. A line starts with "
                                                "what it retimes, as in Instances, followed by name=value pairs whose names are those set "
                                                "in the attribute controls, such as\n/World/inst<0-9> frameoffset=12 timescale=0.5\nLater "
                                                "lines win over earlier ones. Lines starting with # are skipped."));
    instanceValues->setAsMultiLine();
    _instanceValues = instanceValues;
    _retimeMethod = addChoice(tr("Retime Method"), kUSDRetimeInstancesParamRetimeMethod,
                              { ChoiceOption("frameOffsetAndTimeScale", tr("Frame Offset And Time Scale").toStdString(),
                                             tr("Shifts and speeds up or slows down the animation of each instance.").toStdString()),
                                ChoiceOption("explicitFrame", tr("Explicit Frame").toStdString(),
                                             tr("Shows each instance as it is at the frame its value gives, which can itself be "
                                                "animated.")
                                                 .toStdString()) },
                              (int)eRetimeMethodFrameOffsetAndTimeScale,
                              tr("How the values of an instance retime it. Random Values always use a frame offset and time scale."));
    _matchById = addBool(tr("Match By ID"), kUSDRetimeInstancesParamMatchById, false,
                         tr("Matches the points of the External Geometry input to instances by their id attribute instead of by "
                            "point number."));
    _group = addString(tr("Group"), kUSDRetimeInstancesParamGroup, std::string(),
                       tr("The point group of the External Geometry input whose points are read. Leave it empty for all points."));
    _retimePrototypes = addBool(tr("Retime Prototypes"), kUSDRetimeInstancesParamRetimePrototypes, true,
                                tr("Retimes the animation inside the prototypes. A point instancer gets one retimed copy of a "
                                   "prototype for each distinct timing, under RetimedPrototypes inside it; prototypes without "
                                   "animation are left as they are."));
    _retimeTransforms = addBool(tr("Retime Transforms"), kUSDRetimeInstancesParamRetimeTransforms, false,
                                tr("Also retimes the motion of each instance: the positions, orientations, scales and velocities of "
                                   "point instances, or the transform of native instances."));
    _retimePrimvars = addBool(tr("Retime Primvars"), kUSDRetimeInstancesParamRetimePrimvars, false,
                              tr("Also retimes animated primvars: those with one value per point instance, or all of those on a "
                                 "native instance."));
    _onlyAffectRetimed = addBool(tr("Only Affect Retimed"), kUSDRetimeInstancesParamOnlyAffectRetimed, true,
                                 tr("Leaves instances whose timing changes nothing on their own prototypes. When off, they also "
                                    "get a retimed copy."));
    _evaluationFrame = addDouble(tr("Evaluation Frame"), kUSDRetimeInstancesParamEvaluationFrame, 1.,
                                 tr("The project frame the values of the instances are read at, and their indices counted at. With "
                                    "Explicit Frame, values from primvars and geometry are read at every frame instead."));
    KnobDoublePtr quantize = addDouble(tr("Quantize"), kUSDRetimeInstancesParamQuantize, 1.,
                                       tr("Rounds frame offsets and explicit frames to multiples of this many frames, so that instances "
                                          "share fewer retimed prototypes. 0 keeps them exact."));
    quantize->setMinimum(0.);
    quantize->setDisplayMinimum(0.);
    quantize->setDisplayMaximum(10.);
    _quantize = quantize;

    beginGroup(tr("Frame Offset"), "frameOffset");
    _useFrameOffset = addBool(tr("Use Frame Offset"), kUSDRetimeInstancesParamUseFrameOffset, true,
                              tr("Delays the animation of each instance by its frame offset: an offset of 10 shows at frame 11 what "
                                 "was at frame 1."));
    _frameOffsetAttribute = addString(tr("Frame Offset Attribute"), kUSDRetimeInstancesParamFrameOffsetAttribute, "frameoffset",
                                      tr("The name frame offsets are written with in Instance Values, or the point attribute of the "
                                         "External Geometry input that holds them."));
    _frameOffsetPrimvar = addString(tr("Frame Offset Primvar"), kUSDRetimeInstancesParamFrameOffsetPrimvar, "frameoffset",
                                    tr("The primvar that holds frame offsets when Retime Using is Primitive Properties."));
    _globalFrameOffset = addDouble(tr("Global Frame Offset"), kUSDRetimeInstancesParamGlobalFrameOffset, 0.,
                                   tr("Added to the frame offset of every instance, with Primitive Properties and Random Values."));
    KnobIntPtr frameOffsetVariations = addInt(tr("Frame Offset Variations"), kUSDRetimeInstancesParamFrameOffsetVariations, 10,
                                              tr("How many distinct random frame offsets there are, evenly spread from Frame Offset Min to "
                                                 "Frame Offset Max."));
    frameOffsetVariations->setMinimum(1);
    frameOffsetVariations->setDisplayMinimum(1);
    frameOffsetVariations->setDisplayMaximum(100);
    _frameOffsetVariations = frameOffsetVariations;
    _frameOffsetMin = addDouble(tr("Frame Offset Min"), kUSDRetimeInstancesParamFrameOffsetMin, 0., tr("The smallest random frame offset."));
    _frameOffsetMax = addDouble(tr("Frame Offset Max"), kUSDRetimeInstancesParamFrameOffsetMax, 24., tr("The largest random frame offset."));
    _frameOffsetSeed = addInt(tr("Frame Offset Seed"), kUSDRetimeInstancesParamFrameOffsetSeed, 0,
                              tr("Change it for another set of random frame offsets."));
    _frameOffsetDistribution = addChoice(tr("Frame Offset Distribution"), kUSDRetimeInstancesParamFrameOffsetDistribution, distributions,
                                         (int)eDistributionUniform, tr("How random frame offsets spread over their range."));

    beginGroup(tr("Time Scale"), "timeScale");
    _useTimeScale = addBool(tr("Use Time Scale"), kUSDRetimeInstancesParamUseTimeScale, false,
                            tr("Plays the animation of each instance at its time scale: 2 is twice as fast, 0.5 half as fast."));
    _timeScaleAttribute = addString(tr("Time Scale Attribute"), kUSDRetimeInstancesParamTimeScaleAttribute, "timescale",
                                    tr("The name time scales are written with in Instance Values, or the point attribute of the "
                                       "External Geometry input that holds them."));
    _timeScalePrimvar = addString(tr("Time Scale Primvar"), kUSDRetimeInstancesParamTimeScalePrimvar, "timescale",
                                  tr("The primvar that holds time scales when Retime Using is Primitive Properties."));
    KnobIntPtr timeScaleVariations = addInt(tr("Time Scale Variations"), kUSDRetimeInstancesParamTimeScaleVariations, 5,
                                            tr("How many distinct random time scales there are, evenly spread from Time Scale Min to Time "
                                               "Scale Max."));
    timeScaleVariations->setMinimum(1);
    timeScaleVariations->setDisplayMinimum(1);
    timeScaleVariations->setDisplayMaximum(100);
    _timeScaleVariations = timeScaleVariations;
    _timeScaleMin = addDouble(tr("Time Scale Min"), kUSDRetimeInstancesParamTimeScaleMin, 0.5, tr("The smallest random time scale."));
    _timeScaleMax = addDouble(tr("Time Scale Max"), kUSDRetimeInstancesParamTimeScaleMax, 1.5, tr("The largest random time scale."));
    _timeScaleSeed = addInt(tr("Time Scale Seed"), kUSDRetimeInstancesParamTimeScaleSeed, 0,
                            tr("Change it for another set of random time scales."));
    _timeScaleDistribution = addChoice(tr("Time Scale Distribution"), kUSDRetimeInstancesParamTimeScaleDistribution, distributions,
                                       (int)eDistributionUniform, tr("How random time scales spread over their range."));
    _globalTimeScale = addDouble(tr("Global Time Scale"), kUSDRetimeInstancesParamGlobalTimeScale, 1.,
                                 tr("Multiplies the time scale of every instance."));

    beginGroup(tr("Explicit Frame"), "explicitFrame");
    _explicitFrameAttribute = addString(tr("Explicit Frame Attribute"), kUSDRetimeInstancesParamExplicitFrameAttribute, "frame",
                                        tr("The name frames are written with in Instance Values, or the point attribute of the "
                                           "External Geometry input that holds them."));
    _explicitFramePrimvar = addString(tr("Explicit Frame Primvar"), kUSDRetimeInstancesParamExplicitFramePrimvar, "frame",
                                      tr("The primvar that holds frames when Retime Using is Primitive Properties."));

    refreshEnabledKnobs();
} // USDRetimeInstances::initializeKnobs

void
USDRetimeInstances::refreshEnabledKnobs()
{
    KnobChoicePtr type = _type.lock();
    KnobChoicePtr retimeUsing = _retimeUsing.lock();
    KnobChoicePtr retimeMethod = _retimeMethod.lock();
    KnobBoolPtr useFrameOffset = _useFrameOffset.lock();
    KnobBoolPtr useTimeScale = _useTimeScale.lock();
    const int source = retimeUsing ? retimeUsing->getValue() : (int)eRetimeUsingInternal;
    const bool native = type && (type->getValue() == (int)eTypeNativeInstances);
    const bool internal = source == (int)eRetimeUsingInternal;
    const bool external = source == (int)eRetimeUsingExternalGeometry;
    const bool properties = source == (int)eRetimeUsingPrimitiveProperties;
    const bool random = source == (int)eRetimeUsingRandomValues;
    const bool explicitFrame = !random && retimeMethod && (retimeMethod->getValue() == (int)eRetimeMethodExplicitFrame);
    const bool offsets = !explicitFrame && useFrameOffset && useFrameOffset->getValue();
    const bool scales = !explicitFrame && useTimeScale && useTimeScale->getValue();
    const std::pair<KnobIPtr, bool> states[] = {
        { _instanceValues.lock(), internal },
        { _retimeMethod.lock(), !random },
        { _matchById.lock(), external && !native },
        { _group.lock(), external },
        { _useFrameOffset.lock(), !explicitFrame },
        { _frameOffsetAttribute.lock(), offsets && (internal || external) },
        { _frameOffsetPrimvar.lock(), offsets && properties },
        { _globalFrameOffset.lock(), offsets && (properties || random) },
        { _frameOffsetVariations.lock(), offsets && random },
        { _frameOffsetMin.lock(), offsets && random },
        { _frameOffsetMax.lock(), offsets && random },
        { _frameOffsetSeed.lock(), offsets && random },
        { _frameOffsetDistribution.lock(), offsets && random },
        { _useTimeScale.lock(), !explicitFrame },
        { _timeScaleAttribute.lock(), scales && (internal || external) },
        { _timeScalePrimvar.lock(), scales && properties },
        { _timeScaleVariations.lock(), scales && random },
        { _timeScaleMin.lock(), scales && random },
        { _timeScaleMax.lock(), scales && random },
        { _timeScaleSeed.lock(), scales && random },
        { _timeScaleDistribution.lock(), scales && random },
        { _globalTimeScale.lock(), scales },
        { _explicitFrameAttribute.lock(), explicitFrame && (internal || external) },
        { _explicitFramePrimvar.lock(), explicitFrame && properties },
    };

    for (const std::pair<KnobIPtr, bool>& state : states) {
        if (state.first) {
            state.first->setAllDimensionsEnabled(state.second);
        }
    }
} // USDRetimeInstances::refreshEnabledKnobs

void
USDRetimeInstances::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

bool
USDRetimeInstances::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    if ((k == _type.lock().get()) || (k == _retimeUsing.lock().get()) || (k == _retimeMethod.lock().get()) || (k == _useFrameOffset.lock().get())
        || (k == _useTimeScale.lock().get())) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

StatusEnum
USDRetimeInstances::renderScene(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto failed = [this, errorMessage]() {
        // Aborted reads leave it empty.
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

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return failed();
    }
    KnobChoicePtr typeKnob = _type.lock();
    KnobChoicePtr retimeUsingKnob = _retimeUsing.lock();
    KnobStringPtr instanceValuesKnob = _instanceValues.lock();
    KnobChoicePtr retimeMethodKnob = _retimeMethod.lock();
    KnobBoolPtr matchByIdKnob = _matchById.lock();
    KnobStringPtr groupKnob = _group.lock();
    KnobBoolPtr retimePrototypesKnob = _retimePrototypes.lock();
    KnobBoolPtr retimeTransformsKnob = _retimeTransforms.lock();
    KnobBoolPtr retimePrimvarsKnob = _retimePrimvars.lock();
    KnobBoolPtr onlyAffectRetimedKnob = _onlyAffectRetimed.lock();
    KnobDoublePtr evaluationFrameKnob = _evaluationFrame.lock();
    KnobDoublePtr quantizeKnob = _quantize.lock();
    KnobBoolPtr useFrameOffsetKnob = _useFrameOffset.lock();
    KnobStringPtr frameOffsetAttributeKnob = _frameOffsetAttribute.lock();
    KnobStringPtr frameOffsetPrimvarKnob = _frameOffsetPrimvar.lock();
    KnobDoublePtr globalFrameOffsetKnob = _globalFrameOffset.lock();
    KnobIntPtr frameOffsetVariationsKnob = _frameOffsetVariations.lock();
    KnobDoublePtr frameOffsetMinKnob = _frameOffsetMin.lock();
    KnobDoublePtr frameOffsetMaxKnob = _frameOffsetMax.lock();
    KnobIntPtr frameOffsetSeedKnob = _frameOffsetSeed.lock();
    KnobChoicePtr frameOffsetDistributionKnob = _frameOffsetDistribution.lock();
    KnobBoolPtr useTimeScaleKnob = _useTimeScale.lock();
    KnobStringPtr timeScaleAttributeKnob = _timeScaleAttribute.lock();
    KnobStringPtr timeScalePrimvarKnob = _timeScalePrimvar.lock();
    KnobIntPtr timeScaleVariationsKnob = _timeScaleVariations.lock();
    KnobDoublePtr timeScaleMinKnob = _timeScaleMin.lock();
    KnobDoublePtr timeScaleMaxKnob = _timeScaleMax.lock();
    KnobIntPtr timeScaleSeedKnob = _timeScaleSeed.lock();
    KnobChoicePtr timeScaleDistributionKnob = _timeScaleDistribution.lock();
    KnobDoublePtr globalTimeScaleKnob = _globalTimeScale.lock();
    KnobStringPtr explicitFrameAttributeKnob = _explicitFrameAttribute.lock();
    KnobStringPtr explicitFramePrimvarKnob = _explicitFramePrimvar.lock();
    if (!typeKnob || !retimeUsingKnob || !instanceValuesKnob || !retimeMethodKnob || !matchByIdKnob || !groupKnob || !retimePrototypesKnob
        || !retimeTransformsKnob || !retimePrimvarsKnob || !onlyAffectRetimedKnob || !evaluationFrameKnob || !quantizeKnob || !useFrameOffsetKnob
        || !frameOffsetAttributeKnob || !frameOffsetPrimvarKnob || !globalFrameOffsetKnob || !frameOffsetVariationsKnob || !frameOffsetMinKnob
        || !frameOffsetMaxKnob || !frameOffsetSeedKnob || !frameOffsetDistributionKnob || !useTimeScaleKnob || !timeScaleAttributeKnob
        || !timeScalePrimvarKnob || !timeScaleVariationsKnob || !timeScaleMinKnob || !timeScaleMaxKnob || !timeScaleSeedKnob
        || !timeScaleDistributionKnob || !globalTimeScaleKnob || !explicitFrameAttributeKnob || !explicitFramePrimvarKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    RetimeSettings settings;
    settings.native = typeKnob->getValue() == (int)eTypeNativeInstances;
    settings.retimeUsing = (RetimeUsingEnum)retimeUsingKnob->getValue();
    const bool random = settings.retimeUsing == eRetimeUsingRandomValues;
    settings.explicitFrame = !random && (retimeMethodKnob->getValue() == (int)eRetimeMethodExplicitFrame);
    settings.matchById = matchByIdKnob->getValue();
    settings.group = groupKnob->getValue();
    settings.retimePrototypes = retimePrototypesKnob->getValue();
    settings.retimeTransforms = retimeTransformsKnob->getValue();
    settings.retimePrimvars = retimePrimvarsKnob->getValue();
    settings.onlyAffectRetimed = onlyAffectRetimedKnob->getValue();
    settings.evaluationFrame = evaluationFrameKnob->getValue();
    settings.quantize = std::max(0., quantizeKnob->getValue());
    settings.useFrameOffset = !settings.explicitFrame && useFrameOffsetKnob->getValue();
    settings.useTimeScale = !settings.explicitFrame && useTimeScaleKnob->getValue();
    const bool fromPrimvars = settings.retimeUsing == eRetimeUsingPrimitiveProperties;
    settings.channelNames[eChannelFrameOffset] = settings.useFrameOffset ? (fromPrimvars ? frameOffsetPrimvarKnob : frameOffsetAttributeKnob)->getValue() : std::string();
    settings.channelNames[eChannelTimeScale] = settings.useTimeScale ? (fromPrimvars ? timeScalePrimvarKnob : timeScaleAttributeKnob)->getValue() : std::string();
    settings.channelNames[eChannelExplicitFrame] = settings.explicitFrame ? (fromPrimvars ? explicitFramePrimvarKnob : explicitFrameAttributeKnob)->getValue() : std::string();
    settings.globalFrameOffset = globalFrameOffsetKnob->getValue();
    settings.globalTimeScale = globalTimeScaleKnob->getValue();
    settings.frameOffsetRange.variations = frameOffsetVariationsKnob->getValue();
    settings.frameOffsetRange.min = frameOffsetMinKnob->getValue();
    settings.frameOffsetRange.max = frameOffsetMaxKnob->getValue();
    settings.frameOffsetRange.seed = frameOffsetSeedKnob->getValue();
    settings.frameOffsetRange.distribution = (DistributionEnum)frameOffsetDistributionKnob->getValue();
    settings.timeScaleRange.variations = timeScaleVariationsKnob->getValue();
    settings.timeScaleRange.min = timeScaleMinKnob->getValue();
    settings.timeScaleRange.max = timeScaleMaxKnob->getValue();
    // Seeded apart from the frame offsets, so that equal seeds do not tie offsets to scales.
    settings.timeScaleRange.seed = timeScaleSeedKnob->getValue() ^ 0x5bd1e995;
    settings.timeScaleRange.distribution = (DistributionEnum)timeScaleDistributionKnob->getValue();
    settings.table = instanceValuesKnob->getValue();

    const std::string text = _instances.getExpression();
    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    PrimSelector::Reach patternReach;
    if (settings.native) {
        pattern = text;
    } else if (!InstanceSelector::split(text, &pattern, &bracketed, errorMessage)) {
        return failed();
    }
    if (!PrimSelector::getReach(pattern, &patternReach, errorMessage)) {
        return failed();
    }
    const bool hasPattern = !PrimSelector::isBlank(pattern);
    std::vector<TableRow> rows;
    if ((settings.retimeUsing == eRetimeUsingInternal) && !parseTable(settings.table, settings.native, &rows, errorMessage)) {
        return failed();
    }
    if (upstream.isEmpty() || (!hasPattern && bracketed.empty())) {
        return passThrough(std::string());
    }
    if (!settings.retimePrototypes && !settings.retimeTransforms && !settings.retimePrimvars) {
        return passThrough(std::string());
    }

    SceneQueryPool::Lease lease;
    std::map<std::string, InstanceSelector::Entry> entries;
    std::vector<PXR_NS::SdfPath> nativePaths;
    for (const InstanceSelector::Entry& entry : bracketed) {
        entries[entry.path] = entry;
    }
    const auto addWhole = [&entries, &nativePaths, &settings](const std::string& path) {
        if (settings.native) {
            nativePaths.push_back(PXR_NS::SdfPath(path));

            return;
        }
        InstanceSelector::Entry& entry = entries[path];
        entry.path = path;
        entry.all = true;
    };
    Plan plan;
    if (patternReach.literalOnly) {
        for (const std::string& path : patternReach.literals) {
            addWhole(path);
        }
    } else if (hasPattern) {
        SceneNodeAuthoring::PatternMatches found;
        const SceneNodeAuthoring::PatternFilter filter = settings.native
            ? SceneNodeAuthoring::PatternFilter([](const PXR_NS::UsdPrim& prim) {
                  return prim.HasAuthoredReferences();
              })
            : SceneNodeAuthoring::PatternFilter([](const PXR_NS::UsdPrim& prim) {
                  return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
              });
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, settings.native ? 1 : 0, filter, &lease, &found, errorMessage)) {
            return failed();
        }
        for (const PXR_NS::SdfPath& path : found.paths) {
            addWhole(path.GetString());
        }
        if (found.paths.empty()) {
            plan.warnings.push_back((settings.native ? tr("The pattern \"%1\" selects no loaded prim with a reference.") : tr("The pattern \"%1\" selects no loaded point instancer."))
                                        .arg(QString::fromStdString(pattern))
                                        .toStdString());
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

        return failed();
    }

    const double framesPerSecond = layerKey.framesPerSecond;
    const std::function<double(double)> frameToTime = [&upstream, framesPerSecond](double frame) {
        return SceneOps::frameToTimeCode(upstream, frame, framesPerSecond);
    };
    const ViewIdx view = args.view;
    const GeometryAt geometryAt = [this, view](double frame,
                                               GeoDetailConstPtr* detail,
                                               std::string* error) {
        detail->reset();
        EffectInstancePtr input = getInput(1);
        if (!input || !input->producesGeometryData()) {
            return true;
        }
        const EffectInstance::RenderRoIRetCode code = input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, view), detail, error);
        if (code == EffectInstance::eRenderRoIRetCodeOk) {
            return true;
        }
        if (code == EffectInstance::eRenderRoIRetCodeAborted) {
            error->clear();
        } else if (error->empty()) {
            *error = tr("The External Geometry input could not be evaluated.").toStdString();
        }

        return false;
    };
    ValueSource source(settings, stage, frameToTime, geometryAt, rows);
    ReadContext context;
    context.settings = &settings;
    context.stage = stage;
    context.source = &source;
    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    context.frames = SceneNodeAuthoring::getSampleFrames(range);
    context.frameToTime = frameToTime;
    context.aborted = [this]() {
        return aborted();
    };
    context.plan = &plan;

    std::vector<std::string> readPaths;
    const PXR_NS::UsdTimeCode evaluationTime(frameToTime(settings.evaluationFrame));
    bool ok = true;
    if (settings.native) {
        std::sort(nativePaths.begin(), nativePaths.end());
        nativePaths.erase(std::unique(nativePaths.begin(), nativePaths.end()), nativePaths.end());
        for (std::size_t i = 0; ok && (i < nativePaths.size()); ++i) {
            const PXR_NS::SdfPath& path = nativePaths[i];
            readPaths.push_back(path.GetString());
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim || !prim.IsActive()) {
                continue;
            }
            if (prim.IsInstanceProxy()) {
                plan.warnings.push_back(tr("%1 is inside a native instance, where it cannot be edited.").arg(toQString(path)).toStdString());
                continue;
            }
            NativeEdit edit;
            ok = readNative(&context, prim, (std::int64_t)i, &edit, errorMessage);
            if (ok && !edit.path.IsEmpty() && (!edit.references.empty() || edit.authorsTransform || !edit.attributes.empty())) {
                plan.natives.push_back(edit);
            }
        }
    } else {
        for (std::map<std::string, InstanceSelector::Entry>::const_iterator it = entries.begin(); ok && (it != entries.end()); ++it) {
            readPaths.push_back(it->first);
            InstanceSelector::Selection selection;
            ok = InstanceSelector::resolve(stage, it->second, evaluationTime, &selection, errorMessage);
            if (!ok || !selection.found) {
                continue;
            }
            plan.warnings.insert(plan.warnings.end(), selection.warnings.begin(), selection.warnings.end());
            const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(selection.path));
            PXR_NS::SdfPathVector prototypes;
            instancer.GetPrototypesRel().GetTargets(&prototypes);
            for (const PXR_NS::SdfPath& prototype : prototypes) {
                readPaths.push_back(prototype.GetString());
            }
            InstancerEdit edit;
            ok = InstancerReader(&context, selection).read(&edit, errorMessage);
            if (ok && (edit.authorsProtoIndices || !edit.attributes.empty())) {
                plan.instancers.push_back(edit);
            }
        }
    }
    if (hasPattern) {
        readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());
    }
    std::sort(readPaths.begin(), readPaths.end());
    readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
    // Loading what a failed read did not find can be what makes the next one work.
    if (args.context.reach) {
        args.context.reach->add(SceneOps::getLoadReach(stage, readPaths));
    }
    if (!ok) {
        return failed();
    }
    plan.warnings.insert(plan.warnings.end(), source.warnings.begin(), source.warnings.end());
    if (plan.invalidScales > 0) {
        plan.warnings.push_back(tr("%1 instances have a time scale of 0, or a value that is not a number, and are left as they are.")
                                    .arg((qulonglong)plan.invalidScales)
                                    .toStdString());
    }
    std::string warning;
    for (const std::string& sentence : plan.warnings) {
        if (!warning.empty()) {
            warning += '\n';
        }
        warning += sentence;
    }
    if (plan.isEmpty()) {
        return passThrough(warning);
    }

    std::shared_ptr<const Plan> shared = std::make_shared<Plan>(std::move(plan));
    const SceneLayerMemo::AuthorFunc author = [shared](const SceneLayerEdit& edit,
                                                       std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);

        return authorPlan(edit, *shared, error);
    };
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(digestOf(*shared));
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = true;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return failed();
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDRetimeInstances::renderScene

NATRON_NAMESPACE_EXIT
