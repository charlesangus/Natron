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

#ifndef Engine_Geo_GeoOpUtils_h
#define Engine_Geo_GeoOpUtils_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One flag per storage offset of an element class, 1 for a selected element. Dead
 * offsets are never selected.
 **/
typedef std::vector<char> GeoElementMask;

/** @brief Sorts @p v and drops repeated values. */
template <typename T>
void
geoSortUnique(std::vector<T>& v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

/** @brief The live offsets of a map, in element-number order. */
std::vector<std::size_t> geoLiveOffsets(const GeoIndexMap& map);

/** @brief P of every point offset, dead offsets included, at double precision. */
std::vector<std::array<double, 3>> geoPointPositions(const GeoDetail& detail);

/** @brief The offsets selected in @p mask, ascending. */
std::vector<GeoOffset> geoMaskedOffsets(const GeoElementMask& mask);

/**
 * @brief The whitespace-separated terms of a group pattern, an "@attr op value" comparison
 * counting as one term even with spaces around its operator or inside a quoted value.
 **/
std::vector<std::string_view> geoSplitPattern(std::string_view pattern);

/** @brief Glob match with '*' (any run) and '?' (any one character). */
bool geoGlobMatch(std::string_view pattern, std::string_view s);

/**
 * @brief Whether @p name matches a space-separated list of globs, read left to right: a glob
 * adds the names it matches and a glob prefixed with '^' removes them again.
 **/
bool geoNameMatchesPattern(std::string_view patternList, std::string_view name);

enum GeoCompareOpEnum {
    eGeoCompareEqual = 0,
    eGeoCompareNotEqual,
    eGeoCompareLess,
    eGeoCompareLessEqual,
    eGeoCompareGreater,
    eGeoCompareGreaterEqual,
};

/**
 * @brief "attribute op value": an attribute component compared with a value. A numeric
 * attribute compares as a number; a string attribute compares equal or not equal against a
 * glob, and orders lexicographically for the other operators.
 **/
struct GeoAttribCompare {
    std::string attribute;
    int component = 0;
    GeoCompareOpEnum op = eGeoCompareEqual;
    std::string value;
};

/**
 * @brief Splits an attribute reference into its name and component: "P.y" and "P[1]" are
 * component 1 of P; ".x/.y/.z/.w", ".r/.g/.b/.a" and ".u/.v" are accepted. False for an empty
 * name or a malformed suffix.
 **/
bool geoParseAttribComponent(std::string_view text, std::string* name, int* component);

/**
 * @brief Parses "@name op value", with or without the '@'; op is one of = == != < <= > >=. A
 * value in double or single quotes is taken without them.
 **/
bool geoParseAttribCompare(std::string_view text, GeoAttribCompare* compare, std::string* error);

/** @brief False when the component is out of the attribute's tuple or the attribute is an array. */
bool geoEvalAttribCompare(const GeoAttribute& attribute, std::size_t offset, const GeoAttribCompare& compare);

/**
 * @brief The group an attribute name of the form group_<name> stands for when no attribute of that name exists:
 * <name>, or empty for any other name. Kernels and "@attr op value" terms read such a name as membership, 0 or 1.
 **/
std::string_view geoGroupAttributeName(std::string_view attributeName);

/** @brief Every distinct edge of the live polygons and polylines. */
std::set<GeoEdge> geoAllEdges(const GeoDetail& detail);

/**
 * @brief The edges of the live polygons and polylines that @p pattern selects. Edges are named
 * by point paths ("p3-4-5"), edge group names and globs and "@attr" comparisons that both
 * endpoints meet, with "*", "!" and "^" as in geoSelectElements(). A blank pattern selects every
 * edge. Returns false with @p error set for a malformed term.
 **/
bool geoSelectEdges(const GeoDetail& detail,
                    const std::string& pattern,
                    std::set<GeoEdge>* edges,
                    std::string* error);

/**
 * @brief Selects elements of a point, vertex or primitive class with a group pattern. Tokens
 * are separated by spaces (see geoSplitPattern()) and applied left to right:
 *   - "N", "A-B", "A-B:step" and "A-B:every,of": element numbers ("0-10:2" every second one,
 *     "0-9:2,3" two of every three);
 *   - a group name of the class, or a glob over the class's group names;
 *   - "*": every element;
 *   - "@attr op value": an attribute comparison over the class's attributes (for vertices, a
 *     point attribute when the vertices have none of that name); "@group_<name> op value" with no
 *     such attribute compares membership of the group <name>, 0 or 1, found the same way;
 *   - "!token": every element the token does not select;
 *   - "^token": removes what the token selects from the selection so far.
 * An empty or blank pattern selects every element. Unknown group names select nothing.
 * Returns false with @p error set for a malformed token.
 **/
bool geoSelectElements(const GeoDetail& detail,
                       GeoAttribClassEnum cls,
                       std::string_view pattern,
                       GeoElementMask* mask,
                       std::string* error);

/** @brief A named group over a dense element domain; elements are row numbers. */
struct GeoNamedElementGroup {
    std::string name;
    std::span<const std::int32_t> elements;
};

/**
 * @brief geoSelectElements() over @p count dense elements numbered 0..count-1 whose groups are
 * @p namedGroups. Attribute terms ("@attr op value") are an error with @p error set unless
 * @p allowAttributes, and with it select nothing, since the domain carries no attributes.
 **/
bool geoSelectElementsInDomain(std::size_t count,
                               std::span<const GeoNamedElementGroup> namedGroups,
                               std::string_view pattern,
                               GeoElementMask* mask,
                               std::string* error,
                               bool allowAttributes = false);

/**
 * @brief The compact pattern that geoSelectElements() reads back as @p mask: ascending
 * element numbers (not storage offsets, so tombstones are skipped), runs written "A-B", regular
 * strides "A-B:step", and "*" when every live element is selected. A term is only coalesced
 * from three elements up. An empty selection is "" when @p emptyMeansEverything (the caller
 * reads a blank pattern as every element) and "^*" otherwise, which removes everything from a
 * selection that is already empty. With @p collapseFull false a selection of every element is
 * written as explicit numbers ("0-3") instead of "*", so it stays fixed when elements are added later.
 **/
std::string geoEncodePattern(const GeoDetail& detail,
                             GeoAttribClassEnum cls,
                             const GeoElementMask& mask,
                             bool emptyMeansEverything = false,
                             bool collapseFull = true);

/**
 * @brief The pattern that geoSelectEdges() reads back as @p edges: point paths such as
 * "p3-4-5" over point element numbers, edges that share endpoints chained into one path and a
 * closed loop written as one path that returns to its start. Edges with a dead endpoint are
 * dropped. The empty set follows the same "" / "^*" rule as geoEncodePattern().
 **/
std::string geoEncodeEdgePattern(const GeoDetail& detail,
                                 std::span<const GeoEdge> edges,
                                 bool emptyMeansEverything = false);

/**
 * @brief @p pattern, read as geoSelectEdges() reads it except that a blank pattern selects no
 * edge, with the edges of @p add put in and those of @p remove taken out; an edge in both is
 * taken out, and one that is not an edge of a live polygon or polyline is ignored. A pattern
 * already in the form geoEncodeEdgePattern() writes is written again from the new set, and so
 * is an empty result; any other keeps its own terms, which may follow later changes upstream,
 * with point paths for the edges put in and "^" paths for those taken out appended. Returns
 * false with @p error set when @p pattern does not parse.
 **/
bool geoEditEdgePattern(const GeoDetail& detail,
                        const std::string& pattern,
                        std::span<const GeoEdge> add,
                        std::span<const GeoEdge> remove,
                        std::string* out,
                        std::string* error);

inline constexpr std::int32_t kGeoDefaultCurveLod = 10;

enum GeoCurveSamplingEnum {
    eGeoCurveSamplingSegmentsPerSpan = 0,
    eGeoCurveSamplingSegmentLength,
};

/** @brief How a Bezier curve is cut into polyline segments. */
struct GeoCurveSampling {
    GeoCurveSamplingEnum mode = eGeoCurveSamplingSegmentsPerSpan;
    // Segments in every span of a curve (mode eGeoCurveSamplingSegmentsPerSpan); at least 1.
    std::int32_t segmentsPerSpan = kGeoDefaultCurveLod;
    // Target segment length, in the length unit of P (mode eGeoCurveSamplingSegmentLength); a span gets
    // as many equal steps in its parameter as fit its length, at least one.
    double segmentLength = 0.1;
};

/**
 * @brief Replaces the Bezier curve primitives selected in @p selected (every one when null,
 * indexed by primitive offset) with polylines of new points on the curves. Points and vertices
 * take the attribute values interpolated linearly between the control points that bound the
 * span (integer, string and array attributes take the nearer control point's); primitives keep
 * their attributes. A closed curve becomes a polyline whose last vertex reuses its first
 * point. Control points no other primitive uses are deleted. Throws std::invalid_argument for
 * a sampling that is not positive. Returns how many curves were converted.
 **/
std::size_t geoBezierToPolylines(GeoDetailBuilder& builder,
                                 const GeoElementMask* selected,
                                 const GeoCurveSampling& sampling);

/**
 * @brief Replaces the selected polylines of two or more vertices (every polyline when
 * @p selected is null) with open cubic Bezier curves through their points, with Catmull-Rom
 * tangents. The curve keeps the original points as its anchors and adds two handle points per
 * segment, whose attributes are interpolated a third and two thirds of the way along it.
 * Primitives keep their attributes. Returns how many polylines were converted.
 **/
std::size_t geoPolylinesToBezier(GeoDetailBuilder& builder,
                                 const GeoElementMask* selected);

/**
 * @brief For operators that read curves as polylines: when @p detail holds Bezier curves,
 * replaces it with a copy where they are polylines at kGeoDefaultCurveLod segments per span and
 * returns true, setting @p infoMessage (when not null) to say so. Otherwise leaves @p detail
 * alone and returns false.
 **/
bool geoEnsurePolylines(GeoDetailConstPtr* detail,
                        std::string* infoMessage);

/** @brief The same conversion applied in place to @p builder. */
bool geoEnsurePolylines(GeoDetailBuilder& builder,
                        std::string* infoMessage);

/** @brief Calls f(edge) for each edge of @p prim when it is a polygon or polyline. */
template <typename F>
void
geoForEachPrimitiveEdge(const GeoDetail& detail, GeoOffset prim, F&& f)
{
    const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
    if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
        return;
    }
    const GeoVertexRange range = detail.primitiveVertices(prim);
    if (range.count < 2) {
        return;
    }
    const GeoOffset segments = (type == eGeoPrimitivePolygon && range.count > 2) ? range.count : range.count - 1;
    for (GeoOffset i = 0; i < segments; ++i) {
        const GeoOffset a = detail.vertexPoint(range.start + i);
        const GeoOffset b = detail.vertexPoint(range.start + (i + 1) % range.count);
        if (a != b) {
            f(GeoEdge(a, b));
        }
    }
}

