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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#ifdef emit
#define NATRON_SHADERVIEWVALUES_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_SHADERVIEWVALUES_TEST_RESTORE_EMIT
#undef NATRON_SHADERVIEWVALUES_TEST_RESTORE_EMIT
#define emit
#endif

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"

NATRON_NAMESPACE_USING

/*
 * Each renderer's way to put a shader's value in its colour output exactly: scene-linear and unlit,
 * negatives and values above 1 included. A unit quad fills an orthographic frame and shows
 * kConstant and a (u, v, 0) ramp through an emission wrapper of each target.
 *
 * Cycles: an emission closure adds its colour with no clamp, so one pass is exact. Its AOV output
 * node has no output, so a material cannot reach it.
 * MoonRay: DwaEmissiveMaterial and the DwaBase emission MaterialX surface_unlit maps to floor the
 * emission at zero, so a value shows as its positive part minus that of its negation, two passes.
 * Storm: the preview surface adds its emissive colour to light the scene does not have, and a
 * surface with only a uniform_edf outputs that emission; both are exact to the half floats Storm
 * renders to. Storm's MaterialX code assigns environment uniforms that MaterialX declares only for
 * lit surfaces, so a surface_unlit fails to compile there.
 */

namespace {
using ShaderRenderTestUtils::ShaderRender;

const int kValuesSize = 16;
const float kConstant[3] = { -0.5f, 0.25f, 4.f };
const float kExact = 1e-4f;
// A half float rounds to 11 significant bits.
const float kHalfRelative = 1.f / 1024.f;

// The quad overhangs the frame so that no pixel centre lies near an edge, and its st is its
// position, so the frame spans st 0 to 1. An orthographic aperture is in tenths of a scene unit:
// 10 frames the unit square.
const char* const kQuadScene = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Plane"
    {
        float3[] extent = [(-1, -1, 0), (2, 2, 0)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (
            interpolation = "vertex"
        )
        point3f[] points = [(-1, -1, 0), (2, -1, 0), (2, 2, 0), (-1, 2, 0)]
        texCoord2f[] primvars:st = [(-1, -1), (2, -1), (2, 2), (-1, 2)] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
    }

    def Camera "Cam"
    {
        float2 clippingRange = (0.1, 100)
        float horizontalAperture = 10
        token projection = "orthographic"
        float verticalAperture = 10
        double3 xformOp:translate = (0.5, 0.5, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
)";

void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS")
        && (access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

bool
glOrSkip()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return true;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::string(require) == "1")) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";
    } else {
        std::printf("[  SKIPPED ] %s\n", error.c_str());
    }

    return false;
}

// The RGB of every pixel, rows from the bottom.
typedef std::vector<float> RGBImage;

RGBImage
rgbOf(const ShaderRender& render)
{
    RGBImage ret;
    const std::size_t count = render.rgba.pixels.size() / 4;
    ret.reserve(count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        for (int c = 0; c < 3; ++c) {
            ret.push_back(render.rgba.pixels[i * 4 + c]);
        }
    }

    return ret;
}

RGBImage
constantImage(const float value[3])
{
    RGBImage ret;
    for (int i = 0; i < kValuesSize * kValuesSize; ++i) {
        ret.insert(ret.end(), value, value + 3);
    }

    return ret;
}

// The st at each pixel centre.
RGBImage
rampImage()
{
    RGBImage ret;
    for (int y = 0; y < kValuesSize; ++y) {
        for (int x = 0; x < kValuesSize; ++x) {
            ret.push_back((x + 0.5f) / kValuesSize);
            ret.push_back((y + 0.5f) / kValuesSize);
            ret.push_back(0.f);
        }
    }

    return ret;
}

RGBImage
difference(const RGBImage& a,
           const RGBImage& b)
{
    RGBImage ret(a.size(), 0.f);
    for (std::size_t i = 0; (i < a.size()) && (i < b.size()); ++i) {
        ret[i] = a[i] - b[i];
    }

    return ret;
}

// Every channel within absolute + relative * |expected| of expected; the first misses are listed.
void
expectValues(const RGBImage& actual,
             const RGBImage& expected,
             float relative,
             const std::string& what)
{
    ASSERT_EQ(expected.size(), actual.size()) << what;
    int misses = 0;
    std::ostringstream first;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const float tolerance = kExact + relative * std::fabs(expected[i]);
        if (!(std::fabs(actual[i] - expected[i]) <= tolerance)) {
            if (misses < 6) {
                const std::size_t pixel = i / 3;
                first << " (" << (pixel % kValuesSize) << ", " << (pixel / kValuesSize) << ")." << "rgb"[i % 3]
                      << " is " << actual[i] << ", not " << expected[i] << ";";
            }
            ++misses;
        }
    }
    EXPECT_EQ(0, misses) << what << ":" << first.str();
}

