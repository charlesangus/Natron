"""Casts rays through NatronEngine.SceneRayCaster at a stage built in pxr.

NatronEngine only exists inside Natron's embedded interpreter, so this script is run by
Tests/Scene/SceneRayCaster_Test.cpp rather than by the host Python.
"""

import NatronEngine
from pxr import Gf, Usd, UsdGeom, UsdUtils


def _defineCube(stage, path, half):
    mesh = UsdGeom.Mesh.Define(stage, path)
    points = [Gf.Vec3f(x * half, y * half, z * half) for (x, y, z) in
              [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
               (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]]
    mesh.CreatePointsAttr(points)
    mesh.CreateFaceVertexCountsAttr([4] * 6)
    mesh.CreateFaceVertexIndicesAttr([0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4,
                                      3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5])
    mesh.CreateExtentAttr(UsdGeom.PointBased.ComputeExtent(points))


def _expect(condition, message):
    if not condition:
        raise AssertionError(message)


def _close(a, b):
    return abs(a - b) < 1e-6


def _sceneRayCasterCheck():
    stage = Usd.Stage.CreateInMemory()
    ground = UsdGeom.Mesh.Define(stage, "/World/Ground")
    groundPoints = [Gf.Vec3f(-10, 0, -10), Gf.Vec3f(-10, 0, 10),
                    Gf.Vec3f(10, 0, 10), Gf.Vec3f(10, 0, -10)]
    ground.CreatePointsAttr(groundPoints)
    ground.CreateFaceVertexCountsAttr([4])
    ground.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
    ground.CreateExtentAttr(UsdGeom.PointBased.ComputeExtent(groundPoints))

    instancer = UsdGeom.PointInstancer.Define(stage, "/World/Scatter")
    _defineCube(stage, "/World/Scatter/Prototypes/Box", 0.5)
    instancer.CreatePrototypesRel().SetTargets(["/World/Scatter/Prototypes/Box"])
    instancer.CreateProtoIndicesAttr([0, 0, 0])
    instancer.CreatePositionsAttr([Gf.Vec3f(-4, 1, 0), Gf.Vec3f(0, 1, 0), Gf.Vec3f(4, 1, 0)])

    cache = UsdUtils.StageCache.Get()
    cacheId = cache.Insert(stage)
    try:
        builtBefore = NatronEngine.SceneRayCaster.meshBuildCount()
        caster = NatronEngine.SceneRayCaster(cacheId.ToLongInt(), 1.0, 0)
        _expect(caster.isValid(), "no caster for a cached stage")

        hit = caster.intersect([4.0, 10.0, 0.0], [0.0, -1.0, 0.0])
        _expect(hit.hit, "the ray down onto instance 2 missed")
        _expect(hit.primPath == "/World/Scatter/Prototypes/Box", "primPath is %r" % hit.primPath)
        _expect(hit.instancerPath == "/World/Scatter", "instancerPath is %r" % hit.instancerPath)
        _expect(hit.instanceIndex == 2, "instanceIndex is %r" % hit.instanceIndex)
        _expect(_close(hit.point[1], 1.5), "point is %r" % (hit.point,))
        _expect(_close(hit.distance, 8.5), "distance is %r" % hit.distance)
        _expect(_close(hit.geometricNormal[1], 1.0), "normal is %r" % (hit.geometricNormal,))
        built = NatronEngine.SceneRayCaster.meshBuildCount()
        _expect(built > builtBefore, "meshBuildCount went from %r to %r" % (builtBefore, built))

        skipped = caster.intersect([4.0, 10.0, 0.0], [0.0, -1.0, 0.0], 100.0, [], [], ["/World/Scatter"])
        _expect(skipped.hit and skipped.primPath == "/World/Ground",
                "skipping the instancer hit %r" % skipped.primPath)
        _expect(skipped.instanceIndex == -1, "ground instanceIndex is %r" % skipped.instanceIndex)

        missed = caster.intersect([20.0, 10.0, 0.0], [0.0, -1.0, 0.0])
        _expect(not missed.hit, "a ray past the ground hit %r" % missed.primPath)

        closest = caster.closestPoint([8.0, 3.0, 5.0])
        _expect(closest.hit and closest.primPath == "/World/Ground",
                "closestPoint found %r" % closest.primPath)
        _expect(_close(closest.distance, 3.0), "closestPoint distance is %r" % closest.distance)

        invalid = NatronEngine.SceneRayCaster(-12345, 1.0, 0)
        _expect(not invalid.isValid(), "an unknown stage id gave a caster")
        _expect(not invalid.intersect([0.0, 10.0, 0.0], [0.0, -1.0, 0.0]).hit,
                "a caster without a stage hit something")
    finally:
        cache.Erase(cacheId)


_sceneRayCasterCheck()
del _sceneRayCasterCheck