/** @brief Calls f(edge, primitive) for each edge of each live polygon and polyline, edges repeating where primitives share them. */
template <typename F>
void
geoForEachEdge(const GeoDetail& detail, F&& f)
{
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        geoForEachPrimitiveEdge(detail, prim, [&](const GeoEdge& edge) {
            f(edge, prim);
        });
    });
}

/** @brief Whether name holds only ASCII letters, digits and underscores and does not start with a digit. */
bool geoIsValidAttribName(std::string_view name);

/**
 * @brief Any text as a valid attribute or group name (letters, digits and underscores, not
 * starting with a digit). A name that already obeys that is returned unchanged, except one
 * starting with "xn__", which gets another "xn__" in front. Anything else becomes "xn__"
 * followed by its characters' Punycode form with "_" as the delimiter, so "foo:bar" is
 * "xn__foobar_rla". A name whose valid characters themselves start with "xn__" and that also
 * holds an invalid character does not survive geoDecodeAttribName().
 **/
std::string geoEncodeAttribName(std::string_view name);

/** @brief The text geoEncodeAttribName() was given; a name that is not encoded is returned unchanged. */
std::string geoDecodeAttribName(std::string_view name);

/**
 * @brief Carries every edge group of @p source through an operator that replaced part of the
 * topology in @p builder; call it once the replaced primitives and points are deleted. A member
 * with both points in @p replacedPoints (indexed by source point offset) that is no longer an edge
 * of a live polygon or polyline is dropped. Then for each (source edge, output edge) pair of
 * @p lineage whose source edge is a member, the output edge joins the group if it is a live edge.
 **/