class StormValuesBase
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    StormValuesBase()
        : ShaderRenderTest(kRenderDelegateStormId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return std::map<std::string, PXR_NS::VtValue>();
    }
};

template <class Base>
class ValuesTest
    : public Base {
protected:
    // The graph rendering the builder's material on the quad; false after a gtest failure.
    bool buildQuad()
    {
        EXPECT_TRUE(_dir.isValid());
        if (!_dir.isValid()) {
            return false;
        }
        const QString path = _dir.path() + QString::fromUtf8("/quad.usda");
        {
            QFile file(path);
            const QByteArray scene(kQuadScene);
            EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
            if (!file.isOpen() || (file.write(scene) != (qint64)scene.size())) {
                ADD_FAILURE() << "could not write " << path.toStdString();

                return false;
            }
        }
        _fixture = path.toStdString();
        this->_size = kValuesSize;

        return this->buildGraph(_fixture.c_str(), ShaderRenderTestUtils::kPlane);
    }

    // The RGB of a render with no warning; empty after a gtest failure.
    RGBImage renderRGB(const std::string& what)
    {
        ShaderRender out;
        if (!this->render(&out)) {
            ADD_FAILURE() << what << " did not render";

            return RGBImage();
        }
        EXPECT_TRUE(out.warning.empty()) << what << ": " << out.warning;

        return rgbOf(out);
    }

    // A MaterialX node of the builder set to its variant type, or to its first for an empty type.
    NodePtr mtlx(const std::string& node,
                 const std::string& type)
    {
        NodePtr created = this->shader(mtlxPluginId(std::string(), node));
        if (!created || type.empty()) {
            return created;
        }
        NetworkNode* effect = shaderEffect(created);
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }
        ADD_FAILURE() << node << " has no " << type << " variant";

        return NodePtr();
    }

    // A surface_unlit of emission 1 on the MaterialX surface terminal; null after a gtest failure.
    NodePtr mtlxUnlit()
    {
        NodePtr unlit = mtlx("surface_unlit", std::string());
        if (!unlit || !this->set(unlit, "emission", { 1. }) || !this->connectTerminal(unlit, std::string(), "mtlx_surface")) {
            return NodePtr();
        }

        return unlit;
    }

    // texcoord as a colour on the emission colour of unlit.
    bool mtlxRamp(const NodePtr& unlit)
    {
        NodePtr texcoord = mtlx("texcoord", "vector2");
        NodePtr convert = mtlx("convert", "vector2_color3");

        return texcoord && convert && this->connect(texcoord, std::string(), convert, "in")
            && this->connect(convert, std::string(), unlit, "emission_color");
    }

    QTemporaryDir _dir;
    std::string _fixture;
};
} // anon namespace

class ShaderViewValuesCyclesTest
    : public ValuesTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(1);
        // The film filter jitters the sample over its width; this narrow, it samples the pixel
        // centre, where the ramp has its expected value.
        settings["cycles:film:filter_width"] = PXR_NS::VtValue(1e-3f);
        settings["cycles:film:exposure"] = PXR_NS::VtValue(1.f);
        settings["cycles:integrator:sample_clamp_direct"] = PXR_NS::VtValue(0.f);

        return settings;
    }

    // A cycles_emission of strength 1 on the surface terminal; null after a gtest failure.
    NodePtr emission()
    {
        NodePtr node = shader("cycles_emission");
        if (!node || !set(node, "strength", { 1. }) || !connectTerminal(node, "emission", "cycles_surface")) {
            return NodePtr();
        }

        return node;
    }
};

