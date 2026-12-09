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

#include <pxr/usd/usdGeom/modelAPI.h>
#include <pxr/usd/usdGeom/subset.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AssetGalleryScan.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoGroup.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Scene/ComponentLayout.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDBakeLook.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentGeometryVariants.h"
#include "Engine/Nodes/Scene/USDComponentMaterial.h"
#include "Engine/Nodes/Scene/USDComponentOutput.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDVariant.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kSet = "#usda 1.0\n"
                         "def Xform \"set\"\n{\n"
                         "}\n";

// A MaterialX material, read as the "red" look's material.
const char* const kRedMaterial = "#usda 1.0\n"
                                 "def Material \"Red\"\n{\n"
                                 "    token outputs:mtlx:surface.connect = </Red/Surface.outputs:out>\n"
                                 "    def Shader \"Surface\"\n    {\n"
                                 "        uniform token info:id = \"ND_standard_surface_surfaceshader\"\n"
                                 "        color3f inputs:base_color = (0.8, 0.1, 0.1)\n"
                                 "        token outputs:out\n"
                                 "    }\n"
                                 "}\n";

const char* const kMaterialXId = "ND_standard_surface_surfaceshader";
const char* const kPreviewId = "UsdPreviewSurface";
const char* const kSubsetName = "sel";
const char* const kInstance = "/set/chair_01";

template <typename KNOB>
KNOB*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = getKnob<KnobString>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setChoice(const NodePtr& node,
          const char* name,
          const char* id)
{
    KnobChoice* knob = getKnob<KnobChoice>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValueFromID(id, 0);
}

void
setColour(const NodePtr& node,
          const char* name,
          double r,
          double g,
          double b)
{
    KnobColor* knob = getKnob<KnobColor>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(r, ViewSpec::all(), 0);
    knob->setValue(g, ViewSpec::all(), 1);
    knob->setValue(b, ViewSpec::all(), 2);
}

bool
startsWith(const std::string& text,
           const std::string& prefix)
{
    return text.compare(0, prefix.size(), prefix) == 0;
}

PXR_NS::SdfPath
firstMeshUnder(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& root)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(root));

    if (prim) {
        for (const PXR_NS::UsdPrim& descendant : PXR_NS::UsdPrimRange(prim)) {
            if (descendant.IsA<PXR_NS::UsdGeomMesh>()) {
                return descendant.GetPath();
            }
        }
    }

    return PXR_NS::SdfPath();
}

PXR_NS::UsdShadeMaterial
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);

    EXPECT_TRUE(bool(prim)) << path.GetString();

    return prim ? PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial() : PXR_NS::UsdShadeMaterial();
}

// The first shader of material that has shaderId, an invalid shader when there is none.
PXR_NS::UsdShadeShader
shaderWithId(const PXR_NS::UsdShadeMaterial& material,
             const char* shaderId)
{
    if (!material) {
        return PXR_NS::UsdShadeShader();
    }
    for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(material.GetPrim())) {
        const PXR_NS::UsdShadeShader shader(prim);
        PXR_NS::TfToken id;
        if (shader && shader.GetShaderId(&id) && (id.GetString() == shaderId)) {
            return shader;
        }
    }

    return PXR_NS::UsdShadeShader();
}

PXR_NS::GfVec3f
diffuseColour(const PXR_NS::UsdShadeMaterial& material)
{
    PXR_NS::GfVec3f colour(-1.f);
    const PXR_NS::UsdShadeShader shader = shaderWithId(material, kPreviewId);

    EXPECT_TRUE(static_cast<bool>(shader));
    if (shader) {
        const PXR_NS::UsdShadeInput input = shader.GetInput(PXR_NS::TfToken("diffuseColor"));
        EXPECT_TRUE(static_cast<bool>(input));
        if (input) {
            input.Get(&colour);
        }
    }

    return colour;
}

std::size_t
pointCount(const PXR_NS::UsdStageRefPtr& stage,
           const PXR_NS::SdfPath& meshPath)
{
    PXR_NS::VtVec3fArray points;
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(meshPath));

    EXPECT_TRUE(static_cast<bool>(mesh)) << meshPath.GetString();
    if (mesh) {
        mesh.GetPointsAttr().Get(&points);
    }

    return points.size();
}

// Everything the Asset Gallery's scan lists under root.
std::vector<AssetGalleryScan::AssetEntry>
scanLibrary(const QString& root)
{
    std::vector<AssetGalleryScan::AssetEntry> entries;
    std::atomic<bool> cancelled(false);
    const AssetGalleryScan::ScanReport report = AssetGalleryScan::scanRoot(root, QStringList(), cancelled, [&entries](std::vector<AssetGalleryScan::AssetEntry>&& batch) {
        entries.insert(entries.end(), batch.begin(), batch.end());
    });

    EXPECT_TRUE(report.errors.isEmpty()) << report.errors.join(QLatin1Char('\n')).toStdString();
    EXPECT_FALSE(report.cancelled);

    return entries;
}