void geoRemapEdgeGroups(GeoDetailBuilder& builder,
                        const GeoDetail& source,
                        const std::vector<char>& replacedPoints,
                        std::span<const std::pair<GeoEdge, GeoEdge>> lineage);

/**
 * @brief The description two attributes of one name share after a merge: integer and float
 * storage promote to float, 32 to 64 bits, and the larger tuple wins. The type info is the
 * first's unless it has none. nullopt when they cannot share one (string against numeric,
 * array against non-array).
 **/
std::optional<GeoAttributeDesc> geoPromotedDesc(const GeoAttributeDesc& a, const GeoAttributeDesc& b);

/**
 * @brief Writes src's elements srcOffsets[i] into dst's elements dstOffsets[i], converting
 * storage and padding with zeros or truncating tuples where the descriptions differ. Pages of
 * dst whose content does not change stay shared. Nothing is written when one is a string
 * attribute and the other is not, or one is an array and the other is not.
 **/
void geoCopyAttributeElements(const GeoAttribute& src,
                              std::span<const std::size_t> srcOffsets,
                              GeoAttribute& dst,
                              std::span<const std::size_t> dstOffsets);

/**
 * @brief For each of @p vertices, the element of class @p cls whose value it takes when a
 * @p cls attribute is spread onto vertices: the vertex itself, its point, its primitive, or 0
 * for the detail. Copying these elements to the vertices loses nothing.
 **/
