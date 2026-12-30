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

#include "ShaderViewScene.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <system_error>
#include <utility>
#include <vector>

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace ShaderView {
const char* const kRootPath = "/__shaderView";
const char* const kShapeName = "shape";
const char* const kCameraName = "camera";
const char* const kLightsName = "lights";
const char* const kDomeName = "dome";
const char* const kKeyName = "key";
const char* const kCoreName = "core";
const char* const kBaseName = "base";
const char* const kBarsName = "bars";
const char* const kGroundName = "ground";
const char* const kNeutralMaterialName = "neutral";
const char* const kStPrimvar = "st";
const char* const kTangentsPrimvar = "tangents";
const float kDomeIntensity = 0.3f;
const float kKeyIntensity = 2.f;
const float kKeyAngle = 1.f;
const float kEnvironmentIntensity = 1.f;
const double kFieldOfView = 30.;
const double kShaderBallRadius = 0.1;
const double kShaderBallCenter = 0.11832538468048731;
const char* const kShaderBallPrim = "/shaderBall";
const char* const kShaderBallSurfaceName = "material_surface";
const char* const kShaderBallCoreName = "core";
const char* const kShaderBallBaseName = "base";
const char* const kShaderBallBarsName = "sss_bars";

namespace {
    // The frame's margin around the bounding sphere of the sphere and the shader ball.
    const double kFramePadding = 1.08;
    const double kFocalLength = 50.;
    // The camera's elevation above the shape, in degrees.
    const double kSphereElevation = 10.;
    const double kShaderBallElevation = 18.;
    const float kNeutralGrey = 0.18f;
    // The ground's checkered cells, in scene units at Size 1.
    const double kGroundRadius = 0.5;
    const double kGroundCell = 0.05;
    // How far the ground sits under the ball's base, so that the two never share a plane.
    const double kGroundDrop = 0.001;
    const float kGroundDark = 0.18f;
    const float kGroundLight = 0.36f;

    struct UvRect {
        double u0;
        double v0;
        double u1;
        double v1;

        GfVec2d at(double a,
                   double b) const
        {
            return GfVec2d(u0 + a * (u1 - u0), v0 + b * (v1 - v0));
        }
    };

    class MeshBuilder {
    public:
        int addVertex(const GfVec3d& point,
                      const GfVec3d& normal,
                      const GfVec2d& st)
        {
            _points.push_back(point);
            _normals.push_back(normal.GetNormalized());
            _st.push_back(st);

            return (int)_points.size() - 1;
        }

        // Winds the face counter-clockwise about its vertices' normals, as rightHanded meshes need.
        void addFace(std::vector<int> vertices)
        {
            GfVec3d area(0.);
            GfVec3d normal(0.);
            for (std::size_t i = 0; i < vertices.size(); ++i) {
                const GfVec3d& a = _points[vertices[i]];
                const GfVec3d& b = _points[vertices[(i + 1) % vertices.size()]];
                area += GfCross(a, b);
                normal += _normals[vertices[i]];
            }
            if (GfDot(area, normal) < 0.) {
                std::reverse(vertices.begin(), vertices.end());
            }
            _counts.push_back((int)vertices.size());
            _indices.insert(_indices.end(), vertices.begin(), vertices.end());
        }

        std::size_t faceCount() const
        {
            return _counts.size();
        }

        GfRange3d bounds() const
        {
            GfRange3d range;
            for (const GfVec3d& p : _points) {
                range.UnionWith(p);
            }

            return range;
        }

        double radiusAbout(const GfVec3d& center) const
        {
            double radius = 0.;
            for (const GfVec3d& p : _points) {
                radius = std::max(radius, (p - center).GetLength());
            }

            return radius;
        }

        void scale(double factor)
        {
            for (GfVec3d& p : _points) {
                p *= factor;
            }
        }

        // Per vertex, dP/du of its triangles made orthogonal to its normal.
        std::vector<GfVec3d> tangents() const
        {
            std::vector<GfVec3d> sums(_points.size(), GfVec3d(0.));
            std::size_t start = 0;
            for (int count : _counts) {
                for (int k = 1; k + 1 < count; ++k) {
                    const int i0 = _indices[start];
                    const int i1 = _indices[start + k];
                    const int i2 = _indices[start + k + 1];
                    const GfVec3d e1 = _points[i1] - _points[i0];
                    const GfVec3d e2 = _points[i2] - _points[i0];
                    const GfVec2d d1 = _st[i1] - _st[i0];
                    const GfVec2d d2 = _st[i2] - _st[i0];
                    const double det = d1[0] * d2[1] - d2[0] * d1[1];
                    if (std::abs(det) < 1e-14) {
                        continue;
                    }
                    GfVec3d dPdu = (e1 * d2[1] - e2 * d1[1]) / det;
                    if (dPdu.Normalize() <= 0.) {
                        continue;
                    }
                    sums[i0] += dPdu;
                    sums[i1] += dPdu;
                    sums[i2] += dPdu;
                }
                start += count;
            }
            for (std::size_t i = 0; i < sums.size(); ++i) {
                const GfVec3d& n = _normals[i];
                GfVec3d t = sums[i] - n * GfDot(n, sums[i]);
                if (t.Normalize() <= 1e-12) {
                    t = GfCross(GfVec3d(0., 1., 0.), n);
                    if (t.Normalize() <= 1e-12) {
                        t = GfVec3d(1., 0., 0.);
                    }
                }
                sums[i] = t;
            }

            return sums;
        }

        bool author(UsdGeomMesh mesh,
                    const GfVec2f& stOffset) const
        {
            VtVec3fArray points;
            VtVec3fArray normals;
            VtVec2fArray st;
            VtVec3fArray tangentValues;
            const std::vector<GfVec3d> perVertexTangents = tangents();
            for (std::size_t i = 0; i < _points.size(); ++i) {
                points.push_back(GfVec3f(_points[i]));
                normals.push_back(GfVec3f(_normals[i]));
                st.push_back(GfVec2f(_st[i]) + stOffset);
                tangentValues.push_back(GfVec3f(perVertexTangents[i]));
            }
            VtIntArray counts(_counts.begin(), _counts.end());
            VtIntArray indices(_indices.begin(), _indices.end());
            VtVec3fArray extent;
            if (!UsdGeomPointBased::ComputeExtent(points, &extent)) {
                return false;
            }
            const UsdGeomPrimvarsAPI primvars(mesh);
            const UsdGeomPrimvar stPrimvar = primvars.CreatePrimvar(TfToken(kStPrimvar), SdfValueTypeNames->TexCoord2fArray, UsdGeomTokens->vertex);
            const UsdGeomPrimvar tangentPrimvar = primvars.CreatePrimvar(TfToken(kTangentsPrimvar), SdfValueTypeNames->Vector3fArray, UsdGeomTokens->vertex);

            // Without a subdivision scheme of none, renderers would subdivide the mesh and ignore its normals.
            return mesh.CreatePointsAttr().Set(points) && mesh.CreateExtentAttr().Set(extent)
                && mesh.CreateFaceVertexCountsAttr().Set(counts) && mesh.CreateFaceVertexIndicesAttr().Set(indices)
                && mesh.CreateNormalsAttr().Set(normals) && mesh.SetNormalsInterpolation(UsdGeomTokens->vertex)
                && mesh.CreateSubdivisionSchemeAttr().Set(UsdGeomTokens->none)
                && stPrimvar && stPrimvar.Set(st)
                && tangentPrimvar && tangentPrimvar.Set(tangentValues);
        }

    private:
        std::vector<GfVec3d> _points;
        std::vector<GfVec3d> _normals;
        std::vector<GfVec2d> _st;
        std::vector<int> _counts;
        std::vector<int> _indices;
    };

    // A point of a profile revolved about Y, with its outward normal in the (r, y) plane.
    struct ProfilePoint {
        double r;
        double y;
        double nr;
        double ny;
    };
    using ProfileCurve = std::vector<ProfilePoint>;

    // Appends to curve, skipping a first point that repeats the curve's last.
    void
    appendPoint(ProfileCurve* curve,
                const ProfilePoint& point)
    {
        if (!curve->empty()) {
            const ProfilePoint& last = curve->back();
            if ((std::abs(last.r - point.r) < 1e-12) && (std::abs(last.y - point.y) < 1e-12)) {
                return;
            }
        }
        curve->push_back(point);
    }

    // An arc whose outward side is away from its center when it turns counter-clockwise, towards it otherwise.
    void
    appendArc(ProfileCurve* curve,
              const GfVec2d& center,
              double radius,
              double fromAngle,
              double toAngle,
              int steps)
    {
        const double side = (toAngle > fromAngle) ? 1. : -1.;
        for (int i = 0; i <= steps; ++i) {
            const double a = fromAngle + (toAngle - fromAngle) * (double(i) / steps);
            const double c = std::cos(a);
            const double s = std::sin(a);
            const double r = center[0] + radius * c;
            appendPoint(curve, ProfilePoint { (std::abs(r) < 1e-12) ? 0. : r, center[1] + radius * s, side * c, side * s });
        }
    }

    GfVec3d
    revolve(double r,
            double y,
            double phi)
    {
        return GfVec3d(r * std::sin(phi), y, r * std::cos(phi));
    }

    /*
     * The angles from `from` to `to`: both ends and every multiple of 2 pi / segments from origin
     * between them, so that lathes on one grid meet vertex to vertex where they share an edge.
     */
    std::vector<double>
    gridAngles(double from,
               double to,
               int segments,
               double origin)
    {
        const double step = 2. * M_PI / segments;
        std::vector<double> angles { from };
        for (double k = std::ceil((from - origin) / step - 1e-9); origin + k * step < to - 1e-9; k += 1.) {
            const double angle = origin + k * step;
            if (angle > from + 1e-9) {
                angles.push_back(angle);
            }
        }
        angles.push_back(to);

        return angles;
    }

    /*
     * Revolves curves about Y through phis, u following phi and v the length along the curves,
     * mapped into rect. Curves meet at hard edges. A point on the axis gets a vertex per segment, at
     * the segment's middle u, so the triangles around it do not overlap in UV.
     */
    void
    addLathe(MeshBuilder* mesh,
             const std::vector<ProfileCurve>& curves,
             const std::vector<double>& phis,
             const UvRect& rect)
    {
        double total = 0.;
        std::vector<std::vector<double>> lengths;
        const ProfilePoint* previous = nullptr;
        for (const ProfileCurve& curve : curves) {
            std::vector<double> along;
            for (const ProfilePoint& p : curve) {
                if (previous) {
                    total += GfVec2d(p.r - previous->r, p.y - previous->y).GetLength();
                }
                along.push_back(total);
                previous = &p;
            }
            lengths.push_back(along);
        }
        const int segments = (int)phis.size() - 1;
        const double phi0 = phis.front();
        const double span = phis.back() - phi0;
        if ((total <= 0.) || (segments < 1) || !(std::abs(span) > 0.)) {
            return;
        }

        for (std::size_t c = 0; c < curves.size(); ++c) {
            std::vector<std::vector<int>> rows;
            std::vector<bool> poles;
            for (std::size_t j = 0; j < curves[c].size(); ++j) {
                const ProfilePoint& p = curves[c][j];
                const double v = lengths[c][j] / total;
                const bool pole = (p.r <= 0.);
                std::vector<int> row;
                for (int i = 0; i <= segments; ++i) {
                    if (pole && (i == segments)) {
                        break;
                    }
                    const double phi = pole ? 0.5 * (phis[i] + phis[i + 1]) : phis[i];
                    const double a = (phi - phi0) / span;
                    row.push_back(mesh->addVertex(revolve(p.r, p.y, phi), revolve(p.nr, p.ny, phi), rect.at(a, v)));
                }
                rows.push_back(row);
                poles.push_back(pole);
            }
            for (std::size_t j = 0; j + 1 < rows.size(); ++j) {
                const std::vector<int>& lower = rows[j];
                const std::vector<int>& upper = rows[j + 1];
                if (poles[j] && poles[j + 1]) {
                    continue;
                }
                for (int i = 0; i < segments; ++i) {
                    if (poles[j]) {
                        mesh->addFace({ lower[i], upper[i], upper[i + 1] });
                    } else if (poles[j + 1]) {
                        mesh->addFace({ lower[i], lower[i + 1], upper[i] });
                    } else {
                        mesh->addFace({ lower[i], lower[i + 1], upper[i + 1], upper[i] });
                    }
                }
            }
        }
    } // addLathe

    void
    buildTile(int subdivisions,
              MeshBuilder* mesh)
    {
        std::vector<int> ids;
        for (int j = 0; j <= subdivisions; ++j) {
            for (int i = 0; i <= subdivisions; ++i) {
                const double u = double(i) / subdivisions;
                const double v = double(j) / subdivisions;
                ids.push_back(mesh->addVertex(GfVec3d(u - 0.5, v - 0.5, 0.), GfVec3d(0., 0., 1.), GfVec2d(u, v)));
            }
        }
        const int row = subdivisions + 1;
        for (int j = 0; j < subdivisions; ++j) {
            for (int i = 0; i < subdivisions; ++i) {
                mesh->addFace({ ids[j * row + i], ids[j * row + i + 1], ids[(j + 1) * row + i + 1], ids[(j + 1) * row + i] });
            }
        }
    }

    // A square per tile of tiles, over the tile's own st square, at its place in grid about the origin.
    void
    buildTileGrid(int subdivisions,
                  const std::vector<int>& tiles,
                  const UdimGrid& grid,
                  MeshBuilder* mesh)
    {
        for (int tile : tiles) {
            GfVec2f offset;
            if (!udimOffset(tile, &offset)) {
                continue;
            }
            std::vector<int> ids;
            for (int j = 0; j <= subdivisions; ++j) {
                for (int i = 0; i <= subdivisions; ++i) {
                    const double u = offset[0] + double(i) / subdivisions;
                    const double v = offset[1] + double(j) / subdivisions;
                    ids.push_back(mesh->addVertex(GfVec3d(u - 0.5 * grid.columns, v - 0.5 * grid.rows, 0.), GfVec3d(0., 0., 1.), GfVec2d(u, v)));
                }
            }
            const int row = subdivisions + 1;
            for (int j = 0; j < subdivisions; ++j) {
                for (int i = 0; i < subdivisions; ++i) {
                    mesh->addFace({ ids[j * row + i], ids[j * row + i + 1], ids[(j + 1) * row + i + 1], ids[(j + 1) * row + i] });
                }
            }
        }
    }

    void
    buildSphere(MeshBuilder* mesh)
    {
        ProfileCurve meridian;
        appendArc(&meridian, GfVec2d(0., 0.), 0.5, -M_PI / 2., M_PI / 2., 32);
        // The seam faces away from the camera.
        addLathe(mesh, { meridian }, gridAngles(M_PI, 3. * M_PI, 64, M_PI), UvRect { 0., 0., 1., 1. });
    }

    // The part of the convex polygon on the left of the line from a to b.
    std::vector<GfVec2d>
    clipToLeftOf(const std::vector<GfVec2d>& polygon,
                 const GfVec2d& a,
                 const GfVec2d& b)
    {
        const GfVec2d edge = b - a;
        const auto side = [&a, &edge](const GfVec2d& p) {
            return edge[0] * (p[1] - a[1]) - edge[1] * (p[0] - a[0]);
        };
        std::vector<GfVec2d> out;
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const GfVec2d& p = polygon[i];
            const GfVec2d& q = polygon[(i + 1) % polygon.size()];
            const double sp = side(p);
            const double sq = side(q);
            if (sp >= 0.) {
                out.push_back(p);
            }
            if ((sp >= 0.) != (sq >= 0.)) {
                out.push_back(p + (q - p) * (sp / (sp - sq)));
            }
        }

        return out;
    }

    // A disc just under y = 0 cut into a checkered grid of square cells, one grey per face in greys, st in 0-1.
    void
    buildGround(MeshBuilder* mesh,
                std::vector<float>* greys)
    {
        const int sides = 128;
        std::vector<GfVec2d> disc;
        for (int i = 0; i < sides; ++i) {
            const double a = 2. * M_PI * double(i) / sides;
            disc.push_back(GfVec2d(std::cos(a), std::sin(a)) * kGroundRadius);
        }
        const GfVec3d up(0., 1., 0.);
        const int cells = (int)std::lround(2. * kGroundRadius / kGroundCell);
        for (int j = 0; j < cells; ++j) {
            for (int i = 0; i < cells; ++i) {
                const double x0 = -kGroundRadius + i * kGroundCell;
                const double z0 = -kGroundRadius + j * kGroundCell;
                std::vector<GfVec2d> polygon = { GfVec2d(x0, z0), GfVec2d(x0 + kGroundCell, z0), GfVec2d(x0 + kGroundCell, z0 + kGroundCell), GfVec2d(x0, z0 + kGroundCell) };
                for (int s = 0; (s < sides) && !polygon.empty(); ++s) {
                    polygon = clipToLeftOf(polygon, disc[s], disc[(s + 1) % sides]);
                }
                std::vector<GfVec2d> corners;
                for (const GfVec2d& p : polygon) {
                    if (corners.empty() || ((p - corners.back()).GetLength() > 1e-9)) {
                        corners.push_back(p);
                    }
                }
                while ((corners.size() > 1) && ((corners.front() - corners.back()).GetLength() <= 1e-9)) {
                    corners.pop_back();
                }
                double area = 0.;
                for (std::size_t k = 0; k < corners.size(); ++k) {
                    const GfVec2d& p = corners[k];
                    const GfVec2d& q = corners[(k + 1) % corners.size()];
                    area += p[0] * q[1] - q[0] * p[1];
                }
                if ((corners.size() < 3) || (std::abs(area) < 1e-10)) {
                    continue;
                }
                std::vector<int> ids;
                for (const GfVec2d& p : corners) {
                    const GfVec2d st(0.5 + p[0] / (2. * kGroundRadius), 0.5 - p[1] / (2. * kGroundRadius));
                    ids.push_back(mesh->addVertex(GfVec3d(p[0], -kGroundDrop, p[1]), up, st));
                }
                mesh->addFace(ids);
                greys->push_back(((i + j) % 2 == 0) ? kGroundDark : kGroundLight);
            }
        }
    } // buildGround

    UsdShadeMaterial
    authorNeutralMaterial(const UsdStageRefPtr& stage,
                          const SdfPath& path)
    {
        UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
        UsdShadeShader surface = UsdShadeShader::Define(stage, path.AppendChild(TfToken("surface")));
        UsdShadeShader color = UsdShadeShader::Define(stage, path.AppendChild(TfToken("displayColor")));
        if (!material || !surface || !color || !surface.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")))
            || !color.CreateIdAttr(VtValue(TfToken("UsdPrimvarReader_float3")))) {
            return UsdShadeMaterial();
        }
        const UsdShadeOutput colorOut = color.CreateOutput(TfToken("result"), SdfValueTypeNames->Float3);
        const UsdShadeOutput surfaceOut = surface.CreateOutput(TfToken("surface"), SdfValueTypeNames->Token);
        const bool authored = colorOut && surfaceOut
            && color.CreateInput(TfToken("varname"), SdfValueTypeNames->String).Set(std::string("displayColor"))
            && color.CreateInput(TfToken("fallback"), SdfValueTypeNames->Float3).Set(GfVec3f(kNeutralGrey))
            && surface.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f).ConnectToSource(colorOut)
            && surface.CreateInput(TfToken("roughness"), SdfValueTypeNames->Float).Set(0.8f)
            && material.CreateSurfaceOutput().ConnectToSource(surfaceOut);

        return authored ? material : UsdShadeMaterial();
    }

    bool
    authorNeutralMesh(const UsdStageRefPtr& stage,
                      const SdfPath& path,
                      const MeshBuilder& mesh,
                      const VtVec3fArray& colors,
                      const TfToken& interpolation,
                      const UsdShadeMaterial& material)
    {
        const UsdGeomMesh prim = UsdGeomMesh::Define(stage, path);
        if (!prim || !mesh.author(prim, GfVec2f(0.f))) {
            return false;
        }
        const UsdGeomPrimvar color = prim.CreateDisplayColorPrimvar(interpolation);

        return color && color.Set(colors) && UsdShadeMaterialBindingAPI::Apply(prim.GetPrim()).Bind(material);
    }

    struct ShaderBallAsset {
        std::string path;
        // Held so that every scene's reference to the file resolves without reading it again.
        SdfLayerRefPtr layer;
        GfRange3d bounds;
        double radius = 0.;
        VtVec2fArray st;
    };

    std::shared_ptr<const ShaderBallAsset>
    shaderBallAsset(QStringList* warnings)
    {
        static std::mutex mutex;
        static std::shared_ptr<const ShaderBallAsset> cached;
        std::lock_guard<std::mutex> lock(mutex);
        if (cached) {
            return cached;
        }
        const std::string path = shaderBallPath();
        if (path.empty()) {
            *warnings += EffectInstance::tr("The shader ball, Resources/shaderball/standard_shader_ball.usdc, is missing from the installation.");

            return nullptr;
        }
        const UsdStageRefPtr stage = UsdStage::Open(path, UsdStage::LoadNone);
        if (!stage) {
            *warnings += EffectInstance::tr("USD could not read the shader ball, %1.").arg(QString::fromStdString(path));

            return nullptr;
        }
        auto asset = std::make_shared<ShaderBallAsset>();
        asset->path = path;
        asset->layer = stage->GetRootLayer();
        const SdfPath ballPath(kShaderBallPrim);
        std::vector<GfVec3d> points;
        for (const char* name : { kShaderBallSurfaceName, kShaderBallCoreName, kShaderBallBaseName, kShaderBallBarsName }) {
            const UsdGeomMesh mesh(stage->GetPrimAtPath(ballPath.AppendChild(TfToken(name))));
            VtVec3fArray values;
            if (!mesh || !mesh.GetPointsAttr().Get(&values) || values.empty()) {
                *warnings += EffectInstance::tr("The shader ball, %1, has no mesh %2.").arg(QString::fromStdString(path)).arg(QString::fromUtf8(name));

                return nullptr;
            }
            for (const GfVec3f& point : values) {
                asset->bounds.UnionWith(GfVec3d(point));
                points.push_back(GfVec3d(point));
            }
        }
        const GfVec3d center = asset->bounds.GetMidpoint();
        for (const GfVec3d& point : points) {
            asset->radius = std::max(asset->radius, (point - center).GetLength());
        }
        const UsdGeomPrimvar st = UsdGeomPrimvarsAPI(stage->GetPrimAtPath(ballPath.AppendChild(TfToken(kShaderBallSurfaceName)))).GetPrimvar(TfToken(kStPrimvar));
        if (!st || !st.Get(&asset->st) || asset->st.empty()) {
            *warnings += EffectInstance::tr("The shader ball's test surface, in %1, has no st primvar.").arg(QString::fromStdString(path));

            return nullptr;
        }
        cached = asset;

        return cached;
    } // shaderBallAsset

    bool
    referenceShaderBall(const UsdPrim& prim,
                        const ShaderBallAsset& ball,
                        const char* name,
                        double size)
    {
        const UsdGeomXformOp scale = UsdGeomXformable(prim).AddScaleOp();

        return prim.GetReferences().AddReference(SdfReference(ball.path, SdfPath(kShaderBallPrim).AppendChild(TfToken(name))))
            && scale && scale.Set(GfVec3f(float(size)));
    }

    bool
    authorCamera(const UsdStageRefPtr& stage,
                 const SdfPath& path,
                 const SceneSettings& settings,
                 const GfRange3d& bounds,
                 double radius,
                 GfFrustum* frustum)
    {
        const UsdGeomCamera camera = UsdGeomCamera::Define(stage, path);
        if (!camera) {
            return false;
        }
        GfMatrix4d view(1.);
        GfVec2f clipping;
        bool authored = true;
        if (settings.shape == eShapeTile) {
            const double distance = 5. * settings.size;
            view.SetLookAt(GfVec3d(0., 0., distance), GfVec3d(0.), GfVec3d(0., 1., 0.));
            const UdimGrid grid = settings.udimTiles.empty() ? UdimGrid() : udimGrid(settings.udimTiles);
            clipping = GfVec2f(float(0.1 * settings.size), float(10. * settings.size));
            authored = camera.CreateProjectionAttr().Set(UsdGeomTokens->orthographic)
                && camera.CreateHorizontalApertureAttr().Set(float(grid.columns * settings.size / GfCamera::APERTURE_UNIT))
                && camera.CreateVerticalApertureAttr().Set(float(grid.rows * settings.size / GfCamera::APERTURE_UNIT));
        } else {
            const GfVec3d target = bounds.GetMidpoint();
            const double halfFov = GfDegreesToRadians(kFieldOfView / 2.);
            const double distance = radius * kFramePadding / std::sin(halfFov);
            const double elevation = GfDegreesToRadians((settings.shape == eShapeSphere) ? kSphereElevation : kShaderBallElevation);
            const GfVec3d eye = target + GfVec3d(0., std::sin(elevation), std::cos(elevation)) * distance;
            view.SetLookAt(eye, target, GfVec3d(0., 1., 0.));
            const double aperture = 2. * kFocalLength * std::tan(halfFov) * GfCamera::FOCAL_LENGTH_UNIT / GfCamera::APERTURE_UNIT;
            clipping = GfVec2f(float(0.1 * distance), float(10. * distance));
            authored = camera.CreateProjectionAttr().Set(UsdGeomTokens->perspective)
                && camera.CreateFocalLengthAttr().Set(float(kFocalLength))
                && camera.CreateHorizontalApertureAttr().Set(float(aperture))
                && camera.CreateVerticalApertureAttr().Set(float(aperture));
        }
        const UsdGeomXformOp op = camera.MakeMatrixXform();
        if (!authored || !camera.CreateClippingRangeAttr().Set(clipping) || !op || !op.Set(view.GetInverse())) {
            return false;
        }
        *frustum = camera.GetCamera(UsdTimeCode::Default()).GetFrustum();

        return true;
    } // authorCamera

    bool
    authorLights(const UsdStageRefPtr& stage,
                 const SdfPath& rig,
                 const SceneSettings& settings,
                 const GfFrustum& view,
                 SdfPathVector* lights)
    {
        // A Scope cannot carry a transform; the whole rig turns so the default key light moves with the dome.
        UsdGeomXform xform = UsdGeomXform::Define(stage, rig);
        if (!xform) {
            return false;
        }
        // The last op applies first: the turn about up, then the tilt about X, the camera's side axis.
        const UsdGeomXformOp tilt = xform.AddRotateXOp();
        const UsdGeomXformOp turn = xform.AddRotateYOp();
        if (!tilt || !turn || !tilt.Set(float(settings.lightTilt)) || !turn.Set(float(settings.lightRotation))) {
            return false;
        }
        const SdfPath domePath = rig.AppendChild(TfToken(kDomeName));
        const UsdLuxDomeLight dome = UsdLuxDomeLight::Define(stage, domePath);
        if (!dome) {
            return false;
        }
        lights->push_back(domePath);
        // The viewer shows the shape over a transparent background, not the dome.
        if (!dome.GetPrim().CreateAttribute(TfToken(kLightVisibleInPrimaryRayAttribute), SdfValueTypeNames->Bool).Set(false)) {
            return false;
        }
        if (!settings.environmentPath.empty()) {
            return dome.CreateIntensityAttr().Set(kEnvironmentIntensity)
                && dome.CreateTextureFileAttr().Set(SdfAssetPath(settings.environmentPath))
                && dome.CreateTextureFormatAttr().Set(UsdLuxTokens->latlong);
        }
        if (!dome.CreateIntensityAttr().Set(kDomeIntensity)) {
            return false;
        }

        GfVec3d side;
        GfVec3d up;
        GfVec3d direction;
        view.ComputeViewFrame(&side, &up, &direction);
        GfVec3d towardLight = -direction + up * 0.8 - side * 0.7;
        if (towardLight.Normalize() <= 0.) {
            return false;
        }
        const SdfPath keyPath = rig.AppendChild(TfToken(kKeyName));
        const UsdLuxDistantLight key = UsdLuxDistantLight::Define(stage, keyPath);
        if (!key) {
            return false;
        }
        lights->push_back(keyPath);
        // Normalized, a distant light's intensity is the illuminance it gives a surface facing it.
        if (!key.CreateIntensityAttr().Set(kKeyIntensity) || !key.CreateNormalizeAttr().Set(true) || !key.CreateAngleAttr().Set(kKeyAngle)) {
            return false;
        }
        // A distant light shines down its -Z axis.
        GfMatrix4d orientation(1.);
        orientation.SetRotate(GfRotation(GfVec3d(0., 0., 1.), towardLight));
        const UsdGeomXformOp op = key.MakeMatrixXform();

        return op && op.Set(orientation);
    } // authorLights
} // anonymous namespace

