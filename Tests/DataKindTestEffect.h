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

#ifndef Tests_DataKindTestEffect_h
#define Tests_DataKindTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/NoOpBase.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define kTestPluginIDDataKindDeepSource "test.natron.built-in.DataKindDeepSource"
#define kTestPluginIDDataKindImageSink "test.natron.built-in.DataKindImageSink"
#define kTestPluginIDDataKindDeepSink "test.natron.built-in.DataKindDeepSink"
#define kTestPluginIDDataKindPolyTwoInputs "test.natron.built-in.DataKindPolyTwoInputs"
#define kTestPluginIDDataKindPolyAndImageInput "test.natron.built-in.DataKindPolyAndImageInput"
#define kTestPluginIDDataKindScenePolicy "test.natron.built-in.DataKindScenePolicy"
#define kTestPluginIDDataKindSelectFirstInputPolicy "test.natron.built-in.DataKindSelectFirstInputPolicy"
#define kTestPluginIDDataKindConsumerMirrorPolicy "test.natron.built-in.DataKindConsumerMirrorPolicy"
#define kTestPluginIDDataKindAdapterSink "test.natron.built-in.DataKindAdapterSink"
#define kTestPluginIDDataKindSceneAdapterSink "test.natron.built-in.DataKindSceneAdapterSink"
#define kTestPluginIDDataKindRawSource "test.natron.built-in.DataKindRawSource"
#define kTestPluginIDDataKindRawSink "test.natron.built-in.DataKindRawSink"
#define kTestPluginIDDataKindRawAdapterSink "test.natron.built-in.DataKindRawAdapterSink"
#define kTestPluginIDDataKindGeometrySource "test.natron.built-in.DataKindGeometrySource"
#define kTestPluginIDDataKindGeometrySink "test.natron.built-in.DataKindGeometrySink"
#define kTestPluginIDDataKindSceneSink "test.natron.built-in.DataKindSceneSink"
#define kTestPluginIDDataKindAdapterChoice "test.natron.built-in.DataKindAdapterChoice"

NATRON_NAMESPACE_ENTER

class DataKindTestDeepSource
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestDeepSource(n);
    }

    DataKindTestDeepSource(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindDeepSource;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Deep Source";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindDeep;
    }
};

class DataKindTestImageSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestImageSink(n);
    }

    DataKindTestImageSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindImageSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Image Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }
};

// No shipped node is a polymorphic pass-through with more than one input, so nothing else can
// exercise what a node touching two different concrete kinds at once resolves to.
class DataKindTestPolyTwoInputs
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestPolyTwoInputs(n);
    }

    DataKindTestPolyTwoInputs(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindPolyTwoInputs;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Poly Two Inputs";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    // Distinct per input: a node's connections are serialized keyed by input label, so two
    // inputs sharing a label cannot both survive a project round-trip.
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return inputNb == 0 ? "A" : "B";
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 2;
    }
};

// Same shape, but the second input declares a concrete kind, the way a mask input would: it must
// not hand its kind to the polymorphic output.
class DataKindTestPolyAndImageInput
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestPolyAndImageInput(n);
    }

    DataKindTestPolyAndImageInput(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindPolyAndImageInput;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Poly And Image Input";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return inputNb == 0 ? "A" : "B";
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 2;
    }

    virtual DataKindEnum getInputDataKind(int inputNb) const OVERRIDE WARN_UNUSED_RETURN
    {
        return inputNb == 0 ? eDataKindPolymorphic : eDataKindImage;
    }
};

class DataKindTestDeepSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestDeepSink(n);
    }

    DataKindTestDeepSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindDeepSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Deep Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindDeep;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindDeep;
    }
};

