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
#include <deque>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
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
#include "Engine/Node.h"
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
// What an instance without a value for a control reads as.
const double kNone = std::numeric_limits<double>::quiet_NaN();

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
    int line = 0;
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
        row.line = lineNumber;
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
            return lineError(EffectInstance::tr("it does not start with the absolute path of a prim. Patterns are not taken here."));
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

// The values one point attribute gives, by the path of the points, then by point number or id.
struct PointTable {
    bool hasPath = false;
    std::map<std::string, std::map<std::int64_t, double>> values;
    // The value of the lowest-numbered point of each path, which a native instance takes.
    std::map<std::string, double> first;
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
 * points of the External Geometry input or primvars. The table is resolved once per instancer, and
 * the last geometry and primvar reads are kept, since the same frame is asked for again for every
 * instancer. Geometry and primvars that do not vary over time are read once.
 **/
class ValueSource {
public:
    ValueSource(const RetimeSettings& settings,
                const PXR_NS::UsdStageRefPtr& stage,
                const std::function<double(double)>& frameToTime,
                const GeometryAt& geometryAt,
                const std::function<bool()>& geometryVaries,
                const std::vector<TableRow>& rows)
        : _settings(settings)
        , _stage(stage)
        , _frameToTime(frameToTime)
        , _geometryAt(geometryAt)
        , _geometryVaries(geometryVaries)
    {
        for (const TableRow& row : rows) {
            _rowsByPath[row.path].push_back(&row);
        }
    }

