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

#include <array>
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPaintSurface.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<std::array<double, 3>> Points;

// A stroke of length 10 along X at height y in the default ground plane, radius 1, 8 segments
// per half circle: a 10 by 2 rectangle and two caps.
const double kCapArea = 8. * std::sin(M_PI / 8.);
const double kStrokeArea = 20. + kCapArea;

class GeoPaintSurfaceTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "geoPaintSurface640x480", 1.));
        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPAINTSURFACE));
    }

    virtual void TearDown() OVERRIDE
    {
        if (_node) {
            _node->destroyNode(true, false);
            _node.reset();
        }
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    GeoPaintSurface* effect() const
    {
        return _node ? dynamic_cast<GeoPaintSurface*>(_node->getEffectInstance().get()) : nullptr;
    }

    GeoDetailConstPtr cook(std::string* error = nullptr)
    {
        GeoDetailConstPtr detail;
        std::string localError;
        const EffectInstance::RenderRoIRetCode code = _node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, error ? error : &localError);
        if (!error) {
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << localError;
        } else if (code != EffectInstance::eRenderRoIRetCodeOk) {
            detail.reset();
        }

        return detail;
    }

    GeoPaintSurfaceSummary summary()
    {
        std::shared_ptr<const GeoPaintSurfaceLayers> layers;
        std::string error;
        EXPECT_TRUE(effect()->currentLayers(&layers, &error)) << error;

        return layers ? geoPaintSurfaceSummarize(*layers) : GeoPaintSurfaceSummary();
    }

    KnobOutputFilePtr geometryFile() const
    {
        return std::dynamic_pointer_cast<KnobOutputFile>(_node->getKnobByName(kGeoPaintSurfaceParamGeometryFile));
    }

    KnobDoublePtr doubleKnob(const char* name) const
    {
        return std::dynamic_pointer_cast<KnobDouble>(_node->getKnobByName(name));
    }

    static Points strokeAlongX(double z)
    {
        return Points { { 0., 0., z }, { 5., 0., z }, { 10., 0., z } };
    }

    // The summed areas of the flat polygons, by Newell's formula, which a bridged polygon's cuts
    // add nothing to.
    static double meshArea(const GeoDetail& mesh)
    {
        double area = 0.;
        for (GeoIndex i = 0; i < mesh.primitiveCount(); ++i) {
            const GeoVertexRange vertices = mesh.primitiveVertices(mesh.primitiveMap().offsetFromIndex(i));
            std::array<double, 3> n { 0., 0., 0. };
            for (GeoOffset v = 0; v < vertices.count; ++v) {
                const std::array<double, 3> a = mesh.pointPosition(mesh.vertexPoint(vertices.start + v));
                const std::array<double, 3> b = mesh.pointPosition(mesh.vertexPoint(vertices.start + (v + 1) % vertices.count));
                n[0] += a[1] * b[2] - a[2] * b[1];
                n[1] += a[2] * b[0] - a[0] * b[2];
                n[2] += a[0] * b[1] - a[1] * b[0];
            }
            area += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        }

        return area;
    }

    static bool allTriangles(const GeoDetail& mesh)
    {
        for (GeoIndex i = 0; i < mesh.primitiveCount(); ++i) {
            if (mesh.primitiveVertices(mesh.primitiveMap().offsetFromIndex(i)).count != 3) {
                return false;
            }
        }

        return true;
    }

    NodePtr _node;
};