// Stands in for a native node that owns its resolution policy (a Switch following its selected
// input, say): it declares a polymorphic output but answers with a fixed kind regardless of what
// the graph around it structurally says, which is the only thing the hook has to guarantee.
class DataKindTestScenePolicy
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestScenePolicy(n);
    }

    explicit DataKindTestScenePolicy(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual DataKindEnum resolveOutputDataKind(bool* isAmbiguous) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (isAmbiguous) {
            *isAmbiguous = false;
        }

        return eDataKindScene;
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindPolymorphic, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDDataKindScenePolicy,
        .label = "Test Data Kind Scene Policy",
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

// Stands in for a native switch: it declares two polymorphic inputs but its policy follows only
// the one it has selected, and it says so, so the branch it ignores is not typed by what the
// selected branch has to deliver.
class DataKindTestSelectFirstInputPolicy
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestSelectFirstInputPolicy(n);
    }

    explicit DataKindTestSelectFirstInputPolicy(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual DataKindEnum resolveOutputDataKind(bool* isAmbiguous) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (isAmbiguous) {
            *isAmbiguous = false;
        }
        NodePtr node = getNode();
        NodePtr selected = node ? node->getRealInput(0) : NodePtr();
        if (!selected) {
            return eDataKindPolymorphic;
        }

        return selected->getEffectiveOutputDataKind(isAmbiguous);
    }

    virtual bool inputParticipatesInDataKindPropagation(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return inputNb == 0;
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "A", .kind = eDataKindPolymorphic, .optional = true },
        InputSpec { .label = "B", .kind = eDataKindPolymorphic, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDDataKindSelectFirstInputPolicy,
        .label = "Test Data Kind Select First Input Policy",
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

// A policy that reads a neighbour: it carries whatever the node it feeds carries. Put in front of
// a node that resolves structurally, it is the one shape that closes a resolution loop -- the
// engine refuses to connect a node graph into a cycle, so nothing built out of inputs alone can.
class DataKindTestConsumerMirrorPolicy
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestConsumerMirrorPolicy(n);
    }

    explicit DataKindTestConsumerMirrorPolicy(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual DataKindEnum resolveOutputDataKind(bool* isAmbiguous) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (isAmbiguous) {
            *isAmbiguous = false;
        }
        NodePtr node = getNode();
        if (!node) {
            return eDataKindPolymorphic;
        }

        NodesWList outputs;
        node->getOutputs_mt_safe(outputs);
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr consumer = it->lock();
            if (consumer) {
                return consumer->getEffectiveOutputDataKind(isAmbiguous);
            }
        }

        return eDataKindPolymorphic;
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindPolymorphic, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDDataKindConsumerMirrorPolicy,
        .label = "Test Data Kind Consumer Mirror Policy",
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

// Stands in for the Viewer: an image input that also takes deep through the engine's registered
// deep->image adapter. ViewerInstance itself is out of reach here -- its plugin is only registered
// in a GUI application, and this binary does not link NatronGui -- so the seam is exercised
// through a stub declaring the same thing.
class DataKindTestAdapterSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestAdapterSink(n);
    }

    DataKindTestAdapterSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindAdapterSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Adapter Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual bool inputAcceptsDataKindViaAdapter(int /*inputNb*/,
                                                DataKindEnum kind) const OVERRIDE WARN_UNUSED_RETURN
    {
        return kind == eDataKindDeep;
    }
};

// The other half of the adapter permission, and the invariant it protects: an effect asking for
// scene->image must still be refused, because the engine's table has no such row and a node
// cannot add one.
class DataKindTestSceneAdapterSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestSceneAdapterSink(n);
    }

    DataKindTestSceneAdapterSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindSceneAdapterSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Scene Adapter Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual bool inputAcceptsDataKindViaAdapter(int /*inputNb*/,
                                                DataKindEnum kind) const OVERRIDE WARN_UNUSED_RETURN
    {
        return kind == eDataKindScene;
    }
};

class DataKindTestRawSource
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestRawSource(n);
    }

    DataKindTestRawSource(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindRawSource;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Raw Source";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindRaw;
    }
};

class DataKindTestRawSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestRawSink(n);
    }

    DataKindTestRawSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindRawSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Raw Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindRaw;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindRaw;
    }
};

// An image input asking to take raw through an adapter: the engine has no raw adapter to grant.
class DataKindTestRawAdapterSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestRawAdapterSink(n);
    }

    DataKindTestRawAdapterSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindRawAdapterSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Raw Adapter Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual bool inputAcceptsDataKindViaAdapter(int /*inputNb*/,
                                                DataKindEnum kind) const OVERRIDE WARN_UNUSED_RETURN
    {
        return kind == eDataKindRaw;
    }
};

// Three image-or-deep inputs in the order the preferred-input passes rank them, so a deep
// upstream shows which pass picked: Plain (image only) is the kind-blind choice, Adapted takes
// deep through the deep-to-image adapter, and Deep declares deep.
class DataKindTestAdapterChoice
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestAdapterChoice(n);
    }

    DataKindTestAdapterChoice(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindAdapterChoice;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Adapter Choice";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return (inputNb == 0) ? "Plain" : ((inputNb == 1) ? "Adapted" : "Deep");
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 3;
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    virtual DataKindEnum getInputDataKind(int inputNb) const OVERRIDE WARN_UNUSED_RETURN
    {
        return (inputNb == 2) ? eDataKindDeep : eDataKindImage;
    }

    virtual bool inputAcceptsDataKindViaAdapter(int inputNb,
                                                DataKindEnum kind) const OVERRIDE WARN_UNUSED_RETURN
    {
        return (inputNb == 1) && (kind == eDataKindDeep);
    }
};

class DataKindTestGeometrySource
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestGeometrySource(n);
    }

    DataKindTestGeometrySource(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindGeometrySource;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Geometry Source";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual int getNInputs() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindGeometry;
    }
};

class DataKindTestGeometrySink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestGeometrySink(n);
    }

    DataKindTestGeometrySink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindGeometrySink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Geometry Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindGeometry;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindGeometry;
    }
};

class DataKindTestSceneSink
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new DataKindTestSceneSink(n);
    }

    DataKindTestSceneSink(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDDataKindSceneSink;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Data Kind Scene Sink";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindScene;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindScene;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Tests_DataKindTestEffect_h
