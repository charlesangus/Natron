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

#ifndef Tests_DeepColorOpTestEffect_h
#define Tests_DeepColorOpTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Deep/DeepColorOpBase.h"

#define kTestPluginIDDeepColorOp "test.natron.built-in.DeepColorOp"

NATRON_NAMESPACE_ENTER

/**
 * @brief The test operation of DeepColorOpTest, value * 2 + 0.25 on every channel: linear, so a
 * test can compute the effect of the base's unpremult, masks and mix by hand.
 **/
inline double
deepColorOpTestApply(double value)
{
    return (value * 2.) + 0.25;
}

/**
 * @brief A DeepColorOpBase node with no knobs of its own applying deepColorOpTestApply().
 **/
class DeepColorOpTest
    : public DeepColorOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DeepColorOpTest(n);
    }

    explicit DeepColorOpTest(NodePtr n)
        : DeepColorOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& /*page*/) OVERRIDE FINAL
    {
    }

    virtual DeepColorOpPtr makeColorOp(double /*time*/,
                                       ViewIdx /*view*/) const OVERRIDE FINAL
    {
        return DeepColorOpPtr(new TestOp);
    }

private:
    struct TestOp
        : public DeepColorOp {
        virtual double perChannel(double value,
                                  int /*colorIndex*/,
                                  double /*perSampleData*/) const OVERRIDE FINAL
        {
            return deepColorOpTestApply(value);
        }
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDDeepColorOp,
        .label = "Test Deep Color Op",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Tests_DeepColorOpTestEffect_h