std::vector<std::string>
relPathsOfKind(const std::vector<AssetGalleryScan::AssetEntry>& entries,
               AssetGalleryScan::AssetKind kind)
{
    std::vector<std::string> paths;

    for (const AssetGalleryScan::AssetEntry& entry : entries) {
        if (entry.kind == kind) {
            paths.push_back(entry.relPath.toStdString());
        }
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}
} // anonymous namespace

class ComponentBuilderTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static QString message(const NodePtr& node,
                           int* type)
    {
        QString text;

        *type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, type, false);
        }

        return text;
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    QString writeFile(const char* relativePath,
                      const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(relativePath));
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
        file.write(text);
        file.close();

        return path;
    }

    NodePtr reading(const char* relativePath,
                    const char* text)
    {
        const QString path = writeFile(relativePath, text);
        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        KnobFile* knob = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;

        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // A primitive with a one-face group, converted to USD under pathPrefix.
    NodePtr groupedGeometry(const char* primitive,
                            const char* pathPrefix)
    {
        NodePtr source = make(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr group = make(PLUGINID_NATRON_GEOGROUP);
        NodePtr toUSD = make(PLUGINID_NATRON_GEOTOUSD);

        EXPECT_TRUE(source && group && toUSD);
        if (!(source && group && toUSD)) {
            return NodePtr();
        }
        setChoice(source, kGeoPrimitiveParamType, primitive);
        setString(group, kGeoGroupParamGroupName, kSubsetName);
        setChoice(group, kGeoGroupParamGroupType, "primitives");
        KnobBool* usePattern = getKnob<KnobBool>(group, kGeoGroupParamUsePattern);
        EXPECT_TRUE(usePattern != NULL);
        if (usePattern) {
            usePattern->setValue(true);
        }
        setString(group, kGeoGroupParamPattern, "0");
        connectNodes(source, group, 0, true);
        connectNodes(group, toUSD, kGeoToUSDInputGeometry, true);
        setString(toUSD, kGeoToUSDParamPathPrefix, pathPrefix);

        return toUSD;
    }

    // groupedGeometry() as the geometry variant variantName, on the Proxy input too with proxy.
    // GeoToUSD defaults to a prefix named after the node, so variants sharing their prims need a
    // prefix of their own choosing.
    NodePtr geometryVariant(const char* primitive,
                            const char* variantName,
                            const char* pathPrefix = "/geo",
                            bool proxy = false)
    {
        NodePtr toUSD = groupedGeometry(primitive, pathPrefix);
        NodePtr proxyToUSD = proxy ? groupedGeometry(primitive, pathPrefix) : NodePtr();
        NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);

        EXPECT_TRUE(toUSD && component && (proxyToUSD || !proxy));
        if (!(toUSD && component && (proxyToUSD || !proxy))) {
            return NodePtr();
        }
        connectNodes(toUSD, component, kUSDComponentGeometryInputRender, true);
        if (proxyToUSD) {
            connectNodes(proxyToUSD, component, kUSDComponentGeometryInputProxy, true);
        }
        setString(component, kUSDComponentGeometryParamVariantName, variantName);

        return component;
    }

    // The first mesh under root in a geometry node's scene.
    PXR_NS::SdfPath meshOf(const NodePtr& geometry,
                           const char* root = "/ASSET/geo")
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  geometry->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        EXPECT_TRUE(bool(stage)) << error;

        return stage ? firstMeshUnder(stage, root) : PXR_NS::SdfPath();
    }

    NodePtr assign(const NodePtr& scene,
                   const NodePtr& material,
                   const std::string& pattern)
    {
        NodePtr node = make(PLUGINID_NATRON_USDASSIGNMATERIAL);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(scene, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(node->connectInput(material, kUSDAssignMaterialInputMaterial));
        setString(node, kUSDAssignMaterialParamPrimPattern, pattern);

        return node;
    }

    NodePtr previewSurface(const char* rootPrim,
                           double r,
                           double g,
                           double b)
    {
        NodePtr node = make(PLUGINID_NATRON_USDPREVIEWSURFACE);

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kSceneParamPrimPath, rootPrim);
            setColour(node, kUSDPreviewSurfaceParamDiffuseColor, r, g, b);
        }

        return node;
    }

    NodePtr materialVariant(const NodePtr& scene,
                            const NodePtr& look,
                            const char* variantName)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(scene, kUSDComponentMaterialInputScene));
        EXPECT_TRUE(node->connectInput(look, kUSDComponentMaterialInputLook));
        setString(node, kUSDComponentMaterialParamVariantName, variantName);

        return node;
    }

    QDir folder() const
    {
        return QDir(_dir.filePath(QString::fromUtf8("assets/chair")));
    }

    QString topFile() const
    {
        return folder().filePath(QString::fromUtf8("chair.usd"));
    }

    // Builds the publish graph: box and sphere geometry variants, a MaterialX "red" and a
    // UsdPreviewSurface "blue" material variant, the blue one binding the one-face subset to a
    // second material. Output writes to <test dir>/assets/chair/chair.usd with an automatic
    // thumbnail.
    void buildPublishGraph()
    {
        NodePtr box = geometryVariant("cube", "box");
        NodePtr sphere = geometryVariant("sphere", "sphere");
        ASSERT_TRUE(box && sphere);
        const PXR_NS::SdfPath boxMesh = meshOf(box);
        const PXR_NS::SdfPath sphereMesh = meshOf(sphere);
        ASSERT_FALSE(boxMesh.IsEmpty());
        ASSERT_EQ(boxMesh.GetString(), sphereMesh.GetString());
        _meshPath = boxMesh.GetString();
        _geoRelative = _meshPath.substr(std::string("/ASSET").size());

        NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
        ASSERT_TRUE(bool(variants));
        ASSERT_TRUE(variants->connectInput(box, 0));
        ASSERT_TRUE(variants->connectInput(sphere, 1));

        NodePtr redSource = reading("looks/red.usda", kRedMaterial);
        _blueSurface = previewSurface("/Blue", 0.1, 0.2, 0.8);
        NodePtr accentSurface = previewSurface("/Accent", 0.9, 0.9, 0.1);
        ASSERT_TRUE(redSource && _blueSurface && accentSurface);
        NodePtr redLook = assign(variants, redSource, _meshPath);
        NodePtr blueLook = assign(variants, _blueSurface, _meshPath);
        ASSERT_TRUE(redLook && blueLook);
        NodePtr accentLook = assign(blueLook, accentSurface, _meshPath + "/" + kSubsetName);
        ASSERT_TRUE(bool(accentLook));
        NodePtr red = materialVariant(variants, redLook, "red");
        ASSERT_TRUE(bool(red));
        NodePtr blue = materialVariant(red, accentLook, "blue");
        ASSERT_TRUE(bool(blue));
        attachOutput(blue);
    }

    // The /look lookdev geometry with mesh bound to material, and its group to accent when given,
    // baked at /look: a look made apart from the component, which can bind any of its variants.
    NodePtr bakedLook(const NodePtr& lookdev,
                      const std::string& mesh,
                      const NodePtr& material,
                      const NodePtr& accent)
    {
        NodePtr look = assign(lookdev, material, mesh);
        if (look && accent) {
            look = assign(look, accent, mesh + "/" + kSubsetName);
        }
        NodePtr layerBreak = make(PLUGINID_NATRON_USDLAYERBREAK);
        NodePtr bake = make(PLUGINID_NATRON_USDBAKELOOK);

        EXPECT_TRUE(look && layerBreak && bake);
        if (!(look && layerBreak && bake)) {
            return NodePtr();
        }
        EXPECT_TRUE(layerBreak->connectInput(look, 0));
        EXPECT_TRUE(bake->connectInput(layerBreak, 0));
        setString(bake, kUSDBakeLookParamRootPrim, "/look");

        return bake;
    }

    // How buildDifferingPrimsGraph() lays the geometry out and matches the looks onto it.
    struct DifferingPrims {
        const char* boxPrefix = "/box";
        const char* spherePrefix = "/sphere";
        // Empty keeps the default pattern.
        const char* pattern = "/ASSET/geo/*";
        const char* matchBy = "path";
        // The geometry on the Proxy input too, the meshes looked for under /ASSET/geo/render.
        bool proxy = false;
    };

    // buildPublishGraph() with the box and the sphere under the prefixes layout gives them, and
    // the looks baked from a lookdev scene of their own at /look, matched onto the geometry as
    // layout says.
    void buildDifferingPrimsGraph(const DifferingPrims& layout = DifferingPrims())
    {
        NodePtr box = geometryVariant("cube", "box", layout.boxPrefix, layout.proxy);
        NodePtr sphere = geometryVariant("sphere", "sphere", layout.spherePrefix, layout.proxy);
        NodePtr lookdev = groupedGeometry("cube", "/look");
        ASSERT_TRUE(box && sphere && lookdev);
        const char* const meshRoot = layout.proxy ? "/ASSET/geo/render" : "/ASSET/geo";
        const PXR_NS::SdfPath boxMesh = meshOf(box, meshRoot);
        const PXR_NS::SdfPath sphereMesh = meshOf(sphere, meshRoot);
        const PXR_NS::SdfPath lookMesh = meshOf(lookdev, "/look");
        ASSERT_FALSE(boxMesh.IsEmpty() || sphereMesh.IsEmpty() || lookMesh.IsEmpty());
        ASSERT_NE(boxMesh.GetString(), sphereMesh.GetString());
        _geoRelativeBy["box"] = boxMesh.GetString().substr(std::string("/ASSET").size());
        _geoRelativeBy["sphere"] = sphereMesh.GetString().substr(std::string("/ASSET").size());

        NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
        ASSERT_TRUE(bool(variants));
        ASSERT_TRUE(variants->connectInput(box, 0));
        ASSERT_TRUE(variants->connectInput(sphere, 1));

        NodePtr redSource = reading("looks/red.usda", kRedMaterial);
        _blueSurface = previewSurface("/Blue", 0.1, 0.2, 0.8);
        NodePtr accentSurface = previewSurface("/Accent", 0.9, 0.9, 0.1);
        ASSERT_TRUE(redSource && _blueSurface && accentSurface);
        NodePtr redLook = bakedLook(lookdev, lookMesh.GetString(), redSource, NodePtr());
        NodePtr blueLook = bakedLook(lookdev, lookMesh.GetString(), _blueSurface, accentSurface);
        ASSERT_TRUE(redLook && blueLook);
        NodePtr red = materialVariant(variants, redLook, "red");
        ASSERT_TRUE(bool(red));
        NodePtr blue = materialVariant(red, blueLook, "blue");
        ASSERT_TRUE(bool(blue));
        for (const NodePtr& node : { red, blue }) {
            setString(node, kUSDComponentMaterialParamTargetPattern, layout.pattern);
            setChoice(node, kUSDComponentMaterialParamMatchBy, layout.matchBy);
        }
        attachOutput(blue);
    }

    // A USDComponentOutput on scene writing <test dir>/assets/chair/chair.usd with an automatic
    // thumbnail.
    void attachOutput(const NodePtr& scene)
    {
        _output = make(PLUGINID_NATRON_USDCOMPONENTOUTPUT);
        ASSERT_TRUE(bool(_output));
        ASSERT_TRUE(_output->connectInput(scene, kUSDComponentOutputInputScene));
        setString(_output, kUSDComponentOutputParamRootPrim, "chair");
        setString(_output, kUSDComponentOutputParamAssetVersion, "v002");
        KnobOutputFile* location = getKnob<KnobOutputFile>(_output, kUSDComponentOutputParamLocation);
        ASSERT_TRUE(location != NULL);
        location->setValue(topFile().toStdString());
        KnobChoice* mode = getKnob<KnobChoice>(_output, kUSDComponentOutputParamThumbnailMode);
        ASSERT_TRUE(mode != NULL);
        mode->setValue((int)USDComponentOutput::eThumbnailModeAutomatic);
        KnobInt* resolution = getKnob<KnobInt>(_output, kUSDComponentOutputParamThumbnailResolution);
        ASSERT_TRUE(resolution != NULL);
        resolution->setValue(64, ViewSpec::all(), 0);
        resolution->setValue(64, ViewSpec::all(), 1);

        std::map<std::string, PXR_NS::VtValue> settings;
        settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
        settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(1);
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, settings);
    }

    // A write runs on a render thread, which the tests do not.
    static StatusEnum writeOffMainThread(const NodePtr& node)
    {
        EffectInstance* effect = node->getEffectInstance().get();
        StatusEnum status = eStatusFailed;

        EXPECT_TRUE(effect != NULL);
        if (!effect) {
            return status;
        }
        std::thread renderThread([&]() {
            USDComponentOutput* output = dynamic_cast<USDComponentOutput*>(effect);
            USDWrite* writer = dynamic_cast<USDWrite*>(effect);
            if (output) {
                status = output->writeFrameRange(1, 1, ViewIdx(0));
            } else if (writer) {
                status = writer->writeFrameRange(1, 1, ViewIdx(0));
            }
        });
        renderThread.join();

        return status;
    }

    void setThumbnailMode(USDComponentOutput::ThumbnailModeEnum mode)
    {
        KnobChoice* knob = getKnob<KnobChoice>(_output, kUSDComponentOutputParamThumbnailMode);

        ASSERT_TRUE(knob != NULL);
        knob->setValue((int)mode);
    }

    void publish()
    {
        ASSERT_TRUE(bool(_output));
        int type = 0;
        ASSERT_EQ(eStatusOK, writeOffMainThread(_output)) << message(_output, &type).toStdString();
        const QString text = message(_output, &type);
        EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
    }

    // The published component (referencedFile, else topFile()) referenced at /set/chair_01 with
    // the geometry and material variants selected, written to shots/<name>.usda and opened afresh
    // from disk.
    PXR_NS::UsdStageRefPtr loadShot(const char* name,
                                    const char* geometryVariantName,
                                    const char* materialVariantName,
                                    PXR_NS::UsdStage::InitialLoadSet loadSet = PXR_NS::UsdStage::LoadAll,
                                    const QString& referencedFile = QString())
    {
        NodePtr set = reading("set.usda", kSet);
        NodePtr reference = make(PLUGINID_NATRON_USDREFERENCE);
        NodePtr geoSelect = make(PLUGINID_NATRON_USDVARIANT);
        NodePtr mtlSelect = make(PLUGINID_NATRON_USDVARIANT);
        NodePtr writer = make(PLUGINID_NATRON_USDWRITE);

        EXPECT_TRUE(set && reference && geoSelect && mtlSelect && writer);
        if (!(set && reference && geoSelect && mtlSelect && writer)) {
            return PXR_NS::UsdStageRefPtr();
        }
        setString(reference, kSceneParamPrimPath, kInstance);
        setChoice(reference, kUSDReferenceParamSource, "file");
        KnobFile* file = getKnob<KnobFile>(reference, kUSDReferenceParamFile);
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue((referencedFile.isEmpty() ? topFile() : referencedFile).toStdString());
        }
        EXPECT_TRUE(reference->connectInput(set, 0));

        setString(geoSelect, kUSDVariantParamPrimPattern, kInstance);
        setString(geoSelect, kUSDVariantParamVariantSet, "geo");
        setString(geoSelect, kUSDVariantParamVariant, geometryVariantName);
        EXPECT_TRUE(geoSelect->connectInput(reference, 0));
        setString(mtlSelect, kUSDVariantParamPrimPattern, kInstance);
        setString(mtlSelect, kUSDVariantParamVariantSet, "mtl");
        setString(mtlSelect, kUSDVariantParamVariant, materialVariantName);
        EXPECT_TRUE(mtlSelect->connectInput(geoSelect, 0));

        const QString path = _dir.filePath(QString::fromUtf8("shots/") + QString::fromUtf8(name) + QString::fromUtf8(".usda"));
        EXPECT_TRUE(writer->connectInput(mtlSelect, 0));
        KnobOutputFile* output = getKnob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoice* exportMode = getKnob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoice* pathMode = getKnob<KnobChoice>(writer, kUSDWriteParamPathMode);
        KnobChoice* frameRange = getKnob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobInt* first = getKnob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobInt* last = getKnob<KnobInt>(writer, kUSDWriteParamLastFrame);
        EXPECT_TRUE(output && exportMode && pathMode && frameRange && first && last);
        if (!(output && exportMode && pathMode && frameRange && first && last)) {
            return PXR_NS::UsdStageRefPtr();
        }
        output->setValue(path.toStdString());
        exportMode->setValue((int)USDWrite::eExportModeLayered);
        pathMode->setValue((int)USDWrite::ePathModeRelative);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);

        int type = 0;
        EXPECT_EQ(eStatusOK, writeOffMainThread(writer)) << message(writer, &type).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString(), loadSet);
        EXPECT_TRUE(bool(stage)) << path.toStdString();

        return stage;
    }

    // Loads the published component with each geometry and material variant of combinations
    // selected, label naming the shots: the geometry variant's mesh and subset take the material
    // variant's materials, and the other geometry variant's mesh is not defined.
    void expectDifferingPrimsBound(const char* label,
                                   const std::vector<std::pair<std::string, std::string>>& combinations)
    {
        for (const std::pair<std::string, std::string>& combination : combinations) {
            const std::string& geometryName = combination.first;
            const std::string& materialName = combination.second;
            const std::string other = (geometryName == "box") ? "sphere" : "box";
            const std::string name = std::string(label) + "_" + geometryName + "_" + materialName;
            const PXR_NS::UsdStageRefPtr stage = loadShot(name.c_str(), geometryName.c_str(), materialName.c_str());
            ASSERT_TRUE(bool(stage)) << name;
            // The material variant binds both variants' meshes, so the other variant's mesh may
            // be left as an undefined over, or be absent altogether.
            const PXR_NS::UsdPrim otherMesh = stage->GetPrimAtPath(PXR_NS::SdfPath(std::string(kInstance) + _geoRelativeBy[other]));
            EXPECT_FALSE(otherMesh.IsValid() && otherMesh.IsDefined()) << name;
            std::size_t points = 0;
            expectCombination(stage, materialName, _geoRelativeBy[geometryName], &points);
        }
    }

    // The checks every geometry and material combination of the shot must pass; the mesh's
    // point count goes to *points.
    void expectCombination(const PXR_NS::UsdStageRefPtr& stage,
                           const std::string& materialVariantName,
                           const std::string& geoRelative,
                           std::size_t* points)
    {
        const std::string instance = kInstance;
        const PXR_NS::SdfPath meshPath(instance + geoRelative);
        const PXR_NS::SdfPath subsetPath = meshPath.AppendChild(PXR_NS::TfToken(kSubsetName));

        *points = pointCount(stage, meshPath);
        EXPECT_GT(*points, (std::size_t)0);
        EXPECT_TRUE(PXR_NS::UsdGeomSubset(stage->GetPrimAtPath(subsetPath)).GetPrim().IsValid());

        const PXR_NS::UsdShadeMaterial meshMaterial = boundMaterial(stage, meshPath);
        const PXR_NS::UsdShadeMaterial subsetMaterial = boundMaterial(stage, subsetPath);
        ASSERT_TRUE(static_cast<bool>(meshMaterial)) << materialVariantName;
        ASSERT_TRUE(static_cast<bool>(subsetMaterial)) << materialVariantName;
        EXPECT_TRUE(startsWith(meshMaterial.GetPath().GetString(), instance + "/")) << meshMaterial.GetPath().GetString();
        EXPECT_TRUE(startsWith(subsetMaterial.GetPath().GetString(), instance + "/")) << subsetMaterial.GetPath().GetString();
        if (materialVariantName == "red") {
            EXPECT_TRUE(static_cast<bool>(shaderWithId(meshMaterial, kMaterialXId)));
            EXPECT_EQ(meshMaterial.GetPath().GetString(), subsetMaterial.GetPath().GetString());
        } else {
            EXPECT_TRUE(static_cast<bool>(shaderWithId(meshMaterial, kPreviewId)));
            EXPECT_TRUE(static_cast<bool>(shaderWithId(subsetMaterial, kPreviewId)));
            EXPECT_NE(meshMaterial.GetPath().GetString(), subsetMaterial.GetPath().GetString());
        }
    }

    QTemporaryDir _dir;
    NodePtr _output;
    NodePtr _blueSurface;
    // The mesh's path in the geometry nodes, and what follows /ASSET in it.
    std::string _meshPath;
    std::string _geoRelative;
    // What follows /ASSET in each geometry variant's mesh path, by variant, when they differ.
    std::map<std::string, std::string> _geoRelativeBy;
};

