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

#ifndef NATRON_TESTS_SLOWSCENEPAYLOADS_H
#define NATRON_TESTS_SLOWSCENEPAYLOADS_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <chrono>
#include <functional>
#include <sstream>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/ScenePayload.h"

namespace SlowSceneTest {
typedef std::chrono::steady_clock Clock;

const std::chrono::milliseconds kCancelBound(500);
// Twice the bound, so that an abort lands well inside the build however the machine's speed varies.
const std::chrono::milliseconds kMinCompose(1000);
const std::chrono::milliseconds kAbortAfter(20);
const std::chrono::seconds kTimeout(120);
const int kFirstArcs = 1024;
const int kMaxArcs = 1 << 19;
const int kGeosPerArc = 4;

inline long long
toMs(Clock::duration duration)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

inline bool
waitUntil(const std::function<bool()>& condition)
{
    const Clock::time_point deadline = Clock::now() + kTimeout;

    while (!condition()) {
        if (Clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return true;
}

// In-memory /World/P_<i> prims, each with a payload arc to its own prim of one content layer, as
// many as it takes for a LoadAll stage to compose them in at least kMinCompose on this machine.
class SlowPayloads {
public:
    static const SlowPayloads& get()
    {
        // Leaked: its layers must not be destroyed after OpenUSD's own statics.
        static const SlowPayloads* payloads = new SlowPayloads;

        return *payloads;
    }

    NATRON_NAMESPACE::ScenePayload payload;
    int arcs;
    Clock::duration composeTime;

    std::string describe() const
    {
        std::ostringstream text;

        text << arcs << " payload arcs compose in " << toMs(composeTime) << " ms, under the " << kMinCompose.count()
             << " ms the abort tests need to abort mid-build";

        return text.str();
    }

    // Whether stage composes every arc's payload.
    ::testing::AssertionResult isComplete(const PXR_NS::UsdStageRefPtr& stage) const
    {
        if (!stage) {
            return ::testing::AssertionFailure() << "no stage";
        }
        for (int i : { 0, arcs / 2, arcs - 1 }) {
            const std::string path = "/World/P_" + std::to_string(i);
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
            if (!prim || !prim.IsLoaded()) {
                return ::testing::AssertionFailure() << path << " is not loaded";
            }
            if (!stage->GetPrimAtPath(PXR_NS::SdfPath(path + "/Geo_" + std::to_string(kGeosPerArc - 1)))) {
                return ::testing::AssertionFailure() << path << " lacks its payload's prims";
            }
        }

        return ::testing::AssertionSuccess();
    }

    /**
     * The same arcs as files in dir, for a node that reads a scene from disk: slow_root.usda, with
     * a camera at /World/Cam with a lens, whose arcs name slow_content.usda beside it. Parsing the content
     * only adds to the compose. Returns the root's path, empty when a file cannot be written.
     **/
    std::string writeFiles(const std::string& dir) const
    {
        const std::string contentPath = dir + "/slow_content.usda";
        const std::string rootPath = dir + "/slow_root.usda";
        const PXR_NS::SdfLayerRefPtr content = PXR_NS::SdfLayer::CreateNew(contentPath);
        const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateNew(rootPath);
        if (!content || !root) {
            return std::string();
        }
        authorArcs(content, root, "./slow_content.usda", arcs);
        {
            const PXR_NS::SdfPrimSpecHandle world = root->GetPrimAtPath(PXR_NS::SdfPath("/World"));
            const PXR_NS::SdfPrimSpecHandle camera = PXR_NS::SdfPrimSpec::New(world, "Cam", PXR_NS::SdfSpecifierDef, "Camera");
            const PXR_NS::SdfPrimSpecHandle lens = camera ? PXR_NS::SdfPrimSpec::New(camera, "lens", PXR_NS::SdfSpecifierDef, "NatronLens") : PXR_NS::SdfPrimSpecHandle();
            if (!lens) {
                return std::string();
            }
            PXR_NS::SdfAttributeSpec::New(lens, "model", PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityUniform)->SetDefaultValue(PXR_NS::VtValue(PXR_NS::TfToken("nuke")));
            PXR_NS::SdfAttributeSpec::New(lens, "parameters:k1", PXR_NS::SdfValueTypeNames->Float)->SetDefaultValue(PXR_NS::VtValue(-0.05f));
        }
        if (!content->Save() || !root->Save()) {
            return std::string();
        }

        return rootPath;
    }

private:
    SlowPayloads()
        : arcs(kFirstArcs)
        , composeTime(Clock::duration::zero())
    {
        for (U64 attempt = 1;; ++attempt) {
            _content = PXR_NS::SdfLayer::CreateAnonymous("slow_content.usda");
            _root = PXR_NS::SdfLayer::CreateAnonymous("slow_root.usda");
            authorArcs(_content, _root, _content->GetIdentifier(), arcs);
            payload = NATRON_NAMESPACE::SceneOps::appendLayer(NATRON_NAMESPACE::ScenePayload(), _root, 0x9650000 + attempt);
            const Clock::time_point start = Clock::now();
            {
                NATRON_NAMESPACE::SceneStage stage(PXR_NS::UsdStage::LoadAll);
                stage.sync(payload);
                composeTime = Clock::now() - start;
            }
            if ((composeTime >= kMinCompose) || (arcs >= kMaxArcs)) {
                break;
            }
            arcs *= 2;
        }
    }

    static void authorArcs(const PXR_NS::SdfLayerRefPtr& content,
                           const PXR_NS::SdfLayerRefPtr& root,
                           const std::string& contentAsset,
                           int count)
    {
        PXR_NS::SdfChangeBlock block;
        const PXR_NS::SdfPrimSpecHandle world = PXR_NS::SdfPrimSpec::New(root, "World", PXR_NS::SdfSpecifierDef, "Xform");
        for (int i = 0; i < count; ++i) {
            const std::string name = "P_" + std::to_string(i);
            const PXR_NS::SdfPrimSpecHandle target = PXR_NS::SdfPrimSpec::New(content, name, PXR_NS::SdfSpecifierDef, "Xform");
            for (int g = 0; g < kGeosPerArc; ++g) {
                const PXR_NS::SdfPrimSpecHandle geo = PXR_NS::SdfPrimSpec::New(target, "Geo_" + std::to_string(g), PXR_NS::SdfSpecifierDef, "Cube");
                const PXR_NS::SdfAttributeSpecHandle size = PXR_NS::SdfAttributeSpec::New(geo, "size", PXR_NS::SdfValueTypeNames->Double);
                size->SetDefaultValue(PXR_NS::VtValue(1. + g));
            }
            const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfPrimSpec::New(world, name, PXR_NS::SdfSpecifierDef, "Xform");
            prim->GetPayloadList().Prepend(PXR_NS::SdfPayload(contentAsset, PXR_NS::SdfPath("/" + name)));
        }
    }

    PXR_NS::SdfLayerRefPtr _content;
    PXR_NS::SdfLayerRefPtr _root;
};
} // namespace SlowSceneTest

#endif // NATRON_TESTS_SLOWSCENEPAYLOADS_H
