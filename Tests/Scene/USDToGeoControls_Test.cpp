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

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Two components, the chair holding two meshes, a guide mesh only the guide purpose shows, and
// an inactive mesh. Every mesh is the unit quad, translated so that its prim is told apart.
const char* const kHierarchyScene = "#usda 1.0\n"
                                    "(\n"
                                    "    metersPerUnit = 0.01\n"
                                    "    upAxis = \"Y\"\n"
                                    ")\n"
                                    "\n"
                                    "def Xform \"World\" (\n"
                                    "    kind = \"group\"\n"
                                    ")\n"
                                    "{\n"
                                    "    def Xform \"Chair\" (\n"
                                    "        kind = \"component\"\n"
                                    "    )\n"
                                    "    {\n"
                                    "        def Mesh \"Seat\"\n"
                                    "        {\n"
                                    "            int[] faceVertexCounts = [4]\n"
                                    "            int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "        }\n"
                                    "\n"
                                    "        def Mesh \"Leg\"\n"
                                    "        {\n"
                                    "            int[] faceVertexCounts = [4]\n"
                                    "            int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "            double3 xformOp:translate = (0, -2, 0)\n"
                                    "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                    "        }\n"
                                    "    }\n"
                                    "\n"
                                    "    def Xform \"Table\" (\n"
                                    "        kind = \"component\"\n"
                                    "    )\n"
                                    "    {\n"
                                    "        def Mesh \"Top\"\n"
                                    "        {\n"
                                    "            int[] faceVertexCounts = [4]\n"
                                    "            int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "            double3 xformOp:translate = (5, 0, 0)\n"
                                    "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                    "        }\n"
                                    "\n"
                                    "        def Mesh \"Guide\"\n"
                                    "        {\n"
                                    "            uniform token purpose = \"guide\"\n"
                                    "            int[] faceVertexCounts = [4]\n"
                                    "            int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "        }\n"
                                    "    }\n"
                                    "\n"
                                    "    def Mesh \"Off\" (\n"
                                    "        active = false\n"
                                    "    )\n"
                                    "    {\n"
                                    "        int[] faceVertexCounts = [4]\n"
                                    "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "    }\n"
                                    "}\n";

// Two instances of one sphere, the second moved by 5 in X and hidden by its id.
const char* const kInstancerScene = "#usda 1.0\n"
                                    "(\n"
                                    "    metersPerUnit = 0.01\n"
                                    "    upAxis = \"Y\"\n"
                                    ")\n"
                                    "\n"
                                    "def PointInstancer \"Inst\"\n"
                                    "{\n"
                                    "    rel prototypes = [</Inst/Protos/Ball>]\n"
                                    "    int[] protoIndices = [0, 0]\n"
                                    "    point3f[] positions = [(0, 0, 0), (5, 0, 0)]\n"
                                    "    int64[] ids = [7, 8]\n"
                                    "    int64[] invisibleIds = [8]\n"
                                    "\n"
                                    "    def Scope \"Protos\"\n"
                                    "    {\n"
                                    "        def Sphere \"Ball\"\n"
                                    "        {\n"
                                    "            double radius = 1\n"
                                    "        }\n"
                                    "    }\n"
                                    "}\n";

// One instance of a prototype outside the instancer, the prototype moving from X 0 at frame 1 to
// X 19 at frame 20.
const char* const kOutsidePrototypeScene = "#usda 1.0\n"
                                           "(\n"
                                           "    metersPerUnit = 0.01\n"
                                           "    upAxis = \"Y\"\n"
                                           "    timeCodesPerSecond = 24\n"
                                           "    startTimeCode = 1\n"
                                           "    endTimeCode = 20\n"
                                           ")\n"
                                           "\n"
                                           "def Scope \"Protos\"\n"
                                           "{\n"
                                           "    def Sphere \"Ball\"\n"
                                           "    {\n"
                                           "        double radius = 1\n"
                                           "        double3 xformOp:translate.timeSamples = {\n"
                                           "            1: (0, 0, 0),\n"
                                           "            20: (19, 0, 0),\n"
                                           "        }\n"
                                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                           "    }\n"
                                           "}\n"
                                           "\n"
                                           "def PointInstancer \"Inst\"\n"
                                           "{\n"
                                           "    rel prototypes = [</Protos/Ball>]\n"
                                           "    int[] protoIndices = [0]\n"
                                           "    point3f[] positions = [(0, 0, 0)]\n"
                                           "}\n";

// /Anim moves from X 0 at frame 1 to X 19 at frame 20, one unit a frame; /Still is the unit
// quad translated by 10 in X.
const char* const kTimeScene = "#usda 1.0\n"
                               "(\n"
                               "    metersPerUnit = 0.01\n"
                               "    upAxis = \"Y\"\n"
                               "    timeCodesPerSecond = 24\n"
                               "    startTimeCode = 1\n"
                               "    endTimeCode = 20\n"
                               ")\n"
                               "\n"
                               "def Mesh \"Anim\"\n"
                               "{\n"
                               "    int[] faceVertexCounts = [4]\n"
                               "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                               "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                               "    double3 xformOp:translate.timeSamples = {\n"
                               "        1: (0, 0, 0),\n"
                               "        20: (19, 0, 0),\n"
                               "    }\n"
                               "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "}\n"
                               "\n"
                               "def Mesh \"Still\"\n"
                               "{\n"
                               "    int[] faceVertexCounts = [4]\n"
                               "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                               "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                               "    double3 xformOp:translate = (10, 0, 0)\n"
                               "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "}\n";

// /Geo/Bound is two quads translated by 10 in X, bound to /mtl/a with its second face bound to
// /mtl/b through a GeomSubset; its parent carries a constant primvar it inherits.
const char* const kDataScene = "#usda 1.0\n"
                               "(\n"
                               "    metersPerUnit = 0.01\n"
                               "    upAxis = \"Y\"\n"
                               ")\n"
                               "\n"
                               "def Scope \"mtl\"\n"
                               "{\n"
                               "    def Material \"a\"\n"
                               "    {\n"
                               "    }\n"
                               "\n"
                               "    def Material \"b\"\n"
                               "    {\n"
                               "    }\n"
                               "}\n"
                               "\n"
                               "def Xform \"Geo\"\n"
                               "{\n"
                               "    float primvars:shade = 2\n"
                               "\n"
                               "    def Mesh \"Bound\" (\n"
                               "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                               "    )\n"
                               "    {\n"
                               "        int[] faceVertexCounts = [4, 4]\n"
                               "        int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                               "        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 1, 0), (1, 1, 0), (2, 1, 0)]\n"
                               "        color3f[] primvars:displayColor = [(1, 0, 0)] (\n"
                               "            interpolation = \"constant\"\n"
                               "        )\n"
                               "        float[] primvars:foo = [1, 2, 3, 4, 5, 6] (\n"
                               "            interpolation = \"vertex\"\n"
                               "        )\n"
                               "        point3f[] primvars:rest = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 1, 0), (1, 1, 0), (2, 1, 0)] (\n"
                               "            interpolation = \"vertex\"\n"
                               "        )\n"
                               "        texCoord2f[] primvars:st = [(0, 0), (0.5, 0), (1, 0), (0, 1), (0.5, 1), (1, 1)] (\n"
                               "            interpolation = \"vertex\"\n"
                               "        )\n"
                               "        custom float[] weight = [0, 1, 2, 3, 4, 5]\n"
                               "        rel material:binding = </mtl/a>\n"
                               "        double3 xformOp:translate = (10, 0, 0)\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "\n"
                               "        def GeomSubset \"second\" (\n"
                               "            prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                               "        )\n"
                               "        {\n"
                               "            uniform token elementType = \"face\"\n"
                               "            uniform token familyName = \"materialBind\"\n"
                               "            int[] indices = [1]\n"
                               "            rel material:binding = </mtl/b>\n"
                               "        }\n"
                               "    }\n"
                               "}\n";

// A quad whose st, translated to uv, and its own string uv both read into the attribute uv.
const char* const kCollidingUvScene = "#usda 1.0\n"
                                      "(\n"
                                      "    metersPerUnit = 0.01\n"
                                      "    upAxis = \"Y\"\n"
                                      ")\n"
                                      "\n"
                                      "def Mesh \"Quad\"\n"
                                      "{\n"
                                      "    int[] faceVertexCounts = [4]\n"
                                      "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                      "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                      "    texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                                      "        interpolation = \"vertex\"\n"
                                      "    )\n"
                                      "    string[] primvars:uv = [\"a\", \"b\", \"c\", \"d\"] (\n"
                                      "        interpolation = \"vertex\"\n"
                                      "    )\n"
                                      "}\n";

// Two quads under /Geo sharing the constant primvar same and differing in diff.
const char* const kConstantsScene = "#usda 1.0\n"
                                    "(\n"
                                    "    metersPerUnit = 0.01\n"
                                    "    upAxis = \"Y\"\n"
                                    ")\n"
                                    "\n"
                                    "def Xform \"Geo\"\n"
                                    "{\n"
                                    "    def Mesh \"A\"\n"
                                    "    {\n"
                                    "        int[] faceVertexCounts = [4]\n"
                                    "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "        float primvars:same = 3\n"
                                    "        float primvars:diff = 1\n"
                                    "    }\n"
                                    "\n"
                                    "    def Mesh \"B\"\n"
                                    "    {\n"
                                    "        int[] faceVertexCounts = [4]\n"
                                    "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "        point3f[] points = [(2, 0, 0), (3, 0, 0), (3, 1, 0), (2, 1, 0)]\n"
                                    "        float primvars:same = 3\n"
                                    "        float primvars:diff = 2\n"
                                    "    }\n"
                                    "}\n";

