#!/usr/bin/env python3
# Regenerates the OpenVDB fixtures VolumeFields_Test.cpp, VolumeRender_Test.cpp and USDVolume_Test.cpp read:
#
#   python3 Tests/fixtures/make-volume-fixtures.py Tests/fixtures [file name ...]
#
# With file names, only those fixtures are written.
#
# volume-sphere.0001.vdb and volume-sphere.0002.vdb: a sphere of radius 0.5 centred at x = -0.625 on
# frame 1 and x = +0.625 on frame 2 (y = z = 0), in 32^3 voxels of 1/24 around its centre, with
# three grids:
#   density      float, 4 inside, falling smoothly to 0 over the outer fifth of the radius
#   temperature  float, 1 at the centre, 0 at the surface
#   velocity     vec3s, (30, 0, 0) units per second wherever density is set: the 1.25 units the
#                sphere moves between the frames at 24 frames per second
# volume-sphere-dilated.0001.vdb: the frame 1 sphere with its velocity carried 0.5 units past the
# density, as simulation output carries a dilated velocity band: the 0.3125 units a shutter open a
# quarter frame either side of the frame moves the sphere, and a margin. A renderer that reads the
# velocity where it shades blurs the density only as far as the velocity reaches.
# volume-grids.vdb: grid names USDVolume_Test.cpp reads, each a 2^3 block of voxels of 0.1:
#   density      float fog volume at index (0, 0, 0)
#   density      float fog volume at index (10, 0, 0), a second grid of the same name
#   temperature  float fog volume at index (0, 10, 0)
#   heat map     float level set at index (0, 0, 10), a name that is no USD identifier
#   Cd           vec3s, invariant, at index (10, 10, 10)
# volume-mixed.0001.vdb and volume-mixed.0002.vdb: a sequence whose frames have different grids, in
# the same 2^3 blocks: density on both frames, temperature on frame 1 only and velocity (vec3s,
# contravariant relative) on frame 2 only.
# Floats are saved as half and the files are zip-compressed, a few tens of KB each.
#
# The image has no OpenVDB Python module, so this compiles a small writer against the image's
# libopenvdb and runs it. Run it inside the dev container (tools/ci/local/devshell.sh).
import os
import shutil
import subprocess
import sys
import tempfile