TEST_F(GeoPaintSurfaceTest, StrokeIsOneUndoStep)
{
    ASSERT_TRUE(effect() != nullptr);
    std::string error;
    const std::shared_ptr<GeoPaintSurfaceEditCommand> first = effect()->makeStrokeCommand(strokeAlongX(0.), false, &error);
    ASSERT_TRUE(bool(first)) << error;
    first->redo();
    EXPECT_EQ(1, summary().polygons);
    EXPECT_NEAR(kStrokeArea, summary().area, 1e-6);

    GeoDetailConstPtr mesh = cook();
    ASSERT_TRUE(bool(mesh));
    EXPECT_NEAR(kStrokeArea, meshArea(*mesh), 1e-6);
    const GeoAttribute* normal = mesh->findAttribute(eGeoAttribClassPoint, "N");
    ASSERT_TRUE(normal != nullptr);
    for (GeoIndex i = 0; i < mesh->pointCount(); ++i) {
        const GeoOffset point = mesh->pointMap().offsetFromIndex(i);
        EXPECT_FLOAT_EQ(1.f, normal->get<float>(point, 1));
        EXPECT_NEAR(0., mesh->pointPosition(point)[1], 1e-12);
    }

    const std::shared_ptr<GeoPaintSurfaceEditCommand> second = effect()->makeStrokeCommand(strokeAlongX(8.), false, &error);
    ASSERT_TRUE(bool(second)) << error;
    second->redo();
    EXPECT_EQ(2, summary().polygons);
    EXPECT_NEAR(2. * kStrokeArea, summary().area, 1e-6);

    second->undo();
    EXPECT_EQ(1, summary().polygons);
    EXPECT_NEAR(kStrokeArea, summary().area, 1e-6);
    first->undo();
    EXPECT_EQ(0, summary().polygons);
    EXPECT_TRUE(effect()->getEditState().stash.empty());
    first->redo();
    second->redo();
    EXPECT_EQ(2, summary().polygons);
    mesh = cook();
    ASSERT_TRUE(bool(mesh));
    EXPECT_NEAR(2. * kStrokeArea, meshArea(*mesh), 1e-6);
}

TEST_F(GeoPaintSurfaceTest, OutputsOnePolygonPerArea)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    effect()->setBrushRadius(0.3);
    ASSERT_TRUE(effect()->applyStroke(Points { { 2., 0., 0. }, { 2., 0., 0.2 } }, true));
    effect()->setBrushRadius(1.);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(8.), false));
    const GeoPaintSurfaceSummary painted = summary();
    ASSERT_EQ(2, painted.polygons);
    ASSERT_EQ(1, painted.holes);

    const GeoDetailConstPtr polygons = cook();
    ASSERT_TRUE(bool(polygons));
    EXPECT_EQ(2, (int)polygons->primitiveCount());
    EXPECT_NEAR(painted.area, meshArea(*polygons), 1e-6);
    EXPECT_TRUE(polygons->findAttribute(eGeoAttribClassPoint, "N") != nullptr);

    const KnobBoolPtr triangulate = std::dynamic_pointer_cast<KnobBool>(_node->getKnobByName(kGeoPaintSurfaceParamTriangulate));
    ASSERT_TRUE(bool(triangulate));
    EXPECT_FALSE(triangulate->getValue());
    triangulate->setValue(true);
    const GeoDetailConstPtr triangles = cook();
    ASSERT_TRUE(bool(triangles));
    EXPECT_GT((int)triangles->primitiveCount(), 2);
    EXPECT_TRUE(allTriangles(*triangles));
    EXPECT_NEAR(painted.area, meshArea(*triangles), 1e-6);
}

TEST_F(GeoPaintSurfaceTest, StrokeHandsOverItsSurface)
{
    ASSERT_TRUE(effect() != nullptr);
    GeoPaintSurfaceSummary last;
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    ASSERT_TRUE(effect()->lastSummary(&last));
    EXPECT_EQ(1, last.polygons);
    EXPECT_NEAR(kStrokeArea, last.area, 1e-6);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(8.), false));
    ASSERT_TRUE(effect()->lastSummary(&last));
    EXPECT_EQ(2, last.polygons);
    effect()->resetAllChanges();
    ASSERT_TRUE(effect()->lastSummary(&last));
    EXPECT_EQ(0, last.polygons);
}