// Two instancers of two instances each, sharing the constant primvar same and differing in
// diff, and a quad carrying the first instancer's constants.
const char* const kInstancerConstantsScene = "#usda 1.0\n"
                                             "(\n"
                                             "    metersPerUnit = 0.01\n"
                                             "    upAxis = \"Y\"\n"
                                             ")\n"
                                             "\n"
                                             "def Xform \"Instancers\"\n"
                                             "{\n"
                                             "    def PointInstancer \"First\"\n"
                                             "    {\n"
                                             "        rel prototypes = [</Protos/Ball>]\n"
                                             "        int[] protoIndices = [0, 0]\n"
                                             "        point3f[] positions = [(0, 0, 0), (5, 0, 0)]\n"
                                             "        float primvars:same = 3\n"
                                             "        float primvars:diff = 1\n"
                                             "    }\n"
                                             "\n"
                                             "    def PointInstancer \"Second\"\n"
                                             "    {\n"
                                             "        rel prototypes = [</Protos/Ball>]\n"
                                             "        int[] protoIndices = [0, 0]\n"
                                             "        point3f[] positions = [(0, 5, 0), (5, 5, 0)]\n"
                                             "        float primvars:same = 3\n"
                                             "        float primvars:diff = 2\n"
                                             "    }\n"
                                             "}\n"
                                             "\n"
                                             "def Scope \"Protos\"\n"
                                             "{\n"
                                             "    def Sphere \"Ball\"\n"
                                             "    {\n"
                                             "        double radius = 1\n"
                                             "    }\n"
                                             "}\n"
                                             "\n"
                                             "def Mesh \"Quad\"\n"
                                             "{\n"
                                             "    int[] faceVertexCounts = [4]\n"
                                             "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                             "    float primvars:same = 3\n"
                                             "    float primvars:diff = 1\n"
                                             "}\n";

// Two quads that share same and flag and differ in diff and in the type of clash, and a malformed
// mesh, skipped by the read, holding other values.
const char* const kConstantEdgesScene = "#usda 1.0\n"
                                        "(\n"
                                        "    metersPerUnit = 0.01\n"
                                        "    upAxis = \"Y\"\n"
                                        ")\n"
                                        "\n"
                                        "def Xform \"Geo\"\n"
                                        "{\n"
                                        "    def Mesh \"A\"\n"
                                        "    {\n"
                                        "        int[] faceVertexCounts = [4]\n"
                                        "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                        "        float primvars:same = 3\n"
                                        "        float primvars:diff = 1\n"
                                        "        bool primvars:flag = 1\n"
                                        "        float primvars:clash = 1\n"
                                        "    }\n"
                                        "\n"
                                        "    def Mesh \"B\"\n"
                                        "    {\n"
                                        "        int[] faceVertexCounts = [4]\n"
                                        "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                        "        float primvars:same = 3\n"
                                        "        float primvars:diff = 2\n"
                                        "        bool primvars:flag = 1\n"
                                        "        int primvars:clash = 2\n"
                                        "    }\n"
                                        "\n"
                                        "    def Mesh \"Bad\"\n"
                                        "    {\n"
                                        "        int[] faceVertexCounts = [2]\n"
                                        "        int[] faceVertexIndices = [0, 1]\n"
                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0)]\n"
                                        "        float primvars:same = 7\n"
                                        "        float primvars:diff = 1\n"
                                        "    }\n"
                                        "}\n";

// Two quads with one constant normal, the first translated and the second rotated about Y.
const char* const kRotatedNormalsScene = "#usda 1.0\n"
                                         "(\n"
                                         "    metersPerUnit = 0.01\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "\n"
                                         "def Xform \"Geo\"\n"
                                         "{\n"
                                         "    def Mesh \"A\"\n"
                                         "    {\n"
                                         "        int[] faceVertexCounts = [4]\n"
                                         "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                         "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                         "        normal3f[] normals = [(0, 0, 1)] (\n"
                                         "            interpolation = \"constant\"\n"
                                         "        )\n"
                                         "        double3 xformOp:translate = (5, 0, 0)\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                         "    }\n"
                                         "\n"
                                         "    def Mesh \"B\"\n"
                                         "    {\n"
                                         "        int[] faceVertexCounts = [4]\n"
                                         "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                         "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                         "        normal3f[] normals = [(0, 0, 1)] (\n"
                                         "            interpolation = \"constant\"\n"
                                         "        )\n"
                                         "        float xformOp:rotateY = 90\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n"
                                         "    }\n"
                                         "}\n";

// A points prim and a linear curve, each with a constant primvar c and constant widths (pscale is half a width).
const char* const kPointsAndCurvesScene = "#usda 1.0\n"
                                          "(\n"
                                          "    metersPerUnit = 0.01\n"
                                          "    upAxis = \"Y\"\n"
                                          ")\n"
                                          "\n"
                                          "def Xform \"Geo\"\n"
                                          "{\n"
                                          "    def Points \"Dots\"\n"
                                          "    {\n"
                                          "        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n"
                                          "        float[] widths = [0.5] (\n"
                                          "            interpolation = \"constant\"\n"
                                          "        )\n"
                                          "        float primvars:c = 4\n"
                                          "    }\n"
                                          "\n"
                                          "    def BasisCurves \"Line\"\n"
                                          "    {\n"
                                          "        uniform token type = \"linear\"\n"
                                          "        int[] curveVertexCounts = [3]\n"
                                          "        point3f[] points = [(0, 1, 0), (1, 1, 0), (2, 1, 0)]\n"
                                          "        float[] widths = [0.25] (\n"
                                          "            interpolation = \"constant\"\n"
                                          "        )\n"
                                          "        float primvars:c = 5\n"
                                          "    }\n"
                                          "}\n";

// A mesh with points but no faces, holding a constant primvar.
const char* const kFacelessMeshScene = "#usda 1.0\n"
                                       "(\n"
                                       "    metersPerUnit = 0.01\n"
                                       "    upAxis = \"Y\"\n"
                                       ")\n"
                                       "\n"
                                       "def Mesh \"Bare\"\n"
                                       "{\n"
                                       "    int[] faceVertexCounts = []\n"
                                       "    int[] faceVertexIndices = []\n"
                                       "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0)]\n"
                                       "    float primvars:c = 4\n"
                                       "}\n";

// Two instancers sharing same and differing in diff, and an instancer with no instances whose
// values differ from both.
const char* const kEmptyInstancerScene = "#usda 1.0\n"
                                         "(\n"
                                         "    metersPerUnit = 0.01\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "\n"
                                         "def Xform \"Instancers\"\n"
                                         "{\n"
                                         "    def PointInstancer \"First\"\n"
                                         "    {\n"
                                         "        rel prototypes = [</Protos/Ball>]\n"
                                         "        int[] protoIndices = [0, 0]\n"
                                         "        point3f[] positions = [(0, 0, 0), (5, 0, 0)]\n"
                                         "        float primvars:same = 3\n"
                                         "        float primvars:diff = 1\n"
                                         "    }\n"
                                         "\n"
                                         "    def PointInstancer \"Second\"\n"
                                         "    {\n"
                                         "        rel prototypes = [</Protos/Ball>]\n"
                                         "        int[] protoIndices = [0, 0]\n"
                                         "        point3f[] positions = [(0, 5, 0), (5, 5, 0)]\n"
                                         "        float primvars:same = 3\n"
                                         "        float primvars:diff = 2\n"
                                         "    }\n"
                                         "\n"
                                         "    def PointInstancer \"Empty\"\n"
                                         "    {\n"
                                         "        rel prototypes = [</Protos/Ball>]\n"
                                         "        int[] protoIndices = []\n"
                                         "        point3f[] positions = []\n"
                                         "        float primvars:same = 9\n"
                                         "        float primvars:diff = 9\n"
                                         "    }\n"
                                         "}\n"
                                         "\n"
                                         "def Scope \"Protos\"\n"
                                         "{\n"
                                         "    def Sphere \"Ball\"\n"
                                         "    {\n"
                                         "        double radius = 1\n"
                                         "    }\n"
                                         "}\n";