    /**
     * @brief The value of channel for the native instance prim at path, the index-th of those
     * retimed, at frame; kNone when there is none. Returns false with *errorMessage set when a read
     * fails, and with it empty when aborted.
     **/
    bool getNative(ChannelEnum channel,
                   const PXR_NS::SdfPath& path,
                   std::int64_t index,
                   double frame,
                   double* value,
                   std::string* errorMessage)
    {
        *value = kNone;
        const std::string& name = _settings.channelNames[channel];
        if (name.empty()) {
            return true;
        }
        switch (_settings.retimeUsing) {
        case USDRetimeInstances::eRetimeUsingInternal: {
            const std::map<std::string, std::vector<const TableRow*>>::const_iterator rows = _rowsByPath.find(path.GetString());
            if (rows != _rowsByPath.end()) {
                for (const TableRow* row : rows->second) {
                    const std::map<std::string, double>::const_iterator it = row->values.find(name);
                    if (it != row->values.end()) {
                        *value = it->second;
                    }
                }
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingExternalGeometry: {
            const PointTable* table = nullptr;
            if (!getPoints(channel, frame, &table, errorMessage)) {
                return false;
            }
            if (table->hasPath) {
                const std::map<std::string, double>::const_iterator it = table->first.find(path.GetString());
                if (it != table->first.end()) {
                    *value = it->second;
                }

                return true;
            }
            const std::map<std::string, std::map<std::int64_t, double>>::const_iterator points = table->values.find(std::string());
            if (points != table->values.end()) {
                const std::map<std::int64_t, double>::const_iterator point = points->second.find(index);
                if (point != points->second.end()) {
                    *value = point->second;
                }
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingPrimitiveProperties: {
            const std::vector<double>& values = getPrimvar(channel, path, frame);
            if (!values.empty()) {
                *value = values.front();
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingRandomValues:
            return true;
        }

        return true;
    } // getNative

    /**
     * @brief The values of channel for the count instances of the instancer at path at frame, kNone
     * where there is none. The points of the External Geometry input are matched by the instances'
     * ids when Match By ID is on and ids has one per instance, by their index otherwise. Returns false
     * as getNative() does.
     **/
    bool getInstances(ChannelEnum channel,
                      const PXR_NS::SdfPath& path,
                      std::size_t count,
                      const PXR_NS::VtInt64Array& ids,
                      double frame,
                      std::vector<double>* values,
                      std::string* errorMessage)
    {
        values->assign(count, kNone);
        const std::string& name = _settings.channelNames[channel];
        if (name.empty() || (count == 0)) {
            return true;
        }
        switch (_settings.retimeUsing) {
        case USDRetimeInstances::eRetimeUsingInternal: {
            const std::map<std::string, std::vector<const TableRow*>>::const_iterator rows = _rowsByPath.find(path.GetString());
            if (rows == _rowsByPath.end()) {
                return true;
            }
            for (const TableRow* row : rows->second) {
                const std::map<std::string, double>::const_iterator it = row->values.find(name);
                if (it == row->values.end()) {
                    continue;
                }
                if (row->all) {
                    std::fill(values->begin(), values->end(), it->second);
                    continue;
                }
                for (const InstanceSelector::IndexRange& range : row->ranges) {
                    const std::int64_t first = std::max<std::int64_t>(0, range.first);
                    const std::int64_t last = std::min<std::int64_t>(range.last, (std::int64_t)count - 1);
                    if (first <= last) {
                        std::fill(values->begin() + first, values->begin() + last + 1, it->second);
                    }
                }
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingExternalGeometry: {
            const PointTable* table = nullptr;
            if (!getPoints(channel, frame, &table, errorMessage)) {
                return false;
            }
            const std::map<std::string, std::map<std::int64_t, double>>::const_iterator points = table->values.find(table->hasPath ? path.GetString() : std::string());
            if (points == table->values.end()) {
                return true;
            }
            const bool byId = _settings.matchById && (ids.size() == count);
            for (std::size_t i = 0; i < count; ++i) {
                const std::map<std::int64_t, double>::const_iterator point = points->second.find(byId ? ids.cdata()[i] : (std::int64_t)i);
                if (point != points->second.end()) {
                    (*values)[i] = point->second;
                }
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingPrimitiveProperties: {
            const std::vector<double>& numbers = getPrimvar(channel, path, frame);
            if (numbers.size() == 1) {
                std::fill(values->begin(), values->end(), numbers.front());
            } else {
                std::copy(numbers.begin(), numbers.begin() + std::min(count, numbers.size()), values->begin());
            }

            return true;
        }
        case USDRetimeInstances::eRetimeUsingRandomValues:
            return true;
        }

        return true;
    } // getInstances

    std::vector<std::string> warnings;

private:
    bool getPoints(ChannelEnum channel,
                   double frame,
                   const PointTable** table,
                   std::string* errorMessage)
    {
        if (_geometryVariesState < 0) {
            _geometryVariesState = (_geometryVaries && _geometryVaries()) ? 1 : 0;
        }
        if (_geometryVariesState == 0) {
            frame = _settings.evaluationFrame;
        }
        // Only the last frame read is kept: frames are read in order, and the tables of every frame
        // of a large point cloud would not fit.
        std::map<int, std::pair<double, PointTable>>::iterator it = _points.find((int)channel);
        if ((it != _points.end()) && (it->second.first == frame)) {
            *table = &it->second.second;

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
        std::pair<double, PointTable>& kept = _points[(int)channel];
        kept.first = frame;
        kept.second = std::move(read);
        *table = &kept.second;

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
            const double value = readNumber(*attribute, offset);
            table->values[path][key] = value;
            table->first.emplace(path, value);
        });

        return true;
    }

    const std::vector<double>& getPrimvar(ChannelEnum channel,
                                          const PXR_NS::SdfPath& path,
                                          double frame)
    {
        PrimvarRead& read = _primvars[std::make_pair(path, (int)channel)];
        if (!read.looked) {
            read.looked = true;
            const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(path);
            read.primvar = prim ? PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(_settings.channelNames[channel])) : PXR_NS::UsdGeomPrimvar();
            read.varies = read.primvar && read.primvar.ValueMightBeTimeVarying();
        }
        if (!read.varies) {
            frame = _settings.evaluationFrame;
        }
        if (read.hasValues && (read.frame == frame)) {
            return read.values;
        }
        read.hasValues = true;
        read.frame = frame;
        read.values.clear();
        PXR_NS::VtValue value;
        if (read.primvar && read.primvar.HasValue() && read.primvar.ComputeFlattened(&value, PXR_NS::UsdTimeCode(_frameToTime(frame)))
            && !toNumbers(value, &read.values)) {
            warnOnce(EffectInstance::tr("The primvar %1 of %2 holds no numbers.").arg(QString::fromStdString(_settings.channelNames[channel])).arg(toQString(path)));
        }

        return read.values;
    }

    void warnOnce(const QString& warning)
    {
        const std::string text = warning.toStdString();
        if (std::find(warnings.begin(), warnings.end(), text) == warnings.end()) {
            warnings.push_back(text);
        }
    }

    struct PrimvarRead {
        bool looked = false;
        bool varies = false;
        PXR_NS::UsdGeomPrimvar primvar;
        bool hasValues = false;
        double frame = 0.;
        std::vector<double> values;
    };

    const RetimeSettings& _settings;
    PXR_NS::UsdStageRefPtr _stage;
    std::function<double(double)> _frameToTime;
    GeometryAt _geometryAt;
    std::function<bool()> _geometryVaries;
    int _geometryVariesState = -1;
    std::map<std::string, std::vector<const TableRow*>> _rowsByPath;
    std::map<int, std::pair<double, PointTable>> _points;
    std::map<std::pair<PXR_NS::SdfPath, int>, PrimvarRead> _primvars;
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
};

// What an attribute is authored with: a default, or time samples.
struct AuthoredValues {
    PXR_NS::VtValue defaultValue;
    PXR_NS::SdfTimeSampleMap samples;

    bool isEmpty() const
    {
        return defaultValue.IsEmpty() && samples.empty();
    }
};

typedef std::vector<std::pair<double, PXR_NS::VtValue>> SampleList;

// Appends a sample to samples in time order. Of a run of equal values only the first and last are
// kept, since what lies between interpolates to that same value.
void
addSample(SampleList* samples,
          double time,
          PXR_NS::VtValue value)
{
    const std::size_t count = samples->size();
    if ((count >= 2) && ((*samples)[count - 1].second == value) && ((*samples)[count - 2].second == value)) {
        (*samples)[count - 1].first = time;

        return;
    }
    samples->emplace_back(time, std::move(value));
}

// Sets authored from samples, as a default when they hold a single value.
void
setSamples(SampleList* samples,
           AuthoredValues* authored)
{
    // Before the first sample and after the last their values hold, so equal neighbours at either
    // end add nothing.
    while ((samples->size() >= 2) && ((*samples)[0].second == (*samples)[1].second)) {
        samples->erase(samples->begin());
    }
    while ((samples->size() >= 2) && (samples->back().second == (*samples)[samples->size() - 2].second)) {
        samples->pop_back();
    }
    if (samples->size() == 1) {
        authored->defaultValue = samples->front().second;
    } else {
        for (std::pair<double, PXR_NS::VtValue>& sample : *samples) {
            authored->samples[sample.first].Swap(sample.second);
        }
    }
    samples->clear();
}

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
    std::size_t invalidScales = 0;
    // What the read looked at, for the load set to keep loaded when the read is reused.
    std::vector<std::string> loadReach;
    U64 digest = 0;

    bool isEmpty() const
    {
        return instancers.empty() && natives.empty();
    }
};

typedef std::shared_ptr<const Plan> PlanPtr;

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

// Instances of one timing at one time: their positions then, and those at the time they show.
struct Group {
    double offsetTime = 0.;
    double scale = 1.;
    double time = 0.;
    std::vector<std::int64_t> targets;
    // Empty when the instances keep their positions over time.
    std::vector<std::int64_t> sources;
};

template <typename T>
void
scaleElements(T* first,
              std::size_t count,
              double factor)
{
    if constexpr (std::is_same_v<T, PXR_NS::GfVec3f> || std::is_same_v<T, PXR_NS::GfVec3d> || std::is_same_v<T, PXR_NS::GfVec3h>) {
        for (std::size_t i = 0; i < count; ++i) {
            first[i] *= factor;
        }
    } else {
        (void)first;
        (void)count;
        (void)factor;
    }
}

// Copies into an array value, element by element, those of the same array type at other times,
// each group's scaled by its factor.
struct Resampler {
    const std::vector<Group>* groups;
    const std::vector<PXR_NS::VtValue>* sources;
    const std::vector<double>* factors;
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
            const std::vector<std::int64_t>& elements = group.sources.empty() ? group.targets : group.sources;
            const double factor = (*factors)[g];
            for (std::size_t i = 0; i < group.targets.size(); ++i) {
                const std::int64_t target = group.targets[i];
                const std::int64_t element = elements[i];
                if ((target < 0) || (element < 0) || ((std::size_t)(target + 1) * elementSize > out.size())
                    || ((std::size_t)(element + 1) * elementSize > from.size())) {
                    continue;
                }
                if (!data) {
                    data = out.data();
                }
                const T* first = from.cdata() + (std::size_t)element * elementSize;
                T* to = data + (std::size_t)target * elementSize;
                std::copy(first, first + elementSize, to);
                if (factor != 1.) {
                    scaleElements(to, elementSize, factor);
                }
            }
        }

        return PXR_NS::VtValue::Take(out);
    }

    PXR_NS::VtValue operator()(const PXR_NS::VtValue& value) const
    {
        return value;
    }
};

// What the reads of one resampled attribute keep at most, unless more groups need them at once.
const std::size_t kReadBudgetBytes = std::size_t(256) << 20;

// An attribute retimed per instance, read flattened when it is a primvar.
struct Resampled {
    PXR_NS::UsdAttribute attribute;
    PXR_NS::UsdGeomPrimvar primvar;
    std::size_t elementSize = 1;
    // Velocities are scaled by one over the time scale, accelerations by its square.
    int scalePower = 0;
    AuthoredAttribute authored;
    SampleList samples;
    // How many reads are kept, 0 until the size of a value is known.
    std::size_t keep = 0;
    std::map<double, PXR_NS::VtValue> reads;
    std::deque<double> readOrder;

    std::vector<double> getTimes() const
    {
        std::vector<double> times;
        if (primvar) {
            primvar.GetTimeSamples(&times);
        } else {
            attribute.GetTimeSamples(&times);
        }

        return times;
    }

    // The value at time, kept for the next reads at the same time while at most keep are.
    PXR_NS::VtValue read(double time,
                         std::size_t keep)
    {
        const std::map<double, PXR_NS::VtValue>::const_iterator it = reads.find(time);
        if (it != reads.end()) {
            return it->second;
        }
        PXR_NS::VtValue value;
        const bool ok = primvar ? primvar.ComputeFlattened(&value, PXR_NS::UsdTimeCode(time)) : attribute.Get(&value, PXR_NS::UsdTimeCode(time));
        if (!ok) {
            value = PXR_NS::VtValue();
        }
        while ((reads.size() >= std::max<std::size_t>(1, keep)) && !readOrder.empty()) {
            reads.erase(readOrder.front());
            readOrder.pop_front();
        }
        readOrder.push_back(time);
        reads[time] = value;

        return value;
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

// A time something is sampled at, and the project frame it is.
struct SampleTime {
    double frame = 0.;
    double time = 0.;
};

// What reading one instancer or native instance needs.
struct ReadContext {
    const RetimeSettings* settings = nullptr;
    PXR_NS::UsdStageRefPtr stage;
    ValueSource* source = nullptr;
    // The project's whole frames and their times, in order.
    std::vector<double> frames;
    std::vector<double> frameTimes;
    std::function<double(double)> frameToTime;
    double timeAtFrameZero = 0.;
    double timePerFrame = 1.;
    // Those of the layer the node authors, which USD scales the offsets of its references by.
    double timeCodesPerSecond = 24.;
    std::function<bool()> aborted;
    std::map<PXR_NS::SdfPath, bool> animatedPrototypes;
    std::map<std::string, bool> animatedAssets;
    Plan* plan = nullptr;

    double toFrame(double time) const
    {
        return (timePerFrame != 0.) ? (time - timeAtFrameZero) / timePerFrame : time;
    }

    bool isAborted(std::size_t iteration = 0) const
    {
        return ((iteration % 65536) == 0) && aborted && aborted();
    }
};

/**
 * @brief The times within the project's frame range at which something read at times is sampled,
 * in order and each once: the times in the range, with all the project's frames when withFrames is
 * set, or with the two ends of the range otherwise.
 **/
std::vector<SampleTime>
getSampleTimes(const ReadContext& context,
               bool withFrames,
               const std::vector<double>& times)
{
    std::map<double, double> frameAt;
    if (context.frameTimes.empty()) {
        return std::vector<SampleTime>();
    }
    const double first = context.frameTimes.front();
    const double last = context.frameTimes.back();
    if (withFrames) {
        for (std::size_t i = 0; i < context.frameTimes.size(); ++i) {
            frameAt[context.frameTimes[i]] = context.frames[i];
        }
    } else {
        frameAt[first] = context.frames.front();
        frameAt[last] = context.frames.back();
    }
    for (double time : times) {
        if ((time >= first) && (time <= last)) {
            frameAt.emplace(time, context.toFrame(time));
        }
    }
    std::vector<SampleTime> result;
    result.reserve(frameAt.size());
    for (const std::pair<const double, double>& entry : frameAt) {
        SampleTime sample;
        sample.frame = entry.second;
        sample.time = entry.first;
        result.push_back(sample);
    }

    return result;
}

/**
 * @brief The timing of an instance from its frame offset and time scale, each kNone when the
 * instance has none.
 **/
void
makeTiming(ReadContext* context,
           double offsetValue,
           double scaleValue,
           U64 randomKey,
           Timing* timing)
{
    const RetimeSettings& settings = *context->settings;
    *timing = Timing();
    if (!settings.useFrameOffset && !settings.useTimeScale) {
        return;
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
        if (settings.useFrameOffset && !std::isnan(offsetValue)) {
            offset = offsetValue;
            any = true;
        }
        if (settings.useTimeScale && !std::isnan(scaleValue)) {
            scale = scaleValue;
            any = true;
        }
        if (settings.retimeUsing == USDRetimeInstances::eRetimeUsingPrimitiveProperties) {
            any = true;
            if (settings.useFrameOffset) {
                offset += settings.globalFrameOffset;
            }
        }
    }
    if (!any) {
        return;
    }
    if (settings.useTimeScale) {
        scale *= settings.globalTimeScale;
    }
    offset = quantized(settings, offset);
    if (!std::isfinite(offset) || !std::isfinite(scale) || (scale == 0.)) {
        ++context->plan->invalidScales;

        return;
    }
    timing->set = true;
    timing->offset = offset;
    timing->scale = scale;
} // makeTiming

// The timing showing at frame what is at the frame value gives, unless that is kNone.
void
makeExplicitTiming(const RetimeSettings& settings,
                   double frame,
                   double value,
                   Timing* timing)
{
    *timing = Timing();
    if (!std::isnan(value)) {
        timing->set = true;
        timing->offset = frame - quantized(settings, value);
    }
}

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

/**
 * @brief Whether what the native instance prim references can change over time. A new layer
 * offset changes only what the references bring in, so prims sharing a prototype, or the same
 * reference targets, share the answer.
 **/
bool
isAnimatedAsset(ReadContext* context,
                const PXR_NS::UsdPrim& prim)
{
    std::string key;
    if (prim.IsInstance() && prim.GetPrototype()) {
        key = "prototype " + prim.GetPrototype().GetPath().GetString();
    } else {
        for (const PXR_NS::UsdPrimCompositionQueryArc& arc : PXR_NS::UsdPrimCompositionQuery::GetDirectReferences(prim).GetCompositionArcs()) {
            const PXR_NS::SdfLayerHandle layer = arc.GetTargetLayer();
            key += layer ? layer->GetIdentifier() : std::string();
            key += '\n';
            key += arc.GetTargetPrimPath().GetString();
            key += '\n';
        }
        // Variant selections pick what the referenced asset brings in.
        for (const std::pair<const std::string, std::string>& selection : prim.GetVariantSets().GetAllVariantSelections()) {
            key += selection.first + '=' + selection.second + '\n';
        }
    }
    if (key.empty()) {
        return isAnimated(prim);
    }
    const std::map<std::string, bool>::const_iterator it = context->animatedAssets.find(key);
    if (it != context->animatedAssets.end()) {
        return it->second;
    }
    const bool animated = isAnimated(prim);
    context->animatedAssets[key] = animated;

    return animated;
}

/**
 * @brief Reads one point instancer into an InstancerEdit: retimed prototypes for the distinct
 * timings of its animated prototypes, its protoIndices pointing at them, and its per-instance
 * arrays resampled when asked. Values are sampled only where they can change, and a value that
 * stays the same is authored once.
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
        const std::size_t count = (std::size_t)std::max<std::int64_t>(0, _selection.instanceCount);
        _selected.assign(count, 0);
        for (const InstanceSelector::IndexRange& range : _selection.indices) {
            const std::int64_t first = std::max<std::int64_t>(0, range.first);
            const std::int64_t last = std::min<std::int64_t>(range.last, (std::int64_t)count - 1);
            if (first <= last) {
                std::fill(_selected.begin() + first, _selected.begin() + last + 1, 1);
            }
        }
        _evaluationTime = _context->frameToTime(_settings.evaluationFrame);
        _instancesVary = _instancer.GetProtoIndicesAttr().ValueMightBeTimeVarying() || _instancer.GetIdsAttr().ValueMightBeTimeVarying();
        if (_instancesVary) {
            std::vector<double> times;
            _instancer.GetProtoIndicesAttr().GetTimeSamples(&_instanceTimes);
            _instancer.GetIdsAttr().GetTimeSamples(&times);
            _instanceTimes.insert(_instanceTimes.end(), times.begin(), times.end());
            std::sort(_instanceTimes.begin(), _instanceTimes.end());
            _instanceTimes.erase(std::unique(_instanceTimes.begin(), _instanceTimes.end()), _instanceTimes.end());
        }
        ValueSource& source = *_context->source;
        const bool fromTable = _settings.retimeUsing == USDRetimeInstances::eRetimeUsingInternal;
        if (_settings.explicitFrame) {
            if (fromTable && !source.getInstances(eChannelExplicitFrame, _selection.path, count, _selection.authoredIds, _settings.evaluationFrame, &_tableFrames, errorMessage)) {
                return false;
            }
        } else {
            std::vector<double> offsets(count, kNone);
            std::vector<double> scales(count, kNone);
            if ((_settings.useFrameOffset && !source.getInstances(eChannelFrameOffset, _selection.path, count, _selection.authoredIds, _settings.evaluationFrame, &offsets, errorMessage))
                || (_settings.useTimeScale && !source.getInstances(eChannelTimeScale, _selection.path, count, _selection.authoredIds, _settings.evaluationFrame, &scales, errorMessage))) {
                return false;
            }
            _timings.resize(count);
            for (std::size_t index = 0; index < count; ++index) {
                if (_context->isAborted(index)) {
                    errorMessage->clear();

                    return false;
                }
                if (_selected[index]) {
                    makeTiming(_context, offsets[index], scales[index], randomKeyOf(_selection.path, _selection.getId((std::int64_t)index)), &_timings[index]);
                }
            }
        }
        _instancer.GetPrototypesRel().GetTargets(&_prototypes);
        _animated.assign(_prototypes.size(), 0);
        if (_settings.retimePrototypes) {
            for (std::size_t p = 0; p < _prototypes.size(); ++p) {
                _animated[p] = isAnimatedPrototype(_context, _prototypes[p]) ? 1 : 0;
            }
        }

        return readPrototypes(edit, errorMessage) && readResampled(edit, errorMessage);
    } // read

private:
    // The timing of each instance at sample, by its position then, and the protoIndices then.
    bool timingsAt(const SampleTime& sample,
                   std::vector<Timing>* timings,
                   PXR_NS::VtIntArray* protoIndices,
                   std::string* errorMessage)
    {
        protoIndices->clear();
        _instancer.GetProtoIndicesAttr().Get(protoIndices, PXR_NS::UsdTimeCode(sample.time));
        timings->assign(protoIndices->size(), Timing());
        std::vector<std::int64_t> positions(_selected.size());
        std::iota(positions.begin(), positions.end(), std::int64_t(0));
        if ((sample.time != _evaluationTime)
            && !InstanceSelector::mapPositions(_context->stage, _selection.path, PXR_NS::UsdTimeCode(_evaluationTime), PXR_NS::UsdTimeCode(sample.time), &positions, errorMessage)) {
            return false;
        }
        // The table names instances by their index at the Evaluation Frame; the other sources are
        // read at each frame, by the instances' positions and ids then.
        const bool fromTable = _settings.retimeUsing == USDRetimeInstances::eRetimeUsingInternal;
        std::vector<double> frames;
        if (_settings.explicitFrame && !fromTable) {
            PXR_NS::VtInt64Array ids;
            if (_settings.matchById) {
                _instancer.GetIdsAttr().Get(&ids, PXR_NS::UsdTimeCode(sample.time));
            }
            if (!_context->source->getInstances(eChannelExplicitFrame, _selection.path, protoIndices->size(), ids, sample.frame, &frames, errorMessage)) {
                return false;
            }
        }
        for (std::size_t k = 0; k < positions.size(); ++k) {
            if (_context->isAborted(k)) {
                errorMessage->clear();

                return false;
            }
            const std::int64_t position = positions[k];
            if ((position < 0) || ((std::size_t)position >= timings->size()) || !_selected[k]) {
                continue;
            }
            Timing& timing = (*timings)[(std::size_t)position];
            if (!_settings.explicitFrame) {
                timing = _timings[k];
            } else {
                makeExplicitTiming(_settings, sample.frame, fromTable ? _tableFrames[k] : frames[(std::size_t)position], &timing);
            }
        }

        return true;
    } // timingsAt

    bool isRetimedPrototype(const Timing& timing,
                            int prototype) const
    {
        return timing.set && (prototype >= 0) && ((std::size_t)prototype < _prototypes.size()) && !(_settings.onlyAffectRetimed && timing.isIdentity())
            && _animated[(std::size_t)prototype];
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
        if (!_settings.retimePrototypes || (std::find(_animated.begin(), _animated.end(), 1) == _animated.end())) {
            return true;
        }
        // Outside Explicit Frame every instance keeps its timing, so the new protoIndices change
        // only where the input's protoIndices or ids do.
        std::vector<SampleTime> times;
        if (_settings.explicitFrame || _instancesVary) {
            times = getSampleTimes(*_context, _settings.explicitFrame, _instanceTimes);
        } else {
            SampleTime sample;
            sample.frame = _settings.evaluationFrame;
            sample.time = _evaluationTime;
            times.push_back(sample);
        }
        typedef std::pair<double, double> Key;
        typedef std::pair<int, Key> Use;
        std::map<Use, int> slots;
        std::vector<Use> uses;
        std::vector<std::pair<double, PXR_NS::VtIntArray>> samples;
        // For each sample, the slot in uses of each retimed instance, or -1; empty when none is.
        std::vector<std::vector<int>> sampleSlots;
        std::vector<Timing> timings;
        PXR_NS::VtIntArray protoIndices;
        for (const SampleTime& sample : times) {
            if (_context->isAborted()) {
                errorMessage->clear();

                return false;
            }
            if (!timingsAt(sample, &timings, &protoIndices, errorMessage)) {
                return false;
            }
            std::vector<int> slotOf;
            for (std::size_t j = 0; j < timings.size(); ++j) {
                if (_context->isAborted(j)) {
                    errorMessage->clear();

                    return false;
                }
                const int prototype = protoIndices[j];
                if (!isRetimedPrototype(timings[j], prototype)) {
                    continue;
                }
                const Use use(prototype, Key(timings[j].offset, timings[j].scale));
                const std::pair<std::map<Use, int>::iterator, bool> inserted = slots.insert(std::make_pair(use, (int)uses.size()));
                if (inserted.second) {
                    uses.push_back(use);
                }
                if (slotOf.empty()) {
                    slotOf.assign(timings.size(), -1);
                }
                slotOf[j] = inserted.first->second;
            }
            // protoIndices hold between samples, so a sample equal to the one before adds nothing.
            if (!samples.empty() && (samples.back().second == protoIndices) && (sampleSlots.back() == slotOf)) {
                continue;
            }
            samples.emplace_back(sample.time, protoIndices);
            sampleSlots.push_back(std::move(slotOf));
        }
        if (uses.empty()) {
            return true;
        }
        std::map<Key, int> buckets;
        for (const Use& use : uses) {
            buckets[use.second] = 0;
        }
        int bucket = 0;
        for (std::pair<const Key, int>& entry : buckets) {
            entry.second = bucket++;
        }
        std::set<std::string> taken;
        const PXR_NS::SdfPath container = _selection.path.AppendChild(PXR_NS::TfToken(kRetimedPrototypes));
        std::vector<int> newIndices(uses.size(), 0);
        edit->prototypes = _prototypes;
        for (const std::pair<const Use, int>& entry : slots) {
            const Use& use = entry.first;
            const std::string name = nameFor(use.first, buckets[use.second], taken);
            taken.insert(name);
            RetimedPrototype retimed;
            retimed.path = container.AppendChild(PXR_NS::TfToken(name));
            retimed.prototype = _prototypes[(std::size_t)use.first];
            retimed.offset = PXR_NS::SdfLayerOffset(_context->frameToTime(use.second.first), use.second.second);
            newIndices[(std::size_t)entry.second] = (int)edit->prototypes.size();
            edit->prototypes.push_back(retimed.path);
            edit->retimed.push_back(retimed);
        }
        for (std::size_t s = 0; s < samples.size(); ++s) {
            const std::vector<int>& slotOf = sampleSlots[s];
            if (slotOf.empty()) {
                continue;
            }
            PXR_NS::VtIntArray& indices = samples[s].second;
            int* data = indices.data();
            for (std::size_t j = 0; j < slotOf.size(); ++j) {
                if (slotOf[j] >= 0) {
                    data[j] = newIndices[(std::size_t)slotOf[j]];
                }
            }
        }
        edit->authorsProtoIndices = true;
        if (samples.size() == 1) {
            edit->protoIndices.defaultValue = PXR_NS::VtValue::Take(samples.front().second);
        } else {
            for (std::pair<double, PXR_NS::VtIntArray>& sample : samples) {
                edit->protoIndices.samples[sample.first] = PXR_NS::VtValue::Take(sample.second);
            }
        }

        return true;
    } // readPrototypes

    /**
     * @brief The times the resampled arrays are authored at. An instance shows at stage time t
     * what the input has at (t - offset) / scale, which changes as the input does only where t is
     * offset + scale times one of the input's own sample times; in between it interpolates as the
     * input does. When those times outnumber the project's frames, the frames are taken instead.
     **/
    std::vector<SampleTime> resampleTimes(const std::vector<double>& inputTimes) const
    {
        const std::vector<SampleTime> framed = getSampleTimes(*_context, true, inputTimes);
        if (_settings.explicitFrame || _context->frameTimes.empty()) {
            return framed;
        }
        const double first = _context->frameTimes.front();
        const double last = _context->frameTimes.back();
        std::set<std::pair<double, double>> timings;
        for (std::size_t index = 0; index < _timings.size(); ++index) {
            const Timing& timing = _timings[index];
            if (timing.set && !timing.isIdentity()) {
                timings.insert(std::make_pair(_context->frameToTime(timing.offset), timing.scale));
            }
        }
        std::set<double> breaks;
        for (double time : inputTimes) {
            if ((time >= first) && (time <= last)) {
                breaks.insert(time);
            }
        }
        for (const std::pair<double, double>& timing : timings) {
            for (double time : inputTimes) {
                const double shown = timing.first + timing.second * time;
                if ((shown >= first) && (shown <= last)) {
                    breaks.insert(shown);
                }
            }
            if (breaks.size() + 2 > framed.size()) {
                return framed;
            }
        }

        return getSampleTimes(*_context, false, std::vector<double>(breaks.begin(), breaks.end()));
    } // resampleTimes

    bool readResampled(InstancerEdit* edit,
                       std::string* errorMessage)
    {
        bool scaled = false;
        for (std::size_t index = 0; !scaled && (index < _timings.size()); ++index) {
            scaled = _timings[index].set && (_timings[index].scale != 1.);
        }
        std::vector<Resampled> resampled;
        if (_settings.retimeTransforms) {
            const struct {
                const char* name;
                int scalePower;
            } names[] = { { "positions", 0 }, { "orientations", 0 }, { "orientationsf", 0 }, { "scales", 0 }, { "velocities", 1 }, { "accelerations", 2 }, { "angularVelocities", 1 } };
            for (const auto& name : names) {
                const PXR_NS::UsdAttribute attribute = _instancer.GetPrim().GetAttribute(PXR_NS::TfToken(name.name));
                // A rate needs scaling for scaled instances even where it does not vary.
                if (attribute && attribute.HasAuthoredValue() && (attribute.ValueMightBeTimeVarying() || (scaled && (name.scalePower > 0)))) {
                    Resampled entry;
                    entry.attribute = attribute;
                    entry.scalePower = name.scalePower;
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
        std::vector<double> inputTimes = _instanceTimes;
        for (const Resampled& entry : resampled) {
            const std::vector<double> times = entry.getTimes();
            inputTimes.insert(inputTimes.end(), times.begin(), times.end());
        }
        std::sort(inputTimes.begin(), inputTimes.end());
        inputTimes.erase(std::unique(inputTimes.begin(), inputTimes.end()), inputTimes.end());
        const std::vector<SampleTime> times = resampleTimes(inputTimes);

        std::vector<Timing> timings;
        PXR_NS::VtIntArray protoIndices;
        std::vector<Group> groups;
        bool groupsKnown = false;
        bool retimesAny = false;
        std::vector<PXR_NS::VtValue> sources;
        std::vector<double> factors;
        for (const SampleTime& sample : times) {
            if (_context->isAborted()) {
                errorMessage->clear();

                return false;
            }
            if (!groupsKnown) {
                if (!timingsAt(sample, &timings, &protoIndices, errorMessage)) {
                    return false;
                }
                std::map<std::pair<double, double>, std::vector<std::int64_t>> byTiming;
                for (std::size_t j = 0; j < timings.size(); ++j) {
                    if (_context->isAborted(j)) {
                        errorMessage->clear();

                        return false;
                    }
                    const Timing& timing = timings[j];
                    if (timing.set && !timing.isIdentity()) {
                        byTiming[std::make_pair(_context->frameToTime(timing.offset), timing.scale)].push_back((std::int64_t)j);
                    }
                }
                groups.clear();
                for (std::pair<const std::pair<double, double>, std::vector<std::int64_t>>& entry : byTiming) {
                    Group group;
                    group.offsetTime = entry.first.first;
                    group.scale = entry.first.second;
                    group.targets.swap(entry.second);
                    groups.push_back(std::move(group));
                }
                // Outside Explicit Frame the timings stay, and so do the groups when the instances
                // keep their positions.
                groupsKnown = !_settings.explicitFrame && !_instancesVary;
            }
            for (Group& group : groups) {
                group.time = (sample.time - group.offsetTime) / group.scale;
                if (_instancesVary) {
                    group.sources = group.targets;
                    if (!InstanceSelector::mapPositions(_context->stage, _selection.path, PXR_NS::UsdTimeCode(sample.time), PXR_NS::UsdTimeCode(group.time), &group.sources, errorMessage)) {
                        return false;
                    }
                }
            }
            retimesAny = retimesAny || !groups.empty();
            for (Resampled& entry : resampled) {
                const std::size_t keep = std::max(entry.keep, groups.size() + 2);
                PXR_NS::VtValue base = entry.read(sample.time, keep);
                if (base.IsEmpty()) {
                    continue;
                }
                if (entry.keep == 0) {
                    entry.keep = std::max<std::size_t>(1, kReadBudgetBytes / std::max<std::size_t>(1, base.GetArraySize() * 16));
                }
                sources.clear();
                factors.clear();
                for (const Group& group : groups) {
                    sources.push_back(entry.read(group.time, keep));
                    factors.push_back((entry.scalePower > 0) ? std::pow(1. / group.scale, entry.scalePower) : 1.);
                }
                const Resampler resampler = { &groups, &sources, &factors, entry.elementSize };
                addSample(&entry.samples, sample.time, PXR_NS::VtVisitValue(base, resampler));
            }
        }
        if (!retimesAny) {
            return true;
        }
        for (Resampled& entry : resampled) {
            entry.reads.clear();
            setSamples(&entry.samples, &entry.authored.values);
            if (!entry.authored.values.isEmpty()) {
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
    double _evaluationTime = 0.;
    bool _instancesVary = false;
    // The sample times of protoIndices and ids, empty when neither varies.
    std::vector<double> _instanceTimes;
    // By instance index at the Evaluation Frame.
    std::vector<Timing> _timings;
    std::vector<double> _tableFrames;
    PXR_NS::SdfPathVector _prototypes;
    std::vector<char> _animated;
};

/**
 * @brief The references of the native instance prim, each with timing's layer offset applied over
 * the one it composes with. False with *why set when one cannot be rewritten in the node's layer.
 **/
bool
retimeReferences(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::UsdPrim& prim,
                 const PXR_NS::SdfLayerOffset& retime,
                 double timeCodesPerSecond,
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
        // The arc's offset to the root already holds the reference's own, its layer's, and the
        // ratio of time codes per second between the two. USD applies that ratio again to an offset
        // authored in the node's layer, so it is taken out here.
        const PXR_NS::PcpLayerStackRefPtr target = arc.GetTargetNode().GetLayerStack();
        const double targetTimeCodesPerSecond = target ? target->GetTimeCodesPerSecond() : timeCodesPerSecond;
        const double ratio = ((timeCodesPerSecond > 0.) && (targetTimeCodesPerSecond > 0.)) ? targetTimeCodesPerSecond / timeCodesPerSecond : 1.;
        const PXR_NS::SdfLayerOffset offset = retime * arc.GetTargetNode().GetMapToRoot().GetTimeOffset() * PXR_NS::SdfLayerOffset(0., ratio);
        references->push_back(PXR_NS::SdfReference(assetPath, reference.GetPrimPath(), offset, reference.GetCustomData()));
    }
    if (references->empty()) {
        *why = EffectInstance::tr("%1 has no reference to retime.").arg(toQString(prim.GetPath()));

        return false;
    }

    return true;
} // retimeReferences

bool
readNative(ReadContext* context,
           const PXR_NS::UsdPrim& prim,
           std::int64_t index,
           NativeEdit* edit,
           std::string* errorMessage)
{
    const RetimeSettings& settings = *context->settings;
    const PXR_NS::SdfPath& path = prim.GetPath();
    const double frame = settings.evaluationFrame;
    ValueSource& source = *context->source;
    Timing timing;
    if (settings.explicitFrame) {
        double value = kNone;
        if (!source.getNative(eChannelExplicitFrame, path, index, frame, &value, errorMessage)) {
            return false;
        }
        makeExplicitTiming(settings, frame, value, &timing);
    } else {
        double offset = kNone;
        double scale = kNone;
        if ((settings.useFrameOffset && !source.getNative(eChannelFrameOffset, path, index, frame, &offset, errorMessage))
            || (settings.useTimeScale && !source.getNative(eChannelTimeScale, path, index, frame, &scale, errorMessage))) {
            return false;
        }
        makeTiming(context, offset, scale, randomKeyOf(path, 0), &timing);
    }
    if (!timing.set) {
        return true;
    }
    edit->path = path;
    if (settings.retimePrototypes && !(settings.onlyAffectRetimed && timing.isIdentity()) && isAnimatedAsset(context, prim)) {
        QString why;
        const PXR_NS::SdfLayerOffset retime(context->frameToTime(timing.offset), timing.scale);
        if (!retimeReferences(context->stage, prim, retime, context->timeCodesPerSecond, &edit->references, &why)) {
            edit->references.clear();
            context->plan->warnings.push_back(why.toStdString());
        }
    }
    if (timing.isIdentity()) {
        return true;
    }
    const double offsetTime = context->frameToTime(timing.offset);
    // The project's frames, and the times at which what the prim shows reaches a sample of its own.
    const auto timesFor = [context, offsetTime, &timing](const std::vector<double>& inputTimes) {
        std::vector<double> shown;
        shown.reserve(inputTimes.size());
        for (double time : inputTimes) {
            shown.push_back(offsetTime + timing.scale * time);
        }

        return getSampleTimes(*context, true, shown);
    };
    const PXR_NS::UsdGeomXformable xformable(prim);
    if (settings.retimeTransforms && xformable && xformable.TransformMightBeTimeVarying()) {
        std::vector<double> inputTimes;
        xformable.GetTimeSamples(&inputTimes);
        SampleList samples;
        for (const SampleTime& sample : timesFor(inputTimes)) {
            if (context->isAborted()) {
                errorMessage->clear();

                return false;
            }
            PXR_NS::GfMatrix4d transform(1.);
            bool resets = false;
            xformable.GetLocalTransformation(&transform, &resets, PXR_NS::UsdTimeCode((sample.time - offsetTime) / timing.scale));
            addSample(&samples, sample.time, PXR_NS::VtValue(transform));
            edit->resetsXformStack = edit->resetsXformStack || resets;
        }
        edit->authorsTransform = true;
        setSamples(&samples, &edit->transform);
    }
    if (settings.retimePrimvars) {
        std::vector<Resampled> resampled;
        addPrimvars(prim, std::vector<PXR_NS::TfToken>(), &resampled);
        for (Resampled& entry : resampled) {
            for (const SampleTime& sample : timesFor(entry.getTimes())) {
                if (context->isAborted()) {
                    errorMessage->clear();

                    return false;
                }
                const PXR_NS::VtValue value = entry.read((sample.time - offsetTime) / timing.scale, 1);
                if (!value.IsEmpty()) {
                    addSample(&entry.samples, sample.time, value);
                }
            }
            setSamples(&entry.samples, &entry.authored.values);
            if (!entry.authored.values.isEmpty()) {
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
            relationship->GetTargetPathList().ClearEditsAndMakeExplicit();
            relationship->GetTargetPathList().GetExplicitItems() = instancer.prototypes;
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

// Each entry holds the read of whole instancers, so only the last few input states are kept.
const std::size_t kReadCacheEntries = 4;
} // anonymous namespace

struct USDRetimeInstances::ReadCache {
    std::mutex mutex;
    // Most recently used first.
    std::list<std::pair<U64, PlanPtr>> entries;
    U64 readCount = 0;

    PlanPtr find(U64 key)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<std::pair<U64, PlanPtr>>::iterator it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key) {
                entries.splice(entries.begin(), entries, it);

                return entries.front().second;
            }
        }
        ++readCount;

        return PlanPtr();
    }

    void store(U64 key,
               const PlanPtr& plan)
    {
        std::lock_guard<std::mutex> lock(mutex);

        entries.push_front(std::make_pair(key, plan));
        if (entries.size() > kReadCacheEntries) {
            entries.pop_back();
        }
    }
};

USDRetimeInstances::USDRetimeInstances(NodePtr node)
    : NativeEffectBase(node)
    , _readCache(new ReadCache)
{
}

USDRetimeInstances::~USDRetimeInstances()
{
}

U64
USDRetimeInstances::getReadCount() const
{
    std::lock_guard<std::mutex> lock(_readCache->mutex);

    return _readCache->readCount;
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
                                                "the absolute path of what it retimes, without patterns, with instance indices in angle "
                                                "brackets for a point instancer, followed by name=value pairs whose names are those set "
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
                         tr("Matches the points of the External Geometry input to instances by their id attribute, which is "
                            "compared with the instance's id, instead of by point number. Instances of an instancer without "
                            "ids are matched by their index."));
    _group = addString(tr("Group"), kUSDRetimeInstancesParamGroup, std::string(),
                       tr("The point group of the External Geometry input whose points are read. Leave it empty for all points."));
    _retimePrototypes = addBool(tr("Retime Prototypes"), kUSDRetimeInstancesParamRetimePrototypes, true,
                                tr("Retimes the animation inside the prototypes. A point instancer gets one retimed copy of a "
                                   "prototype for each distinct timing, under RetimedPrototypes inside it; prototypes without "
                                   "animation are left as they are."));
    _retimeTransforms = addBool(tr("Retime Transforms"), kUSDRetimeInstancesParamRetimeTransforms, false,
                                tr("Also retimes the motion of each instance: the positions, orientations, scales and velocities of "
                                   "point instances, or the transform of native instances. Velocities are divided by the time "
                                   "scale and accelerations by its square."));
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
                                          "share fewer retimed prototypes. 0 keeps them exact. Time scales are not rounded: each "
                                          "distinct one gets its own retimed prototypes."));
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
                            tr("Stretches the animation of each instance by its time scale: 2 plays it at half speed, 0.5 twice as fast."));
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

    const double framesPerSecond = layerKey.framesPerSecond;
    const double timeCodesPerSecond = upstream.getMetadata().timeCodesPerSecond;
    const ViewIdx view = args.view;
    const bool fromGeometry = settings.retimeUsing == eRetimeUsingExternalGeometry;
    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(timeCodesPerSecond);
    keyHasher.appendBool(fromGeometry);
    if (fromGeometry) {
        const EffectInstancePtr input = getInput(1);
        keyHasher.appendU64((input && input->getNode()) ? input->getNode()->getContentHash() : 0);
        keyHasher.appendI64((int)view);
    }
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    const U64 readKey = keyHasher.finalize();
    PlanPtr plan = _readCache->find(readKey);
    if (plan) {
        if (args.context.reach) {
            args.context.reach->add(plan->loadReach);
        }
    } else {
        std::shared_ptr<Plan> fresh = std::make_shared<Plan>();
        for (const TableRow& row : rows) {
            for (const std::pair<const std::string, double>& value : row.values) {
                if (std::find(std::begin(settings.channelNames), std::end(settings.channelNames), value.first) == std::end(settings.channelNames)) {
                    fresh->warnings.push_back(tr("Line %1 of Instance Values sets %2, which no attribute control in use names.")
                                                  .arg(row.line)
                                                  .arg(QString::fromStdString(value.first))
                                                  .toStdString());
                }
            }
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
                fresh->warnings.push_back((settings.native ? tr("The pattern \"%1\" selects no loaded prim with a reference.") : tr("The pattern \"%1\" selects no loaded point instancer."))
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

        const std::function<double(double)> frameToTime = [&upstream, framesPerSecond](double frame) {
            return SceneOps::frameToTimeCode(upstream, frame, framesPerSecond);
        };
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
        const std::function<bool()> geometryVaries = [this]() {
            const EffectInstancePtr input = getInput(1);

            return input && input->isFrameVaryingOrAnimated_Recursive();
        };
        ValueSource source(settings, stage, frameToTime, geometryAt, geometryVaries, rows);
        ReadContext context;
        context.settings = &settings;
        context.stage = stage;
        context.source = &source;
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        context.frames = SceneNodeAuthoring::getSampleFrames(range);
        for (double frame : context.frames) {
            context.frameTimes.push_back(frameToTime(frame));
        }
        context.frameToTime = frameToTime;
        context.timeAtFrameZero = frameToTime(0.);
        context.timePerFrame = frameToTime(1.) - context.timeAtFrameZero;
        context.timeCodesPerSecond = timeCodesPerSecond;
        context.aborted = [this]() {
            return aborted();
        };
        context.plan = fresh.get();

        std::vector<std::string> readPaths;
        const PXR_NS::UsdTimeCode evaluationTime(frameToTime(settings.evaluationFrame));
        bool ok = true;
        if (settings.native) {
            std::sort(nativePaths.begin(), nativePaths.end());
            nativePaths.erase(std::unique(nativePaths.begin(), nativePaths.end()), nativePaths.end());
            for (std::size_t i = 0; ok && (i < nativePaths.size()); ++i) {
                if (context.isAborted(i)) {
                    errorMessage->clear();
                    ok = false;
                    break;
                }
                const PXR_NS::SdfPath& path = nativePaths[i];
                readPaths.push_back(path.GetString());
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                if (!prim || !prim.IsActive()) {
                    continue;
                }
                if (prim.IsInstanceProxy()) {
                    fresh->warnings.push_back(tr("%1 is inside a native instance, where it cannot be edited.").arg(toQString(path)).toStdString());
                    continue;
                }
                NativeEdit edit;
                ok = readNative(&context, prim, (std::int64_t)i, &edit, errorMessage);
                if (ok && !edit.path.IsEmpty() && (!edit.references.empty() || edit.authorsTransform || !edit.attributes.empty())) {
                    fresh->natives.push_back(std::move(edit));
                }
            }
        } else {
            for (std::map<std::string, InstanceSelector::Entry>::const_iterator it = entries.begin(); ok && (it != entries.end()); ++it) {
                if (context.isAborted()) {
                    errorMessage->clear();
                    ok = false;
                    break;
                }
                readPaths.push_back(it->first);
                InstanceSelector::Selection selection;
                ok = InstanceSelector::resolve(stage, it->second, evaluationTime, &selection, errorMessage);
                if (!ok || !selection.found) {
                    continue;
                }
                fresh->warnings.insert(fresh->warnings.end(), selection.warnings.begin(), selection.warnings.end());
                const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(selection.path));
                PXR_NS::SdfPathVector prototypes;
                instancer.GetPrototypesRel().GetTargets(&prototypes);
                for (const PXR_NS::SdfPath& prototype : prototypes) {
                    readPaths.push_back(prototype.GetString());
                }
                InstancerEdit edit;
                ok = InstancerReader(&context, selection).read(&edit, errorMessage);
                if (ok && (edit.authorsProtoIndices || !edit.attributes.empty())) {
                    fresh->instancers.push_back(std::move(edit));
                }
            }
        }
        if (hasPattern) {
            readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());
        }
        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        // Loading what a failed read did not find can be what makes the next one work.
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        if (!ok) {
            return failed();
        }
        fresh->warnings.insert(fresh->warnings.end(), source.warnings.begin(), source.warnings.end());
        if (fresh->invalidScales > 0) {
            fresh->warnings.push_back(tr("%1 instances have a time scale of 0, or a value that is not a number, and are left as they are.")
                                          .arg((qulonglong)fresh->invalidScales)
                                          .toStdString());
        }
        fresh->digest = digestOf(*fresh);
        plan = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            _readCache->store(readKey, plan);
        }
    }

    std::string warning;
    for (const std::string& sentence : plan->warnings) {
        if (!warning.empty()) {
            warning += '\n';
        }
        warning += sentence;
    }
    if (plan->isEmpty()) {
        return passThrough(warning);
    }

    const SceneLayerMemo::AuthorFunc author = [plan](const SceneLayerEdit& edit,
                                                     std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);

        return authorPlan(edit, *plan, error);
    };
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(plan->digest);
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
