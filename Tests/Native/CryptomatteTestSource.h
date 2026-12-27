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

#ifndef NATRON_TESTS_NATIVE_CRYPTOMATTETESTSOURCE_H
#define NATRON_TESTS_NATIVE_CRYPTOMATTETESTSOURCE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Plugin.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

#define kCryptomatteTestSourceID "net.natron.test.CryptomatteSource"
#define kCryptomatteTestSourceParamScenario "scenario"

NATRON_NAMESPACE_ENTER

namespace CryptomatteTest {
const int kWidth = 16;
const int kHeight = 8;

// What the source's metadata describes. Its layers are the same in every scenario.
enum Scenario {
    eScenarioNoMetadata = 0,
    eScenarioObject = 1, // CryptoObject with a manifest
    eScenarioObjectNoManifest = 2, // CryptoObject without one
    eScenarioObjectAndMaterial = 3, // CryptoObject and CryptoMaterial, both with manifests
};

const char* const kAlpha = "chars/alpha";
const char* const kBeta = "chars/beta";
const char* const kGamma = "props/gamma";
const char* const kRed = "mat/red";
const char* const kBlue = "mat/blue";

const char* const kObjectSet = "CryptoObject";
const char* const kMaterialSet = "CryptoMaterial";

inline const float*
sourceColour()
{
    static const float rgba[4] = { 0.25f, 0.5f, 0.75f, 1.f };

    return rgba;
}

struct Rank {
    std::uint32_t id = 0;
    float coverage = 0.f;
};

inline std::uint32_t
idOf(const char* name)
{
    return CryptomatteSupport::hashName(name);
}

/**
 * @brief The four object ranks at column x, in rank order: alpha fills x < 6 and beta x > 7;
 * columns 6 and 7 are edges the two share; column 10 gives a quarter of its coverage to gamma in
 * the third rank, so that rank sits in the second layer.
 **/
inline void
objectRanks(int x,
            Rank* ranks)
{
    for (int r = 0; r < 4; ++r) {
        ranks[r] = Rank();
    }
    if (x < 6) {
        ranks[0] = Rank { idOf(kAlpha), 1.f };
    } else if (x == 6) {
        ranks[0] = Rank { idOf(kAlpha), 0.6f };
        ranks[1] = Rank { idOf(kBeta), 0.4f };
    } else if (x == 7) {
        ranks[0] = Rank { idOf(kBeta), 0.7f };
        ranks[1] = Rank { idOf(kAlpha), 0.3f };
    } else if (x == 10) {
        ranks[0] = Rank { idOf(kBeta), 0.75f };
        ranks[2] = Rank { idOf(kGamma), 0.25f };
    } else {
        ranks[0] = Rank { idOf(kBeta), 1.f };
    }
}

// The two material ranks at column x: red on the left half, blue on the right.
inline void
materialRanks(int x,
              Rank* ranks)
{
    ranks[0] = Rank { idOf((x < kWidth / 2) ? kRed : kBlue), 1.f };
    ranks[1] = Rank();
}

inline ImageLayerDesc
rankLayer(const std::string& set,
          int number)
{
    const std::string id = set + ((number < 10) ? "0" : "") + std::to_string(number);

    return ImageLayerDesc(id, std::vector<std::string> { "id0", "cov0", "id1", "cov1" });
}

inline std::string
manifestOf(const std::vector<const char*>& names)
{
    std::string json = "{";

    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i > 0) {
            json += ",";
        }
        json += "\"" + std::string(names[i]) + "\":\"" + CryptomatteSupport::formatHash(idOf(names[i])) + "\"";
    }

    return json + "}";
}

inline void
describeSet(ImageMetadata* metadata,
            const std::string& key,
            const std::string& name,
            const std::string& manifest)
{
    const std::string prefix = "exr/cryptomatte/" + key + "/";

    metadata->setString(prefix + "name", name);
    metadata->setString(prefix + "hash", "MurmurHash3_32");
    metadata->setString(prefix + "conversion", "uint32_to_float32");
    if (!manifest.empty()) {
        metadata->setString(prefix + "manifest", manifest);
    }
}

inline ImageMetadata
scenarioMetadata(int scenario)
{
    ImageMetadata metadata;
    const std::string objects = manifestOf({ kAlpha, kBeta, kGamma });

    switch (scenario) {
    case eScenarioObject:
        describeSet(&metadata, "1a2b3c4", kObjectSet, objects);
        break;
    case eScenarioObjectNoManifest:
        describeSet(&metadata, "1a2b3c4", kObjectSet, std::string());
        break;
    case eScenarioObjectAndMaterial:
        describeSet(&metadata, "1a2b3c4", kObjectSet, objects);
        describeSet(&metadata, "5d6e7f8", kMaterialSet, manifestOf({ kRed, kBlue }));
        break;
    default:
        break;
    }

    return metadata;
}