TEST_F(GeoPaintSurfaceTest, EraseOnEmptyIsNoStep)
{
    ASSERT_TRUE(effect() != nullptr);
    std::string error;
    EXPECT_FALSE(bool(effect()->makeStrokeCommand(strokeAlongX(0.), true, &error)));
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_FALSE(effect()->applyStroke(strokeAlongX(0.), true));
    EXPECT_TRUE(effect()->getEditState() == GeoPaintSurfaceState());

    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    const GeoPaintSurfaceState painted = effect()->getEditState();
    EXPECT_FALSE(effect()->applyStroke(strokeAlongX(50.), true));
    EXPECT_FALSE(effect()->applyStroke(Points { { 5., 0., 0. } }, false));
    EXPECT_TRUE(effect()->getEditState() == painted);
}

TEST_F(GeoPaintSurfaceTest, EraseAcrossSplits)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    ASSERT_TRUE(effect()->applyStroke(Points { { 5., 0., -5. }, { 5., 0., 5. } }, true));
    const GeoPaintSurfaceSummary split = summary();
    EXPECT_EQ(2, split.polygons);
    EXPECT_LT(split.area, kStrokeArea - 3.);
}

TEST_F(GeoPaintSurfaceTest, MovedPlaneKeepsPaintedArea)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    const KnobDoublePtr center = doubleKnob(kGeoPaintSurfaceParamProjectionCenter);
    const KnobDoublePtr direction = doubleKnob(kGeoPaintSurfaceParamProjectionDirection);
    ASSERT_TRUE(center && direction);
    center->setValue(3., ViewSpec::all(), 1);
    EXPECT_EQ(1, summary().polygons);

    // The same stroke in a plane 3 above is a second layer, never merged with the first.
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    EXPECT_EQ(2, summary().polygons);
    EXPECT_NEAR(2. * kStrokeArea, summary().area, 1e-6);
    // An erase reaches only its own plane.
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), true));
    EXPECT_EQ(1, summary().polygons);
    EXPECT_NEAR(kStrokeArea, summary().area, 1e-6);
    GeoDetailConstPtr mesh = cook();
    ASSERT_TRUE(bool(mesh));
    ASSERT_GT(mesh->pointCount(), 0);
    EXPECT_NEAR(0., mesh->pointPosition(mesh->pointMap().offsetFromIndex(0))[1], 1e-12);

    direction->setValue(0., ViewSpec::all(), 1);
    std::string error;
    EXPECT_FALSE(bool(effect()->makeStrokeCommand(strokeAlongX(0.), false, &error)));
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_FALSE(bool(cook(&error)));
    EXPECT_NE(std::string::npos, error.find("Projection Direction")) << error;
}

TEST_F(GeoPaintSurfaceTest, SaveAndLoadAreExact)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    ASSERT_TRUE(effect()->applyStroke(Points { { 5., 0., -5. }, { 5.3, 0., 5. } }, false));
    const std::string stash = effect()->getEditState().stash;
    const GeoDetailConstPtr before = cook();
    ASSERT_TRUE(bool(before));
    const std::string name = _node->getFullyQualifiedName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QString savedPath;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("geoPaintSurface.ntp"), &savedPath));
    _node.reset();
    project->reset(false, true);
    const QFileInfo info(savedPath);
    ASSERT_TRUE(project->loadProject(info.absolutePath() + QLatin1Char('/'), info.fileName()));
    _node = getApp()->getNodeByFullySpecifiedName(name);
    ASSERT_TRUE(bool(_node));
    ASSERT_TRUE(effect() != nullptr);
    EXPECT_EQ(stash, effect()->getEditState().stash);
    const GeoDetailConstPtr after = cook();
    ASSERT_TRUE(bool(after));
    EXPECT_EQ(before->contentHash(), after->contentHash());
}

