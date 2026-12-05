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
#ifndef Tests_DeepMatteOpTestEffect_h
#define Tests_DeepMatteOpTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Deep/DeepMatteOpBase.h"

#define kTestPluginIDDeepMatteOp "test.natron.built-in.DeepMatteOp"
#define kDeepMatteOpTestParamData "testData"
#define kDeepMatteOpTestParamMatte "testMatte"

NATRON_NAMESPACE_ENTER

/**
 * @brief A DeepMatteOpBase node whose matte is the constant Test Matte wherever its single input
 * data channel exists, so that a test can check each operation by hand.
 **/
class DeepMatteOpTest
    : public DeepMatteOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DeepMatteOpTest(n);
    }

    explicit DeepMatteOpTest(NodePtr n)
        : DeepMatteOpBase(n)
        , _matte()
    {
    }

protected:
    virtual DeepMatteDataSpec matteDataSpec() const OVERRIDE FINAL
    {
        DeepMatteDataSpec spec;
        spec.name = kDeepMatteOpTestParamData;
        spec.label = QString::fromUtf8("Test Data");
        spec.unpremultName = "unpremultTestData";
        spec.unpremultLabel = QString::fromUtf8("Unpremult Test Data");
        spec.singleChannel = true;

        return spec;
    }

    virtual void initializeMatteKnobs(const KnobPagePtr& page) OVERRIDE FINAL
    {
        KnobDoublePtr matte = createKnob<KnobDouble>(std::string("Test Matte"));
        matte->setName(kDeepMatteOpTestParamMatte);
        matte->setDefaultValue(0.5);
        page->addKnob(matte);
        _matte = matte;
    }

    virtual DeepMatteSourcePtr makeMatteSource(double time,
                                               ViewIdx /*view*/) const OVERRIDE FINAL
    {
        KnobDoublePtr matte = _matte.lock();

        return DeepMatteSourcePtr(new ConstantMatte(matte ? matte->getValueAtTime(time) : 0.5));
    }

private:
    class ConstantMatte
        : public DeepMatteSource {
    public:
        explicit ConstantMatte(double value)
            : _value(value)
        {
        }

        virtual double matte(const double /*data*/[3]) const OVERRIDE FINAL
        {
            return _value;
        }

    private:
        double _value;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDDeepMatteOp,
        .label = "Test Deep Matte Op",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobDoubleWPtr _matte;
};

NATRON_NAMESPACE_EXIT

#endif // Tests_DeepMatteOpTestEffect_h
