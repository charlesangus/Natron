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

#include "GeoAttribFromMap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/Geo/GeoOpenVDB.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/Interpolation.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include <OpenImageIO/imageio.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoFile.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/InputConnectSwitch.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kPi = 3.14159265358979323846;
const char* const kUdimToken = "<UDIM>";
const char* const kUdimPrintfToken = "%(UDIM)d";
const char* const kColorName = "Cd";

double
sinc(double x)
{
    if (std::fabs(x) < 1e-9) {
        return 1.;
    }
    const double px = kPi * x;

    return std::sin(px) / px;
}

double
cubic(double x,
      double b,
      double c)
{
    const double t = std::fabs(x);
    if (t < 1.) {
        return ((12. - 9. * b - 6. * c) * t * t * t + (-18. + 12. * b + 6. * c) * t * t + (6. - 2. * b)) / 6.;
    }
    if (t < 2.) {
        return ((-b - 6. * c) * t * t * t + (6. * b + 30. * c) * t * t + (-12. * b - 48. * c) * t + (8. * b + 24. * c)) / 6.;
    }

    return 0.;
}

// The distance from the centre, in filter widths, past which a kernel is zero.
double
kernelSupport(GeoAttribFromMapFilterEnum filter)
{
    switch (filter) {
    case eGeoAttribFromMapFilterBartlett:
        return 1.;
    case eGeoAttribFromMapFilterGaussian:
        return 1.5;
    case eGeoAttribFromMapFilterCatmullRom:
    case eGeoAttribFromMapFilterMitchell:
        return 2.;
    case eGeoAttribFromMapFilterSinc:
    case eGeoAttribFromMapFilterHanning:
    case eGeoAttribFromMapFilterBlackman:
        return 3.;
    case eGeoAttribFromMapFilterPoint:
    case eGeoAttribFromMapFilterBox:
        break;
    }

    return 0.5;
}

double
kernel(GeoAttribFromMapFilterEnum filter,
       double d)
{
    const double support = kernelSupport(filter);
    if (std::fabs(d) >= support) {
        return 0.;
    }
    switch (filter) {
    case eGeoAttribFromMapFilterBartlett:
        return 1. - std::fabs(d);
    case eGeoAttribFromMapFilterGaussian:
        return std::exp(-2. * d * d);
    case eGeoAttribFromMapFilterCatmullRom:
        return cubic(d, 0., 0.5);
    case eGeoAttribFromMapFilterMitchell:
        return cubic(d, 1. / 3., 1. / 3.);
    case eGeoAttribFromMapFilterSinc:
        return sinc(d);
    case eGeoAttribFromMapFilterHanning:
        return sinc(d) * (0.5 + 0.5 * std::cos(kPi * d / support));
    case eGeoAttribFromMapFilterBlackman:
        return sinc(d) * (0.42 + 0.5 * std::cos(kPi * d / support) + 0.08 * std::cos(2. * kPi * d / support));
    case eGeoAttribFromMapFilterPoint:
    case eGeoAttribFromMapFilterBox:
        break;
    }

    return 1.;
}

// The pixels along one axis a sample centred on pixel coordinate x reads, as the first pixel
// and a weight per pixel from it on.
void
axisWeights(double x,
            int pixels,
            const GeoAttribFromMapParams& params,
            int* first,
            std::vector<double>* weights)
{
    weights->clear();
    if ((params.filterType == eGeoAttribFromMapFilterPoint) || !std::isfinite(params.filterWidth)) {
        *first = (int)std::floor(x + 0.5);
        weights->push_back(1.);

        return;
    }
    // The width is a fraction of the map; a footprint under one pixel would fall between pixels and read nothing.
    const double width = std::max(params.filterWidth * pixels, 1.);
    if (params.filterType == eGeoAttribFromMapFilterBox) {
        // Each pixel weighs the length of the box it covers, so a one-pixel box is bilinear.
        const double lo = x - 0.5 * width;
        const double hi = x + 0.5 * width;
        const int i0 = (int)std::floor(lo + 0.5);
        const int i1 = (int)std::floor(hi + 0.5);
        *first = i0;
        for (int i = i0; i <= i1; ++i) {
            const double overlap = std::min(hi, i + 0.5) - std::max(lo, i - 0.5);
            weights->push_back(std::max(0., overlap));
        }

        return;
    }
    const double scale = width;
    const double radius = kernelSupport(params.filterType) * scale;
    const int i0 = (int)std::ceil(x - radius);
    const int i1 = (int)std::floor(x + radius);
    *first = i0;
    for (int i = i0; i <= i1; ++i) {
        weights->push_back(kernel(params.filterType, (i - x) / scale));
    }
}

// The pixel index i reads along an axis of n pixels; false for one Decal puts outside.
bool
wrapIndex(int i,
          int n,
          GeoAttribFromMapWrapEnum wrap,
          int* out)
{
    if ((i >= 0) && (i < n)) {
        *out = i;

        return true;
    }
    switch (wrap) {
    case eGeoAttribFromMapWrapRepeat:
        *out = ((i % n) + n) % n;

        return true;
    case eGeoAttribFromMapWrapStreak:
        *out = std::clamp(i, 0, n - 1);

        return true;
    case eGeoAttribFromMapWrapDecal:
        break;
    }

    return false;
}

std::array<double, 4>
texel(const GeoAttribFromMapTexture& texture,
      int x,
      int y)
{
    std::array<double, 4> rgba = { 0., 0., 0., 1. };
    for (std::size_t c = 0; c < 4; ++c) {
        const int slot = texture.channelOf[c];
        if ((slot >= 0) && (slot < texture.image.channels)) {
            rgba[c] = (double)texture.image.at(x, y, slot);
        }
    }

    return rgba;
}

double
luminance(const std::array<double, 4>& rgba,
          const GeoAttribFromMapParams& params)
{
    switch (params.colorChannel) {
    case eGeoAttribFromMapChannelRed:
        return rgba[0];
    case eGeoAttribFromMapChannelGreen:
        return rgba[1];
    case eGeoAttribFromMapChannelBlue:
        return rgba[2];
    case eGeoAttribFromMapChannelAlpha:
        return rgba[3];
    case eGeoAttribFromMapChannelGreyscale:
        break;
    }

    return rgba[0] * params.colorInfluence[0] + rgba[1] * params.colorInfluence[1] + rgba[2] * params.colorInfluence[2];
}

double
remap(double value,
      const GeoAttribFromMapParams& params,
      bool useRamp)
{
    double v = std::clamp(value, 0., 1.);
    // The rolloff narrows the band about mid grey that contrast reaches, fading it out towards
    // black and white.
    const double rolloff = std::clamp(params.contrastRolloff, 0., 1.);
    double weight = 1.;
    if (rolloff < 1.) {
        weight = std::clamp((rolloff - std::fabs(2. * v - 1.)) / (1. - rolloff), 0., 1.);
    }
    const double contrasted = std::clamp((v - 0.5) * params.contrast + 0.5, 0., 1.);
    v += weight * (contrasted - v);
    if (useRamp && params.remapInfluence) {
        v = params.remapInfluence(v);
    }

    return v * params.colorScale;
}

// Reads a numeric attribute of the elements of one class, from that class or through the
// topology from the classes around it.
class ElementReader {
public:
    ElementReader(const GeoDetail& detail,
                  const std::string& name,
                  GeoAttribClassEnum cls,
                  int components,
                  GeoAttribFromMapPromotionEnum promotion)
        : _detail(detail)
        , _cls(cls)
        , _components(components)
        , _promotion(promotion)
    {
        auto usable = [&](GeoAttribClassEnum from) -> const GeoAttribute* {
            const GeoAttribute* attribute = detail.findAttribute(from, name);
            if (attribute && geoIsNumeric(*attribute) && (attribute->tupleSize() >= components)) {
                return attribute;
            }

            return nullptr;
        };
        std::vector<GeoAttribClassEnum> order;
        if (cls == eGeoAttribClassPoint) {
            order = { eGeoAttribClassPoint, eGeoAttribClassVertex };
        } else {
            order = { eGeoAttribClassPrimitive, eGeoAttribClassVertex, eGeoAttribClassPoint };
        }
        for (const GeoAttribClassEnum from : order) {
            if (const GeoAttribute* attribute = usable(from)) {
                _attribute = attribute;
                _from = from;
                break;
            }
        }
        if (_attribute && (cls == eGeoAttribClassPoint) && (_from == eGeoAttribClassVertex)) {
            _reverse = detail.reverseTopology();
        }
    }