TEST_F(ComponentBuilderTest, PublishedComponentLoadsWithVariants)
{
    buildPublishGraph();
    ASSERT_TRUE(bool(_output));
    publish();

    EXPECT_TRUE(QFileInfo(folder().filePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName))).isFile());
    EXPECT_GT(QFileInfo(folder().filePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName))).size(), (qint64)0);

    // The published top file on its own.
    const PXR_NS::SdfLayerRefPtr top = PXR_NS::SdfLayer::OpenAsAnonymous(topFile().toStdString());
    ASSERT_TRUE(bool(top));
    const PXR_NS::SdfPrimSpecHandle root = top->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(root));
    const PXR_NS::SdfPathVector inherits = root->GetInheritPathList().GetPrependedItems();
    ASSERT_EQ((std::size_t)1, inherits.size());
    EXPECT_EQ("/__class__/chair", inherits.front().GetString());
    EXPECT_EQ((std::size_t)1, root->GetPayloadList().GetPrependedItems().size());
    const PXR_NS::UsdStageRefPtr published = PXR_NS::UsdStage::Open(topFile().toStdString());
    ASSERT_TRUE(bool(published));
    const PXR_NS::UsdModelAPI publishedModel(published->GetPrimAtPath(PXR_NS::SdfPath("/chair")));
    PXR_NS::TfToken publishedKind;
    EXPECT_TRUE(publishedModel.GetKind(&publishedKind));
    EXPECT_EQ(PXR_NS::KindTokens->component, publishedKind);
    std::string assetName;
    EXPECT_TRUE(publishedModel.GetAssetName(&assetName));
    EXPECT_EQ("chair", assetName);
    PXR_NS::SdfAssetPath identifier;
    EXPECT_TRUE(publishedModel.GetAssetIdentifier(&identifier));
    EXPECT_EQ("./chair.usd", identifier.GetAssetPath());
    std::string version;
    EXPECT_TRUE(publishedModel.GetAssetVersion(&version));
    EXPECT_EQ("v002", version);
    const PXR_NS::UsdVariantSets variantSets = published->GetPrimAtPath(PXR_NS::SdfPath("/chair")).GetVariantSets();
    EXPECT_EQ((std::size_t)2, variantSets.GetVariantSet("geo").GetVariantNames().size());
    EXPECT_EQ((std::size_t)2, variantSets.GetVariantSet("mtl").GetVariantNames().size());

    // The shot with the payload unloaded: the extents hint is there, the geometry is not.
    {
        const PXR_NS::UsdStageRefPtr unloaded = loadShot("unloaded", "box", "red", PXR_NS::UsdStage::LoadNone);
        ASSERT_TRUE(bool(unloaded));
        const PXR_NS::UsdPrim prim = unloaded->GetPrimAtPath(PXR_NS::SdfPath(kInstance));
        ASSERT_TRUE(bool(prim));
        EXPECT_TRUE(prim.HasAuthoredPayloads());
        EXPECT_FALSE(prim.IsLoaded());
        PXR_NS::TfToken kind;
        EXPECT_TRUE(PXR_NS::UsdModelAPI(prim).GetKind(&kind));
        EXPECT_EQ(PXR_NS::KindTokens->component, kind);
        PXR_NS::VtVec3fArray hint;
        EXPECT_TRUE(PXR_NS::UsdGeomModelAPI(prim).GetExtentsHint(&hint));
        EXPECT_GE(hint.size(), (std::size_t)2);
        EXPECT_FALSE(unloaded->GetPrimAtPath(PXR_NS::SdfPath(std::string(kInstance) + "/geo")).IsValid());
        EXPECT_TRUE(firstMeshUnder(unloaded, kInstance).IsEmpty());
    }

    // Every combination, loaded.
    std::map<std::string, std::size_t> pointsByGeometry;
    for (const char* geometryName : { "box", "sphere" }) {
        for (const char* materialName : { "red", "blue" }) {
            const std::string name = std::string(geometryName) + "_" + materialName;
            const PXR_NS::UsdStageRefPtr stage = loadShot(name.c_str(), geometryName, materialName);
            ASSERT_TRUE(bool(stage)) << name;
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(kInstance));
            ASSERT_TRUE(bool(prim)) << name;
            EXPECT_TRUE(prim.IsLoaded()) << name;
            EXPECT_EQ(geometryName, prim.GetVariantSets().GetVariantSet("geo").GetVariantSelection());
            EXPECT_EQ(materialName, prim.GetVariantSets().GetVariantSet("mtl").GetVariantSelection());
            std::size_t points = 0;
            expectCombination(stage, materialName, _geoRelative, &points);
            const std::map<std::string, std::size_t>::const_iterator seen = pointsByGeometry.find(geometryName);
            if (seen == pointsByGeometry.end()) {
                pointsByGeometry[geometryName] = points;
            } else {
                EXPECT_EQ(seen->second, points) << name;
            }
        }
    }
    ASSERT_EQ((std::size_t)2, pointsByGeometry.size());
    EXPECT_NE(pointsByGeometry["box"], pointsByGeometry["sphere"]);
}