std::vector<std::size_t> geoVertexSourceOffsets(const GeoDetail& detail,
                                                GeoAttribClassEnum cls,
                                                std::span<const std::size_t> vertices);

/**
 * @brief Adds a class @p to copy of the class @p from attribute @p name, losing nothing: a vertex
 * takes the value of its point, its primitive or the detail (geoVertexSourceOffsets()), a point
 * or primitive the detail's. The copy has the source's description and default, and the source
 * stays. Adds nothing and returns false when there is no source, @p to already holds the name,
 * or @p to is not finer than @p from in that sense.
 **/
bool geoSpreadAttribute(GeoDetailBuilder& builder,
                        GeoAttribClassEnum from,
                        GeoAttribClassEnum to,
                        std::string_view name);

/**
 * @brief The attribute with exactly @p desc, created when absent. An existing one of another
 * description is replaced and its values carried over through geoCopyAttributeElements().
 **/
GeoAttribute& geoConformAttribute(GeoDetailBuilder& builder, GeoAttribClassEnum cls, const GeoAttributeDesc& desc);

/** @brief What an attribute of @p desc holds, for messages: "text", "a dict array", "numeric" and so on. */
const char* geoKindOf(const GeoAttributeDesc& desc);

/** @brief Two elements of one class of a detail and the weight of the second; a == b for a single element. */
struct GeoElementMix {
    GeoOffset a = 0;
    GeoOffset b = 0;
    double t = 0.;
};