    bool valid() const
    {
        return _attribute != nullptr;
    }

    // Reads components values of element into out; false when it reaches none.
    bool read(GeoOffset element,
              double* out) const
    {
        std::fill(out, out + _components, 0.);
        if (!_attribute) {
            return false;
        }
        if (_from == _cls) {
            readOne(element, out);

            return true;
        }
        int count = 0;
        auto add = [&](GeoOffset offset) {
            if ((count > 0) && (_promotion == eGeoAttribFromMapPromotionFirstMatch)) {
                return;
            }
            double value[GeoAttribute::kMaxTupleSize];
            readOne(offset, value);
            for (int c = 0; c < _components; ++c) {
                out[c] += value[c];
            }
            ++count;
        };
        if (_cls == eGeoAttribClassPoint) {
            if (_reverse) {
                for (const GeoOffset vertex : _reverse->pointVertices(element)) {
                    add(vertex);
                }
            }
        } else {
            const GeoVertexRange range = _detail.primitiveVertices(element);
            for (GeoOffset v = 0; v < range.count; ++v) {
                const GeoOffset vertex = range.start + v;
                add(_from == eGeoAttribClassVertex ? vertex : _detail.vertexPoint(vertex));
            }
        }
        if (count == 0) {
            return false;
        }
        for (int c = 0; c < _components; ++c) {
            out[c] /= count;
        }

        return true;
    }

private:
    void readOne(GeoOffset offset,
                 double* out) const
    {
        double value[GeoAttribute::kMaxTupleSize];
        const std::size_t size = (std::size_t)_attribute->tupleSize();
        geoReadNumeric(*_attribute, (std::size_t)offset, std::span<double>(value, size));
        std::copy(value, value + _components, out);
    }

    const GeoDetail& _detail;
    GeoAttribClassEnum _cls;
    int _components;
    GeoAttribFromMapPromotionEnum _promotion;
    const GeoAttribute* _attribute = nullptr;
    GeoAttribClassEnum _from = eGeoAttribClassPoint;
    std::shared_ptr<const GeoReverseTopology> _reverse;
};

std::array<double, 3>
elementPosition(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                GeoOffset element)
{
    if (cls == eGeoAttribClassPoint) {
        return detail.pointPosition(element);
    }
    std::array<double, 3> sum = { 0., 0., 0. };
    const GeoVertexRange range = detail.primitiveVertices(element);
    for (GeoOffset v = 0; v < range.count; ++v) {
        const std::array<double, 3> p = detail.pointPosition(detail.vertexPoint(range.start + v));
        for (std::size_t c = 0; c < 3; ++c) {
            sum[c] += p[c];
        }
    }
    if (range.count > 0) {
        for (std::size_t c = 0; c < 3; ++c) {
            sum[c] /= (double)range.count;
        }
    }

    return sum;
}

// The plane coordinates an orthographic projection along axis takes from a position.
std::pair<std::size_t, std::size_t>
orthographicAxes(GeoAttribFromMapAxisEnum axis)
{
    switch (axis) {
    case eGeoAttribFromMapAxisX:
        return { 1, 2 };
    case eGeoAttribFromMapAxisY:
        return { 0, 2 };
    case eGeoAttribFromMapAxisZ:
        break;
    }

    return { 0, 1 };
}

double
unitAlong(double value,
          double lo,
          double hi)
{
    const double extent = hi - lo;

    return (extent > 0.) ? (value - lo) / extent : 0.5;
}

std::array<double, 2>
transformCoordinates(double u,
                     double v,
                     const GeoAttribFromMapParams& params)
{
    if (params.invertU) {
        u = 1. - u;
    }
    if (params.invertV) {
        v = 1. - v;
    }
    const double x = (u - 0.5) * params.uvScale[0];
    const double y = (v - 0.5) * params.uvScale[1];
    const double angle = params.uvRotate * kPi / 180.;
    const double c = std::cos(angle);
    const double s = std::sin(angle);

    return { x * c - y * s + 0.5 + params.uvTranslate[0], x * s + y * c + 0.5 + params.uvTranslate[1] };
}

// A VDB primitive's grid read as a colour across its world XY bounds at its middle depth.
class VolumeMap {
public:
    bool find(const GeoDetail& detail,
              const std::string& name)
    {
        detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (_grid || (detail.primitiveType(prim) != eGeoPrimitiveVDB)) {
                return;
            }
            const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(detail, prim);
            if (!grid || !(grid->isType<openvdb::FloatGrid>() || grid->isType<openvdb::DoubleGrid>() || grid->isType<openvdb::Vec3SGrid>())) {
                return;
            }
            if (!name.empty() && (geoVDBName(detail, prim) != name)) {
                return;
            }
            _grid = grid;
        });
        if (_grid) {
            _bounds = geoVDBGridBounds(*_grid);
            _active = _grid->evalActiveVoxelBoundingBox();
            int depth = 0;
            for (int a = 1; a < 3; ++a) {
                if (_bounds.max[a] - _bounds.min[a] < _bounds.max[depth] - _bounds.min[depth]) {
                    depth = a;
                }
            }
            int next = 0;
            for (int a = 0; a < 3; ++a) {
                if (a != depth) {
                    _axes[next++] = a;
                }
            }
            _axes[2] = depth;
        }

        return (bool)_grid;
    }

    std::array<double, 4> sample(double u,
                                 double v) const
    {
        openvdb::Vec3d world(0.);
        const double t[3] = { u, v, 0.5 };
        for (int k = 0; k < 3; ++k) {
            const int a = _axes[k];
            world[a] = _bounds.min[a] + t[k] * (_bounds.max[a] - _bounds.min[a]);
        }
        openvdb::Vec3d index = _grid->transform().worldToIndex(world);
        // The bounds run to the outer faces of the edge voxels; past their centres the trilinear
        // read would blend in the background, so the map's edge reads the edge voxels themselves.
        if (!_active.empty()) {
            for (int k = 0; k < 3; ++k) {
                index[k] = std::clamp(index[k], (double)_active.min()[k], (double)_active.max()[k]);
            }
        }
        if (_grid->isType<openvdb::Vec3SGrid>()) {
            const openvdb::Vec3SGrid& grid = static_cast<const openvdb::Vec3SGrid&>(*_grid);
            openvdb::Vec3s value(0.f);
            openvdb::tools::BoxSampler::sample(grid.getConstUnsafeAccessor(), index, value);

            return { (double)value[0], (double)value[1], (double)value[2], 1. };
        }
        double grey = 0.;
        if (_grid->isType<openvdb::FloatGrid>()) {
            float value = 0.f;
            openvdb::tools::BoxSampler::sample(static_cast<const openvdb::FloatGrid&>(*_grid).getConstUnsafeAccessor(), index, value);
            grey = (double)value;
        } else {
            double value = 0.;
            openvdb::tools::BoxSampler::sample(static_cast<const openvdb::DoubleGrid&>(*_grid).getConstUnsafeAccessor(), index, value);
            grey = value;
        }

        return { grey, grey, grey, 1. };
    }

private:
    GeoVDBGridBaseConstPtr _grid;
    GeoBounds _bounds;
    openvdb::CoordBBox _active;
    // The world axes u, v and the depth run along: the flattest axis is the depth.
    int _axes[3] = { 0, 1, 2 };
};

int
findChannel(const OIIO::ImageSpec& spec,
            const std::string& name)
{
    const int named = std::min(spec.nchannels, (int)spec.channelnames.size());
    for (int c = 0; c < named; ++c) {
        if (spec.channelnames[(std::size_t)c] == name) {
            return c;
        }
    }

    return -1;
}

std::vector<ChoiceOption>
classOptions()
{
    return {
        ChoiceOption("points", QObject::tr("Points").toStdString(), QObject::tr("Each point samples the map.").toStdString()),
        ChoiceOption("primitives", QObject::tr("Primitives").toStdString(), QObject::tr("Each primitive samples the map at its centre.").toStdString()),
    };
}
} // namespace

double
GeoAttribFromMapTexture::aspect() const
{
    if ((image.width <= 0) || (image.height <= 0)) {
        return 1.;
    }

    return image.width * image.pixelAspect / image.height;
}