TEST_F(ComponentBuilderTest, ClassOverrideReachesInstance)
{
    buildPublishGraph();
    ASSERT_TRUE(bool(_output));
    publish();

    const PXR_NS::UsdStageRefPtr stage = loadShot("class", "box", "red");
    ASSERT_TRUE(bool(stage));
    const PXR_NS::TfToken weight("userProperties:weight");
    const PXR_NS::UsdPrim instance = stage->GetPrimAtPath(PXR_NS::SdfPath(kInstance));
    ASSERT_TRUE(bool(instance));
    EXPECT_FALSE(instance.HasAttribute(weight));

    PXR_NS::SdfPrimSpecHandle classOver = PXR_NS::SdfCreatePrimInLayer(stage->GetSessionLayer(), PXR_NS::SdfPath("/__class__/chair"));
    ASSERT_TRUE(bool(classOver));
    classOver->SetSpecifier(PXR_NS::SdfSpecifierOver);
    PXR_NS::SdfAttributeSpecHandle attribute = PXR_NS::SdfAttributeSpec::New(classOver, weight.GetString(), PXR_NS::SdfValueTypeNames->Float);
    ASSERT_TRUE(bool(attribute));
    attribute->SetCustom(true);
    attribute->SetDefaultValue(PXR_NS::VtValue(4.f));

    const PXR_NS::UsdAttribute reached = stage->GetPrimAtPath(PXR_NS::SdfPath(kInstance)).GetAttribute(weight);
    ASSERT_TRUE(static_cast<bool>(reached));
    float value = 0.f;
    EXPECT_TRUE(reached.Get(&value));
    EXPECT_EQ(4.f, value);
}