TEST_F(GeoPaintSurfaceTest, MoveStashToFileAndBack)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    effect()->setBrushRadius(0.3);
    ASSERT_TRUE(effect()->applyStroke(Points { { 2., 0., 0. }, { 2., 0., 0.2 } }, true));
    const GeoPaintSurfaceSummary painted = summary();
    EXPECT_EQ(1, painted.holes);
    const GeoDetailConstPtr before = cook();
    ASSERT_TRUE(bool(before));

    std::string error;
    EXPECT_FALSE(effect()->moveStashToNewFile(&error));
    EXPECT_FALSE(error.empty());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QString::fromUtf8("/surface.ngeo")).toStdString();
    geometryFile()->setValue(path);
    error.clear();
    ASSERT_TRUE(effect()->moveStashToNewFile(&error)) << error;
    EXPECT_TRUE(QFileInfo(QString::fromStdString(path)).isFile());
    EXPECT_TRUE(effect()->getEditState().stash.empty());
    EXPECT_EQ(path, effect()->getEditState().file);
    GeoDetailConstPtr fromFile = cook();
    ASSERT_TRUE(bool(fromFile));
    EXPECT_EQ(before->contentHash(), fromFile->contentHash());

    ASSERT_TRUE(effect()->loadStashFromFile(&error)) << error;
    EXPECT_FALSE(effect()->getEditState().stash.empty());
    EXPECT_TRUE(effect()->getEditState().file.empty());
    const GeoDetailConstPtr loaded = cook();
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(before->contentHash(), loaded->contentHash());
    const GeoPaintSurfaceSummary back = summary();
    EXPECT_EQ(painted.polygons, back.polygons);
    EXPECT_EQ(painted.holes, back.holes);
    EXPECT_NEAR(painted.area, back.area, 1e-9);

    // A file already there is never overwritten, since earlier undo steps may still read it.
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(20.), false));
    geometryFile()->setValue(path);
    error.clear();
    ASSERT_TRUE(effect()->moveStashToNewFile(&error)) << error;
    const std::string second = effect()->getEditState().file;
    EXPECT_EQ((tmp.path() + QString::fromUtf8("/surface_1.ngeo")).toStdString(), second);
    EXPECT_TRUE(QFileInfo(QString::fromStdString(second)).isFile());
    geometryFile()->setValue(path);
    fromFile = cook();
    ASSERT_TRUE(bool(fromFile));
    EXPECT_EQ(before->contentHash(), fromFile->contentHash());
}

TEST_F(GeoPaintSurfaceTest, UnreadableFileKeepsSurface)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    const GeoDetailConstPtr before = cook();
    ASSERT_TRUE(bool(before));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QString::fromUtf8("/broken.ngeo");
    {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("not geometry");
    }
    geometryFile()->setValue(path.toStdString());
    const GeoPaintSurfaceState state = effect()->getEditState();
    std::string error;
    EXPECT_FALSE(effect()->loadStashFromFile(&error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(effect()->getEditState() == state);
    const GeoDetailConstPtr after = cook();
    ASSERT_TRUE(bool(after));
    EXPECT_EQ(before->contentHash(), after->contentHash());

    geometryFile()->setValue((tmp.path() + QString::fromUtf8("/missing.ngeo")).toStdString());
    error.clear();
    EXPECT_FALSE(effect()->loadStashFromFile(&error));
    EXPECT_NE(std::string::npos, error.find("missing.ngeo")) << error;
    EXPECT_FALSE(effect()->getEditState().stash.empty());
}

TEST_F(GeoPaintSurfaceTest, ResetAllChangesEmpties)
{
    ASSERT_TRUE(effect() != nullptr);
    ASSERT_TRUE(effect()->applyStroke(strokeAlongX(0.), false));
    geometryFile()->setValue(std::string("/nowhere/surface.ngeo"));
    effect()->resetAllChanges();
    EXPECT_TRUE(effect()->getEditState() == GeoPaintSurfaceState());
    const GeoDetailConstPtr mesh = cook();
    ASSERT_TRUE(bool(mesh));
    EXPECT_EQ(0, (int)mesh->primitiveCount());
}

} // anon namespace
