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

#include "IccColourSpaceMatch.h"

#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <lcms2.h>

#include "Global/FloatingPointExceptions.h"

NATRON_NAMESPACE_ENTER

namespace IccColourSpaceMatch {
namespace {

    const char* const kXyzD65Role = "cie_xyz_d65_interchange";
    const char* const kBuiltinAces = "ACES2065-1";
    const char* const kAcesToXyzBuiltin = "UTILITY - ACES-AP0_to_CIE-XYZ-D65_BFD";

    typedef std::array<double, 3> Triple;

    // Dense near black, where the tone curves of sRGB, a pure 2.2 gamma and a 2.4 gamma part most.
    const double kLevels[] = { 0., 0.02, 0.06, 0.15, 0.3, 0.5, 0.75, 1. };

    const std::vector<Triple>&
    samples()
    {
        static const std::vector<Triple> values = [] {
            std::vector<Triple> out;
            for (double r : kLevels) {
                for (double g : kLevels) {
                    for (double b : kLevels) {
                        out.push_back(Triple { r, g, b });
                    }
                }
            }
            return out;
        }();
        return values;
    }

    const cmsCIEXYZ&
    d65()
    {
        static const cmsCIEXYZ white = { 0.3127 / 0.3290, 1., (1. - 0.3127 - 0.3290) / 0.3290 };
        return white;
    }

    Triple
    labOf(const Triple& xyz)
    {
        const cmsCIEXYZ value = { xyz[0], xyz[1], xyz[2] };
        cmsCIELab lab;
        cmsXYZ2Lab(&d65(), &lab, &value);
        return Triple { lab.L, lab.a, lab.b };
    }

    // What the samples are in CIE XYZ D65 through the config, empty without a path to it.
    std::vector<Triple>
    throughConfig(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space)
    {
        if (!config) {
            return {};
        }
        const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
        try {
            const OCIO_NAMESPACE::ConstColorSpaceRcPtr source = config->getColorSpace(space.c_str());
            if (!source || source->isData()) {
                return {};
            }
            const OCIO_NAMESPACE::ReferenceSpaceType reference = source->getReferenceSpaceType();
            const OCIO_NAMESPACE::ConstColorSpaceRcPtr xyz = config->hasRole(kXyzD65Role) ? config->getColorSpace(config->getRoleColorSpace(kXyzD65Role)) : OCIO_NAMESPACE::ConstColorSpaceRcPtr();
            OCIO_NAMESPACE::GroupTransformRcPtr group = OCIO_NAMESPACE::GroupTransform::Create();
            // A conversion between the two references would pass through a view transform, which
            // is a rendering choice and not the colorimetry of the encoding.
            if (xyz && !xyz->isData() && xyz->getReferenceSpaceType() == reference) {
                OCIO_NAMESPACE::ColorSpaceTransformRcPtr toXyz = OCIO_NAMESPACE::ColorSpaceTransform::Create();
                toXyz->setSrc(source->getName());
                toXyz->setDst(xyz->getName());
                group->appendTransform(toXyz);
            } else if (reference != OCIO_NAMESPACE::REFERENCE_SPACE_SCENE) {
                return {};
            } else {
                if (config->hasRole(OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE)) {
                    OCIO_NAMESPACE::ColorSpaceTransformRcPtr toAces = OCIO_NAMESPACE::ColorSpaceTransform::Create();
                    toAces->setSrc(source->getName());
                    toAces->setDst(OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE);
                    group->appendTransform(toAces);
                } else {
                    group->appendTransform(OCIO_NAMESPACE::Config::GetProcessorToBuiltinColorSpace(config, source->getName(), kBuiltinAces)->createGroupTransform());
                }
                OCIO_NAMESPACE::BuiltinTransformRcPtr toXyz = OCIO_NAMESPACE::BuiltinTransform::Create();
                toXyz->setStyle(kAcesToXyzBuiltin);
                group->appendTransform(toXyz);
            }
            const OCIO_NAMESPACE::ConstCPUProcessorRcPtr cpu = config->getProcessor(group)->getOptimizedCPUProcessor(OCIO_NAMESPACE::BIT_DEPTH_F32, OCIO_NAMESPACE::BIT_DEPTH_F32, OCIO_NAMESPACE::OPTIMIZATION_NONE);
            std::vector<Triple> out;
            out.reserve(samples().size());
            for (const Triple& value : samples()) {
                float pixel[3] = { float(value[0]), float(value[1]), float(value[2]) };
                cpu->applyRGB(pixel);
                if (!std::isfinite(pixel[0]) || !std::isfinite(pixel[1]) || !std::isfinite(pixel[2])) {
                    return {};
                }
                out.push_back(Triple { pixel[0], pixel[1], pixel[2] });
            }
            return out;
        } catch (const OCIO_NAMESPACE::Exception&) {
            return {};
        }
    }