TEST_F(ComponentBuilderTest, RepublishChangesSeenAfterReload)
{
    buildPublishGraph();
    ASSERT_TRUE(bool(_output));
    publish();

    const PXR_NS::UsdStageRefPtr stage = loadShot("republish", "box", "blue");
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath meshPath(std::string(kInstance) + _geoRelative);
    const PXR_NS::GfVec3f before = diffuseColour(boundMaterial(stage, meshPath));

    setColour(_blueSurface, kUSDPreviewSurfaceParamDiffuseColor, 0.1, 0.9, 0.1);
    publish();
    stage->Reload();

    const PXR_NS::GfVec3f after = diffuseColour(boundMaterial(stage, meshPath));
    EXPECT_GT(after[1], before[1]);
    EXPECT_LT(after[2], before[2]);
}

TEST_F(ComponentBuilderTest, PublishedComponentListedByGallery)
{
    buildPublishGraph();
    ASSERT_TRUE(bool(_output));
    const QString picture = writeFile("picture.png", "a png source is copied byte for byte");
    setThumbnailMode(USDComponentOutput::eThumbnailModeFile);
    KnobFile* thumbnailFile = getKnob<KnobFile>(_output, kUSDComponentOutputParamThumbnailFile);
    ASSERT_TRUE(thumbnailFile != NULL);
    thumbnailFile->setValue(picture.toStdString());
    KnobBool* variantLayers = getKnob<KnobBool>(_output, kUSDComponentOutputParamVariantLayers);
    ASSERT_TRUE(variantLayers != NULL);
    variantLayers->setValue(true);
    setString(_output, kUSDComponentOutputParamVariantLayersSet, "mtl");
    publish();

    const QString root = QFileInfo(_dir.path()).canonicalFilePath();
    const std::vector<AssetGalleryScan::AssetEntry> entries = scanLibrary(root);

    ASSERT_EQ(std::vector<std::string>(1, "assets/chair/chair.usd"), relPathsOfKind(entries, AssetGalleryScan::AssetKind::Component));
    EXPECT_EQ(std::vector<std::string>(1, "looks/red.usda"), relPathsOfKind(entries, AssetGalleryScan::AssetKind::File));
    std::vector<std::string> expectedLayers;
    expectedLayers.push_back("assets/chair/variants/chair_blue.usd");
    expectedLayers.push_back("assets/chair/variants/chair_red.usd");
    ASSERT_EQ(expectedLayers, relPathsOfKind(entries, AssetGalleryScan::AssetKind::VariantLayer));

    const QString canonicalFolder = QFileInfo(folder().path()).canonicalFilePath();
    for (const AssetGalleryScan::AssetEntry& entry : entries) {
        if (entry.kind == AssetGalleryScan::AssetKind::File) {
            continue;
        }
        EXPECT_EQ(QDir(canonicalFolder).filePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName)).toStdString(), entry.thumbnailPath.toStdString()) << entry.relPath.toStdString();
        if (entry.kind != AssetGalleryScan::AssetKind::VariantLayer) {
            continue;
        }
        EXPECT_EQ("assets/chair/chair.usd", entry.componentRelPath.toStdString());
        const PXR_NS::UsdStageRefPtr layerStage = PXR_NS::UsdStage::Open(QDir(root).filePath(entry.relPath).toStdString(), PXR_NS::UsdStage::LoadAll);
        ASSERT_TRUE(bool(layerStage)) << entry.relPath.toStdString();
        const PXR_NS::UsdPrim chair = layerStage->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
        ASSERT_TRUE(bool(chair)) << entry.relPath.toStdString();
        EXPECT_EQ(entry.variant.toStdString(), chair.GetVariantSets().GetVariantSet("mtl").GetVariantSelection());
    }
    QFile copied(QDir(canonicalFolder).filePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName)));
    ASSERT_TRUE(copied.open(QIODevice::ReadOnly));
    EXPECT_EQ(std::string("a png source is copied byte for byte"), copied.readAll().toStdString());

    const QString published = QDir(root).filePath(QString::fromUtf8("assets/chair/chair.usd"));
    EXPECT_EQ(QFileInfo(topFile()).canonicalFilePath().toStdString(), published.toStdString());
    std::map<std::string, std::string> variables;
    variables[NATRON_PROJECT_ENV_VAR_NAME] = _dir.path().toStdString();
    EXPECT_EQ("[Project]/assets/chair/chair.usd", AssetGalleryScan::fileKnobValue(variables, published).toStdString());

    const PXR_NS::UsdStageRefPtr shot = loadShot("gallery", "sphere", "blue", PXR_NS::UsdStage::LoadAll, published);
    ASSERT_TRUE(bool(shot));
    const PXR_NS::UsdPrim instance = shot->GetPrimAtPath(PXR_NS::SdfPath(kInstance));
    ASSERT_TRUE(bool(instance));
    EXPECT_EQ("sphere", instance.GetVariantSets().GetVariantSet("geo").GetVariantSelection());
    EXPECT_EQ("blue", instance.GetVariantSets().GetVariantSet("mtl").GetVariantSelection());
    std::size_t points = 0;
    expectCombination(shot, "blue", _geoRelative, &points);
}