std::array<double, 4>
geoAttribFromMapSample(const GeoAttribFromMapTexture& texture,
                       double u,
                       double v,
                       const GeoAttribFromMapParams& params)
{
    const int width = texture.image.width;
    const int height = texture.image.height;
    if ((width <= 0) || (height <= 0) || !texture.image.valid() || !std::isfinite(u) || !std::isfinite(v)) {
        return params.borderColor;
    }
    int firstX = 0;
    int firstY = 0;
    std::vector<double> wx;
    std::vector<double> wy;
    axisWeights(u * width - 0.5, width, params, &firstX, &wx);
    axisWeights(v * height - 0.5, height, params, &firstY, &wy);
    std::array<double, 4> sum = { 0., 0., 0., 0. };
    double total = 0.;
    for (std::size_t j = 0; j < wy.size(); ++j) {
        if (wy[j] == 0.) {
            continue;
        }
        int y = 0;
        const bool rowInside = wrapIndex(firstY + (int)j, height, params.wrap, &y);
        for (std::size_t i = 0; i < wx.size(); ++i) {
            const double weight = wx[i] * wy[j];
            if (weight == 0.) {
                continue;
            }
            int x = 0;
            const bool inside = rowInside && wrapIndex(firstX + (int)i, width, params.wrap, &x);
            const std::array<double, 4> value = inside ? texel(texture, x, y) : params.borderColor;
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += weight * value[c];
            }
            total += weight;
        }
    }
    if (std::fabs(total) < 1e-12) {
        int x = 0;
        int y = 0;
        const int nx = (int)std::floor(u * width);
        const int ny = (int)std::floor(v * height);
        if (wrapIndex(nx, width, params.wrap, &x) && wrapIndex(ny, height, params.wrap, &y)) {
            return texel(texture, x, y);
        }

        return params.borderColor;
    }
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] /= total;
    }

    return sum;
} // geoAttribFromMapSample

std::array<double, 3>
geoAttribFromMapValue(const std::array<double, 4>& rgba,
                      const GeoAttribFromMapParams& params)
{
    if (params.exportType == eGeoAttribFromMapExportFloat) {
        double value = luminance(rgba, params);
        if (params.doRemap) {
            value = remap(value, params, true);
        }

        return { value, value, value };
    }
    std::array<double, 3> rgb = { rgba[0], rgba[1], rgba[2] };
    if (params.doRemap) {
        for (double& c : rgb) {
            c = remap(c, params, false);
        }
    }

    return rgb;
}

bool
geoAttribFromMapHasUdimToken(const std::string& path)
{
    return (path.find(kUdimToken) != std::string::npos) || (path.find(kUdimPrintfToken) != std::string::npos);
}

std::string
geoAttribFromMapExpandUdim(const std::string& path,
                           int tile)
{
    std::string out = path;
    const std::string number = std::to_string(tile);
    for (const std::string token : { std::string(kUdimToken), std::string(kUdimPrintfToken) }) {
        std::size_t at = 0;
        while ((at = out.find(token, at)) != std::string::npos) {
            out.replace(at, token.size(), number);
            at += number.size();
        }
    }

    return out;
}

bool
geoAttribFromMapReadFile(const std::string& path,
                         const std::string& layer,
                         GeoAttribFromMapTexture* texture,
                         std::string* errorMessage)
{
    std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::open(path);
    if (!input) {
        *errorMessage = "The texture map " + path + " could not be read: " + OIIO::geterror();

        return false;
    }
    const OIIO::ImageSpec spec = input->spec();
    if ((spec.width <= 0) || (spec.height <= 0) || (spec.nchannels <= 0)) {
        *errorMessage = "The texture map " + path + " has no pixels.";

        return false;
    }
    std::array<int, 4> found = { -1, -1, -1, -1 };
    const char* const names[4] = { "R", "G", "B", "A" };
    const std::string prefix = layer.empty() ? std::string() : layer + ".";
    bool any = false;
    for (std::size_t c = 0; c < 4; ++c) {
        found[c] = findChannel(spec, prefix + names[c]);
        any = any || (found[c] >= 0);
    }
    if (!any) {
        if (!layer.empty()) {
            *errorMessage = "The texture map " + path + " has no channels in the layer \"" + layer + "\".";

            return false;
        }
        if (spec.nchannels < 3) {
            found = { 0, 0, 0, (spec.nchannels == 2) ? 1 : -1 };
        } else {
            found = { 0, 1, 2, (spec.nchannels >= 4) ? 3 : -1 };
        }
    }
    std::vector<float> pixels((std::size_t)spec.width * (std::size_t)spec.height * (std::size_t)spec.nchannels);
    if (!input->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data())) {
        *errorMessage = "The texture map " + path + " could not be read: " + input->geterror();

        return false;
    }
    input->close();

    std::vector<int> kept;
    std::array<int, 4> channelOf = { -1, -1, -1, -1 };
    for (std::size_t c = 0; c < 4; ++c) {
        if (found[c] < 0) {
            continue;
        }
        const auto it = std::find(kept.begin(), kept.end(), found[c]);
        if (it == kept.end()) {
            channelOf[c] = (int)kept.size();
            kept.push_back(found[c]);
        } else {
            channelOf[c] = (int)(it - kept.begin());
        }
    }
    GeoImageSampler& image = texture->image;
    image.width = spec.width;
    image.height = spec.height;
    image.channels = (int)kept.size();
    image.originX = 0;
    image.originY = 0;
    const float aspect = spec.get_float_attribute("PixelAspectRatio", 1.f);
    image.pixelAspect = (std::isfinite(aspect) && (aspect > 0.f)) ? (double)aspect : 1.;
    image.values.assign((std::size_t)image.width * (std::size_t)image.height * kept.size(), 0.f);
    // Files run top-down, the sampler bottom-up.
    for (int row = 0; row < spec.height; ++row) {
        const float* in = pixels.data() + (std::size_t)row * (std::size_t)spec.width * (std::size_t)spec.nchannels;
        float* out = image.values.data() + (std::size_t)(spec.height - 1 - row) * (std::size_t)spec.width * kept.size();
        for (int x = 0; x < spec.width; ++x) {
            for (std::size_t k = 0; k < kept.size(); ++k) {
                out[(std::size_t)x * kept.size() + k] = in[(std::size_t)x * (std::size_t)spec.nchannels + (std::size_t)kept[k]];
            }
        }
    }
    texture->channelOf = channelOf;

    return true;
} // geoAttribFromMapReadFile