    // What the samples are in CIE XYZ D65 through the profile, relative colorimetric, so the
    // profile's D50 connection space is adapted back to the D65 white the config is referred to.
    std::vector<Triple>
    throughProfile(const IccProfile& profile)
    {
        if (!profile.isRgb()) {
            return {};
        }
        cmsContext context = cmsCreateContext(nullptr, nullptr);
        if (context == nullptr) {
            return {};
        }
        std::vector<Triple> out;
        cmsHPROFILE device = cmsOpenProfileFromMemTHR(context, profile.bytes().data(), static_cast<cmsUInt32Number>(profile.bytes().size()));
        cmsHPROFILE xyz = cmsCreateXYZProfileTHR(context);
        cmsHTRANSFORM transform = (device != nullptr && xyz != nullptr) ? cmsCreateTransformTHR(context, device, TYPE_RGB_DBL, xyz, TYPE_XYZ_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE) : nullptr;
        if (transform != nullptr) {
            out.reserve(samples().size());
            for (const Triple& value : samples()) {
                cmsCIEXYZ d50Value;
                cmsDoTransform(transform, value.data(), &d50Value, 1);
                cmsCIEXYZ adapted;
                if (!cmsAdaptToIlluminant(&adapted, cmsD50_XYZ(), &d65(), &d50Value)) {
                    out.clear();
                    break;
                }
                out.push_back(Triple { adapted.X, adapted.Y, adapted.Z });
            }
            cmsDeleteTransform(transform);
        }
        if (xyz != nullptr) {
            cmsCloseProfile(xyz);
        }
        if (device != nullptr) {
            cmsCloseProfile(device);
        }
        cmsDeleteContext(context);
        return out;
    }

    const std::vector<Triple>&
    builtinLab(IccProfile::Builtin which)
    {
        static const std::array<std::vector<Triple>, 3> labs = [] {
            std::array<std::vector<Triple>, 3> out;
            for (int i = 0; i < 3; ++i) {
                const IccProfile::Ptr profile = IccProfile::builtin(static_cast<IccProfile::Builtin>(i));
                if (profile) {
                    for (const Triple& xyz : throughProfile(*profile)) {
                        out[i].push_back(labOf(xyz));
                    }
                }
            }
            return out;
        }();
        return labs[static_cast<int>(which)];
    }

    double
    largest(const std::vector<Triple>& labA, const std::vector<Triple>& labB)
    {
        if (labA.empty() || labA.size() != labB.size()) {
            return -1.;
        }
        double worst = 0.;
        for (std::size_t i = 0; i < labA.size(); ++i) {
            const double d = std::hypot(labA[i][0] - labB[i][0], labA[i][1] - labB[i][1], labA[i][2] - labB[i][2]);
            worst = std::max(worst, d);
        }
        return worst;
    }

    std::vector<Triple>
    configLab(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space)
    {
        std::vector<Triple> out;
        for (const Triple& xyz : throughConfig(config, space)) {
            out.push_back(labOf(xyz));
        }
        return out;
    }

} // namespace

double
largestDifference(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space, const IccProfile& profile)
{
    std::vector<Triple> profileLab;
    for (const Triple& xyz : throughProfile(profile)) {
        profileLab.push_back(labOf(xyz));
    }
    return largest(configLab(config, space), profileLab);
}

std::optional<IccProfile::Builtin>
builtinFor(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space)
{
    if (!config || space.empty()) {
        return std::nullopt;
    }
    static std::mutex mutex;
    static std::map<std::pair<std::string, std::string>, std::optional<IccProfile::Builtin>> cache;
    const std::pair<std::string, std::string> key(config->getCacheID(), space);
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = cache.find(key);
        if (found != cache.end()) {
            return found->second;
        }
    }

    std::optional<IccProfile::Builtin> result;
    const std::vector<Triple> lab = configLab(config, space);
    if (!lab.empty()) {
        double best = kMatchTolerance;
        for (const IccProfile::Builtin which : { IccProfile::eBuiltinSRGB, IccProfile::eBuiltinAdobeRgb, IccProfile::eBuiltinDisplayP3 }) {
            const double d = largest(lab, builtinLab(which));
            if (d >= 0. && d < best) {
                best = d;
                result = which;
            }
        }
    }

    std::lock_guard<std::mutex> lock(mutex);
    cache.emplace(key, result);
    return result;
}

IccProfile::Ptr
profileFor(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space)
{
    const std::optional<IccProfile::Builtin> which = builtinFor(config, space);
    return which ? IccProfile::builtin(*which) : IccProfile::Ptr();
}
} // namespace IccColourSpaceMatch

NATRON_NAMESPACE_EXIT