/**
 * @brief A 16x8 source: a constant RGBA, CryptoObject00 and CryptoObject01 holding objectRanks(),
 * and CryptoMaterial00 holding materialRanks(), with the metadata of the scenario knob.
 **/
class CryptomatteTestSource
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new CryptomatteTestSource(n);
    }

    explicit CryptomatteTestSource(NodePtr n)
        : NativeEffectBase(n)
    {
        setSupportsRenderScaleMaybe(eSupportsNo);
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *rod = RectD(0., 0., kWidth, kHeight);

        return eStatusOK;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = kCryptomatteTestSourceID,
        .label = "Test Cryptomatte Source",
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        KnobPagePtr page = createKnob<KnobPage>(std::string("Controls"));
        KnobIntPtr scenario = createKnob<KnobInt>(std::string("Scenario"));
        scenario->setName(kCryptomatteTestSourceParamScenario);
        scenario->setAnimationEnabled(false);
        scenario->setDefaultValue(eScenarioObject);
        page->addKnob(scenario);
        _scenario = scenario;
    }

    virtual StatusEnum getPreferredMetadataAt(double /*time*/,
                                              ViewIdx /*view*/,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        metadata.setNComps(-1, 4);
        metadata.setBitDepth(-1, eImageBitDepthFloat);

        return eStatusOK;
    }

    virtual ImageMetadata deriveOutputMetadata(double /*time*/,
                                               ViewIdx /*view*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        KnobIntPtr scenario = _scenario.lock();

        return scenarioMetadata(scenario ? scenario->getValue() : (int)eScenarioObject);
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL
    {
        std::list<ImageLayerDesc>& produced = (*comps)[-1];

        produced.clear();
        produced.push_back(ImageLayerDesc::getRGBAComponents());
        produced.push_back(rankLayer(kObjectSet, 0));
        produced.push_back(rankLayer(kObjectSet, 1));
        produced.push_back(rankLayer(kMaterialSet, 0));
        *passThroughTime = time;
        *passThroughView = view;
        *passThroughInputNb = -1;
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            const ImagePtr& image = it->second;
            if (!image) {
                continue;
            }
            if (image->getBitDepth() != eImageBitDepthFloat) {
                return eStatusFailed;
            }
            const std::string& layerID = it->first.getLayerID();
            const int nComps = (int)image->getComponentsCount();
            Image::WriteAccess access(image.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float values[4] = { 0.f, 0.f, 0.f, 0.f };
                    if ((x >= 0) && (x < kWidth) && (y >= 0) && (y < kHeight)) {
                        Rank ranks[4];
                        int first = -1;
                        if (layerID == rankLayer(kObjectSet, 0).getLayerID()) {
                            objectRanks(x, ranks);
                            first = 0;
                        } else if (layerID == rankLayer(kObjectSet, 1).getLayerID()) {
                            objectRanks(x, ranks);
                            first = 2;
                        } else if (layerID == rankLayer(kMaterialSet, 0).getLayerID()) {
                            materialRanks(x, ranks);
                            first = 0;
                        }
                        if (first >= 0) {
                            for (int r = 0; r < 2; ++r) {
                                values[2 * r] = CryptomatteSupport::hashToFloat(ranks[first + r].id);
                                values[2 * r + 1] = ranks[first + r].coverage;
                            }
                        } else {
                            for (int c = 0; c < 4; ++c) {
                                values[c] = sourceColour()[c];
                            }
                        }
                    }
                    float* pixel = reinterpret_cast<float*>(access.pixelAt(x, y));
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    for (int c = 0; c < nComps && c < 4; ++c) {
                        pixel[c] = values[(nComps == 1) ? 3 : c];
                    }
                }
            }
        }

        return eStatusOK;
    } // render

    KnobIntWPtr _scenario;
};

/**
 * @brief Registers CryptomatteTestSource with the application's plug-ins, once per process.
 **/
inline void
registerCryptomatteTestSourceOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(CryptomatteTestSource::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;
        functions.insert(std::make_pair("BuildEffect", (void (*)())&CryptomatteTestSource::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);
        Plugin* p = appPTR->registerPlugin(QString(), QStringList(QString::fromUtf8("Other")), QString::fromUtf8(node->getPluginID().c_str()),
                                           QString::fromUtf8(node->getPluginLabel().c_str()), QString(), QStringList(), node->isReader(), node->isWriter(), binary, false,
                                           node->getMajorVersion(), node->getMinorVersion(), false);
        // Registered after AppManager::load(), so the label the script name is made from was
        // never assigned.
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
        p->setOpenGLRenderSupport(node->supportsOpenGLRender());
    });
}
} // namespace CryptomatteTest

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_NATIVE_CRYPTOMATTETESTSOURCE_H