bool
geoAttribFromMap(GeoDetailBuilder& builder,
                 const GeoAttribFromMapParams& params,
                 const GeoAttribFromMapTextureSource& textures,
                 std::string* warning,
                 std::string* errorMessage)
{
    const GeoDetail& detail = builder.detail();
    const GeoAttribClassEnum cls = (params.attributeClass == eGeoAttribClassPrimitive) ? eGeoAttribClassPrimitive : eGeoAttribClassPoint;
    if (params.exportAttribute.empty()) {
        *errorMessage = "Export Attribute is empty.";

        return false;
    }
    GeoElementMask mask;
    if (!GeoAttribOps::selectElements(detail, cls, params.group, &mask, errorMessage)) {
        return false;
    }
    const std::size_t size = detail.elementOffsetSize(cls);
    mask.resize(size, char(0));

    std::vector<std::array<double, 3>> values(size, std::array<double, 3> { 0., 0., 0. });
    const GeoIndexMap& map = (cls == eGeoAttribClassPoint) ? detail.pointMap() : detail.primitiveMap();

    if (params.mapSource == eGeoAttribFromMapSourceColorAttribute) {
        const ElementReader colour(detail, kColorName, cls, 3, params.vertexUVPromotion);
        if (!colour.valid()) {
            *errorMessage = "The geometry has no Cd attribute to read the colour from.";

            return false;
        }
        map.forEachLive([&](GeoIndex /*index*/, GeoOffset element) {
            if (!mask[(std::size_t)element]) {
                return;
            }
            double rgb[3] = { 0., 0., 0. };
            colour.read(element, rgb);
            values[(std::size_t)element] = geoAttribFromMapValue({ rgb[0], rgb[1], rgb[2], 1. }, params);
        });
    } else {
        VolumeMap volume;
        if ((params.mapSource == eGeoAttribFromMapSourceVolume) && !volume.find(detail, params.volumeName)) {
            *errorMessage = params.volumeName.empty() ? std::string("The geometry has no float or vector volume to sample.")
                                                      : "The geometry has no float or vector volume named \"" + params.volumeName + "\".";

            return false;
        }
        GeoAttribFromMapLookupEnum lookup = params.lookup;
        const ElementReader uvs(detail, params.uvAttribute, cls, 2, params.vertexUVPromotion);
        if ((lookup == eGeoAttribFromMapLookupUV) && !uvs.valid()) {
            lookup = eGeoAttribFromMapLookupOrthographic;
            if (warning) {
                *warning = "The geometry has no \"" + params.uvAttribute + "\" attribute: the map is projected orthographically instead.";
            }
        }
        const std::pair<std::size_t, std::size_t> axes = orthographicAxes(params.orthographicAxis);
        std::array<double, 2> lo = { 0., 0. };
        std::array<double, 2> hi = { 0., 0. };
        if (lookup == eGeoAttribFromMapLookupOrthographic) {
            bool first = true;
            detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
                const std::array<double, 3> p = detail.pointPosition(point);
                const double a = p[axes.first];
                const double b = p[axes.second];
                if (first) {
                    lo = { a, b };
                    hi = { a, b };
                    first = false;
                } else {
                    lo = { std::min(lo[0], a), std::min(lo[1], b) };
                    hi = { std::max(hi[0], a), std::max(hi[1], b) };
                }
            });
        }
        const std::array<double, 16>& m = params.cameraWorldToFrame;
        bool stopped = false;
        std::size_t visited = 0;
        map.forEachLive([&](GeoIndex /*index*/, GeoOffset element) {
            if (stopped || !mask[(std::size_t)element]) {
                return;
            }
            if (params.aborted && ((visited++ & 15u) == 0) && params.aborted()) {
                stopped = true;

                return;
            }
            double u = 0.;
            double v = 0.;
            bool outside = false;
            if (lookup == eGeoAttribFromMapLookupUV) {
                double uv[2] = { 0., 0. };
                uvs.read(element, uv);
                u = uv[0];
                v = uv[1];
            } else {
                const std::array<double, 3> p = elementPosition(detail, cls, element);
                if (lookup == eGeoAttribFromMapLookupOrthographic) {
                    u = unitAlong(p[axes.first], lo[0], hi[0]);
                    v = unitAlong(p[axes.second], lo[1], hi[1]);
                } else {
                    std::array<double, 4> r = { 0., 0., 0., 0. };
                    for (std::size_t c = 0; c < 4; ++c) {
                        r[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c];
                    }
                    if (!(r[3] > 0.)) {
                        outside = true;
                    } else {
                        u = r[0] / r[3];
                        v = r[1] / r[3];
                        outside = !(u >= 0.) || !(u <= 1.) || !(v >= 0.) || !(v <= 1.);
                    }
                }
            }
            std::array<double, 4> rgba = params.outsideValue;
            if (!outside) {
                const std::array<double, 2> st = transformCoordinates(u, v, params);
                if (params.mapSource == eGeoAttribFromMapSourceVolume) {
                    rgba = volume.sample(st[0], st[1]);
                } else if (params.udim) {
                    const double tu = std::floor(st[0]);
                    const double tv = std::floor(st[1]);
                    const GeoAttribFromMapTexture* texture = nullptr;
                    if ((tu >= 0.) && (tu <= 9.) && (tv >= 0.) && (tv < 100.)) {
                        texture = textures ? textures(1001 + (int)tu + 10 * (int)tv) : nullptr;
                    }
                    rgba = texture ? geoAttribFromMapSample(*texture, st[0] - tu, st[1] - tv, params) : params.borderColor;
                } else {
                    const GeoAttribFromMapTexture* texture = textures ? textures(0) : nullptr;
                    rgba = texture ? geoAttribFromMapSample(*texture, st[0], st[1], params) : params.borderColor;
                }
            }
            values[(std::size_t)element] = geoAttribFromMapValue(rgba, params);
        });
        if (stopped) {
            errorMessage->clear();

            return false;
        }
    }

    const bool isFloat = params.exportType == eGeoAttribFromMapExportFloat;
    const GeoAttributeDesc desc { params.exportAttribute, eGeoStorageFloat32, isFloat ? 1 : 3, isFloat ? eGeoTypeInfoNone : eGeoTypeInfoColour, false };
    GeoAttribute* out = GeoAttribOps::writableNumericAttribute(builder, cls, desc, errorMessage);
    if (!out) {
        return false;
    }
    const int outSize = out->tupleSize();
    GeoAttribOps::editSelected(*out, mask, [&](std::size_t offset, double* tuple) {
        const std::array<double, 3>& value = values[offset];
        for (int c = 0; c < std::min(outSize, 3); ++c) {
            tuple[c] = value[(std::size_t)c];
        }
    });
    if (params.visualize && (params.exportAttribute != kColorName || isFloat)) {
        const GeoAttributeDesc colourDesc { kColorName, eGeoStorageFloat32, 3, eGeoTypeInfoColour, false };
        GeoAttribute* colour = GeoAttribOps::writableNumericAttribute(builder, cls, colourDesc, errorMessage);
        if (!colour) {
            return false;
        }
        const int colourSize = colour->tupleSize();
        GeoAttribOps::editSelected(*colour, mask, [&](std::size_t offset, double* tuple) {
            const std::array<double, 3>& value = values[offset];
            for (int c = 0; c < std::min(colourSize, 3); ++c) {
                tuple[c] = value[(std::size_t)c];
            }
        });
    }

    return true;
} // geoAttribFromMap

