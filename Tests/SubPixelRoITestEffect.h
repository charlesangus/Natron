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

#ifndef Tests_SubPixelRoITestEffect_h
#define Tests_SubPixelRoITestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>

#include "Engine/EffectInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

#define kTestPluginIDRoIShiftThreeTenths "test.natron.built-in.RoIShiftThreeTenths"
#define kTestPluginIDRoIShiftSixTenths "test.natron.built-in.RoIShiftSixTenths"
#define kTestPluginIDRoIPadOneAndAHalf "test.natron.built-in.RoIPadOneAndAHalf"

NATRON_NAMESPACE_ENTER

/**
 * @brief One input, read over the render window moved right by shift() and widened on both sides by
 * pad(), both in canonical units along x. Fractional amounts hand the input windows that differ only
 * below a pixel. Request-pass planning only: it never renders.
 **/
class SubPixelRoITestEffectBase
    : public NativeEffectBase {
public:
    explicit SubPixelRoITestEffectBase(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eRenderSafetyFullySafe;
    }

    virtual void getRegionsOfInterest(double /*time*/,
                                      const RenderScale& /*scale*/,
                                      const RectD& /*outputRoD*/,
                                      const RectD& renderWindow,
                                      ViewIdx /*view*/,
                                      RoIMap* ret) OVERRIDE FINAL
    {
        const EffectInstancePtr input = getInput(0);

        if (!input) {
            return;
        }
        (*ret)[input] = RectD(renderWindow.x1 + shift() - pad(), renderWindow.y1, renderWindow.x2 + shift() + pad(), renderWindow.y2);
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

protected:
    virtual double shift() const = 0;
    virtual double pad() const = 0;

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

private:
    virtual StatusEnum render(const RenderActionArgs& /*args*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eStatusFailed;
    }
};

class RoIShiftThreeTenthsTestEffect
    : public SubPixelRoITestEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new RoIShiftThreeTenthsTestEffect(n);
    }

    explicit RoIShiftThreeTenthsTestEffect(NodePtr n)
        : SubPixelRoITestEffectBase(n)
    {
    }

private:
    virtual double shift() const OVERRIDE FINAL
    {
        return 0.3;
    }

    virtual double pad() const OVERRIDE FINAL
    {
        return 0.;
    }

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDRoIShiftThreeTenths,
        .label = "Test RoI Shift Three Tenths",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

class RoIShiftSixTenthsTestEffect
    : public SubPixelRoITestEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new RoIShiftSixTenthsTestEffect(n);
    }

    explicit RoIShiftSixTenthsTestEffect(NodePtr n)
        : SubPixelRoITestEffectBase(n)
    {
    }

private:
    virtual double shift() const OVERRIDE FINAL
    {
        return 0.6;
    }

    virtual double pad() const OVERRIDE FINAL
    {
        return 0.;
    }

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDRoIShiftSixTenths,
        .label = "Test RoI Shift Six Tenths",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

class RoIPadOneAndAHalfTestEffect
    : public SubPixelRoITestEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new RoIPadOneAndAHalfTestEffect(n);
    }

    explicit RoIPadOneAndAHalfTestEffect(NodePtr n)
        : SubPixelRoITestEffectBase(n)
    {
    }

private:
    virtual double shift() const OVERRIDE FINAL
    {
        return 0.;
    }

    virtual double pad() const OVERRIDE FINAL
    {
        return 1.5;
    }

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDRoIPadOneAndAHalf,
        .label = "Test RoI Pad One And A Half",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Tests_SubPixelRoITestEffect_h
