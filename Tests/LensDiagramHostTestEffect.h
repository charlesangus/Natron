/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Tests_LensDiagramHostTestEffect_h
#define Tests_LensDiagramHostTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define kTestPluginIDLensDiagramHost "test.natron.built-in.LensDiagramHost"
#define kLensDiagramHostParamDiagram "lensDiagram"
#define kLensDiagramHostParamFocus "focusDistance"

NATRON_NAMESPACE_ENTER

// A node with a lens diagram knob and one ordinary knob, so a save shows what of the node is
// written. No input, renders nothing.
class LensDiagramHostTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new LensDiagramHostTestEffect(n);
    }

    explicit LensDiagramHostTestEffect(NodePtr n)
        : NativeEffectBase(n)
    {
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDLensDiagramHost,
        .label = "Test Lens Diagram Host",
        .outputKind = eDataKindImage,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        KnobPagePtr page = createKnob<KnobPage>(std::string("Lens"));

        KnobLensDiagramPtr diagram = createKnob<KnobLensDiagram>(std::string("Lens Diagram"));
        diagram->setName(kLensDiagramHostParamDiagram);
        page->addKnob(diagram);

        KnobDoublePtr focus = createKnob<KnobDouble>(std::string("Focus Distance"));
        focus->setName(kLensDiagramHostParamFocus);
        focus->setDefaultValue(1000.);
        page->addKnob(focus);
    }
};

NATRON_NAMESPACE_EXIT

#endif // Tests_LensDiagramHostTestEffect_h