GeoAttribFromMap::GeoAttribFromMap(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribFromMap::~GeoAttribFromMap()
{
}

const NodeSpec*
GeoAttribFromMap::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribFromMap::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group.declare(this, page, kGeoAttribFromMapParamGroup, nullptr, { { eGeoSelectionClassPoints, eGeoSelectionClassPrimitives }, eGeoSelectionClassPoints },
                   tr("The elements that sample the map, read in the Attribute Class."));
    _group.setClassKnob(kGeoAttribFromMapParamAttributeClass);
    _attributeClass = geoOpsAddChoiceKnob(this, page, tr("Attribute Class"), kGeoAttribFromMapParamAttributeClass,
                                          tr("The kind of element that samples the map and receives the Export Attribute."), classOptions(), 0);

    std::vector<ChoiceOption> sources;
    sources.push_back(ChoiceOption("colorAttribute", tr("Color Attribute").toStdString(),
                                   tr("The geometry's own Cd, read from the element or the elements around it.").toStdString()));
    sources.push_back(ChoiceOption("file", tr("File").toStdString(), tr("The image file Texture Map names.").toStdString()));
    sources.push_back(ChoiceOption("imageInput", tr("Image Input").toStdString(),
                                   tr("The image on the Image input, at its own format.").toStdString()));
    sources.push_back(ChoiceOption("volume", tr("Volume").toStdString(),
                                   tr("A float or vector volume of the geometry, read across the two longest sides of its bounds at the middle of the thinnest.").toStdString()));
    _mapSource = geoOpsAddChoiceKnob(this, page, tr("Map Source"), kGeoAttribFromMapParamMapSource,
                                     tr("Where the map comes from. Connecting the Image input picks Image Input."), sources, (int)eGeoAttribFromMapSourceFile);

    KnobFilePtr textureMap = createKnob<KnobFile>(tr("Texture Map").toStdString());
    textureMap->setName(kGeoAttribFromMapParamTextureMap);
    textureMap->setHintToolTip(tr("The image file to sample. With UDIM Filename Expansion, write the tile number as <UDIM> or %(UDIM)d. "
                                  "An empty name reads Border Color everywhere; a file that cannot be read is an error.")
                                   .toStdString());
    textureMap->setFileExtensions({ "exr", "tif", "tiff", "tx", "png", "jpg", "jpeg", "tga", "bmp", "hdr", "dpx", "avif" });
    textureMap->setAnimationEnabled(false);
    page->addKnob(textureMap);
    _textureMap = textureMap;
    KnobButtonPtr reload = textureMap->createReloadButton(kGeoAttribFromMapParamReload,
                                                          tr("Reads the texture files, every UDIM tile included, again."));
    page->addKnob(reload);
    _reload = reload;

    _udim = geoOpsAddBoolKnob(this, page, tr("UDIM Filename Expansion"), kGeoAttribFromMapParamUdimFilenameExpansion,
                              tr("Reads one file per UDIM tile: tile 1001 covers uv 0 to 1, each unit of u adds 1 (up to 10 across) and each unit "
                                 "of v adds 10. A tile with no file reads Border Color. It has no effect on a name without a tile token."),
                              false);
    _textureChannel = geoOpsAddStringKnob(this, page, tr("Texture Channel"), kGeoAttribFromMapParamTextureChannel,
                                          tr("The layer of the file to read, as in \"diffuse\" for diffuse.R, diffuse.G, diffuse.B and diffuse.A. "
                                             "Empty reads R, G, B and A, else the file's first channels."),
                                          std::string());
    _volumeName = geoOpsAddStringKnob(this, page, tr("Volume Name"), kGeoAttribFromMapParamVolumeName,
                                      tr("For Volume: the name of a volume on the Geometry input, sampled across the two longest sides of its bounds at the middle of the thinnest. "
                                         "Empty samples the first float or vector volume."),
                                      std::string());
    _uvAttribute = geoOpsAddStringKnob(this, page, tr("UV Attribute"), kGeoAttribFromMapParamUVAttribute,
                                       tr("For the UV lookup: the texture coordinates, read from the element, else from its vertices "
                                          "(through Vertex UV Promotion) or, for primitives, from its points."),
                                       "uv");
    _exportAttribute = geoOpsAddStringKnob(this, page, tr("Export Attribute"), kGeoAttribFromMapParamExportAttribute,
                                           tr("The attribute that receives the sampled value. One that does not exist is created; an existing "
                                              "one keeps its size and storage."),
                                           kColorName);
    std::vector<ChoiceOption> exportTypes;
    exportTypes.push_back(ChoiceOption("float", tr("Float").toStdString(), tr("One value, picked by Color Channel.").toStdString()));
    exportTypes.push_back(ChoiceOption("vector", tr("Vector").toStdString(), tr("The red, green and blue of the map.").toStdString()));
    _exportType = geoOpsAddChoiceKnob(this, page, tr("Export Type"), kGeoAttribFromMapParamExportType,
                                      tr("Whether a created Export Attribute holds one value or three."), exportTypes, (int)eGeoAttribFromMapExportVector);

    geoOpsAddSeparator(this, page, "lookupSeparator", tr("Lookup"));
    std::vector<ChoiceOption> lookups;
    lookups.push_back(ChoiceOption("uv", tr("UV").toStdString(),
                                   tr("Each element samples the map at its UV Attribute. Geometry without it falls back to Orthographic.").toStdString()));
    lookups.push_back(ChoiceOption("orthographic", tr("Orthographic").toStdString(),
                                   tr("The map is stretched over the geometry's bounds, seen along the Orthographic Axis.").toStdString()));
    lookups.push_back(ChoiceOption("camera", tr("Camera").toStdString(),
                                   tr("The map is projected through the camera on the Camera input, at the current frame.").toStdString()));
    _lookup = geoOpsAddChoiceKnob(this, page, tr("Lookup"), kGeoAttribFromMapParamLookup,
                                  tr("Where each element reads the map. Connecting the Camera input picks Camera."), lookups, (int)eGeoAttribFromMapLookupUV);
    std::vector<ChoiceOption> axes;
    axes.push_back(ChoiceOption("x", tr("X").toStdString(), tr("The map's u runs along Y and its v along Z.").toStdString()));
    axes.push_back(ChoiceOption("y", tr("Y").toStdString(), tr("The map's u runs along X and its v along Z.").toStdString()));
    axes.push_back(ChoiceOption("z", tr("Z").toStdString(), tr("The map's u runs along X and its v along Y.").toStdString()));
    _orthographicAxis = geoOpsAddChoiceKnob(this, page, tr("Orthographic Axis"), kGeoAttribFromMapParamOrthographicAxis,
                                            tr("For Orthographic: the axis the map is projected along."), axes, (int)eGeoAttribFromMapAxisZ);
    _cameraPrim = geoOpsAddStringKnob(this, page, tr("Camera Prim"), kGeoAttribFromMapParamCameraPrim,
                                      tr("For Camera: the path of the camera in the Camera input's scene. Empty uses the first camera."),
                                      std::string());
    std::vector<ChoiceOption> fits;
    fits.push_back(ChoiceOption("fill", tr("Fill").toStdString(), tr("The aperture fills the map: the side that does not fit is cropped.").toStdString()));
    fits.push_back(ChoiceOption("horizontal", tr("Horizontal").toStdString(),
                                tr("The aperture's width fills the map's; its height is cropped or extended.").toStdString()));
    fits.push_back(ChoiceOption("vertical", tr("Vertical").toStdString(),
                                tr("The aperture's height fills the map's; its width is cropped or extended.").toStdString()));
    _fitMode = geoOpsAddChoiceKnob(this, page, tr("Fit Mode"), kGeoAttribFromMapParamFitMode,
                                   tr("For Camera: how the camera's aperture is conformed to the map when their shapes differ. Without an "
                                      "image, the project format stands for the map."),
                                   fits, 0);
    KnobColorPtr outsideValue = createKnob<KnobColor>(tr("Outside Value").toStdString(), 4);
    outsideValue->setName(kGeoAttribFromMapParamOutsideValue);
    outsideValue->setHintToolTip(tr("For Camera: the colour elements behind the camera or off its frame read, before Color Channel and the remap.").toStdString());
    for (int i = 0; i < 4; ++i) {
        outsideValue->setDefaultValue(0., i);
    }
    page->addKnob(outsideValue);
    _outsideValue = outsideValue;

    const KnobGroupPtr colorGroup = geoOpsAddGroup(this, page, tr("Color Settings"), "colorSettings", true);
    std::vector<ChoiceOption> channels;
    channels.push_back(ChoiceOption("greyscale", tr("Greyscale").toStdString(), tr("Red, green and blue weighted by Color Influence.").toStdString()));
    channels.push_back(ChoiceOption("red", tr("Red").toStdString(), std::string()));
    channels.push_back(ChoiceOption("green", tr("Green").toStdString(), std::string()));
    channels.push_back(ChoiceOption("blue", tr("Blue").toStdString(), std::string()));
    channels.push_back(ChoiceOption("alpha", tr("Alpha").toStdString(), std::string()));
    _colorChannel = geoOpsAddChoiceKnob(this, colorGroup, tr("Color Channel"), kGeoAttribFromMapParamColorChannel,
                                        tr("For Float: what of the colour the value is."), channels, (int)eGeoAttribFromMapChannelGreyscale);
    KnobDoublePtr influence = geoOpsAddDoubleKnob(this, colorGroup, tr("Color Influence"), kGeoAttribFromMapParamColorInfluence,
                                                  tr("For Greyscale: the weights of red, green and blue in the grey value."), 3, 0., 0., 1.);
    influence->setDefaultValue(0.299, 0);
    influence->setDefaultValue(0.587, 1);
    influence->setDefaultValue(0.114, 2);
    _colorInfluence = influence;
    _visualize = geoOpsAddBoolKnob(this, colorGroup, tr("Visualize"), kGeoAttribFromMapParamVisualize,
                                   tr("Also writes the sampled value to Cd, grey for Float, to see it in the viewer."), false);
    _doRemap = geoOpsAddBoolKnob(this, colorGroup, tr("Do Remap"), kGeoAttribFromMapParamDoRemap,
                                 tr("Applies Contrast, Remap Influence and Color Scale. The values are clamped to 0 to 1 first."), false);
    _colorScale = geoOpsAddDoubleKnob(this, colorGroup, tr("Color Scale"), kGeoAttribFromMapParamColorScale,
                                      tr("With Do Remap: multiplies the final value."), 1, 1., 0., 10.);
    _contrast = geoOpsAddDoubleKnob(this, colorGroup, tr("Contrast"), kGeoAttribFromMapParamContrast,
                                    tr("With Do Remap: pushes values away from mid grey (above 1) or towards it (below 1)."), 1, 1., 0., 4.);
    _contrastRolloff = geoOpsAddDoubleKnob(this, colorGroup, tr("Contrast Rolloff"), kGeoAttribFromMapParamContrastRolloff,
                                           tr("With Do Remap: where Contrast reaches. 1 is everywhere; lower values keep it to a narrower band "
                                              "about mid grey, fading out towards black and white."),
                                           1, 1., 0., 1.);
    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Remap Influence").toStdString(), 1);
    ramp->setName(kGeoAttribFromMapParamRemapInfluence);
    ramp->setHintToolTip(tr("With Do Remap, for Float: maps the value after Contrast (left, 0 to 1) to a new one (up).").toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    colorGroup->addKnob(ramp);
    _remapInfluence = ramp;

    const KnobGroupPtr filterGroup = geoOpsAddGroup(this, page, tr("Filter Settings"), "filterSettings", false);
    std::vector<ChoiceOption> filters;
    filters.push_back(ChoiceOption("point", tr("Point").toStdString(), tr("The nearest pixel.").toStdString()));
    filters.push_back(ChoiceOption("box", tr("Box").toStdString(), tr("The pixels under a square, each by the area it covers; one pixel wide is bilinear.").toStdString()));
    filters.push_back(ChoiceOption("bartlett", tr("Bartlett").toStdString(), tr("A triangle.").toStdString()));
    filters.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(), tr("A soft bell.").toStdString()));
    filters.push_back(ChoiceOption("catmullRom", tr("Catmull-Rom").toStdString(), tr("A sharp cubic.").toStdString()));
    filters.push_back(ChoiceOption("mitchell", tr("Mitchell").toStdString(), tr("A cubic between sharp and soft.").toStdString()));
    filters.push_back(ChoiceOption("sinc", tr("Sinc").toStdString(), tr("A sinc cut off at three widths.").toStdString()));
    filters.push_back(ChoiceOption("hanning", tr("Hanning").toStdString(), tr("A sinc under a Hanning window.").toStdString()));
    filters.push_back(ChoiceOption("blackman", tr("Blackman").toStdString(), tr("A sinc under a Blackman window.").toStdString()));
    _filterType = geoOpsAddChoiceKnob(this, filterGroup, tr("Filter Type"), kGeoAttribFromMapParamFilterType,
                                      tr("How the pixels about the lookup are weighted."), filters, (int)eGeoAttribFromMapFilterBox);
    _filterWidth = geoOpsAddDoubleKnob(this, filterGroup, tr("Filter Width"), kGeoAttribFromMapParamFilterWidth,
                                       tr("The width of the filter in UV space, a fraction of the map (of each UDIM tile). It covers at least one pixel."),
                                       1, 0.001, 0., 1.);
    std::vector<ChoiceOption> wraps;
    wraps.push_back(ChoiceOption("repeat", tr("Repeat").toStdString(), tr("The map tiles beyond 0 to 1.").toStdString()));
    wraps.push_back(ChoiceOption("streak", tr("Streak").toStdString(), tr("The map's edge pixels extend beyond 0 to 1.").toStdString()));
    wraps.push_back(ChoiceOption("decal", tr("Decal").toStdString(), tr("Beyond 0 to 1 reads Border Color.").toStdString()));
    _wrap = geoOpsAddChoiceKnob(this, filterGroup, tr("Wrap"), kGeoAttribFromMapParamWrap,
                                tr("What lookups outside the map read."), wraps, (int)eGeoAttribFromMapWrapStreak);
    KnobColorPtr borderColor = createKnob<KnobColor>(tr("Border Color").toStdString(), 4);
    borderColor->setName(kGeoAttribFromMapParamBorderColor);
    borderColor->setHintToolTip(tr("The colour read outside the map with Decal, for a missing UDIM tile, and everywhere when Texture Map is empty.").toStdString());
    for (int i = 0; i < 4; ++i) {
        borderColor->setDefaultValue(0., i);
    }
    filterGroup->addKnob(borderColor);
    _borderColor = borderColor;
    std::vector<ChoiceOption> promotions;
    promotions.push_back(ChoiceOption("average", tr("Average").toStdString(), tr("The mean of the point's vertex uvs.").toStdString()));
    promotions.push_back(ChoiceOption("firstMatch", tr("First Match").toStdString(),
                                      tr("The uv of the point's first vertex, which keeps a point on a seam on one side of it.").toStdString()));
    _vertexUVPromotion = geoOpsAddChoiceKnob(this, filterGroup, tr("Vertex UV Promotion"), kGeoAttribFromMapParamVertexUVPromotion,
                                             tr("For points whose uvs are on their vertices: which uv a point reads."), promotions,
                                             (int)eGeoAttribFromMapPromotionAverage);

    const KnobGroupPtr imageGroup = geoOpsAddGroup(this, page, tr("Image Settings"), "imageSettings", false);
    _invertU = geoOpsAddBoolKnob(this, imageGroup, tr("Invert U"), kGeoAttribFromMapParamInvertU, tr("Flips the map left to right."), false);
    _invertV = geoOpsAddBoolKnob(this, imageGroup, tr("Invert V"), kGeoAttribFromMapParamInvertV, tr("Flips the map top to bottom."), false);
    _uvScale = geoOpsAddDoubleKnob(this, imageGroup, tr("UV Scale"), kGeoAttribFromMapParamUVScale,
                                   tr("Multiplies the lookup about the map's centre: 2 fits the map twice across."), 2, 1., 0., 4.);
    _uvRotate = geoOpsAddDoubleKnob(this, imageGroup, tr("UV Rotate"), kGeoAttribFromMapParamUVRotate,
                                    tr("Turns the lookup about the map's centre, in degrees counter-clockwise."), 1, 0., -180., 180.);
    _uvTranslate = geoOpsAddDoubleKnob(this, imageGroup, tr("UV Translate"), kGeoAttribFromMapParamUVTranslate,
                                       tr("Moves the lookup, in map widths and heights, after UV Scale and UV Rotate."), 2, 0., -1., 1.);

    updateEnabled();
} // GeoAttribFromMap::initializeKnobs

