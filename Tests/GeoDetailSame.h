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

#ifndef GEODETAILSAME_H
#define GEODETAILSAME_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

namespace GeoDetailSame {

inline bool
sameElement(const GeoAttribute& a,
            const GeoAttribute& b,
            std::size_t offset)
{
    const int tuple = a.tupleSize();
    if (a.isArray()) {
        switch (a.storage()) {
        case eGeoStorageInt32: {
            std::vector<std::int32_t> x, y;
            a.getArray<std::int32_t>(offset, x);
            b.getArray<std::int32_t>(offset, y);

            return x == y;
        }
        case eGeoStorageInt64: {
            std::vector<std::int64_t> x, y;
            a.getArray<std::int64_t>(offset, x);
            b.getArray<std::int64_t>(offset, y);

            return x == y;
        }
        case eGeoStorageFloat32: {
            std::vector<float> x, y;
            a.getArray<float>(offset, x);
            b.getArray<float>(offset, y);

            return (x.size() == y.size()) && (x.empty() || (std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0));
        }
        case eGeoStorageFloat64: {
            std::vector<double> x, y;
            a.getArray<double>(offset, x);
            b.getArray<double>(offset, y);

            return (x.size() == y.size()) && (x.empty() || (std::memcmp(x.data(), y.data(), x.size() * sizeof(double)) == 0));
        }
        case eGeoStorageString: {
            std::vector<std::string> x, y;
            a.getStringArray(offset, x);
            b.getStringArray(offset, y);

            return x == y;
        }
        case eGeoStorageDict: {
            std::vector<GeoDictConstPtr> x, y;
            a.getDictArray(offset, x);
            b.getDictArray(offset, y);

            return x == y;
        }
        }

        return false;
    }
    for (int c = 0; c < tuple; ++c) {
        bool same = false;
        switch (a.storage()) {
        case eGeoStorageInt32:
            same = a.get<std::int32_t>(offset, c) == b.get<std::int32_t>(offset, c);
            break;
        case eGeoStorageInt64:
            same = a.get<std::int64_t>(offset, c) == b.get<std::int64_t>(offset, c);
            break;
        case eGeoStorageFloat32: {
            const float x = a.get<float>(offset, c);
            const float y = b.get<float>(offset, c);
            same = std::memcmp(&x, &y, sizeof(float)) == 0;
            break;
        }
        case eGeoStorageFloat64: {
            const double x = a.get<double>(offset, c);
            const double y = b.get<double>(offset, c);
            same = std::memcmp(&x, &y, sizeof(double)) == 0;
            break;
        }
        case eGeoStorageString:
            same = a.getString(offset, c) == b.getString(offset, c);
            break;
        case eGeoStorageDict:
            same = a.getDict(offset, c) == b.getDict(offset, c);
            break;
        }
        if (!same) {
            return false;
        }
    }

    return true;
}

/**
 * @brief Expects a and b to hold the same elements at the same offsets: topology, every
 * attribute value bit for bit, attribute and group order, and group members.
 **/
inline void
expectSame(const GeoDetail& a,
           const GeoDetail& b)
{
    EXPECT_EQ(a.contentHash(), b.contentHash());
    EXPECT_EQ(a.pointPrecision64(), b.pointPrecision64());

    const GeoAttribClassEnum elementClasses[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive };
    for (GeoAttribClassEnum cls : elementClasses) {
        const GeoIndexMap& mapA = a.indexMap(cls);
        const GeoIndexMap& mapB = b.indexMap(cls);
        ASSERT_EQ(mapA.offsetSize(), mapB.offsetSize()) << "class " << (int)cls;
        ASSERT_EQ(mapA.size(), mapB.size()) << "class " << (int)cls;
        for (GeoOffset o = 0; o < mapA.offsetSize(); ++o) {
            ASSERT_EQ(mapA.isLive(o), mapB.isLive(o)) << "class " << (int)cls << " offset " << o;
        }
    }

    std::size_t topologyMismatches = 0;
    std::string firstTopologyMismatch;
    a.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset prim) {
        const GeoVertexRange ra = a.primitiveVertices(prim);
        const GeoVertexRange rb = b.primitiveVertices(prim);
        bool same = (a.primitiveType(prim) == b.primitiveType(prim)) && (ra.start == rb.start) && (ra.count == rb.count);
        for (GeoOffset j = 0; same && (j < ra.count); ++j) {
            same = a.vertexPoint(ra.start + j) == b.vertexPoint(rb.start + j);
        }
        if (!same && (topologyMismatches++ == 0)) {
            firstTopologyMismatch = "primitive " + std::to_string(index);
        }
    });
    EXPECT_EQ(0u, topologyMismatches) << firstTopologyMismatch;

    const GeoAttribClassEnum allClasses[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (GeoAttribClassEnum cls : allClasses) {
        ASSERT_EQ(a.attributeCount(cls), b.attributeCount(cls)) << "class " << (int)cls;
        for (std::size_t i = 0; i < a.attributeCount(cls); ++i) {
            const GeoAttribute& attrA = a.attribute(cls, i);
            const GeoAttribute& attrB = b.attribute(cls, i);
            ASSERT_TRUE(attrA.desc() == attrB.desc()) << "class " << (int)cls << " attribute " << attrA.name() << " vs " << attrB.name();
            std::vector<GeoOffset> offsets;
            if (cls == eGeoAttribClassDetail) {
                if (attrA.size() > 0) {
                    offsets.push_back(0);
                }
            } else {
                a.indexMap(cls).forEachLive([&](GeoIndex, GeoOffset o) {
                    offsets.push_back(o);
                });
            }
            std::size_t mismatches = 0;
            GeoOffset first = -1;
            for (GeoOffset o : offsets) {
                if (!sameElement(attrA, attrB, std::size_t(o)) && (mismatches++ == 0)) {
                    first = o;
                }
            }
            EXPECT_EQ(0u, mismatches) << "class " << (int)cls << " attribute " << attrA.name() << ", first at offset " << first;
        }
    }

    for (GeoAttribClassEnum cls : elementClasses) {
        const std::vector<std::string> names = a.groupNames(cls);
        ASSERT_EQ(names, b.groupNames(cls)) << "class " << (int)cls;
        for (const std::string& name : names) {
            const GeoElementGroup* groupA = a.findGroup(cls, name);
            const GeoElementGroup* groupB = b.findGroup(cls, name);
            ASSERT_TRUE(groupA != NULL);
            ASSERT_TRUE(groupB != NULL);
            std::vector<GeoOffset> membersA;
            std::vector<GeoOffset> membersB;
            groupA->forEachLiveMember(a.indexMap(cls), [&](GeoIndex, GeoOffset o) {
                membersA.push_back(o);
            });
            groupB->forEachLiveMember(b.indexMap(cls), [&](GeoIndex, GeoOffset o) {
                membersB.push_back(o);
            });
            EXPECT_EQ(membersA, membersB) << "class " << (int)cls << " group " << name;
        }
    }
    const std::vector<std::string> edgeNames = a.edgeGroupNames();
    ASSERT_EQ(edgeNames, b.edgeGroupNames());
    for (const std::string& name : edgeNames) {
        const GeoEdgeGroup* groupA = a.findEdgeGroup(name);
        const GeoEdgeGroup* groupB = b.findEdgeGroup(name);
        ASSERT_TRUE(groupA != NULL);
        ASSERT_TRUE(groupB != NULL);
        const std::vector<GeoEdge> edgesA(groupA->edges().begin(), groupA->edges().end());
        const std::vector<GeoEdge> edgesB(groupB->edges().begin(), groupB->edges().end());
        EXPECT_TRUE(edgesA == edgesB) << "edge group " << name;
    }
} // expectSame
} // namespace GeoDetailSame

NATRON_NAMESPACE_EXIT

#endif // GEODETAILSAME_H
