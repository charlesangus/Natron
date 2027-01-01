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

#include "UtilityAovs.h"

#include <cctype>
#include <limits>

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/value.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
UtilityAovInfo
entry(UtilityAov aov,
      const char* name,
      UtilityAovPattern pattern,
      UtilityAovKind kind,
      HdFormat format,
      const VtValue& clear)
{
    UtilityAovInfo info;

    info.aov = aov;
    info.name = name;
    info.pattern = pattern;
    info.kind = kind;
    info.descriptor = HdAovDescriptor(format, false, clear);

    return info;
}

std::vector<UtilityAovInfo>
makeTable()
{
    const UtilityAovPattern exact = UtilityAovPattern::Exact;
    const UtilityAovKind filtered = UtilityAovKind::Filtered;
    const UtilityAovKind closest = UtilityAovKind::Closest;
    const VtValue noFloat(0.f);
    const VtValue noVec2(GfVec2f(0.f));
    const VtValue noVec3(GfVec3f(0.f));
    const VtValue noVec4(GfVec4f(0.f));
    const VtValue noId(-1);
    const VtValue infinity(std::numeric_limits<float>::infinity());

    std::vector<UtilityAovInfo> table = {
        entry(UtilityAov::Color, "color", exact, filtered, HdFormatFloat32Vec4, noVec4),
        // The window depth, as Hydra's other delegates give it: a miss is the far plane.
        entry(UtilityAov::Depth, "depth", exact, closest, HdFormatFloat32, VtValue(1.f)),
        entry(UtilityAov::Zlinear, "Zlinear", exact, closest, HdFormatFloat32, infinity),
        entry(UtilityAov::Zdistance, "Zdistance", exact, closest, HdFormatFloat32, infinity),
        entry(UtilityAov::P, "P", exact, closest, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Peye, "Peye", exact, closest, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::N, "N", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Ng, "Ng", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Neye, "Neye", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Uv, "uv", exact, filtered, HdFormatFloat32Vec2, noVec2),
        entry(UtilityAov::St, "st", exact, filtered, HdFormatFloat32Vec2, noVec2),
        entry(UtilityAov::MotionFwd, "motionFwd", exact, closest, HdFormatFloat32Vec2, noVec2),
        entry(UtilityAov::MotionBwd, "motionBwd", exact, closest, HdFormatFloat32Vec2, noVec2),
        entry(UtilityAov::PrimId, "primId", exact, closest, HdFormatInt32, noId),
        entry(UtilityAov::InstanceId, "instanceId", exact, closest, HdFormatInt32, noId),
        entry(UtilityAov::Albedo, "albedo", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Coverage, "coverage", exact, filtered, HdFormatFloat32, noFloat),
        entry(UtilityAov::Primvar, "primvars:", UtilityAovPattern::AnySuffix, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Diffuse, "diffuse", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Specular, "specular", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Reflection, "reflection", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Refraction, "refraction", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Emission, "emission", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::Shadow, "shadow", exact, filtered, HdFormatFloat32Vec3, noVec3),
        entry(UtilityAov::LightGroup, "lightgroup:", UtilityAovPattern::AnySuffix, filtered, HdFormatFloat32Vec3, noVec3),
        // Each layer holds two (id hash, coverage) ranks, whose coverage is a filter-weighted sum.
        entry(UtilityAov::CryptoObject, "CryptoObject", UtilityAovPattern::TwoDigits, filtered, HdFormatFloat32Vec4, noVec4),
        entry(UtilityAov::CryptoMaterial, "CryptoMaterial", UtilityAovPattern::TwoDigits, filtered, HdFormatFloat32Vec4, noVec4),
        entry(UtilityAov::CryptoAsset, "CryptoAsset", UtilityAovPattern::TwoDigits, filtered, HdFormatFloat32Vec4, noVec4),
        // The volumes' own premultiplied light and alpha, before they are laid over the surfaces they dim.
        entry(UtilityAov::Volume, "volume", exact, filtered, HdFormatFloat32Vec4, noVec4),
        // Not a plane of the film: the deep samples of every pixel, which UtilityDeepBuffer keeps in bins of their own.
        entry(UtilityAov::Deep, "deep", exact, filtered, HdFormatFloat32Vec4, noVec4),
    };

    return table;
}