std::string
shaderBallPath()
{
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        return std::string();
    }
    const std::filesystem::path path = (exe.parent_path() / ".." / "Resources" / "shaderball" / "standard_shader_ball.usdc").lexically_normal();
    if (!std::filesystem::is_regular_file(path, ec)) {
        return std::string();
    }

    return path.string();
}

bool
udimOffset(int udimTile,
           GfVec2f* offset)
{
    if (udimTile < 1001) {
        return false;
    }
    const int index = udimTile - 1001;
    *offset = GfVec2f(float(index % 10), float(index / 10));

    return true;
}

UdimGrid
udimGrid(const std::vector<int>& tiles)
{
    UdimGrid grid;
    for (int tile : tiles) {
        GfVec2f offset;
        if (udimOffset(tile, &offset)) {
            grid.columns = std::max(grid.columns, int(offset[0]) + 1);
            grid.rows = std::max(grid.rows, int(offset[1]) + 1);
        }
    }

    return grid;
}

bool
authorScene(const SceneSettings& settings,
            const UsdStageRefPtr& stage,
            Scene* out,
            QStringList* warnings)
{
    *out = Scene();
    if (!stage) {
        *warnings += EffectInstance::tr("There is no stage to author the shader view's scene on.");

        return false;
    }
    if (!(settings.size > 0.) || !std::isfinite(settings.size)) {
        *warnings += EffectInstance::tr("Size, %1, is not a positive number.").arg(settings.size);

        return false;
    }
    if (!udimOffset(settings.udimTile, &out->stOffset)) {
        *warnings += EffectInstance::tr("UDIM Tile, %1, is below 1001.").arg(settings.udimTile);

        return false;
    }
    const bool grid = (settings.shape == eShapeTile) && !settings.udimTiles.empty();
    if (grid) {
        out->stOffset = GfVec2f(0.f);
        for (int tile : settings.udimTiles) {
            if (tile < 1001) {
                *warnings += EffectInstance::tr("UDIM tile %1 is below 1001.").arg(tile);

                return false;
            }
        }
    }
    if ((settings.shape == eShapeTile) && (settings.tileSubdivisions < 1)) {
        *warnings += EffectInstance::tr("The tile needs at least one subdivision, not %1.").arg(settings.tileSubdivisions);

        return false;
    }
    if (!std::isfinite(settings.lightRotation)) {
        *warnings += EffectInstance::tr("Light Rotation is not a number.");

        return false;
    }
    if (!std::isfinite(settings.lightTilt)) {
        *warnings += EffectInstance::tr("Light Tilt is not a number.");

        return false;
    }

    MeshBuilder mesh;
    std::shared_ptr<const ShaderBallAsset> ball;
    switch (settings.shape) {
    case eShapeTile:
        if (grid) {
            buildTileGrid(settings.tileSubdivisions, settings.udimTiles, udimGrid(settings.udimTiles), &mesh);
        } else {
            buildTile(settings.tileSubdivisions, &mesh);
        }
        break;
    case eShapeSphere:
        buildSphere(&mesh);
        break;
    case eShapeShaderBall:
        ball = shaderBallAsset(warnings);
        if (!ball) {
            return false;
        }
        break;
    }
    if (!ball && (mesh.faceCount() == 0)) {
        *warnings += EffectInstance::tr("The shader view has no shape %1.").arg((int)settings.shape);

        return false;
    }
    mesh.scale(settings.size);
    const GfRange3d bounds = ball ? GfRange3d(ball->bounds.GetMin() * settings.size, ball->bounds.GetMax() * settings.size) : mesh.bounds();
    const double radius = ball ? ball->radius * settings.size : mesh.radiusAbout(bounds.GetMidpoint());

    TfErrorMark mark;
    const auto fail = [&mark, warnings](const QString& what) {
        const std::string errors = UsdExportLayout::takeUsdErrors(mark);
        *warnings += EffectInstance::tr("USD could not author the shader view's %1%2").arg(what).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));

        return false;
    };

    const SdfPath root(kRootPath);
    if (!UsdGeomXform::Define(stage, root)) {
        return fail(EffectInstance::tr("root prim"));
    }
    out->root = root;

    const SdfPath shapePath = root.AppendChild(TfToken(kShapeName));
    const UsdGeomMesh shape = UsdGeomMesh::Define(stage, shapePath);
    if (!shape) {
        return fail(EffectInstance::tr("shape"));
    }
    if (ball) {
        if (!referenceShaderBall(shape.GetPrim(), *ball, kShaderBallSurfaceName, settings.size)) {
            return fail(EffectInstance::tr("shader ball"));
        }
        if (out->stOffset != GfVec2f(0.f)) {
            // Only the values move to the tile; the referenced primvar's indices still apply to them.
            VtVec2fArray st = ball->st;
            for (GfVec2f& value : st) {
                value += out->stOffset;
            }
            const UsdGeomPrimvar primvar = UsdGeomPrimvarsAPI(shape).CreatePrimvar(TfToken(kStPrimvar), SdfValueTypeNames->TexCoord2fArray, UsdGeomTokens->faceVarying);
            if (!primvar || !primvar.Set(st)) {
                return fail(EffectInstance::tr("shader ball's st"));
            }
        }
    } else if (!mesh.author(shape, out->stOffset)) {
        return fail(EffectInstance::tr("shape"));
    }
    out->bindingPaths.push_back(shapePath);

    const SdfPath cameraPath = root.AppendChild(TfToken(kCameraName));
    if (!authorCamera(stage, cameraPath, settings, bounds, radius, &out->frustum)) {
        return fail(EffectInstance::tr("camera"));
    }
    out->camera = cameraPath;

    if (settings.lit && !authorLights(stage, root.AppendChild(TfToken(kLightsName)), settings, out->frustum, &out->lights)) {
        return fail(EffectInstance::tr("lights"));
    }

    if (settings.lit && ball) {
        const SdfPath materialPath = root.AppendChild(TfToken(kNeutralMaterialName));
        const UsdShadeMaterial material = authorNeutralMaterial(stage, materialPath);
        if (!material) {
            return fail(EffectInstance::tr("neutral material"));
        }
        const std::pair<const char*, const char*> parts[] = { { kCoreName, kShaderBallCoreName }, { kBaseName, kShaderBallBaseName }, { kBarsName, kShaderBallBarsName } };
        SdfPathVector neutralPaths;
        for (const auto& part : parts) {
            const SdfPath path = root.AppendChild(TfToken(part.first));
            const UsdGeomMesh prim = UsdGeomMesh::Define(stage, path);
            if (!prim || !referenceShaderBall(prim.GetPrim(), *ball, part.second, settings.size)
                || !UsdShadeMaterialBindingAPI::Apply(prim.GetPrim()).Bind(material)) {
                return fail(EffectInstance::tr("shader ball's %1").arg(QString::fromUtf8(part.first)));
            }
            neutralPaths.push_back(path);
        }
        MeshBuilder ground;
        std::vector<float> greys;
        buildGround(&ground, &greys);
        ground.scale(settings.size);
        VtVec3fArray groundColors;
        for (float grey : greys) {
            groundColors.push_back(GfVec3f(grey));
        }
        const SdfPath groundPath = root.AppendChild(TfToken(kGroundName));
        if (!authorNeutralMesh(stage, groundPath, ground, groundColors, UsdGeomTokens->uniform, material)) {
            return fail(EffectInstance::tr("ground"));
        }
        neutralPaths.push_back(groundPath);
        neutralPaths.push_back(materialPath);
        out->neutralPaths = neutralPaths;
    }

    return true;
} // authorScene

bool
authorScene(const SceneSettings& settings,
            const SdfLayerRefPtr& layer,
            Scene* out,
            QStringList* warnings)
{
    *out = Scene();
    const UsdStageRefPtr stage = layer ? UsdStage::Open(layer, SdfLayerHandle(), UsdStage::LoadNone) : UsdStageRefPtr();
    if (!stage || !UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y)) {
        *warnings += EffectInstance::tr("USD could not open the shader view's layer.");

        return false;
    }

    return authorScene(settings, stage, out, warnings);
}
} // namespace ShaderView

NATRON_NAMESPACE_EXIT