// Quads storing normals, st and displayColor at different interpolations: Face per corner,
// Flat per face (two faces), Soft per point (its corners start at point 1), Const once, Both
// under two names each, and a points prim Dots per point. Read together, each attribute must land on one class.
const char* const kMixedInterpolationScene = "#usda 1.0\n"
                                             "(\n"
                                             "    metersPerUnit = 0.01\n"
                                             "    upAxis = \"Y\"\n"
                                             ")\n"
                                             "\n"
                                             "def Xform \"Geo\"\n"
                                             "{\n"
                                             "    def Mesh \"Face\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                             "        normal3f[] normals = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (-1, 0, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"Flat\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4, 4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                                             "        point3f[] points = [(0, 2, 0), (1, 2, 0), (2, 2, 0), (0, 3, 0), (1, 3, 0), (2, 3, 0)]\n"
                                             "        normal3f[] normals = [(0, 0, 1), (0, 1, 0)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "        color3f[] primvars:displayColor = [(0.5, 0, 0), (0, 0.5, 0)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"Soft\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [1, 2, 3, 0]\n"
                                             "        point3f[] points = [(0, 4, 0), (1, 4, 0), (1, 5, 0), (0, 5, 0)]\n"
                                             "        normal3f[] normals = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (0, 0, -1)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0, 0), (0.25, 0), (0.5, 0), (0.75, 0)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"Const\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "        point3f[] points = [(0, 6, 0), (1, 6, 0), (1, 7, 0), (0, 7, 0)]\n"
                                             "        normal3f[] normals = [(0, -1, 0)] (\n"
                                             "            interpolation = \"constant\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"Twin\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "        point3f[] points = [(2, 0, 0), (3, 0, 0), (3, 1, 0), (2, 1, 0)]\n"
                                             "        normal3f[] normals = [(0, 0, -1)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"Both\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "        point3f[] points = [(2, 4, 0), (3, 4, 0), (3, 5, 0), (2, 5, 0)]\n"
                                             "        normal3f[] normals = [(0, 0, 1)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "        normal3f[] primvars:N = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (-1, 0, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0.5, 0.5)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:uv = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "        color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        color3f[] primvars:Cd = [(0.5, 0.5, 0.5)] (\n"
                                             "            interpolation = \"constant\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Points \"Dots\"\n"
                                             "    {\n"
                                             "        point3f[] points = [(0, 9, 0), (1, 9, 0)]\n"
                                             "        normal3f[] normals = [(1, 0, 0), (0, 1, 0)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "}\n";

typedef std::array<float, 3> Vec3f;

// The float vertex attribute @p name, padded to three components, on the corners of the primitives read from @p path, in order.
std::vector<Vec3f>
cornerVec3s(const GeoDetail& detail,
            const char* name,
            const std::string& path)
{
    std::vector<Vec3f> out;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassVertex, name);
    if (!attribute) {
        return out;
    }
    for (GeoIndex i = 0; i < detail.primitiveCount(); ++i) {
        const GeoOffset primitive = detail.primitiveMap().offsetFromIndex(i);
        const GeoAttribute* paths = detail.findAttribute(eGeoAttribClassPrimitive, "path");
        if (!paths || std::string(paths->getString(std::size_t(primitive))) != path) {
            continue;
        }
        const GeoVertexRange r = detail.primitiveVertices(primitive);
        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
            Vec3f f = { 0.f, 0.f, 0.f };
            for (int c = 0; c < std::min(3, attribute->tupleSize()); ++c) {
                f[c] = attribute->get<float>(std::size_t(v), c);
            }
            out.push_back(f);
        }
    }

    return out;
}

// The 3-float point attribute @p name on the points read from the points prim @p path, in order.
std::vector<Vec3f>
pointVec3s(const GeoDetail& detail,
           const char* name,
           const std::string& path)
{
    std::vector<Vec3f> out;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    const GeoAttribute* paths = detail.findAttribute(eGeoAttribClassPoint, "path");
    if (!attribute || !paths || attribute->tupleSize() < 3) {
        return out;
    }
    for (GeoIndex i = 0; i < detail.pointCount(); ++i) {
        const GeoOffset point = detail.pointMap().offsetFromIndex(i);
        if (std::string(paths->getString(std::size_t(point))) != path) {
            continue;
        }
        Vec3f f = { 0.f, 0.f, 0.f };
        for (int c = 0; c < 3; ++c) {
            f[c] = attribute->get<float>(std::size_t(point), c);
        }
        out.push_back(f);
    }

    return out;
}

// The class holding the attribute @p name, or -1 when none or more than one does.
int
classOf(const GeoDetail& detail,
        const char* name)
{
    int found = -1;
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        if (detail.findAttribute(cls, name)) {
            if (found != -1) {
                return -1;
            }
            found = (int)cls;
        }
    }

    return found;
}

// The float attribute's value on each live element of its class, in index order.
std::vector<float>
floatsOf(const GeoDetail& detail,
         GeoAttribClassEnum cls,
         const char* name)
{
    std::vector<float> out;
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute) {
        return out;
    }
    if (cls == eGeoAttribClassDetail) {
        out.push_back(attribute->get<float>(0));

        return out;
    }
    const GeoIndexMap& map = cls == eGeoAttribClassPoint ? detail.pointMap() : (cls == eGeoAttribClassVertex ? detail.vertexMap() : detail.primitiveMap());
    for (GeoIndex i = 0; i < map.size(); ++i) {
        out.push_back(attribute->get<float>(std::size_t(map.offsetFromIndex(i))));
    }

    return out;
}

std::string
stringAt(const GeoDetail& detail,
         GeoAttribClassEnum cls,
         const char* name,
         GeoOffset offset)
{
    const GeoAttribute* attribute = detail.findAttribute(cls, name);

    return attribute ? std::string(attribute->getString(std::size_t(offset))) : std::string();
}

std::array<double, 3>
pivotOf(const GeoDetail& detail,
        GeoOffset primitive)
{
    return detail.pointPosition(detail.topology().vertexPoint(detail.topology().primitiveVertices(primitive).start));
}

bool
hasAttribute(const GeoDetail& detail,
             const char* name)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        if (detail.findAttribute(cls, name)) {
            return true;
        }
    }

    return false;
}

// The 3-float attribute's value on the primitive at @p index, or on the detail.
std::array<double, 3>
vec3Of(const GeoDetail& detail,
       GeoAttribClassEnum cls,
       const char* name,
       GeoIndex index)
{
    std::array<double, 3> out { 0., 0., 0. };
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute || attribute->tupleSize() != 3) {
        return out;
    }
    const GeoOffset offset = cls == eGeoAttribClassDetail ? GeoOffset(0) : detail.primitiveMap().offsetFromIndex(index);
    float v[3] = { 0.f, 0.f, 0.f };
    attribute->getTuple<float>(std::size_t(offset), std::span<float>(v, 3));
    out = { v[0], v[1], v[2] };

    return out;
}

void
expectNear(const std::array<double, 3>& expected,
           const std::array<double, 3>& got)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], got[i], 1e-9) << "component " << i;
    }
}
} // anonymous namespace

class USDToGeoControlsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(0.01);
    }

    virtual void TearDown() OVERRIDE
    {
        for (NodePtr& node : _nodes) {
            if (node) {
                node->destroyNode(false, false);
            }
        }
        _nodes.clear();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    std::string writeScene(const std::string& name,
                           const std::string& content)
    {
        const std::string path = _dir.path().toStdString() + "/" + name;
        QFile f(QString::fromStdString(path));

        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(content.c_str(), (qint64)content.size());

        return path;
    }

    // USDRead(content) -> USDToGeo(pattern, packed, World space); returns the USDToGeo node.
    NodePtr chain(const std::string& content,
                  const std::string& pattern)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr toGeo = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTOGEO));

        EXPECT_TRUE(reader && toGeo);
        if (!reader || !toGeo) {
            return NodePtr();
        }
        _nodes.push_back(toGeo);
        _nodes.push_back(reader);
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(writeScene("scene" + std::to_string(_nodes.size()) + ".usda", content));
        }
        setString(toGeo, kUSDToGeoParamPrimPattern, pattern);
        setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalNone);
        readPacked(toGeo);
        connectNodes(reader, toGeo, 0, true);

        return toGeo;
    }

    // USDXformPrim(/Anim, translate keyed from X 0 at frame 1 to X 19 at frame 20) -> USDToGeo(/Anim).
    NodePtr animatedXformChain()
    {
        NodePtr xform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        NodePtr toGeo = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTOGEO));

        EXPECT_TRUE(xform && toGeo);
        if (!xform || !toGeo) {
            return NodePtr();
        }
        _nodes.push_back(toGeo);
        _nodes.push_back(xform);
        setString(xform, kSceneParamPrimPath, "/Anim");
        if (KnobDouble* translate = knob<KnobDouble>(xform, kSceneParamTranslate)) {
            translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
            translate->setValueAtTime(20., 19., ViewSpec::all(), 0);
        }
        setString(toGeo, kUSDToGeoParamPrimPattern, "/Anim");
        setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalNone);
        readPacked(toGeo);
        connectNodes(xform, toGeo, 0, true);

        return toGeo;
    }

    // The packed checks place prims and pivots in world space.
    static void readPacked(const NodePtr& toGeo)
    {
        setBool(toGeo, kUSDToGeoParamUnpack, false);
        setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceWorld);
    }

    static void readUnpacked(const NodePtr& toGeo)
    {
        setBool(toGeo, kUSDToGeoParamUnpack, true);
        setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceComponent);
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = dynamic_cast<K*>(node->getKnobByName(name).get());

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        if (KnobBool* k = knob<KnobBool>(node, name)) {
            k->setValue(value);
        }
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        if (KnobString* k = knob<KnobString>(node, name)) {
            k->setValue(value);
        }
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        if (KnobChoice* k = knob<KnobChoice>(node, name)) {
            k->setValue(value);
        }
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        if (KnobDouble* k = knob<KnobDouble>(node, name)) {
            k->setValue(value);
        }
    }

    static GeoDetailConstPtr evaluate(const NodePtr& node,
                                      double time = 1.)
    {
        GeoDetailConstPtr detail;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), &detail, &error)) << error;

        return detail;
    }

    static std::vector<std::string> paths(const GeoDetail& detail)
    {
        std::vector<std::string> out;
        for (GeoIndex i = 0; i < detail.primitiveCount(); ++i) {
            out.push_back(stringAt(detail, eGeoAttribClassPrimitive, "path", detail.primitiveMap().offsetFromIndex(i)));
        }

        return out;
    }

    NodePtr merged(const NodePtr& first,
                   const NodePtr& second)
    {
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOMERGE));

        EXPECT_TRUE(bool(merge));
        if (!merge) {
            return NodePtr();
        }
        _nodes.insert(_nodes.begin(), merge);
        connectNodes(first, merge, 0, true);
        connectNodes(second, merge, 1, true);

        return merge;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = -1;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

private:
    QTemporaryDir _dir;
    std::vector<NodePtr> _nodes;
};