void
GeoAttribFromMap::updateEnabled()
{
    const KnobChoicePtr source = _mapSource.lock();
    const KnobChoicePtr lookup = _lookup.lock();
    const KnobChoicePtr exportType = _exportType.lock();
    const KnobChoicePtr channel = _colorChannel.lock();
    const KnobBoolPtr doRemap = _doRemap.lock();
    if (!source || !lookup || !exportType || !channel || !doRemap) {
        return;
    }
    const int s = source->getValue();
    const bool file = s == (int)eGeoAttribFromMapSourceFile;
    const bool sampled = s != (int)eGeoAttribFromMapSourceColorAttribute;
    const bool image = file || (s == (int)eGeoAttribFromMapSourceImageInput);
    const int l = lookup->getValue();
    const bool isFloat = exportType->getValue() == (int)eGeoAttribFromMapExportFloat;
    const bool remapOn = doRemap->getValue();
    auto enable = [](const KnobIPtr& knob, bool on) {
        if (knob) {
            knob->setAllDimensionsEnabled(on);
        }
    };
    enable(_textureMap.lock(), file);
    enable(_reload.lock(), file);
    enable(_udim.lock(), file);
    enable(_textureChannel.lock(), file);
    enable(_volumeName.lock(), s == (int)eGeoAttribFromMapSourceVolume);
    enable(_lookup.lock(), sampled);
    enable(_uvAttribute.lock(), sampled && (l == (int)eGeoAttribFromMapLookupUV));
    enable(_orthographicAxis.lock(), sampled && (l != (int)eGeoAttribFromMapLookupCamera));
    const bool camera = sampled && (l == (int)eGeoAttribFromMapLookupCamera);
    enable(_cameraPrim.lock(), camera);
    enable(_fitMode.lock(), camera);
    enable(_outsideValue.lock(), camera);
    enable(_colorChannel.lock(), isFloat);
    enable(_colorInfluence.lock(), isFloat && (channel->getValue() == (int)eGeoAttribFromMapChannelGreyscale));
    enable(_colorScale.lock(), remapOn);
    enable(_contrast.lock(), remapOn);
    enable(_contrastRolloff.lock(), remapOn);
    enable(_remapInfluence.lock(), remapOn && isFloat);
    enable(_filterType.lock(), image);
    enable(_filterWidth.lock(), image);
    enable(_wrap.lock(), image);
    enable(_borderColor.lock(), image);
    enable(_invertU.lock(), sampled);
    enable(_invertV.lock(), sampled);
    enable(_uvScale.lock(), sampled);
    enable(_uvRotate.lock(), sampled);
    enable(_uvTranslate.lock(), sampled);
} // GeoAttribFromMap::updateEnabled