class ShaderViewValuesMoonRayTest
    : public ValuesTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTestUtils::pixelSamples(1);
        // A box this narrow samples the pixel centre, where the ramp has its expected value.
        settings["moonray:sceneVariable:pixel_filter"] = PXR_NS::VtValue(PXR_NS::TfToken("box"));
        settings["moonray:sceneVariable:pixel_filter_width"] = PXR_NS::VtValue(1e-3f);
        settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(1);

        return settings;
    }

    // MaterialX through MoonRay also needs its ND_* shader classes installed.
    static bool mtlxOrSkip()
    {
        if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
            return false;
        }
        if (mtlxMoonRayInstalledShaderClasses().empty()) {
            const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
            if (require && (std::string(require) == "1")) {
                ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but RDL2_DSO_PATH holds no MoonRay ND_* shader";
            } else {
                std::printf("[  SKIPPED ] RDL2_DSO_PATH holds no MoonRay ND_* shader\n");
            }

            return false;
        }

        return true;
    }

    // A DwaEmissiveMaterial on the surface terminal whose emission is kConstant times the
    // OpMap's op2, set by setScale(); null after a gtest failure.
    NodePtr scaledEmissive()
    {
        NodePtr material = shader("DwaEmissiveMaterial");
        _scale = shader("OpMap");
        if (!material || !_scale) {
            return NodePtr();
        }
        const bool built = set(_scale, "operation", { 2. }) && set(_scale, "op1", { kConstant[0], kConstant[1], kConstant[2] })
            && setScale(1.) && connect(_scale, "out", material, "emission")
            && connectTerminal(material, "out", "moonray_surface");

        return built ? material : NodePtr();
    }

    bool setScale(double scale)
    {
        return set(_scale, "op2", { scale, scale, scale });
    }

    // The MaterialX twin of scaledEmissive(): kConstant times a multiply's in2 on a surface_unlit.
    NodePtr scaledUnlit()
    {
        NodePtr unlit = mtlxUnlit();
        _scale = mtlx("multiply", "color3FA");
        if (!unlit || !_scale) {
            return NodePtr();
        }
        const bool built = set(_scale, "in1", { kConstant[0], kConstant[1], kConstant[2] }) && setMtlxScale(1.)
            && connect(_scale, std::string(), unlit, "emission_color");

        return built ? unlit : NodePtr();
    }

    bool setMtlxScale(double scale)
    {
        return set(_scale, "in2", { scale });
    }

    NodePtr _scale;
};

class ShaderViewValuesStormTest
    : public ValuesTest<StormValuesBase> {
protected:
    // A uniform_edf on the edf of a surface on the MaterialX surface terminal, the wrapper the
    // ShaderView authors for Storm; null after a gtest failure.
    NodePtr mtlxEmission()
    {
        NodePtr edf = mtlx("uniform_edf", std::string());
        NodePtr surface = mtlx("surface", std::string());
        if (!edf || !surface || !this->connect(edf, std::string(), surface, "edf")
            || !this->connectTerminal(surface, std::string(), "mtlx_surface")) {
            return NodePtr();
        }

        return edf;
    }

    // texcoord as a colour on the colour of edf.
    bool mtlxEmissionRamp(const NodePtr& edf)
    {
        NodePtr texcoord = mtlx("texcoord", "vector2");
        NodePtr convert = mtlx("convert", "vector2_color3");

        return texcoord && convert && this->connect(texcoord, std::string(), convert, "in")
            && this->connect(convert, std::string(), edf, "color");
    }
};

TEST_F(ShaderViewValuesCyclesTest, TheAovOutputNodeHasNoOutputToView)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr aov = shader("cycles_aov_output");
    ASSERT_TRUE(aov && shaderEffect(aov));
    EXPECT_TRUE(shaderEffect(aov)->getOutputPorts().empty());
}

TEST_F(ShaderViewValuesCyclesTest, EmissionShowsExactConstants)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr node = emission();
    ASSERT_TRUE(node && set(node, "color", { kConstant[0], kConstant[1], kConstant[2] }));
    expectValues(renderRGB("emission"), constantImage(kConstant), 0.f, "cycles_emission of kConstant");
}

TEST_F(ShaderViewValuesCyclesTest, EmissionShowsTheExactRamp)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr node = emission();
    NodePtr coordinates = shader("cycles_texture_coordinate");
    ASSERT_TRUE(node && coordinates && connect(coordinates, "UV", node, "color"));
    expectValues(renderRGB("ramp"), rampImage(), 0.f, "cycles_emission of UV");
}

TEST_F(ShaderViewValuesCyclesTest, MtlxUnlitShowsExactConstants)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr unlit = mtlxUnlit();
    ASSERT_TRUE(unlit && set(unlit, "emission_color", { kConstant[0], kConstant[1], kConstant[2] }));
    expectValues(renderRGB("unlit"), constantImage(kConstant), 0.f, "surface_unlit of kConstant in Cycles");
}