bool
startsWith(const std::string& text,
           const std::string& prefix)
{
    return text.compare(0, prefix.size(), prefix) == 0;
}

bool
matches(const UtilityAovInfo& info,
        const std::string& text)
{
    const std::size_t n = info.name.size();

    switch (info.pattern) {
    case UtilityAovPattern::Exact:
        return text == info.name;
    case UtilityAovPattern::AnySuffix:
        return (text.size() > n) && startsWith(text, info.name);
    case UtilityAovPattern::TwoDigits:
        return (text.size() == n + 2) && startsWith(text, info.name) && std::isdigit(static_cast<unsigned char>(text[n])) && std::isdigit(static_cast<unsigned char>(text[n + 1]));
    }

    return false;
}
} // anon namespace

const std::vector<UtilityAovInfo>&
utilityAovTable()
{
    static const std::vector<UtilityAovInfo> table = makeTable();

    return table;
}

const UtilityAovInfo&
utilityAovInfo(UtilityAov aov)
{
    return utilityAovTable()[utilityAovIndex(aov)];
}

bool
utilityAovFind(const TfToken& name,
               UtilityAov* aov)
{
    const std::string& text = name.GetString();

    for (const UtilityAovInfo& info : utilityAovTable()) {
        if (matches(info, text)) {
            if (aov) {
                *aov = info.aov;
            }

            return true;
        }
    }

    return false;
}

TfToken
utilityAovSuffix(const TfToken& name)
{
    UtilityAov aov = UtilityAov::Color;

    if (!utilityAovFind(name, &aov)) {
        return TfToken();
    }

    const UtilityAovInfo& info = utilityAovInfo(aov);

    return (info.pattern == UtilityAovPattern::Exact) ? TfToken() : TfToken(name.GetString().substr(info.name.size()));
}

HdAovDescriptor
utilityAovDescriptor(const TfToken& name)
{
    UtilityAov aov = UtilityAov::Color;

    if (!utilityAovFind(name, &aov)) {
        return HdAovDescriptor();
    }

    return utilityAovInfo(aov).descriptor;
}

std::vector<std::string>
utilityAovChecklistNames()
{
    // The default depth of 6 holds two ranks per layer.
    const int cryptoLayers = 3;
    std::vector<std::string> names;

    for (const UtilityAovInfo& info : utilityAovTable()) {
        switch (info.pattern) {
        case UtilityAovPattern::Exact:
            names.push_back(info.name);
            break;
        case UtilityAovPattern::AnySuffix:
            break;
        case UtilityAovPattern::TwoDigits:
            for (int i = 0; i < cryptoLayers; ++i) {
                names.push_back(info.name + char('0' + i / 10) + char('0' + i % 10));
            }
            break;
        }
    }

    return names;
}

UtilityAovMask
utilityAovKindMask(UtilityAovKind kind)
{
    UtilityAovMask mask = 0;

    for (const UtilityAovInfo& info : utilityAovTable()) {
        if (info.kind == kind) {
            mask |= utilityAovBit(info.aov);
        }
    }

    return mask;
}

std::size_t
utilityAovComponents(UtilityAov aov)
{
    return HdGetComponentCount(utilityAovInfo(aov).descriptor.format);
}

std::size_t
utilityAovPixelBytes(UtilityAov aov)
{
    return HdDataSizeOfFormat(utilityAovInfo(aov).descriptor.format);
}

bool
utilityAovIsInt(UtilityAov aov)
{
    return HdGetComponentFormat(utilityAovInfo(aov).descriptor.format) == HdFormatInt32;
}

NATRON_NAMESPACE_EXIT
