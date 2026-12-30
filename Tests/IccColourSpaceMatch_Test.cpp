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

#include <gtest/gtest.h>

#include <optional>
#include <string>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/Icc/IccColourSpaceMatch.h"
#include "Engine/Icc/IccProfile.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kStudioURI = "ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5";

OCIO_NAMESPACE::ConstConfigRcPtr
studio()
{
    static const OCIO_NAMESPACE::ConstConfigRcPtr config = OCIO_NAMESPACE::Config::CreateFromFile(kStudioURI);
    return config;
}

void
expectMatch(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const char* space, IccProfile::Builtin expected)
{
    const std::optional<IccProfile::Builtin> found = IccColourSpaceMatch::builtinFor(config, space);
    ASSERT_TRUE(found.has_value()) << space;
    EXPECT_EQ(expected, *found) << space;
    const IccProfile::Ptr profile = IccColourSpaceMatch::profileFor(config, space);
    ASSERT_TRUE(profile != nullptr) << space;
    EXPECT_EQ(IccProfile::builtin(expected)->sha256(), profile->sha256()) << space;
}

void
expectNoMatch(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const char* space)
{
    EXPECT_FALSE(IccColourSpaceMatch::builtinFor(config, space).has_value()) << space;
    EXPECT_TRUE(IccColourSpaceMatch::profileFor(config, space) == nullptr) << space;
}

} // namespace

TEST(IccColourSpaceMatch, StudioDisplayEncodingsMatchTheirProfiles)
{
    ASSERT_TRUE(studio() != nullptr);
    expectMatch(studio(), "sRGB - Display", IccProfile::eBuiltinSRGB);
    expectMatch(studio(), "Display P3 - Display", IccProfile::eBuiltinDisplayP3);
}

TEST(IccColourSpaceMatch, StudioSceneEncodingsMatchTheirProfiles)
{
    ASSERT_TRUE(studio() != nullptr);
    expectMatch(studio(), "sRGB Encoded Rec.709 (sRGB)", IccProfile::eBuiltinSRGB);
    expectMatch(studio(), "sRGB Encoded P3-D65", IccProfile::eBuiltinDisplayP3);
    expectMatch(studio(), "Gamma 2.2 Encoded AdobeRGB", IccProfile::eBuiltinAdobeRgb);
}

TEST(IccColourSpaceMatch, ColourspacesOfOtherColoursMatchNone)
{
    ASSERT_TRUE(studio() != nullptr);
    expectNoMatch(studio(), "ACEScg");
    expectNoMatch(studio(), "Rec.1886 Rec.709 - Display");
    expectNoMatch(studio(), "Gamma 2.4 Encoded Rec.709");
    expectNoMatch(studio(), "Gamma 2.2 Rec.709 - Display");
    expectNoMatch(studio(), "Linear Rec.709 (sRGB)");
    expectNoMatch(studio(), "Raw");
    expectNoMatch(studio(), "no such colourspace");
}

TEST(IccColourSpaceMatch, MatchesByColoursNotByName)
{
    ASSERT_TRUE(studio() != nullptr);
    OCIO_NAMESPACE::ConfigRcPtr custom = studio()->createEditableCopy();
    OCIO_NAMESPACE::ColorSpaceRcPtr renamed = studio()->getColorSpace("sRGB Encoded Rec.709 (sRGB)")->createEditableCopy();
    renamed->setName("Web Pictures");
    renamed->clearAliases();
    custom->addColorSpace(renamed);
    OCIO_NAMESPACE::ColorSpaceRcPtr misnamed = studio()->getColorSpace("ACEScg")->createEditableCopy();
    misnamed->setName("sRGB");
    misnamed->clearAliases();
    custom->addColorSpace(misnamed);

    expectMatch(custom, "Web Pictures", IccProfile::eBuiltinSRGB);
    expectNoMatch(custom, "sRGB");
}

TEST(IccColourSpaceMatch, AConfigWithNoPathToXyzMatchesNone)
{
    const OCIO_NAMESPACE::ConstConfigRcPtr raw = OCIO_NAMESPACE::Config::CreateRaw();
    ASSERT_TRUE(raw != nullptr);
    expectNoMatch(raw, "raw");
    expectNoMatch(OCIO_NAMESPACE::ConstConfigRcPtr(), "sRGB - Display");
}

TEST(IccColourSpaceMatch, TheDifferenceToTheMatchedProfileIsSmall)
{
    ASSERT_TRUE(studio() != nullptr);
    const double same = IccColourSpaceMatch::largestDifference(studio(), "sRGB - Display", *IccProfile::builtin(IccProfile::eBuiltinSRGB));
    EXPECT_GE(same, 0.);
    EXPECT_LT(same, IccColourSpaceMatch::kMatchTolerance);
    const double other = IccColourSpaceMatch::largestDifference(studio(), "sRGB - Display", *IccProfile::builtin(IccProfile::eBuiltinDisplayP3));
    EXPECT_GT(other, 10.);
    EXPECT_LT(IccColourSpaceMatch::largestDifference(studio(), "Raw", *IccProfile::builtin(IccProfile::eBuiltinSRGB)), 0.);
}