TEST_F(ShaderViewValuesCyclesTest, MtlxUnlitShowsTheExactRamp)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr unlit = mtlxUnlit();
    ASSERT_TRUE(unlit && mtlxRamp(unlit));
    expectValues(renderRGB("ramp"), rampImage(), 0.f, "surface_unlit of texcoord in Cycles");
}

TEST_F(ShaderViewValuesMoonRayTest, DwaEmissiveFloorsNegatives)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    ASSERT_TRUE(bool(scaledEmissive()));
    const float floored[3] = { 0.f, kConstant[1], kConstant[2] };
    expectValues(renderRGB("emissive"), constantImage(floored), 0.f, "DwaEmissiveMaterial of kConstant");
}

TEST_F(ShaderViewValuesMoonRayTest, DwaEmissiveShowsExactConstantsInTwoPasses)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    ASSERT_TRUE(bool(scaledEmissive()));
    const RGBImage positive = renderRGB("positive pass");
    ASSERT_TRUE(setScale(-1.));
    const RGBImage negative = renderRGB("negative pass");
    expectValues(difference(positive, negative), constantImage(kConstant), 0.f, "DwaEmissiveMaterial of kConstant less that of -kConstant");
}

TEST_F(ShaderViewValuesMoonRayTest, DwaEmissiveShowsTheExactRamp)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr material = shader("DwaEmissiveMaterial");
    NodePtr st = shader("AttributeMap");
    // Map type 2 is the texture st.
    ASSERT_TRUE(material && st && set(st, "map_type", { 2. }) && connect(st, "out", material, "emission")
                && connectTerminal(material, "out", "moonray_surface"));
    expectValues(renderRGB("ramp"), rampImage(), 0.f, "DwaEmissiveMaterial of the texture st");
}

TEST_F(ShaderViewValuesMoonRayTest, MtlxUnlitFloorsNegatives)
{
    if (!mtlxOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    ASSERT_TRUE(bool(scaledUnlit()));
    const float floored[3] = { 0.f, kConstant[1], kConstant[2] };
    expectValues(renderRGB("unlit"), constantImage(floored), 0.f, "surface_unlit of kConstant in MoonRay");
}

TEST_F(ShaderViewValuesMoonRayTest, MtlxUnlitShowsExactConstantsInTwoPasses)
{
    if (!mtlxOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    ASSERT_TRUE(bool(scaledUnlit()));
    const RGBImage positive = renderRGB("positive pass");
    ASSERT_TRUE(setMtlxScale(-1.));
    const RGBImage negative = renderRGB("negative pass");
    expectValues(difference(positive, negative), constantImage(kConstant), 0.f, "surface_unlit of kConstant less that of -kConstant in MoonRay");
}

TEST_F(ShaderViewValuesMoonRayTest, MtlxUnlitShowsTheExactRamp)
{
    if (!mtlxOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr unlit = mtlxUnlit();
    ASSERT_TRUE(unlit && mtlxRamp(unlit));
    expectValues(renderRGB("ramp"), rampImage(), 0.f, "surface_unlit of texcoord in MoonRay");
}

// The preview surface has no node that carries a float2 to a colour, so its ramp is MaterialX's.
TEST_F(ShaderViewValuesStormTest, PreviewEmissiveShowsExactConstants)
{
    if (!glOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr surface = shader("preview_UsdPreviewSurface");
    ASSERT_TRUE(surface && set(surface, "diffuseColor", { 0., 0., 0. })
                && set(surface, "emissiveColor", { kConstant[0], kConstant[1], kConstant[2] })
                && connectTerminal(surface, "surface", "preview_surface"));
    expectValues(renderRGB("preview"), constantImage(kConstant), kHalfRelative, "UsdPreviewSurface emissiveColor of kConstant");
}

TEST_F(ShaderViewValuesStormTest, MtlxEmissionShowsExactConstants)
{
    if (!glOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr edf = mtlxEmission();
    ASSERT_TRUE(edf && set(edf, "color", { kConstant[0], kConstant[1], kConstant[2] }));
    expectValues(renderRGB("emission"), constantImage(kConstant), kHalfRelative, "surface with a uniform_edf of kConstant in Storm");
}

TEST_F(ShaderViewValuesStormTest, MtlxEmissionShowsTheExactRamp)
{
    if (!glOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildQuad());
    NodePtr edf = mtlxEmission();
    ASSERT_TRUE(edf && mtlxEmissionRamp(edf));
    expectValues(renderRGB("ramp"), rampImage(), kHalfRelative, "surface with a uniform_edf of texcoord in Storm");
}