TEST_F(ComponentBuilderTest, NewLocationExtensionRemovesTheOldTopFile)
{
    buildPublishGraph();
    ASSERT_TRUE(bool(_output));
    setThumbnailMode(USDComponentOutput::eThumbnailModeNone);
    publish();
    ASSERT_TRUE(QFileInfo(topFile()).isFile());

    const QString asciiTop = folder().filePath(QString::fromUtf8("chair.usda"));
    KnobOutputFile* location = getKnob<KnobOutputFile>(_output, kUSDComponentOutputParamLocation);
    ASSERT_TRUE(location != NULL);
    location->setValue(asciiTop.toStdString());
    publish();

    EXPECT_FALSE(QFileInfo::exists(topFile()));
    EXPECT_TRUE(QFileInfo(asciiTop).isFile());
    const std::vector<AssetGalleryScan::AssetEntry> entries = scanLibrary(QFileInfo(_dir.path()).canonicalFilePath());
    EXPECT_EQ(std::vector<std::string>(1, "assets/chair/chair.usda"), relPathsOfKind(entries, AssetGalleryScan::AssetKind::Component));
}

TEST_F(ComponentBuilderTest, MaterialsBindGeometryVariantsWithDifferentPrims)
{
    buildDifferingPrimsGraph();
    ASSERT_TRUE(bool(_output));
    publish();

    expectDifferingPrimsBound("prims", { { "box", "red" }, { "box", "blue" }, { "sphere", "red" }, { "sphere", "blue" } });
}

