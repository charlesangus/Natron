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
const char* const kStPrimvar = "st";
const char* const kTangentsPrimvar = "tangents";
const float kDomeIntensity = 0.3f;
const float kKeyIntensity = 2.f;
const float kKeyAngle = 1.f;
const float kEnvironmentIntensity = 1.f;
const double kFieldOfView = 30.;

namespace {
    // The frame's margin around the bounding sphere of the sphere and the shader ball.
    const double kFramePadding = 1.08;
    const double kFocalLength = 50.;
    // The camera's elevation above the shape, in degrees.
    const double kSphereElevation = 10.;
    const double kShaderBallElevation = 18.;
    // Space between the shader ball's UV islands, so a filtered texture lookup does not bleed.
    const double kIslandPadding = 0.01;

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

        UvRect inset(double margin) const
        {
            return UvRect { u0 + margin, v0 + margin, u1 - margin, v1 - margin };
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

    // A segment whose outward side is on the right of its direction in the (r, y) plane.
    void
    appendLine(ProfileCurve* curve,
               const GfVec2d& from,
               const GfVec2d& to,
               int steps)
    {
        GfVec2d direction = to - from;
        direction.Normalize();
        const GfVec2d normal(direction[1], -direction[0]);
        for (int i = 0; i <= steps; ++i) {
            const GfVec2d p = from + (to - from) * (double(i) / steps);
            appendPoint(curve, ProfilePoint { p[0], p[1], normal[0], normal[1] });
        }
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
     * Revolves curves about Y from phi0 to phi1, u following phi and v the length along the curves,
     * mapped into rect. Curves meet at hard edges. A point on the axis gets a vertex per segment, at
     * the segment's middle u, so the triangles around it do not overlap in UV.
     */
    void
    addLathe(MeshBuilder* mesh,
             const std::vector<ProfileCurve>& curves,
             double phi0,
             double phi1,
             int segments,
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
        if (total <= 0.) {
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
                    const double a = pole ? (i + 0.5) / segments : double(i) / segments;
                    const double phi = phi0 + a * (phi1 - phi0);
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

    /*
     * A flat sector of a disc, center + rho * (cos a * axisA + sin a * axisB) for rho in 0-radius
     * and a from fromAngle to toAngle, with normal facing. Its st is its planar projection onto
     * (tangent, normal x tangent), scaled uniformly to fit rect.
     */
    void
    addSector(MeshBuilder* mesh,
              const GfVec3d& center,
              const GfVec3d& axisA,
              const GfVec3d& axisB,
              double radius,
              double fromAngle,
              double toAngle,
              int rings,
              int segments,
              const GfVec3d& normal,
              const GfVec3d& tangent,
              const UvRect& rect)
    {
        const GfVec3d bitangent = GfCross(normal, tangent);
        std::vector<GfVec3d> points;
        points.push_back(center);
        for (int k = 1; k <= rings; ++k) {
            const double rho = radius * double(k) / rings;
            for (int j = 0; j <= segments; ++j) {
                const double a = fromAngle + (toAngle - fromAngle) * (double(j) / segments);
                points.push_back(center + (axisA * std::cos(a) + axisB * std::sin(a)) * rho);
            }
        }

        GfVec2d lo(1e300, 1e300);
        GfVec2d hi(-1e300, -1e300);
        std::vector<GfVec2d> planar;
        for (const GfVec3d& p : points) {
            const GfVec2d q(GfDot(p - center, tangent), GfDot(p - center, bitangent));
            planar.push_back(q);
            lo = GfVec2d(std::min(lo[0], q[0]), std::min(lo[1], q[1]));
            hi = GfVec2d(std::max(hi[0], q[0]), std::max(hi[1], q[1]));
        }
        const GfVec2d extent = hi - lo;
        const double fit = std::min((rect.u1 - rect.u0) / extent[0], (rect.v1 - rect.v0) / extent[1]);

        std::vector<int> ids;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const GfVec2d q = (planar[i] - lo) * fit;
            ids.push_back(mesh->addVertex(points[i], normal, GfVec2d(rect.u0 + q[0], rect.v0 + q[1])));
        }
        const auto at = [segments, &ids](int ring, int j) {
            return ids[1 + (ring - 1) * (segments + 1) + j];
        };
        for (int j = 0; j < segments; ++j) {
            mesh->addFace({ ids[0], at(1, j), at(1, j + 1) });
        }
        for (int k = 1; k < rings; ++k) {
            for (int j = 0; j < segments; ++j) {
                mesh->addFace({ at(k, j), at(k, j + 1), at(k + 1, j + 1), at(k + 1, j) });
            }
        }
    } // addSector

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
        addLathe(mesh, { meridian }, M_PI, 3. * M_PI, 64, UvRect { 0., 0., 1., 1. });
    }

    void
    buildShaderBall(MeshBuilder* mesh)
    {
        const double ballRadius = 0.36;
        const double ballCenter = 0.52;
        const double baseRadius = 0.34;
        const double baseHeight = 0.07;
        const double baseFillet = 0.02;
        const double neckRadius = 0.11;
        const double neckFillet = 0.04;
        // The neck ends inside the ball's closed lower half.
        const double neckTop = ballCenter - std::sqrt(ballRadius * ballRadius - neckRadius * neckRadius) + 0.02;

        // The slice cut out of the top, between these angles about Y, turned off-centre from the camera.
        const double cutFrom = GfDegreesToRadians(-22.5);
        const double cutTo = GfDegreesToRadians(67.5);

        const UvRect lowerRect = UvRect { 0., 0., 1., 0.25 }.inset(kIslandPadding);
        const UvRect upperRect = UvRect { 0., 0.25, 0.75, 0.5 }.inset(kIslandPadding);
        const UvRect wallFromRect = UvRect { 0.75, 0.25, 1., 0.5 }.inset(kIslandPadding);
        const UvRect standRect = UvRect { 0., 0.5, 0.75, 0.75 }.inset(kIslandPadding);
        const UvRect wallToRect = UvRect { 0.75, 0.5, 1., 0.75 }.inset(kIslandPadding);
        const UvRect floorRect = UvRect { 0.75, 0.75, 1., 1. }.inset(kIslandPadding);

        const GfVec2d center(0., ballCenter);
        ProfileCurve lower;
        appendArc(&lower, center, ballRadius, -M_PI / 2., 0., 16);
        addLathe(mesh, { lower }, M_PI, 3. * M_PI, 64, lowerRect);

        ProfileCurve upper;
        appendArc(&upper, center, ballRadius, 0., M_PI / 2., 16);
        addLathe(mesh, { upper }, cutTo, cutFrom + 2. * M_PI, 48, upperRect);

        const GfVec3d up(0., 1., 0.);
        const GfVec3d ballOrigin(0., ballCenter, 0.);
        const GfVec3d radialFrom = revolve(1., 0., cutFrom);
        const GfVec3d radialTo = revolve(1., 0., cutTo);
        const GfVec3d aroundFrom(std::cos(cutFrom), 0., -std::sin(cutFrom));
        const GfVec3d aroundTo(std::cos(cutTo), 0., -std::sin(cutTo));
        // Each wall faces into the cut; its tangent is chosen so tangent x up is that facing.
        addSector(mesh, ballOrigin, radialFrom, up, ballRadius, 0., M_PI / 2., 8, 16, aroundFrom, -radialFrom, wallFromRect);
        addSector(mesh, ballOrigin, radialTo, up, ballRadius, 0., M_PI / 2., 8, 16, -aroundTo, radialTo, wallToRect);
        addSector(mesh, ballOrigin, GfVec3d(0., 0., 1.), GfVec3d(1., 0., 0.), ballRadius, cutFrom, cutTo, 8, 16, up, GfVec3d(1., 0., 0.), floorRect);

        ProfileCurve bottom;
        appendLine(&bottom, GfVec2d(0., 0.), GfVec2d(baseRadius, 0.), 6);
        ProfileCurve body;
        appendLine(&body, GfVec2d(baseRadius, 0.), GfVec2d(baseRadius, baseHeight - baseFillet), 3);
        appendArc(&body, GfVec2d(baseRadius - baseFillet, baseHeight - baseFillet), baseFillet, 0., M_PI / 2., 8);
        appendLine(&body, GfVec2d(baseRadius - baseFillet, baseHeight), GfVec2d(neckRadius + neckFillet, baseHeight), 8);
        appendArc(&body, GfVec2d(neckRadius + neckFillet, baseHeight + neckFillet), neckFillet, -M_PI / 2., -M_PI, 8);
        appendLine(&body, GfVec2d(neckRadius, baseHeight + neckFillet), GfVec2d(neckRadius, neckTop), 4);
        addLathe(mesh, { bottom, body }, M_PI, 3. * M_PI, 64, standRect);
    } // buildShaderBall

    bool
    authorCamera(const UsdStageRefPtr& stage,
                 const SdfPath& path,
                 const SceneSettings& settings,
                 const MeshBuilder& mesh,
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
            const GfRange3d bounds = mesh.bounds();
            const GfVec3d target = bounds.GetMidpoint();
            const double radius = mesh.radiusAbout(target);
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
                 const SdfPath& scope,
                 const SceneSettings& settings,
                 const GfFrustum& view,
                 SdfPathVector* lights)
    {
        if (!UsdGeomScope::Define(stage, scope)) {
            return false;
        }
        const SdfPath domePath = scope.AppendChild(TfToken(kDomeName));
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
            const UsdGeomXformOp rotation = dome.AddRotateYOp();

            return dome.CreateIntensityAttr().Set(kEnvironmentIntensity)
                && dome.CreateTextureFileAttr().Set(SdfAssetPath(settings.environmentPath))
                && dome.CreateTextureFormatAttr().Set(UsdLuxTokens->latlong)
                && rotation && rotation.Set(float(settings.environmentRotation));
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
        const SdfPath keyPath = scope.AppendChild(TfToken(kKeyName));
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
    if (!std::isfinite(settings.environmentRotation)) {
        *warnings += EffectInstance::tr("Environment Rotation is not a number.");

        return false;
    }

    MeshBuilder mesh;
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
        buildShaderBall(&mesh);
        break;
    }
    if (mesh.faceCount() == 0) {
        *warnings += EffectInstance::tr("The shader view has no shape %1.").arg((int)settings.shape);

        return false;
    }
    mesh.scale(settings.size);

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
    if (!shape || !mesh.author(shape, out->stOffset)) {
        return fail(EffectInstance::tr("shape"));
    }
    out->bindingPaths.push_back(shapePath);

    const SdfPath cameraPath = root.AppendChild(TfToken(kCameraName));
    if (!authorCamera(stage, cameraPath, settings, mesh, &out->frustum)) {
        return fail(EffectInstance::tr("camera"));
    }
    out->camera = cameraPath;

    if (settings.lit && !authorLights(stage, root.AppendChild(TfToken(kLightsName)), settings, out->frustum, &out->lights)) {
        return fail(EffectInstance::tr("lights"));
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