typedef std::vector<std::pair<const GeoAttribute*, GeoAttribute*>> GeoAttributePairs;

/**
 * @brief Copies the attributes and group membership of class @p cls of @p source element
 * pair.second to the builder's element pair.first, for every pair.
 **/
void geoCopyElements(GeoDetailBuilder& builder,
                     const GeoDetail& source,
                     GeoAttribClassEnum cls,
                     std::span<const std::pair<GeoOffset, GeoOffset>> pairs);

/** @brief Writes element @p destination of every pair from the mix: a copy for a single element, a blend otherwise. */
void geoCarryMix(const GeoAttributePairs& pairs,
                 std::size_t destination,
                 const GeoElementMix& mix);

/** @brief Fills dst's elements [begin, end) with src's default, converted; nothing for strings and arrays. */
void geoFillWithDefaultOf(const GeoAttribute& src, GeoAttribute& dst, std::size_t begin, std::size_t end);

/**
 * @brief Gives dst src's default, converted: as dst's own default while dst is empty, otherwise
 * by filling every element, since a non-empty attribute's default cannot change.
 **/
void geoAdoptDefault(const GeoAttribute& src, GeoAttribute& dst);

/**
 * @brief Triangles of a polygon by ear clipping, as indices into @p points, each turning the way
 * the polygon does. Unlike a constrained Delaunay triangulation it keeps every corner, even ones
 * that land on the same spot, uses only the polygon's own diagonals, and never fails: a
 * self-touching polygon that runs out of ears finishes as a fan.
 **/
std::vector<std::array<std::size_t, 3>> geoEarClip(std::span<const std::array<double, 2>> points);

/**
 * @brief The vertex "uv" attribute of the builder when it is a float attribute of at least two
 * components, otherwise a new float32 one of three components that replaces it.
 **/
GeoAttribute& geoVertexUVAttribute(GeoDetailBuilder& builder);

enum GeoRotateOrderEnum {
    eGeoRotateOrderXYZ = 0,
    eGeoRotateOrderXZY,
    eGeoRotateOrderYXZ,
    eGeoRotateOrderYZX,
    eGeoRotateOrderZXY,
    eGeoRotateOrderZYX,
};

/**
 * @brief translate * pivot * rotate * scale * pivot^-1: scaled, then turned (degrees, the first
 * axis of the order first) about the pivot, then moved.
 **/
GeoMatrix4 geoComposeTransform(const std::array<double, 3>& translate,
                               const std::array<double, 3>& rotateDegrees,
                               const std::array<double, 3>& scale,
                               const std::array<double, 3>& pivot,
                               GeoRotateOrderEnum order);

/** @brief The order scale, rotate and translate apply in, first named first. */
enum GeoTransformOrderEnum {
    eGeoTransformOrderSRT = 0,
    eGeoTransformOrderSTR,
    eGeoTransformOrderRST,
    eGeoTransformOrderRTS,
    eGeoTransformOrderTSR,
    eGeoTransformOrderTRS,
};

/**
 * @brief Scale with shear, rotate (degrees, in @p rotateOrder) and translate applied in
 * @p transformOrder, all in a pivot frame placed at @p pivot and turned by
 * @p pivotRotateDegrees (also in @p rotateOrder). Shear is x by y, x by z and y by z, applied
 * after the scale. With no shear, no pivot rotation and Scale Rot Trans this is the
 * five-argument geoComposeTransform().
 **/
GeoMatrix4 geoComposeTransform(const std::array<double, 3>& translate,
                               const std::array<double, 3>& rotateDegrees,
                               const std::array<double, 3>& scale,
                               const std::array<double, 3>& shear,
                               const std::array<double, 3>& pivot,
                               const std::array<double, 3>& pivotRotateDegrees,
                               GeoTransformOrderEnum transformOrder,
                               GeoRotateOrderEnum rotateOrder);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoOpUtils_h