void
GeoAttribFromMap::onKnobsLoaded()
{
    updateEnabled();
}

void
GeoAttribFromMap::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    switchChoiceOnInputConnected(*this, inputNo, kGeoAttribFromMapInputImage, _mapSource.lock(), (int)eGeoAttribFromMapSourceImageInput);
    switchChoiceOnInputConnected(*this, inputNo, kGeoAttribFromMapInputCamera, _lookup.lock(), (int)eGeoAttribFromMapLookupCamera);
}

bool
GeoAttribFromMap::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr reload = _reload.lock();
    if (reload && (k == reload.get())) {
        std::vector<std::string> paths;
        {
            std::lock_guard<std::mutex> lock(_filesMutex);
            for (const auto& entry : _files) {
                paths.push_back(entry.first.substr(0, entry.first.find('\n')));
            }
            _files.clear();
        }
        for (const std::string& path : paths) {
            FileStampRegistry::instance().invalidate(path);
        }
        if (const KnobFilePtr file = _textureMap.lock()) {
            file->reloadFile();
        }
        if (const NodePtr node = getNode()) {
            node->markHashDirty();
        }

        return true;
    }
    const KnobIPtr watched[] = { _mapSource.lock(), _lookup.lock(), _exportType.lock(), _colorChannel.lock(), _doRemap.lock() };
    for (const KnobIPtr& knob : watched) {
        if (knob && (k == knob.get())) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoAttribFromMap::getPreferredMetadataAt(double /*time*/,
                                         ViewIdx /*view*/,
                                         NodeMetadata& metadata)
{
    // The image and the camera may change from frame to frame, and nothing else tells the
    // geometry so.
    const KnobChoicePtr source = _mapSource.lock();
    const KnobChoicePtr lookup = _lookup.lock();
    const bool image = source && (source->getValue() == (int)eGeoAttribFromMapSourceImageInput) && getInput(kGeoAttribFromMapInputImage);
    const bool camera = lookup && (lookup->getValue() == (int)eGeoAttribFromMapLookupCamera) && getInput(kGeoAttribFromMapInputCamera);
    bool sequence = false;
    if (source && source->getValue() == (int)eGeoAttribFromMapSourceFile) {
        if (const KnobFilePtr file = _textureMap.lock()) {
            sequence = GeoFile::isFrameSequencePattern(file->getValue());
        }
    }
    if (image || camera || sequence) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

GeoAttribFromMapParams
GeoAttribFromMap::readParams(double time,
                             ViewIdx view) const
{
    using GeoAttribOps::valueAt;
    GeoAttribFromMapParams p;
    p.group = _group.pattern(time, view);
    p.attributeClass = (valueAt<KnobChoice, int>(_attributeClass, 0, time, view) == 1) ? eGeoAttribClassPrimitive : eGeoAttribClassPoint;
    p.mapSource = (GeoAttribFromMapSourceEnum)std::clamp(valueAt<KnobChoice, int>(_mapSource, (int)p.mapSource, time, view),
                                                         (int)eGeoAttribFromMapSourceColorAttribute, (int)eGeoAttribFromMapSourceVolume);
    p.udim = valueAt<KnobBool, bool>(_udim, p.udim, time, view);
    p.volumeName = valueAt<KnobString, std::string>(_volumeName, p.volumeName, time, view);
    p.uvAttribute = valueAt<KnobString, std::string>(_uvAttribute, p.uvAttribute, time, view);
    p.exportAttribute = valueAt<KnobString, std::string>(_exportAttribute, p.exportAttribute, time, view);
    p.exportType = (GeoAttribFromMapExportTypeEnum)std::clamp(valueAt<KnobChoice, int>(_exportType, (int)p.exportType, time, view),
                                                              (int)eGeoAttribFromMapExportFloat, (int)eGeoAttribFromMapExportVector);
    p.lookup = (GeoAttribFromMapLookupEnum)std::clamp(valueAt<KnobChoice, int>(_lookup, (int)p.lookup, time, view),
                                                      (int)eGeoAttribFromMapLookupUV, (int)eGeoAttribFromMapLookupCamera);
    p.orthographicAxis = (GeoAttribFromMapAxisEnum)std::clamp(valueAt<KnobChoice, int>(_orthographicAxis, (int)p.orthographicAxis, time, view),
                                                              (int)eGeoAttribFromMapAxisX, (int)eGeoAttribFromMapAxisZ);
    p.colorChannel = (GeoAttribFromMapColorChannelEnum)std::clamp(valueAt<KnobChoice, int>(_colorChannel, (int)p.colorChannel, time, view),
                                                                  (int)eGeoAttribFromMapChannelGreyscale, (int)eGeoAttribFromMapChannelAlpha);
    for (int d = 0; d < 3; ++d) {
        p.colorInfluence[(std::size_t)d] = valueAt<KnobDouble, double>(_colorInfluence, p.colorInfluence[(std::size_t)d], time, view, d);
    }
    for (int d = 0; d < 4; ++d) {
        p.outsideValue[(std::size_t)d] = valueAt<KnobColor, double>(_outsideValue, 0., time, view, d);
        p.borderColor[(std::size_t)d] = valueAt<KnobColor, double>(_borderColor, 0., time, view, d);
    }
    p.visualize = valueAt<KnobBool, bool>(_visualize, p.visualize, time, view);
    p.doRemap = valueAt<KnobBool, bool>(_doRemap, p.doRemap, time, view);
    p.colorScale = valueAt<KnobDouble, double>(_colorScale, p.colorScale, time, view);
    p.contrast = valueAt<KnobDouble, double>(_contrast, p.contrast, time, view);
    p.contrastRolloff = valueAt<KnobDouble, double>(_contrastRolloff, p.contrastRolloff, time, view);
    if (const KnobParametricPtr ramp = _remapInfluence.lock()) {
        const std::shared_ptr<const CurveSnapshot> curve = std::make_shared<const CurveSnapshot>(ramp->getParametricCurve(0));
        p.remapInfluence = [curve](double t) { return curve->valueAt(t); };
    }
    p.filterType = (GeoAttribFromMapFilterEnum)std::clamp(valueAt<KnobChoice, int>(_filterType, (int)p.filterType, time, view),
                                                          (int)eGeoAttribFromMapFilterPoint, (int)eGeoAttribFromMapFilterBlackman);
    p.filterWidth = valueAt<KnobDouble, double>(_filterWidth, p.filterWidth, time, view);
    p.wrap = (GeoAttribFromMapWrapEnum)std::clamp(valueAt<KnobChoice, int>(_wrap, (int)p.wrap, time, view),
                                                  (int)eGeoAttribFromMapWrapRepeat, (int)eGeoAttribFromMapWrapDecal);
    p.vertexUVPromotion = (GeoAttribFromMapPromotionEnum)std::clamp(valueAt<KnobChoice, int>(_vertexUVPromotion, (int)p.vertexUVPromotion, time, view),
                                                                    (int)eGeoAttribFromMapPromotionAverage, (int)eGeoAttribFromMapPromotionFirstMatch);
    p.invertU = valueAt<KnobBool, bool>(_invertU, p.invertU, time, view);
    p.invertV = valueAt<KnobBool, bool>(_invertV, p.invertV, time, view);
    for (int d = 0; d < 2; ++d) {
        p.uvScale[(std::size_t)d] = valueAt<KnobDouble, double>(_uvScale, 1., time, view, d);
        p.uvTranslate[(std::size_t)d] = valueAt<KnobDouble, double>(_uvTranslate, 0., time, view, d);
    }
    p.uvRotate = valueAt<KnobDouble, double>(_uvRotate, p.uvRotate, time, view);

    return p;
} // GeoAttribFromMap::readParams

bool
GeoAttribFromMap::fetchImage(double time,
                             ViewIdx view,
                             const GeoAttribFromMapParams& params,
                             GeoAttribFromMapTexture* texture,
                             std::string* errorMessage) const
{
    const EffectInstancePtr input = getInput(kGeoAttribFromMapInputImage);
    const NodePtr node = resolveDisabledNode(input ? input->getNode() : NodePtr(), time);
    if (!node) {
        *errorMessage = tr("Image Input needs an image on the Image input.").toStdString();

        return false;
    }
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr abortInfo = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    const std::string abortMessage = "GeoAttribFromMap: aborted.";
    if (abortInfo && abortInfo->isAborted()) {
        *errorMessage = abortMessage;

        return false;
    }
    std::vector<int> layerChannels;
    std::array<int, 4> channelOf = { -1, -1, -1, -1 };
    if (params.exportType == eGeoAttribFromMapExportFloat) {
        switch (params.colorChannel) {
        case eGeoAttribFromMapChannelRed:
            layerChannels = { 0 };
            channelOf[0] = 0;
            break;
        case eGeoAttribFromMapChannelGreen:
            layerChannels = { 1 };
            channelOf[1] = 0;
            break;
        case eGeoAttribFromMapChannelBlue:
            layerChannels = { 2 };
            channelOf[2] = 0;
            break;
        case eGeoAttribFromMapChannelAlpha:
            layerChannels = { 3 };
            channelOf[3] = 0;
            break;
        case eGeoAttribFromMapChannelGreyscale:
            layerChannels = { 0, 1, 2 };
            channelOf = { 0, 1, 2, -1 };
            break;
        }
    } else {
        layerChannels = { 0, 1, 2 };
        channelOf = { 0, 1, 2, -1 };
    }
    GeoImageReducer reducer;
    reducer.channels = (int)layerChannels.size();
    reducer.reduce = [layerChannels](const float* rgba,
                                     std::size_t count,
                                     float* out) {
        const std::size_t n = layerChannels.size();
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t k = 0; k < n; ++k) {
                out[i * n + k] = rgba[4 * i + (std::size_t)layerChannels[k]];
            }
        }
    };
    const std::string infiniteMessage = tr("The image on the Image input has an infinite region of definition; crop it to sample it.").toStdString();
    bool infinite = false;
    // A render resets the render state of the thread it runs on, and this one is in the middle
    // of the geometry render.
    const bool fetched = geoRunOnOwnThread([&](std::string* failure) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (effect && effect->isRegionOfDefinitionInfinite(time, view)) {
            infinite = true;
            *failure = infiniteMessage;

            return false;
        }

        return geoRenderImage(node, time, view, ImageLayerDesc::getRGBAComponents(), "sample", &texture->image, failure, abortInfo, &reducer);
    },
                                           errorMessage);
    if (!fetched && !infinite && abortInfo && abortInfo->isAborted()) {
        *errorMessage = abortMessage;
    }
    texture->channelOf = channelOf;

    return fetched;
} // GeoAttribFromMap::fetchImage