WRITER = r"""
#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <openvdb/openvdb.h>

template <typename GRID>
typename GRID::Ptr
block(const char* name,
      openvdb::GridClass gridClass,
      const openvdb::Coord& origin,
      const typename GRID::ValueType& value)
{
    typename GRID::Ptr grid = GRID::create(typename GRID::ValueType(0));
    typename GRID::Accessor a = grid->getAccessor();
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 2; ++j) {
            for (int k = 0; k < 2; ++k) {
                a.setValue(origin.offsetBy(i, j, k), value);
            }
        }
    }
    grid->setName(name);
    grid->setGridClass(gridClass);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(0.1));

    return grid;
}

int writeGrids(const char* path)
{
    openvdb::initialize();
    openvdb::Vec3SGrid::Ptr cd = block<openvdb::Vec3SGrid>("Cd", openvdb::GRID_UNKNOWN, openvdb::Coord(10, 10, 10), openvdb::Vec3s(1.f, 0.5f, 0.25f));
    cd->setVectorType(openvdb::VEC_INVARIANT);
    openvdb::GridPtrVec grids;
    grids.push_back(block<openvdb::FloatGrid>("density", openvdb::GRID_FOG_VOLUME, openvdb::Coord(0, 0, 0), 1.f));
    grids.push_back(block<openvdb::FloatGrid>("density", openvdb::GRID_FOG_VOLUME, openvdb::Coord(10, 0, 0), 2.f));
    grids.push_back(block<openvdb::FloatGrid>("temperature", openvdb::GRID_FOG_VOLUME, openvdb::Coord(0, 10, 0), 3.f));
    grids.push_back(block<openvdb::FloatGrid>("heat map", openvdb::GRID_LEVEL_SET, openvdb::Coord(0, 0, 10), -0.1f));
    grids.push_back(cd);
    for (const openvdb::GridBase::Ptr& grid : grids) {
        grid->setSaveFloatAsHalf(true);
    }
    openvdb::io::File file(path);
    file.setCompression(openvdb::io::COMPRESS_ZIP | openvdb::io::COMPRESS_ACTIVE_MASK);
    file.write(grids);
    file.close();

    return 0;
}

int writeMixed(const char* path,
               int frame)
{
    openvdb::initialize();
    openvdb::GridPtrVec grids;
    grids.push_back(block<openvdb::FloatGrid>("density", openvdb::GRID_FOG_VOLUME, openvdb::Coord(0, 0, 0), 1.f));
    if (frame == 1) {
        grids.push_back(block<openvdb::FloatGrid>("temperature", openvdb::GRID_FOG_VOLUME, openvdb::Coord(0, 10, 0), 3.f));
    } else {
        openvdb::Vec3SGrid::Ptr velocity = block<openvdb::Vec3SGrid>("velocity", openvdb::GRID_UNKNOWN, openvdb::Coord(10, 0, 0), openvdb::Vec3s(1.f, 0.f, 0.f));
        velocity->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
        grids.push_back(velocity);
    }
    for (const openvdb::GridBase::Ptr& grid : grids) {
        grid->setSaveFloatAsHalf(true);
    }
    openvdb::io::File file(path);
    file.setCompression(openvdb::io::COMPRESS_ZIP | openvdb::io::COMPRESS_ACTIVE_MASK);
    file.write(grids);
    file.close();

    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 2) {
        return writeGrids(argv[1]);
    }
    if (argc == 3) {
        return writeMixed(argv[1], std::atoi(argv[2]));
    }
    if (argc != 4) {
        return 2;
    }
    const double centreX = std::atof(argv[2]);
    const double band = std::atof(argv[3]);
    const double voxel = 1.0 / 24.0;
    const double radius = 0.5;
    const double speed = 30.0;
    const int half = std::max(16, (int)std::ceil((radius + band) / voxel) + 1);

    openvdb::initialize();
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Ptr temperature = openvdb::FloatGrid::create(0.f);
    openvdb::Vec3SGrid::Ptr velocity = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    openvdb::FloatGrid::Accessor d = density->getAccessor();
    openvdb::FloatGrid::Accessor t = temperature->getAccessor();
    openvdb::Vec3SGrid::Accessor v = velocity->getAccessor();
    const int ci = (int)std::lround(centreX / voxel);
    for (int i = ci - half; i < ci + half; ++i) {
        for (int j = -half; j < half; ++j) {
            for (int k = -half; k < half; ++k) {
                const double x = i * voxel - centreX;
                const double y = j * voxel;
                const double z = k * voxel;
                const double r = std::sqrt(x * x + y * y + z * z);
                const openvdb::Coord c(i, j, k);
                if (r < radius + band) {
                    v.setValue(c, openvdb::Vec3s((float)speed, 0.f, 0.f));
                }
                if (r >= radius) {
                    continue;
                }
                const double edge = 0.8 * radius;
                double falloff = 1.0;
                if (r > edge) {
                    const double s = (r - edge) / (radius - edge);
                    falloff = 1.0 - s * s * (3.0 - 2.0 * s);
                }
                d.setValue(c, (float)(4.0 * falloff));
                t.setValue(c, (float)(1.0 - r / radius));
            }
        }
    }
    openvdb::GridPtrVec grids;
    density->setName("density");
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    temperature->setName("temperature");
    temperature->setGridClass(openvdb::GRID_FOG_VOLUME);
    velocity->setName("velocity");
    velocity->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
    for (openvdb::GridBase::Ptr grid : { openvdb::GridBase::Ptr(density), openvdb::GridBase::Ptr(temperature), openvdb::GridBase::Ptr(velocity) }) {
        grid->setTransform(openvdb::math::Transform::createLinearTransform(voxel));
        grid->setSaveFloatAsHalf(true);
        grid->pruneGrid();
        grids.push_back(grid);
    }
    openvdb::io::File file(argv[1]);
    file.setCompression(openvdb::io::COMPRESS_ZIP | openvdb::io::COMPRESS_ACTIVE_MASK);
    file.write(grids);
    file.close();

    return 0;
}
"""

FIXTURES = (
    ("volume-sphere.0001.vdb", -0.625, 0.0),
    ("volume-sphere.0002.vdb", 0.625, 0.0),
    ("volume-sphere-dilated.0001.vdb", -0.625, 0.5),
    ("volume-grids.vdb", None, None),
    ("volume-mixed.0001.vdb", "mixed", 1),
    ("volume-mixed.0002.vdb", "mixed", 2),
)


def main(directory, names):
    prefix = os.environ.get("NATRON_OPENVDB_PREFIX", "/usr/local")
    compiler = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if compiler is None:
        raise RuntimeError("no C++ compiler on PATH")
    with tempfile.TemporaryDirectory() as work:
        source = os.path.join(work, "writer.cpp")
        binary = os.path.join(work, "writer")
        with open(source, "w") as f:
            f.write(WRITER)
        subprocess.check_call([
            compiler, "-std=c++17", "-O1", source, "-o", binary,
            "-I" + os.path.join(prefix, "include"),
            "-L" + os.path.join(prefix, "lib"),
            "-Wl,-rpath," + os.path.join(prefix, "lib"),
            "-lopenvdb", "-ltbb", "-lImath-3_2",
        ])
        for name, centre, band in FIXTURES:
            if names and name not in names:
                continue
            path = os.path.join(directory, name)
            if centre is None:
                subprocess.check_call([binary, path])
            elif centre == "mixed":
                subprocess.check_call([binary, path, str(band)])
            else:
                subprocess.check_call([binary, path, repr(centre), repr(band)])
            print("%s: %d bytes" % (path, os.path.getsize(path)))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: make-volume-fixtures.py <output directory> [file name ...]")
    unknown = [n for n in sys.argv[2:] if n not in [f[0] for f in FIXTURES]]
    if unknown:
        sys.exit("unknown fixture: " + ", ".join(unknown))
    main(sys.argv[1], sys.argv[2:])