TEST_F(ComponentBuilderTest, DefaultPatternBindsGeometryVariantsWithDifferentPrims)
{
    DifferingPrims layout;
    layout.boxPrefix = "/box/look";
    layout.spherePrefix = "/sphere/look";
    layout.pattern = "";
    buildDifferingPrimsGraph(layout);
    ASSERT_TRUE(bool(_output));
    publish();

    expectDifferingPrimsBound("default", { { "box", "red" }, { "sphere", "blue" } });
}

TEST_F(ComponentBuilderTest, NameModeBindsGeometryVariantsWithDifferentPrims)
{
    DifferingPrims layout;
    layout.spherePrefix = "/sphere/deep";
    layout.matchBy = "name";
    buildDifferingPrimsGraph(layout);
    ASSERT_TRUE(bool(_output));
    publish();

    expectDifferingPrimsBound("name", { { "box", "blue" }, { "sphere", "red" } });
}

TEST_F(ComponentBuilderTest, RenderPatternBindsGeometryVariantsWithDifferentPrims)
{
    DifferingPrims layout;
    layout.pattern = "/ASSET/geo/render/*";
    layout.proxy = true;
    buildDifferingPrimsGraph(layout);
    ASSERT_TRUE(bool(_output));
    publish();

    expectDifferingPrimsBound("render", { { "box", "red" }, { "sphere", "blue" } });
}