std::shared_ptr<const GeoAttribFromMapTexture>
GeoAttribFromMap::loadFile(const std::string& path,
                           const std::string& layer,
                           std::string* errorMessage) const
{
    FileStampRegistry& stamps = FileStampRegistry::instance();
    const long long stamp = (long long)stamps.stamp(path);
    const std::string key = path + '\n' + layer;
    {
        std::lock_guard<std::mutex> lock(_filesMutex);
        const auto found = _files.find(key);
        if ((found != _files.end()) && (found->second.stamp == stamp)) {
            return found->second.texture;
        }
    }
    if (!stamps.matchesDisk(path)) {
        *errorMessage = FileStampRegistry::changedOnDiskMessage(path);

        return nullptr;
    }
    auto texture = std::make_shared<GeoAttribFromMapTexture>();
    if (!geoAttribFromMapReadFile(path, layer, texture.get(), errorMessage)) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(_filesMutex);
    _files[key] = CachedFile { stamp, texture };

    return texture;
}

StatusEnum
GeoAttribFromMap::renderGeometry(const GeoRenderActionArgs& args,
                                 GeoDetailConstPtr* outputDetail,
                                 std::string* errorMessage)
{
    GeoAttribFromMapParams params = readParams(args.time, args.view);
    params.aborted = [this]() { return aborted(); };
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return eStatusFailed;
    };

    GeoAttribFromMapTexture image;
    std::string path;
    std::string layer;
    std::string loadError;
    std::set<std::string> usedKeys;
    std::map<int, std::shared_ptr<const GeoAttribFromMapTexture>> tiles;
    GeoAttribFromMapTextureSource textures;
    double aspect = 0.;
    if (params.mapSource == eGeoAttribFromMapSourceImageInput) {
        std::string error;
        if (!fetchImage(args.time, args.view, params, &image, &error)) {
            return fail(error);
        }
        params.udim = false;
        aspect = image.aspect();
        textures = [&image](int /*tile*/) { return &image; };
    } else if (params.mapSource == eGeoAttribFromMapSourceFile) {
        if (const KnobFilePtr file = _textureMap.lock()) {
            path = file->getFileName((int)std::floor(args.time + 0.5), args.view);
        }
        if (const KnobStringPtr channel = _textureChannel.lock()) {
            layer = channel->getValue();
        }
        params.udim = params.udim && geoAttribFromMapHasUdimToken(path);
        auto tileTexture = [&](int tile) -> const GeoAttribFromMapTexture* {
            const auto known = tiles.find(tile);
            if (known != tiles.end()) {
                return known->second.get();
            }
            const std::string tilePath = params.udim ? geoAttribFromMapExpandUdim(path, tile) : path;
            std::shared_ptr<const GeoAttribFromMapTexture> texture;
            if (params.udim && !FileStampRegistry::statNow(tilePath).exists) {
                tiles[tile] = texture;

                return nullptr;
            }
            std::string error;
            texture = loadFile(tilePath, layer, &error);
            if (!texture && loadError.empty()) {
                loadError = error;
            }
            usedKeys.insert(tilePath + '\n' + layer);
            tiles[tile] = texture;

            return texture.get();
        };
        if (!path.empty()) {
            if (const GeoAttribFromMapTexture* first = tileTexture(params.udim ? 1001 : 0)) {
                aspect = first->aspect();
            }
            if (!loadError.empty()) {
                return fail(loadError);
            }
            textures = tileTexture;
        }
    }

    if ((params.lookup == eGeoAttribFromMapLookupCamera) && (params.mapSource != eGeoAttribFromMapSourceColorAttribute)) {
        const EffectInstancePtr cameraInput = getInput(kGeoAttribFromMapInputCamera);
        if (!cameraInput) {
            return fail(tr("The Camera lookup needs a scene with a camera on the Camera input.").toStdString());
        }
        std::string error;
        ScenePayload scene;
        if (cameraInput->evaluateScene(EvaluateSceneArgs(args.time, args.view), &scene, &error) != eRenderRoIRetCodeOk) {
            return fail(error);
        }
        if (!(aspect > 0.)) {
            Format format;
            getApp()->getProject()->getProjectDefaultFormat(&format);
            aspect = (format.height() > 0) ? format.width() * format.getPixelAspectRatio() / format.height() : 1.;
        }
        const KnobStringPtr cameraPrim = _cameraPrim.lock();
        const KnobChoicePtr fitMode = _fitMode.lock();
        std::string usedPath;
        if (!GeoCameraProjection::worldToFrame(scene, cameraPrim ? cameraPrim->getValue() : std::string(), args.time,
                                               getApp()->getProjectFrameRate(), aspect,
                                               fitMode ? fitMode->getValue() : 0, &params.cameraWorldToFrame, &usedPath, &error,
                                               SceneEvaluationContext::current().loadSet, [this]() { return aborted(); })) {
            return fail(aborted() ? std::string() : error);
        }
    }

    std::string warning;
    const StatusEnum status = renderGeometryFromInput(args, kGeoAttribFromMapInputGeometry, [&](GeoDetailBuilder& detail, std::string* error) {
        std::string message;
        bool ok = false;
        try {
            ok = geoAttribFromMap(detail, params, textures, &warning, &message);
        } catch (const std::exception& e) {
            message = std::string("GeoAttribFromMap: ") + e.what();
        }
        if (!ok || !loadError.empty()) {
            if (error) {
                *error = loadError.empty() ? message : loadError;
            }

            return eStatusFailed;
        }

        return eStatusOK; }, outputDetail, errorMessage);

    if (params.mapSource == eGeoAttribFromMapSourceFile) {
        std::lock_guard<std::mutex> lock(_filesMutex);
        for (auto it = _files.begin(); it != _files.end();) {
            it = usedKeys.count(it->first) ? std::next(it) : _files.erase(it);
        }
    }
    if (status == eStatusOK) {
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }
    }

    return status;
} // GeoAttribFromMap::renderGeometry

NATRON_NAMESPACE_EXIT
