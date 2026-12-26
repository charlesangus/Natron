// opticsIntersect() of one surface for a list of rays, so that tests can hold every surface kind's
// intersection and normal to Optics::TraceSystem::intersect. GpuOpticsIntersectPush in
// Engine/Gpu/GpuLensTable.h mirrors the parameters.

import opticsTrace;

// The lens as GpuLensTable.cpp lays it out: kHeaderWords words of header, then opticsTrace.slang's.
StructuredBuffer<double> lens;
// kRayWords a ray: the position, then the direction.
StructuredBuffer<double> rays;
// kHitWords a ray: 1 when it hit, the hit position, then the normal facing the ray.
RWStructuredBuffer<double> hits;

struct OpticsIntersectPush
{
    uint surfaces;
    uint wavelengths;
    uint iorOffset;
    uint rayCount;
    uint surface;
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<OpticsIntersectPush> pc;

static const uint kHeaderWords = 11 + kOpticsTermWords;
static const uint kRayWords = 6;
static const uint kHitWords = 7;

[numthreads(64, 1, 1)]
void optics_intersect(uint3 id: SV_DispatchThreadID)
{
    const uint ray = id.x;
    if (ray >= pc.rayCount) {
        return;
    }
    OpticsLens l;
    l.surfaces = pc.surfaces;
    l.surfaceOffset = kHeaderWords;
    l.wavelengths = pc.wavelengths;
    l.iorOffset = pc.iorOffset;
    l.imagePlaneZ = lens[0];
    const uint rayAt = ray * kRayWords;
    const double3 position = double3(rays[rayAt], rays[rayAt + 1], rays[rayAt + 2]);
    const double3 direction = double3(rays[rayAt + 3], rays[rayAt + 4], rays[rayAt + 5]);
    double3 hit;
    double3 normal;
    const bool valid = opticsIntersect(lens, l, pc.surface, position, direction, hit, normal);
    const uint hitAt = ray * kHitWords;
    hits[hitAt] = valid ? 1.0l : 0.0l;
    hits[hitAt + 1] = hit.x;
    hits[hitAt + 2] = hit.y;
    hits[hitAt + 3] = hit.z;
    hits[hitAt + 4] = normal.x;
    hits[hitAt + 5] = normal.y;
    hits[hitAt + 6] = normal.z;
}
