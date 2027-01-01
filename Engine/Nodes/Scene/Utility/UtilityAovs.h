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

#ifndef Engine_Nodes_Scene_Utility_UtilityAovs_h
#define Engine_Nodes_Scene_Utility_UtilityAovs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/types.h>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Every AOV the Utility renderer knows, one bit of a UtilityAovMask each. A family bound by pattern, such as
 * the light groups, the primvars or a Cryptomatte level, is one entry whatever name it was bound under.
 **/
enum class UtilityAov : std::uint8_t {
    Color,
    Depth,
    Zlinear,
    Zdistance,
    P,
    Peye,
    N,
    Ng,
    Neye,
    Uv,
    St,
    MotionFwd,
    MotionBwd,
    PrimId,
    InstanceId,
    Albedo,
    Coverage,
    Primvar,
    Diffuse,
    Specular,
    Reflection,
    Refraction,
    Emission,
    Shadow,
    LightGroup,
    CryptoObject,
    CryptoMaterial,
    CryptoAsset,
    Volume,
    Deep,
    Count
};

constexpr std::size_t kUtilityAovCount = static_cast<std::size_t>(UtilityAov::Count);

using UtilityAovMask = std::uint64_t;

static_assert(kUtilityAovCount <= 64, "every AOV needs a bit of the mask");

constexpr std::size_t
utilityAovIndex(UtilityAov aov)
{
    return static_cast<std::size_t>(aov);
}

constexpr UtilityAovMask
utilityAovBit(UtilityAov aov)
{
    return UtilityAovMask(1) << utilityAovIndex(aov);
}

enum class UtilityAovKind {
    // The weighted mean of a pixel's samples, as the colour is.
    Filtered,
    // The value of a pixel's heaviest sample: a mean of depths, ids or positions across an edge is a value no surface has.
    Closest
};

enum class UtilityAovPattern {
    Exact,
    // The name followed by any non-empty suffix, as `lightgroup:key` or `primvars:displayColor`.
    AnySuffix,
    // The name followed by two digits, as Cryptomatte's `CryptoObject00`.
    TwoDigits
};

struct UtilityAovInfo {
    UtilityAov aov = UtilityAov::Color;
    // The whole name, or for a pattern what every name of the family starts with.
    std::string name;
    UtilityAovPattern pattern = UtilityAovPattern::Exact;
    UtilityAovKind kind = UtilityAovKind::Filtered;
    PXR_NS::HdAovDescriptor descriptor;
};

// Every AOV, indexed by utilityAovIndex().
const std::vector<UtilityAovInfo>& utilityAovTable();

const UtilityAovInfo& utilityAovInfo(UtilityAov aov);

// Whether name is a registered AOV, and which one in *aov if so; aov may be null.
bool utilityAovFind(const PXR_NS::TfToken& name,
                    UtilityAov* aov);

// What follows a pattern AOV's prefix in name, as the primvar of `primvars:st`; empty for an exact name or one
// the registry does not know.
PXR_NS::TfToken utilityAovSuffix(const PXR_NS::TfToken& name);

// The descriptor of the AOV name binds, or an invalid one, of HdFormatInvalid, for a name the registry does not know.
PXR_NS::HdAovDescriptor utilityAovDescriptor(const PXR_NS::TfToken& name);

// The concrete names a checklist offers, in table order: every exact AOV and the first ranks of each Cryptomatte
// family. The light groups and primvars are authored by name, so they are not listed.
std::vector<std::string> utilityAovChecklistNames();

UtilityAovMask utilityAovKindMask(UtilityAovKind kind);

// The values a pixel of the AOV holds, and their bytes.
std::size_t utilityAovComponents(UtilityAov aov);
std::size_t utilityAovPixelBytes(UtilityAov aov);

// Whether the AOV holds int32s rather than floats.
bool utilityAovIsInt(UtilityAov aov);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityAovs_h
