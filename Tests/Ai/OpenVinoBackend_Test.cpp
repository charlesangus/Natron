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

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/OpenVinoBackend.h"
#include "Engine/Ai/Tensor.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

/**
 * @brief An OpenVINO backend, created once, independently of the Preferences "AI Enabled" switch
 * that InferenceBackend::openvino() obeys, so sessions opened through it share the cache.
 **/
const std::shared_ptr<const InferenceBackend>&
openVinoBackend()
{
    static const std::shared_ptr<const InferenceBackend> created = std::make_shared<const OpenVinoBackend>();

    return created;
}

// Arbitrary float32 values, distinct per element.
Tensor
rampImage(int64_t height,
          int64_t width)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = 0.001f * (float)i - 1.7f + 1e-7f * (float)(i * i % 13);
    }

    return t;
}

} // namespace

TEST(OpenVinoBackendTest, ReportsItselfAndTheCpu)
{
    const std::shared_ptr<const InferenceBackend>& backend = openVinoBackend();

    ASSERT_TRUE(backend->available()) << backend->unavailableReason();
    EXPECT_EQ(0u, backend->name().find("OpenVINO ")) << backend->name();
    EXPECT_EQ(std::vector<AiDeviceEnum> { eAiDeviceCpu }, backend->devices());
    EXPECT_EQ("cpu", backend->deviceGateKey(eAiDeviceCpu, 0));
    const std::vector<std::string> providers = backend->detectedProviders();
    ASSERT_EQ(1u, providers.size());
    EXPECT_EQ(0u, providers[0].find("OpenVINO ")) << providers[0];
    EXPECT_NE(std::string::npos, providers[0].find(" CPU")) << providers[0];
}

TEST(OpenVinoBackendTest, Float32IdentityIsExact)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = InferenceSession::open(AiTest::modelPath("identity.onnx"), AiTest::cpuOptions(), openVinoBackend());

    ASSERT_TRUE(bool(session));
    EXPECT_EQ(eAiDeviceCpu, session->device());
    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_EQ("image", session->inputs()[0].name);
    EXPECT_FALSE(session->inputs()[0].float16);
    const std::vector<int64_t> declaredShape { 1, 3, -1, -1 };
    EXPECT_EQ(declaredShape, session->inputs()[0].shape);
    ASSERT_EQ(1u, session->outputs().size());
    EXPECT_EQ("output", session->outputs()[0].name);

    const Tensor in = rampImage(7, 5);
    const Tensor out = session->run(in);
    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}