TEST_F(USDToGeoControlsTest, ComponentsTraversalGivesOnePackedPrimitivePerComponent)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalComponents);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    EXPECT_EQ(paths(*detail), (std::vector<std::string> { "/World/Chair", "/World/Table" }));
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        EXPECT_EQ(detail->topology().primitiveType(primitive), eGeoPrimitivePackedUSD);
    }
}

TEST_F(USDToGeoControlsTest, GprimsTraversalSkipsOtherPurposesAndInactivePrims)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_EQ(paths(*detail), (std::vector<std::string> { "/World/Chair/Seat", "/World/Chair/Leg", "/World/Table/Top" }));

    setString(toGeo, kUSDToGeoParamPurpose, "default guide");
    const GeoDetailConstPtr withGuides = evaluate(toGeo);
    ASSERT_TRUE(withGuides != nullptr);
    EXPECT_EQ(paths(*withGuides), (std::vector<std::string> { "/World/Chair/Seat", "/World/Chair/Leg", "/World/Table/Top", "/World/Table/Guide" }));
}

TEST_F(USDToGeoControlsTest, AnUnknownPurposeIsAnError)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World/*");
    ASSERT_TRUE(toGeo != nullptr);
    setString(toGeo, kUSDToGeoParamPurpose, "default rendr");
    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, toGeo->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &detail, &error));
}

TEST_F(USDToGeoControlsTest, AnEmptyPurposeListIsAnError)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World/*");
    ASSERT_TRUE(toGeo != nullptr);
    for (const char* blank : { "", " , " }) {
        SCOPED_TRACE(blank);
        setString(toGeo, kUSDToGeoParamPurpose, blank);
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, toGeo->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &detail, &error));
    }
}

TEST_F(USDToGeoControlsTest, NameAttributeHoldsEachPrimsName)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World/Chair/*");
    ASSERT_TRUE(toGeo != nullptr);
    setString(toGeo, kUSDToGeoParamNameAttribute, "name");
    setString(toGeo, kUSDToGeoParamPathAttribute, "srcpath");
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "path") == nullptr);
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, "srcpath", 0), "/World/Chair/Seat");
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, "name", 0), "Seat");
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, "name", 1), "Leg");

    // The same attributes when unpacked.
    readUnpacked(toGeo);
    const GeoDetailConstPtr unpacked = evaluate(toGeo);
    ASSERT_TRUE(unpacked != nullptr);
    ASSERT_EQ(unpacked->primitiveCount(), GeoIndex(2));
    EXPECT_EQ(stringAt(*unpacked, eGeoAttribClassPrimitive, "srcpath", 1), "/World/Chair/Leg");
    EXPECT_EQ(stringAt(*unpacked, eGeoAttribClassPrimitive, "name", 1), "Leg");
}

TEST_F(USDToGeoControlsTest, AnInactivePrimIsSkippedUnlessInactivePrimsAreIncluded)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World/*");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_EQ(paths(*detail), (std::vector<std::string> { "/World/Chair", "/World/Table" }));
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, kGeoUsdActiveAttr) == nullptr);

    setBool(toGeo, kUSDToGeoParamExcludeInactivePrimitives, false);
    const GeoDetailConstPtr all = evaluate(toGeo);
    ASSERT_TRUE(all != nullptr);
    ASSERT_EQ(paths(*all), (std::vector<std::string> { "/World/Chair", "/World/Table", "/World/Off" }));
    const GeoAttribute* active = all->findAttribute(eGeoAttribClassPrimitive, kGeoUsdActiveAttr);
    ASSERT_TRUE(active != nullptr);
    EXPECT_EQ(active->get<std::int32_t>(0), 1);
    EXPECT_EQ(active->get<std::int32_t>(1), 1);
    EXPECT_EQ(active->get<std::int32_t>(2), 0);

    readUnpacked(toGeo);
    setString(toGeo, kUSDToGeoParamPrimPattern, "/World/Chair/Seat /World/Off");
    const GeoDetailConstPtr unpacked = evaluate(toGeo);
    ASSERT_TRUE(unpacked != nullptr);
    ASSERT_EQ(unpacked->primitiveCount(), GeoIndex(2));
    const GeoAttribute* unpackedActive = unpacked->findAttribute(eGeoAttribClassPrimitive, kGeoUsdActiveAttr);
    ASSERT_TRUE(unpackedActive != nullptr);
    EXPECT_EQ(unpackedActive->get<std::int32_t>(0), 1);
    EXPECT_EQ(unpackedActive->get<std::int32_t>(1), 0);
}

TEST_F(USDToGeoControlsTest, ImportPointInstancesGivesOnePackedPrimitivePerInstance)
{
    const NodePtr toGeo = chain(kInstancerScene, "/Inst");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr whole = evaluate(toGeo);
    ASSERT_TRUE(whole != nullptr);
    EXPECT_EQ(paths(*whole), (std::vector<std::string> { "/Inst" }));

    setBool(toGeo, kUSDToGeoParamImportPointInstances, true);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(paths(*detail), (std::vector<std::string> { "/Inst/Protos/Ball", "/Inst/Protos/Ball" }));
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        EXPECT_EQ(std::string(geoPackedUSDPath(*detail, primitive)), "/Inst/Protos/Ball");
        EXPECT_EQ(geoPackedUSDParentTransform(*detail, primitive), geoMatrixIdentity());
    }
    const GeoMatrix4 second = geoPackedTransform(*detail, 1);
    expectNear({ 5., 0., 0. }, { second[3], second[7], second[11] });
    expectNear({ 5., 0., 0. }, pivotOf(*detail, 1));

    const GeoAttribute* id = detail->findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->get<std::int64_t>(std::size_t(detail->topology().vertexPoint(detail->topology().primitiveVertices(0).start))), 7);
    EXPECT_EQ(id->get<std::int64_t>(std::size_t(detail->topology().vertexPoint(detail->topology().primitiveVertices(1).start))), 8);
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, "usdvisibility", 0), "inherited");
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, "usdvisibility", 1), "invisible");
}

TEST_F(USDToGeoControlsTest, AnAnimatedPrototypeOutsideTheInstancerMakesTheInstancesVary)
{
    // A stale frame-1 entry must still be there to be served at frame 20.
    DisableUnreachableRAMPurging noPurging;
    const NodePtr toGeo = chain(kOutsidePrototypeScene, "/Inst");
    ASSERT_TRUE(toGeo != nullptr);
    setBool(toGeo, kUSDToGeoParamImportPointInstances, true);
    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr first = evaluate(toGeo, 1.);
    ASSERT_TRUE(first != nullptr);
    ASSERT_EQ(first->primitiveCount(), GeoIndex(1));
    expectNear({ 0., 0., 0. }, pivotOf(*first, 0));
    EXPECT_TRUE(toGeo->getEffectInstance()->isFrameVaryingOrAnimated_Recursive());

    const GeoDetailConstPtr last = evaluate(toGeo, 20.);
    ASSERT_TRUE(last != nullptr);
    ASSERT_EQ(last->primitiveCount(), GeoIndex(1));
    expectNear({ 19., 0., 0. }, pivotOf(*last, 0));
}

TEST_F(USDToGeoControlsTest, AStaticSampleReadsTheImportFrameAtEveryFrame)
{
    const NodePtr toGeo = chain(kTimeScene, "/Anim");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr animated = evaluate(toGeo, 20.);
    ASSERT_TRUE(animated != nullptr);
    ASSERT_EQ(animated->primitiveCount(), GeoIndex(1));
    expectNear({ 19., 0., 0. }, pivotOf(*animated, 0));

    setChoice(toGeo, kUSDToGeoParamTimeSample, (int)eUSDToGeoTimeSampleStatic);
    setDouble(toGeo, kUSDToGeoParamImportFrame, 10.);
    const GeoDetailConstPtr first = evaluate(toGeo, 1.);
    const GeoDetailConstPtr last = evaluate(toGeo, 20.);
    ASSERT_TRUE(first && last);
    ASSERT_EQ(first->primitiveCount(), GeoIndex(1));
    ASSERT_EQ(last->primitiveCount(), GeoIndex(1));
    expectNear({ 9., 0., 0. }, pivotOf(*first, 0));
    expectNear({ 9., 0., 0. }, pivotOf(*last, 0));

    // The same when unpacked: the points are read at the import frame.
    readUnpacked(toGeo);
    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceWorld);
    const GeoDetailConstPtr unpackedFirst = evaluate(toGeo, 1.);
    const GeoDetailConstPtr unpackedLast = evaluate(toGeo, 20.);
    ASSERT_TRUE(unpackedFirst && unpackedLast);
    ASSERT_EQ(unpackedFirst->pointCount(), GeoIndex(4));
    ASSERT_EQ(unpackedLast->pointCount(), GeoIndex(4));
    for (GeoIndex i = 0; i < 4; ++i) {
        expectNear(unpackedFirst->pointPosition(unpackedFirst->pointMap().offsetFromIndex(i)), unpackedLast->pointPosition(unpackedLast->pointMap().offsetFromIndex(i)));
    }
    expectNear({ 9., 0., 0. }, unpackedFirst->pointPosition(unpackedFirst->pointMap().offsetFromIndex(0)));
}

TEST_F(USDToGeoControlsTest, AStaticSampleIsTimeInvariantBelowAnAnimatedInput)
{
    // The cache-hit check needs the frame-1 entry to still be there.
    DisableUnreachableRAMPurging noPurging;
    const NodePtr animated = animatedXformChain();
    ASSERT_TRUE(animated != nullptr);
    setChoice(animated, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr atFrame20 = evaluate(animated, 20.);
    ASSERT_TRUE(atFrame20 != nullptr);
    ASSERT_EQ(atFrame20->primitiveCount(), GeoIndex(1));
    expectNear({ 19., 0., 0. }, pivotOf(*atFrame20, 0));
    EXPECT_TRUE(animated->getEffectInstance()->isFrameVaryingOrAnimated_Recursive());

    setChoice(animated, kUSDToGeoParamTimeSample, (int)eUSDToGeoTimeSampleStatic);
    setDouble(animated, kUSDToGeoParamImportFrame, 10.);
    EXPECT_FALSE(animated->getEffectInstance()->isFrameVaryingOrAnimated_Recursive());
    const GeoDetailConstPtr first = evaluate(animated, 1.);
    const GeoDetailConstPtr last = evaluate(animated, 20.);
    ASSERT_TRUE(first && last);
    ASSERT_EQ(first->primitiveCount(), GeoIndex(1));
    const NodePtr xform = animated->getInput(0);
    ASSERT_TRUE(xform != nullptr);
    KnobDouble* translate = knob<KnobDouble>(xform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    expectNear({ translate->getValueAtTime(10., 0), 0., 0. }, pivotOf(*first, 0));
    EXPECT_EQ(first.get(), last.get());
}

TEST_F(USDToGeoControlsTest, PivotLocationPutsThePointAtTheCentroidOrTheOrigin)
{
    const NodePtr toGeo = chain(kTimeScene, "/Still");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr centroid = evaluate(toGeo);
    ASSERT_TRUE(centroid != nullptr);
    ASSERT_EQ(centroid->primitiveCount(), GeoIndex(1));
    expectNear({ 10.5, 0.5, 0. }, pivotOf(*centroid, 0));

    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr origin = evaluate(toGeo);
    ASSERT_TRUE(origin != nullptr);
    ASSERT_EQ(origin->primitiveCount(), GeoIndex(1));
    expectNear({ 10., 0., 0. }, pivotOf(*origin, 0));
    // The pivot does not move the contents.
    EXPECT_EQ(geoPackedTransform(*origin, 0), geoPackedTransform(*centroid, 0));
}

TEST_F(USDToGeoControlsTest, ImportPrimvarsFiltersByUsdName)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr all = evaluate(toGeo);
    ASSERT_TRUE(all != nullptr);
    EXPECT_TRUE(hasAttribute(*all, "Cd"));
    EXPECT_TRUE(hasAttribute(*all, "foo"));

    setString(toGeo, kUSDToGeoParamImportPrimvars, "* ^displayColor");
    const GeoDetailConstPtr filtered = evaluate(toGeo);
    ASSERT_TRUE(filtered != nullptr);
    EXPECT_FALSE(hasAttribute(*filtered, "Cd"));
    EXPECT_TRUE(hasAttribute(*filtered, "foo"));
    EXPECT_TRUE(hasAttribute(*filtered, "uv"));
}

TEST_F(USDToGeoControlsTest, InheritedPrimvarsAndCustomAttributesAreReadOnRequest)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr plain = evaluate(toGeo);
    ASSERT_TRUE(plain != nullptr);
    EXPECT_FALSE(hasAttribute(*plain, "shade"));
    EXPECT_FALSE(hasAttribute(*plain, "weight"));

    setBool(toGeo, kUSDToGeoParamImportInheritedPrimvars, true);
    setString(toGeo, kUSDToGeoParamImportAttributes, "weight");
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_TRUE(hasAttribute(*detail, "shade"));
    const GeoAttribute* weight = detail->findAttribute(eGeoAttribClassPoint, "weight");
    ASSERT_TRUE(weight != nullptr);
    EXPECT_EQ(weight->get<float>(std::size_t(detail->pointMap().offsetFromIndex(5))), 5.f);
}

TEST_F(USDToGeoControlsTest, TranslateStToUvAndNonTransformingPrimvars)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_TRUE(hasAttribute(*detail, "uv"));
    EXPECT_FALSE(hasAttribute(*detail, "st"));
    const GeoAttribute* rest = detail->findAttribute(eGeoAttribClassPoint, "rest");
    ASSERT_TRUE(rest != nullptr);
    EXPECT_EQ(rest->typeInfo(), eGeoTypeInfoNone);

    setBool(toGeo, kUSDToGeoParamTranslateStToUv, false);
    setString(toGeo, kUSDToGeoParamNonTransformingPrimvars, "");
    const GeoDetailConstPtr kept = evaluate(toGeo);
    ASSERT_TRUE(kept != nullptr);
    EXPECT_TRUE(hasAttribute(*kept, "st"));
    EXPECT_FALSE(hasAttribute(*kept, "uv"));
    const GeoAttribute* transforming = kept->findAttribute(eGeoAttribClassPoint, "rest");
    ASSERT_TRUE(transforming != nullptr);
    EXPECT_EQ(transforming->typeInfo(), eGeoTypeInfoPoint);
}

TEST_F(USDToGeoControlsTest, LocalSpaceRecordsTheWorldMatrixAsTheRootXform)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceLocal);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));
    const GeoAttribute* xform = detail->findAttribute(eGeoAttribClassPrimitive, kGeoUsdXformAttr);
    const GeoAttribute* rootXform = detail->findAttribute(eGeoAttribClassPrimitive, kGeoUsdRootXformAttr);
    ASSERT_TRUE(xform != nullptr);
    ASSERT_TRUE(rootXform != nullptr);
    EXPECT_EQ(xform->tupleSize(), 16);
    EXPECT_EQ(xform->typeInfo(), eGeoTypeInfoNone);
    EXPECT_EQ(rootXform->tupleSize(), 16);
    const GeoMatrix4 identity = geoMatrixFromUsd(PXR_NS::GfMatrix4d(1.));
    const GeoMatrix4 world = geoMatrixFromUsd(PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(10., 0., 0.)));
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        GeoMatrix4 got {};
        xform->getTuple<double>(std::size_t(primitive), std::span<double>(got.data(), got.size()));
        EXPECT_EQ(got, identity) << primitive;
        rootXform->getTuple<double>(std::size_t(primitive), std::span<double>(got.data(), got.size()));
        EXPECT_EQ(got, world) << primitive;
    }
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, kGeoUsdSourcePathAttr, 0), "/Geo/Bound");
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, kGeoUsdRootPathAttr, 1), "/Geo/Bound");
}

TEST_F(USDToGeoControlsTest, MaterialPathFollowsTheBindingAndItsSubsets)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, kGeoUsdMaterialPathAttr, 0), "/mtl/a");
    EXPECT_EQ(stringAt(*detail, eGeoAttribClassPrimitive, kGeoUsdMaterialPathAttr, 1), "/mtl/b");

    setBool(toGeo, kUSDToGeoParamImportMaterialPath, false);
    const GeoDetailConstPtr without = evaluate(toGeo);
    ASSERT_TRUE(without != nullptr);
    EXPECT_TRUE(without->findAttribute(eGeoAttribClassPrimitive, kGeoUsdMaterialPathAttr) == nullptr);
}

TEST_F(USDToGeoControlsTest, LocalSpaceLeavesThePointsInThePrimsOwnSpace)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceWorld);
    const GeoDetailConstPtr world = evaluate(toGeo);
    ASSERT_TRUE(world != nullptr);
    expectNear({ 10., 0., 0. }, world->pointPosition(world->pointMap().offsetFromIndex(0)));
    const GeoMatrix4 identity = geoMatrixFromUsd(PXR_NS::GfMatrix4d(1.));
    const GeoAttribute* worldRoot = world->findAttribute(eGeoAttribClassPrimitive, kGeoUsdRootXformAttr);
    ASSERT_TRUE(worldRoot != nullptr);
    GeoMatrix4 got {};
    worldRoot->getTuple<double>(0, std::span<double>(got.data(), got.size()));
    EXPECT_EQ(got, identity);

    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceLocal);
    const GeoDetailConstPtr local = evaluate(toGeo);
    ASSERT_TRUE(local != nullptr);
    ASSERT_EQ(local->pointCount(), GeoIndex(6));
    expectNear({ 0., 0., 0. }, local->pointPosition(local->pointMap().offsetFromIndex(0)));
    expectNear({ 2., 1., 0. }, local->pointPosition(local->pointMap().offsetFromIndex(5)));
    const GeoAttribute* localRoot = local->findAttribute(eGeoAttribClassPrimitive, kGeoUsdRootXformAttr);
    ASSERT_TRUE(localRoot != nullptr);
    localRoot->getTuple<double>(0, std::span<double>(got.data(), got.size()));
    EXPECT_EQ(got, geoMatrixFromUsd(PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(10., 0., 0.))));
}

TEST_F(USDToGeoControlsTest, PromoteConstantsIfDifferentKeepsSharedValuesOnTheDetail)
{
    const NodePtr toGeo = chain(kConstantsScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(paths(*detail), (std::vector<std::string> { "/Geo/A", "/Geo/B" }));

    EXPECT_EQ(classOf(*detail, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassDetail, "same"), (std::vector<float> { 3.f }));
    EXPECT_EQ(classOf(*detail, "diff"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 2.f }));
}

TEST_F(USDToGeoControlsTest, PromoteConstantsCopiesEachPrimsValueOntoTheChosenClass)
{
    const NodePtr toGeo = chain(kConstantsScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPrimitive);
    const GeoDetailConstPtr primitive = evaluate(toGeo);
    ASSERT_TRUE(primitive != nullptr);
    EXPECT_EQ(classOf(*primitive, "same"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*primitive, eGeoAttribClassPrimitive, "same"), (std::vector<float> { 3.f, 3.f }));
    EXPECT_EQ(classOf(*primitive, "diff"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*primitive, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPoint);
    const GeoDetailConstPtr point = evaluate(toGeo);
    ASSERT_TRUE(point != nullptr);
    EXPECT_EQ(classOf(*point, "same"), (int)eGeoAttribClassPoint);
    EXPECT_EQ(floatsOf(*point, eGeoAttribClassPoint, "same"), (std::vector<float>(8, 3.f)));
    EXPECT_EQ(classOf(*point, "diff"), (int)eGeoAttribClassPoint);
    EXPECT_EQ(floatsOf(*point, eGeoAttribClassPoint, "diff"), (std::vector<float> { 1.f, 1.f, 1.f, 1.f, 2.f, 2.f, 2.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsVertex);
    const GeoDetailConstPtr vertex = evaluate(toGeo);
    ASSERT_TRUE(vertex != nullptr);
    EXPECT_EQ(classOf(*vertex, "same"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(floatsOf(*vertex, eGeoAttribClassVertex, "same"), (std::vector<float>(8, 3.f)));
    EXPECT_EQ(classOf(*vertex, "diff"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(floatsOf(*vertex, eGeoAttribClassVertex, "diff"), (std::vector<float> { 1.f, 1.f, 1.f, 1.f, 2.f, 2.f, 2.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsDetail);
    const GeoDetailConstPtr onDetail = evaluate(toGeo);
    ASSERT_TRUE(onDetail != nullptr);
    EXPECT_EQ(classOf(*onDetail, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*onDetail, eGeoAttribClassDetail, "same"), (std::vector<float> { 3.f }));
    // The last prim read wins.
    EXPECT_EQ(classOf(*onDetail, "diff"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*onDetail, eGeoAttribClassDetail, "diff"), (std::vector<float> { 2.f }));
}

TEST_F(USDToGeoControlsTest, PromoteConstantsPutsAnInstancersConstantsOnEveryInstance)
{
    const NodePtr toGeo = chain(kInstancerConstantsScene, "/Instancers");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    setBool(toGeo, kUSDToGeoParamImportPointInstances, true);

    const GeoDetailConstPtr ifDifferent = evaluate(toGeo);
    ASSERT_TRUE(ifDifferent != nullptr);
    ASSERT_EQ(ifDifferent->primitiveCount(), GeoIndex(4));
    EXPECT_EQ(classOf(*ifDifferent, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*ifDifferent, eGeoAttribClassDetail, "same"), (std::vector<float> { 3.f }));
    EXPECT_EQ(classOf(*ifDifferent, "diff"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*ifDifferent, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 1.f, 2.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPoint);
    const GeoDetailConstPtr point = evaluate(toGeo);
    ASSERT_TRUE(point != nullptr);
    ASSERT_EQ(point->primitiveCount(), GeoIndex(4));
    const GeoAttribute* diff = point->findAttribute(eGeoAttribClassPoint, "diff");
    const GeoAttribute* same = point->findAttribute(eGeoAttribClassPoint, "same");
    ASSERT_TRUE(diff != nullptr);
    ASSERT_TRUE(same != nullptr);
    const float expected[] = { 1.f, 1.f, 2.f, 2.f };
    for (GeoIndex i = 0; i < 4; ++i) {
        const GeoOffset primitive = point->primitiveMap().offsetFromIndex(i);
        const std::size_t pivot = std::size_t(point->topology().vertexPoint(point->topology().primitiveVertices(primitive).start));
        EXPECT_EQ(diff->get<float>(pivot), expected[i]) << "instance " << i;
        EXPECT_EQ(same->get<float>(pivot), 3.f) << "instance " << i;
    }

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPrimitive);
    const GeoDetailConstPtr primitive = evaluate(toGeo);
    ASSERT_TRUE(primitive != nullptr);
    EXPECT_EQ(classOf(*primitive, "same"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*primitive, eGeoAttribClassPrimitive, "same"), (std::vector<float>(4, 3.f)));
    EXPECT_EQ(floatsOf(*primitive, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 1.f, 2.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsVertex);
    const GeoDetailConstPtr vertex = evaluate(toGeo);
    ASSERT_TRUE(vertex != nullptr);
    EXPECT_EQ(classOf(*vertex, "diff"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(floatsOf(*vertex, eGeoAttribClassVertex, "diff"), (std::vector<float> { 1.f, 1.f, 2.f, 2.f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsDetail);
    const GeoDetailConstPtr onDetail = evaluate(toGeo);
    ASSERT_TRUE(onDetail != nullptr);
    EXPECT_EQ(classOf(*onDetail, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(classOf(*onDetail, "diff"), (int)eGeoAttribClassDetail);
}

TEST_F(USDToGeoControlsTest, InstancesAndUnpackedPrimsPromoteConstantsAlike)
{
    const NodePtr instances = chain(kInstancerConstantsScene, "/Instancers/First");
    const NodePtr unpacked = chain(kInstancerConstantsScene, "/Quad");
    ASSERT_TRUE(instances != nullptr);
    ASSERT_TRUE(unpacked != nullptr);
    setBool(instances, kUSDToGeoParamImportPointInstances, true);
    readUnpacked(unpacked);
    const USDToGeoPromoteConstantsEnum options[] = {
        eUSDToGeoPromoteConstantsPrimitiveIfDifferent,
        eUSDToGeoPromoteConstantsPrimitive,
        eUSDToGeoPromoteConstantsPoint,
        eUSDToGeoPromoteConstantsVertex,
        eUSDToGeoPromoteConstantsDetail,
    };
    for (USDToGeoPromoteConstantsEnum option : options) {
        setChoice(instances, kUSDToGeoParamPromoteConstants, (int)option);
        setChoice(unpacked, kUSDToGeoParamPromoteConstants, (int)option);
        const GeoDetailConstPtr fromInstances = evaluate(instances);
        const GeoDetailConstPtr fromQuad = evaluate(unpacked);
        ASSERT_TRUE(fromInstances != nullptr);
        ASSERT_TRUE(fromQuad != nullptr);
        for (const char* name : { "same", "diff" }) {
            const int cls = classOf(*fromQuad, name);
            EXPECT_NE(cls, -1) << name << ", option " << (int)option;
            EXPECT_EQ(classOf(*fromInstances, name), cls) << name << ", option " << (int)option;
            if (cls != -1) {
                const std::vector<float> values = floatsOf(*fromInstances, (GeoAttribClassEnum)cls, name);
                EXPECT_FALSE(values.empty()) << name << ", option " << (int)option;
                for (float v : values) {
                    EXPECT_EQ(v, floatsOf(*fromQuad, (GeoAttribClassEnum)cls, name).front()) << name << ", option " << (int)option;
                }
            }
        }
    }
}

TEST_F(USDToGeoControlsTest, PromoteConstantsIfDifferentIgnoresAPrimTheReadSkips)
{
    const NodePtr toGeo = chain(kConstantEdgesScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(paths(*detail), (std::vector<std::string> { "/Geo/A", "/Geo/B" }));

    EXPECT_EQ(classOf(*detail, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassDetail, "same"), (std::vector<float> { 3.f }));
    EXPECT_EQ(classOf(*detail, "diff"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 2.f }));
}

TEST_F(USDToGeoControlsTest, PromoteConstantsIfDifferentTurnsASharedBoolIntoAGroup)
{
    const NodePtr toGeo = chain(kConstantEdgesScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));

    const GeoElementGroup* flag = detail->findGroup(eGeoAttribClassPrimitive, "flag");
    ASSERT_TRUE(flag != nullptr);
    EXPECT_TRUE(flag->contains(detail->primitiveMap().offsetFromIndex(0)));
    EXPECT_TRUE(flag->contains(detail->primitiveMap().offsetFromIndex(1)));
    EXPECT_TRUE(detail->findGroup(eGeoAttribClassDetail, "flag") == nullptr);
    EXPECT_EQ(messageOf(toGeo).find("bool primvar flag"), std::string::npos) << messageOf(toGeo);
}

TEST_F(USDToGeoControlsTest, PromoteConstantsWarnsAndSkipsTheSecondTypeOfAClashingConstant)
{
    const NodePtr toGeo = chain(kConstantEdgesScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));

    EXPECT_EQ(classOf(*detail, "clash"), (int)eGeoAttribClassPrimitive);
    const std::vector<float> clash = floatsOf(*detail, eGeoAttribClassPrimitive, "clash");
    ASSERT_EQ(clash.size(), std::size_t(2));
    EXPECT_EQ(clash[0], 1.f);
    const std::string message = messageOf(toGeo);
    EXPECT_NE(message.find("/Geo/B"), std::string::npos) << message;
    EXPECT_NE(message.find("the attribute clash already exists with another type"), std::string::npos) << message;
}

TEST_F(USDToGeoControlsTest, PromoteConstantsIfDifferentComparesFlattenedNormalsInWorldSpace)
{
    const NodePtr toGeo = chain(kRotatedNormalsScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceLocal);

    const GeoDetailConstPtr local = evaluate(toGeo);
    ASSERT_TRUE(local != nullptr);
    EXPECT_EQ(classOf(*local, "N"), (int)eGeoAttribClassDetail);
    expectNear({ 0., 0., 1. }, vec3Of(*local, eGeoAttribClassDetail, "N", 0));

    setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceWorld);
    const GeoDetailConstPtr world = evaluate(toGeo);
    ASSERT_TRUE(world != nullptr);
    ASSERT_EQ(paths(*world), (std::vector<std::string> { "/Geo/A", "/Geo/B" }));
    EXPECT_EQ(classOf(*world, "N"), (int)eGeoAttribClassPrimitive);
    const std::array<double, 3> a = vec3Of(*world, eGeoAttribClassPrimitive, "N", 0);
    const std::array<double, 3> b = vec3Of(*world, eGeoAttribClassPrimitive, "N", 1);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(a[i], i == 2 ? 1. : 0., 1e-6) << "component " << i;
        EXPECT_NEAR(b[i], i == 0 ? 1. : 0., 1e-6) << "component " << i;
    }
}

TEST_F(USDToGeoControlsTest, PromoteConstantsOnPointsAndCurves)
{
    const NodePtr toGeo = chain(kPointsAndCurvesScene, "/Geo");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    readUnpacked(toGeo);
    const auto prefix = [](const std::vector<float>& values, std::size_t n) {
        return std::vector<float>(values.begin(), values.begin() + std::min(n, values.size()));
    };

    for (USDToGeoPromoteConstantsEnum option : { eUSDToGeoPromoteConstantsPrimitiveIfDifferent, eUSDToGeoPromoteConstantsPrimitive }) {
        setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)option);
        const GeoDetailConstPtr detail = evaluate(toGeo);
        ASSERT_TRUE(detail != nullptr);
        ASSERT_EQ(detail->pointCount(), GeoIndex(6));
        ASSERT_EQ(detail->primitiveCount(), GeoIndex(1));
        // The curve's constants go to its vertices rather than its primitive, so that the
        // points' values, which the curve's points also hold, never stand in for its own.
        EXPECT_EQ(prefix(floatsOf(*detail, eGeoAttribClassPoint, "c"), 3), (std::vector<float>(3, 4.f))) << "option " << (int)option;
        EXPECT_EQ(floatsOf(*detail, eGeoAttribClassVertex, "c"), (std::vector<float>(3, 5.f))) << "option " << (int)option;
        EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "c") == nullptr) << "option " << (int)option;
        EXPECT_EQ(prefix(floatsOf(*detail, eGeoAttribClassPoint, "pscale"), 3), (std::vector<float>(3, .25f))) << "option " << (int)option;
        EXPECT_EQ(floatsOf(*detail, eGeoAttribClassVertex, "pscale"), (std::vector<float>(3, .125f))) << "option " << (int)option;
        EXPECT_TRUE(detail->findAttribute(eGeoAttribClassDetail, "c") == nullptr) << "option " << (int)option;
    }

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPoint);
    const GeoDetailConstPtr point = evaluate(toGeo);
    ASSERT_TRUE(point != nullptr);
    EXPECT_EQ(classOf(*point, "c"), (int)eGeoAttribClassPoint);
    EXPECT_EQ(floatsOf(*point, eGeoAttribClassPoint, "c"), (std::vector<float> { 4.f, 4.f, 4.f, 5.f, 5.f, 5.f }));
    EXPECT_EQ(classOf(*point, "pscale"), (int)eGeoAttribClassPoint);
    EXPECT_EQ(floatsOf(*point, eGeoAttribClassPoint, "pscale"), (std::vector<float> { .25f, .25f, .25f, .125f, .125f, .125f }));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsVertex);
    const GeoDetailConstPtr vertex = evaluate(toGeo);
    ASSERT_TRUE(vertex != nullptr);
    EXPECT_EQ(prefix(floatsOf(*vertex, eGeoAttribClassPoint, "c"), 3), (std::vector<float>(3, 4.f)));
    EXPECT_EQ(floatsOf(*vertex, eGeoAttribClassVertex, "c"), (std::vector<float>(3, 5.f)));
    EXPECT_EQ(floatsOf(*vertex, eGeoAttribClassVertex, "pscale"), (std::vector<float>(3, .125f)));

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsDetail);
    const GeoDetailConstPtr onDetail = evaluate(toGeo);
    ASSERT_TRUE(onDetail != nullptr);
    EXPECT_EQ(classOf(*onDetail, "c"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*onDetail, eGeoAttribClassDetail, "c"), (std::vector<float> { 5.f }));
    EXPECT_EQ(classOf(*onDetail, "pscale"), (int)eGeoAttribClassDetail);
}

TEST_F(USDToGeoControlsTest, PromoteConstantsWarnsWhenThePrimHasNoElementsOfTheClass)
{
    const NodePtr toGeo = chain(kFacelessMeshScene, "/Bare");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPrimitive);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_EQ(detail->pointCount(), GeoIndex(3));
    EXPECT_FALSE(hasAttribute(*detail, "c"));
    const std::string message = messageOf(toGeo);
    EXPECT_NE(message.find("the constant c is skipped: the prim has no primitives"), std::string::npos) << message;

    setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)eUSDToGeoPromoteConstantsPoint);
    const GeoDetailConstPtr point = evaluate(toGeo);
    ASSERT_TRUE(point != nullptr);
    EXPECT_EQ(floatsOf(*point, eGeoAttribClassPoint, "c"), (std::vector<float>(3, 4.f)));
}

TEST_F(USDToGeoControlsTest, PromoteConstantsIfDifferentIgnoresAnInstancerWithoutInstances)
{
    const NodePtr toGeo = chain(kEmptyInstancerScene, "/Instancers");
    ASSERT_TRUE(toGeo != nullptr);
    setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
    setBool(toGeo, kUSDToGeoParamImportPointInstances, true);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(4));

    EXPECT_EQ(classOf(*detail, "same"), (int)eGeoAttribClassDetail);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassDetail, "same"), (std::vector<float> { 3.f }));
    EXPECT_EQ(classOf(*detail, "diff"), (int)eGeoAttribClassPrimitive);
    EXPECT_EQ(floatsOf(*detail, eGeoAttribClassPrimitive, "diff"), (std::vector<float> { 1.f, 1.f, 2.f, 2.f }));
}

TEST_F(USDToGeoControlsTest, SkippedPrimsAreReportedAsAQuietInfoMessageOnTheNode)
{
    const NodePtr toGeo = chain(kHierarchyScene, "/World/*");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setString(toGeo, kUSDToGeoParamPrimPattern, "/World/Chair/Seat /World/Chair");
    ASSERT_TRUE(evaluate(toGeo) != nullptr);

    QString message;
    int type = -1;
    toGeo->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(type, int(eMessageTypeInfo));
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Chair"))) << message.toStdString();
    EXPECT_TRUE(toGeo->hasPersistentMessage());

    setString(toGeo, kUSDToGeoParamPrimPattern, "/World/Chair/Seat");
    ASSERT_TRUE(evaluate(toGeo) != nullptr);
    EXPECT_FALSE(toGeo->hasPersistentMessage());
}

TEST_F(USDToGeoControlsTest, PerCornerAndPerFaceNormalsReadToVerticesOnly)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Face /Geo/Flat");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    EXPECT_EQ(classOf(*detail, "N"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Face"), (std::vector<Vec3f> { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { -1.f, 0.f, 0.f } }));
    EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Flat"), (std::vector<Vec3f> { { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 1.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 1.f, 0.f } }));
}

TEST_F(USDToGeoControlsTest, PerPointAndPerFaceNormalsReadToVertices)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Soft /Geo/Flat");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    EXPECT_EQ(classOf(*detail, "N"), (int)eGeoAttribClassVertex);
    // Each corner takes the normal of the point it uses.
    EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Soft"), (std::vector<Vec3f> { { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, -1.f }, { 1.f, 0.f, 0.f } }));
    EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Flat").size(), std::size_t(8));
}

TEST_F(USDToGeoControlsTest, AConstantNormalJoinsPerCornerNormalsOnTheVertices)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Const /Geo/Face");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    for (USDToGeoPromoteConstantsEnum option : { eUSDToGeoPromoteConstantsPrimitiveIfDifferent, eUSDToGeoPromoteConstantsDetail, eUSDToGeoPromoteConstantsPoint }) {
        setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)option);
        const GeoDetailConstPtr detail = evaluate(toGeo);
        ASSERT_TRUE(detail != nullptr);
        EXPECT_EQ(classOf(*detail, "N"), (int)eGeoAttribClassVertex) << "option " << (int)option;
        EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Const"), (std::vector<Vec3f>(4, Vec3f { 0.f, -1.f, 0.f }))) << "option " << (int)option;
        EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Face").size(), std::size_t(4)) << "option " << (int)option;
    }
}

TEST_F(USDToGeoControlsTest, APointsPrimKeepsItsNormalsOnItsPoints)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Flat /Geo/Dots");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "N") == nullptr);
    EXPECT_EQ(pointVec3s(*detail, "N", "/Geo/Dots"), (std::vector<Vec3f> { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f } }));
    // A primitive N on the mesh would be hidden by the point N its points now share.
    const std::vector<Vec3f> flat = cornerVec3s(*detail, "N", "/Geo/Flat");
    ASSERT_EQ(flat.size(), std::size_t(8));
    EXPECT_EQ(flat.front(), (Vec3f { 0.f, 0.f, 1.f }));
    EXPECT_EQ(flat.back(), (Vec3f { 0.f, 1.f, 0.f }));
}

TEST_F(USDToGeoControlsTest, PrimsThatAgreeReadTheirOwnClass)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Flat /Geo/Twin");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr perFace = evaluate(toGeo);
    ASSERT_TRUE(perFace != nullptr);
    EXPECT_EQ(classOf(*perFace, "N"), (int)eGeoAttribClassPrimitive);
    ASSERT_EQ(paths(*perFace), (std::vector<std::string> { "/Geo/Flat", "/Geo/Flat", "/Geo/Twin" }));
    expectNear({ 0., 0., 1. }, vec3Of(*perFace, eGeoAttribClassPrimitive, "N", 0));
    expectNear({ 0., 1., 0. }, vec3Of(*perFace, eGeoAttribClassPrimitive, "N", 1));
    expectNear({ 0., 0., -1. }, vec3Of(*perFace, eGeoAttribClassPrimitive, "N", 2));

    setString(toGeo, kUSDToGeoParamPrimPattern, "/Geo/Soft");
    const GeoDetailConstPtr perPoint = evaluate(toGeo);
    ASSERT_TRUE(perPoint != nullptr);
    EXPECT_EQ(classOf(*perPoint, "N"), (int)eGeoAttribClassPoint);
    EXPECT_EQ(classOf(*perPoint, "uv"), (int)eGeoAttribClassPoint);
}

TEST_F(USDToGeoControlsTest, StAndDisplayColorPickOneClassLikeNormals)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Face /Geo/Soft");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr st = evaluate(toGeo);
    ASSERT_TRUE(st != nullptr);
    EXPECT_EQ(classOf(*st, "uv"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(cornerVec3s(*st, "uv", "/Geo/Face"), (std::vector<Vec3f> { { 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, { 1.f, 1.f, 0.f }, { 0.f, 1.f, 0.f } }));
    EXPECT_EQ(cornerVec3s(*st, "uv", "/Geo/Soft"), (std::vector<Vec3f> { { 0.25f, 0.f, 0.f }, { 0.5f, 0.f, 0.f }, { 0.75f, 0.f, 0.f }, { 0.f, 0.f, 0.f } }));

    setString(toGeo, kUSDToGeoParamPrimPattern, "/Geo/Face /Geo/Flat");
    const GeoDetailConstPtr colour = evaluate(toGeo);
    ASSERT_TRUE(colour != nullptr);
    EXPECT_EQ(classOf(*colour, "Cd"), (int)eGeoAttribClassVertex);
    EXPECT_EQ(cornerVec3s(*colour, "Cd", "/Geo/Face"), (std::vector<Vec3f> { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 1.f, 0.f } }));
    EXPECT_EQ(cornerVec3s(*colour, "Cd", "/Geo/Flat"), (std::vector<Vec3f> { { 0.5f, 0.f, 0.f }, { 0.5f, 0.f, 0.f }, { 0.5f, 0.f, 0.f }, { 0.5f, 0.f, 0.f }, { 0.f, 0.5f, 0.f }, { 0.f, 0.5f, 0.f }, { 0.f, 0.5f, 0.f }, { 0.f, 0.5f, 0.f } }));
}

TEST_F(USDToGeoControlsTest, CombiningReadClassesFollowsTheFinestClass)
{
    GeoUsdReadOptions options;
    options.constantClass = eGeoAttribClassPrimitive;
    const auto mesh = [](GeoAttribClassEnum cls) {
        GeoUsdReadClass c;
        c.cls = cls;

        return c;
    };
    GeoUsdReadClass points;
    points.cls = eGeoAttribClassPoint;
    points.points = true;
    const auto combine = [&](const std::vector<GeoUsdReadClass>& entries) {
        std::vector<std::map<std::string, GeoUsdReadClass>> perPrim;
        for (const GeoUsdReadClass& entry : entries) {
            perPrim.push_back({ { "N", entry } });
        }
        const std::map<std::string, GeoAttribClassEnum> combined = geoUsdCombineReadClasses(perPrim, options);
        const auto it = combined.find("N");

        return it == combined.end() ? -1 : (int)it->second;
    };

    EXPECT_EQ(combine({ mesh(eGeoAttribClassVertex), mesh(eGeoAttribClassPrimitive) }), (int)eGeoAttribClassVertex);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassPoint), mesh(eGeoAttribClassPrimitive) }), (int)eGeoAttribClassVertex);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassDetail), mesh(eGeoAttribClassVertex) }), (int)eGeoAttribClassVertex);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassDetail), mesh(eGeoAttribClassPoint) }), (int)eGeoAttribClassPoint);
    EXPECT_EQ(combine({ points, mesh(eGeoAttribClassPrimitive) }), (int)eGeoAttribClassVertex);
    // Prims whose own reads already fit together, and constants everywhere, are left to the read's own rules.
    EXPECT_EQ(combine({ points, mesh(eGeoAttribClassVertex) }), -1);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassVertex), mesh(eGeoAttribClassVertex) }), -1);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassPrimitive), mesh(eGeoAttribClassPrimitive) }), -1);
    EXPECT_EQ(combine({ mesh(eGeoAttribClassDetail), mesh(eGeoAttribClassDetail) }), -1);
    EXPECT_EQ(combine({ points, mesh(eGeoAttribClassPoint) }), -1);
    // A prim reading several properties into the name at different classes is always given one.
    GeoUsdReadClass mixed = mesh(eGeoAttribClassVertex);
    mixed.mixed = true;
    EXPECT_EQ(combine({ mixed }), (int)eGeoAttribClassVertex);
    EXPECT_EQ(combine({ mixed, mesh(eGeoAttribClassVertex) }), (int)eGeoAttribClassVertex);
}

TEST_F(USDToGeoControlsTest, PropertiesReadUnderOneNameOnOnePrimPickOneClass)
{
    const NodePtr toGeo = chain(kMixedInterpolationScene, "/Geo/Both");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    for (USDToGeoPromoteConstantsEnum option : { eUSDToGeoPromoteConstantsPrimitiveIfDifferent, eUSDToGeoPromoteConstantsDetail, eUSDToGeoPromoteConstantsPoint }) {
        setChoice(toGeo, kUSDToGeoParamPromoteConstants, (int)option);
        const GeoDetailConstPtr detail = evaluate(toGeo);
        ASSERT_TRUE(detail != nullptr);
        EXPECT_EQ(classOf(*detail, "N"), (int)eGeoAttribClassVertex) << "option " << (int)option;
        EXPECT_EQ(classOf(*detail, "uv"), (int)eGeoAttribClassVertex) << "option " << (int)option;
        EXPECT_EQ(classOf(*detail, "Cd"), (int)eGeoAttribClassVertex) << "option " << (int)option;
        EXPECT_EQ(cornerVec3s(*detail, "N", "/Geo/Both").size(), std::size_t(4)) << "option " << (int)option;
    }
}

namespace {
std::vector<std::string>
readAttributeRecord(const GeoDetail& detail)
{
    std::vector<std::string> out;
    const GeoAttribute* record = detail.findAttribute(eGeoAttribClassDetail, kGeoUsdReadAttributesAttr);
    EXPECT_TRUE(record != nullptr);
    if (record) {
        EXPECT_TRUE(record->isArray());
        record->getStringArray(0, out);
    }

    return out;
}
} // anonymous namespace

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordListsEachPropertyWithItsAttribute)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const std::vector<std::string> expected = { "primvars:displayColor Cd", "primvars:foo foo", "primvars:rest rest", "primvars:st uv" };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordFollowsTranslateStToUv)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setBool(toGeo, kUSDToGeoParamTranslateStToUv, false);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const std::vector<std::string> expected = { "primvars:displayColor Cd", "primvars:foo foo", "primvars:rest rest", "primvars:st st" };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordLeavesOutWhatImportPrimvarsLeftOut)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setString(toGeo, kUSDToGeoParamImportPrimvars, "* ^displayColor ^st");
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const std::vector<std::string> expected = { "primvars:foo foo", "primvars:rest rest" };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordListsInheritedPrimvarsAndCustomAttributesWhenRead)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    setBool(toGeo, kUSDToGeoParamImportInheritedPrimvars, true);
    setString(toGeo, kUSDToGeoParamImportAttributes, "weight");
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const std::vector<std::string> expected = { "primvars:displayColor Cd", "primvars:foo foo", "primvars:rest rest", "primvars:shade shade", "primvars:st uv", "weight weight" };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordLeavesOutAPropertySkippedForANameAnotherPropertyTook)
{
    const NodePtr toGeo = chain(kCollidingUvScene, "/Quad");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const GeoAttribute* uv = detail->findAttribute(eGeoAttribClassPoint, "uv");
    ASSERT_TRUE(uv != nullptr);
    const std::string written = (uv->storage() == eGeoStorageString) ? "primvars:uv uv" : "primvars:st uv";
    const std::vector<std::string> expected = { written };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, MergingTwoReadsJoinsTheirReadAttributeRecords)
{
    const NodePtr first = chain(kDataScene, "/Geo/Bound");
    const NodePtr second = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(first && second);
    readUnpacked(first);
    readUnpacked(second);
    setBool(second, kUSDToGeoParamTranslateStToUv, false);
    const NodePtr merge = merged(first, second);
    ASSERT_TRUE(merge != nullptr);
    const GeoDetailConstPtr detail = evaluate(merge);
    ASSERT_TRUE(detail != nullptr);
    const std::vector<std::string> expected = { "primvars:displayColor Cd", "primvars:foo foo", "primvars:rest rest", "primvars:st st", "primvars:st uv" };
    EXPECT_EQ(expected, readAttributeRecord(*detail));
}

TEST_F(USDToGeoControlsTest, TheReadAttributeRecordIsNeverWrittenToUsd)
{
    const NodePtr toGeo = chain(kDataScene, "/Geo/Bound");
    ASSERT_TRUE(toGeo != nullptr);
    readUnpacked(toGeo);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_FALSE(readAttributeRecord(*detail).empty());
    for (GeoUsdModeEnum mode : { eGeoUsdModeEditSourcePrims, eGeoUsdModeCreatePrims }) {
        GeoUsdConvertOptions options;
        options.mode = mode;
        const GeoUsdConvert convert(detail, options);
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        std::string error;
        ASSERT_TRUE(convert.author(layer, PXR_NS::UsdTimeCode::Default(), &error)) << error;
        std::string text;
        ASSERT_TRUE(layer->ExportToString(&text));
        EXPECT_EQ(std::string::npos, text.find(kGeoUsdReadAttributesAttr)) << (int)mode;
        EXPECT_NE(std::string::npos, text.find("primvars:foo")) << (int)mode;
    }
}
