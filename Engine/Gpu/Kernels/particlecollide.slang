// geoSdfCollide() on the particles resident on the device, one thread per particle: the same
// prediction, swept march, bisection, push-out and responses as Engine/Geo/GeoSdfCollide.cpp, in
// its order of operations, in float where the CPU works in double.

import nanovdbgrid;

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> grids;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> consts;

struct CollideParams
{
    uint first;
    uint bound;
    uint stride;
    uint options;
    uint colP;
    uint colV;
    uint colForce;
    uint colMass;
    uint colDead;
    uint colStuck;
    uint colStuckId;
    uint colShift;
    uint colHitNum;
    uint colHitTime;
    uint colHitPos;
    uint colHitN;
    uint colHitV;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] ConstantBuffer<CollideParams> params;

static const uint kMetaCount = 0;
static const uint kNone = 0xFFFFFFFFu;

// CollideParams::options.
static const uint kClearHits = 1u;

// The words of consts, as ParticleCollide.cpp's CollideConsts writes them.
static const uint kConstFlags = 0u;
static const uint kConstIntegrator = 1u;
static const uint kConstResponse = 2u;
static const uint kConstColliderId = 3u;
static const uint kConstGridFirst = 4u;
static const uint kConstGridSecond = 5u;
static const uint kConstVelocityFirst = 6u;
static const uint kConstVelocitySecond = 7u;
static const uint kConstDt = 8u;
static const uint kConstWeightStart = 9u;
static const uint kConstWeightEnd = 10u;
static const uint kConstVoxel = 11u;
static const uint kConstOffset = 12u;
static const uint kConstShellFirst = 13u;
static const uint kConstShellSecond = 14u;
static const uint kConstRestitution = 15u;
static const uint kConstFriction = 16u;
static const uint kConstStartFrame = 17u;
static const uint kConstFrames = 18u;
static const uint kConstLo = 19u;
static const uint kConstHi = 22u;
static const uint kConstGroundOrigin = 25u;
static const uint kConstGroundNormal = 28u;

// The bits of consts[kConstFlags].
static const uint kHasFirst = 1u;
static const uint kHasSecond = 2u;
static const uint kFirstVelocity = 4u;
static const uint kSecondVelocity = 8u;
static const uint kBounded = 16u;
static const uint kGround = 32u;
static const uint kPlanar = 64u;

// GeoParticleIntegratorEnum.
static const uint kEuler = 0u;
static const uint kConstantAcceleration = 2u;

// GeoSdfCollideResponseEnum.
static const uint kBounce = 0u;
static const uint kStick = 2u;
static const uint kKill = 3u;

static const float kGroundStickReach = 1e-3;
static const float kFieldStickReachVoxels = 4.0;
static const int kBisections = 16;
static const int kPushOutIterations = 4;
static const uint kMaxMarchSteps = 16384u;
// openvdb::math::Vec3::normalize()'s tolerance.
static const float kNormalizeTolerance = 1e-7;
// GeoSdfCollide.cpp's kPlanarNormalTolerance.
static const float kPlanarNormalTolerance = 1e-4;
// GeoSdfCollide.cpp's kMaxPlanarStretch.
static const float kMaxPlanarStretch = 16.0;

float infinity()
{
    return asfloat(0x7F800000u);
}

uint element(uint3 tid)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || e >= meta[kMetaCount])
        return kNone;
    return e;
}

float loadFloat(uint column, uint e)
{
    return asfloat(data[column * params.stride + e]);
}

float3 loadFloat3(uint column, uint e)
{
    return float3(loadFloat(column, e), loadFloat(column + 1u, e), loadFloat(column + 2u, e));
}

void storeWord(uint column, uint e, uint value)
{
    data[column * params.stride + e] = value;
}

void storeFloat3(uint column, uint e, float3 value)
{
    storeWord(column, e, asuint(value.x));
    storeWord(column + 1u, e, asuint(value.y));
    storeWord(column + 2u, e, asuint(value.z));
}

float constFloat(uint word)
{
    return asfloat(consts[word]);
}

float3 constFloat3(uint word)
{
    return float3(constFloat(word), constFloat(word + 1u), constFloat(word + 2u));
}

bool flag(uint bit)
{
    return (consts[kConstFlags] & bit) != 0u;
}

// openvdb's Vec3 dot and length, summed in the same order.
float dot3(float3 a, float3 b)
{
    precise float d = a.x * b.x + a.y * b.y;
    return d + a.z * b.z;
}

float length3(float3 a)
{
    return sqrt(dot3(a, a));
}

bool normalized(float3 v, out float3 n)
{
    const float d = length3(v);
    n = v;
    if (!(abs(d) > kNormalizeTolerance))
        return false;
    n = v * (1.0 / d);
    return true;
}

bool finite3(float3 v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

struct Particle
{
    float3 p;
    float3 v;
    // force / mass.
    float3 a;
    float3 shift;
};

float weight(float s)
{
    const float ws = constFloat(kConstWeightStart);
    return ws + s * (constFloat(kConstWeightEnd) - ws);
}

// The accessors of the first and second distance and velocity grids, kept across the samples of
// one particle.
static pnanovdb_readaccessor_t distanceAccessors[2];
static pnanovdb_readaccessor_t velocityAccessors[2];

uint colliderCount()
{
    return flag(kHasSecond) ? 2u : 1u;
}

void initAccessors()
{
    if (!flag(kHasFirst))
        return;
    for (uint g = 0u; g < colliderCount(); ++g)
    {
        distanceAccessors[g] = nanoVdbAccessor(grids, consts[kConstGridFirst + g]);
        if (flag(kFirstVelocity << g))
            velocityAccessors[g] = nanoVdbAccessor(grids, consts[kConstVelocityFirst + g]);
    }
}

// Lavapipe inlines every call, so each sampler is reached from as few places as possible: the
// colliders are sampled in loops rather than one after the other.
[noinline]
float sampleDistance(uint g, float3 x)
{
    return nanoVdbSampleFloat(grids, consts[kConstGridFirst + g], distanceAccessors[g], x) - constFloat(kConstShellFirst + g);
}

[noinline]
float3 sampleVelocity(uint g, float3 x)
{
    return nanoVdbSampleVec3(grids, consts[kConstVelocityFirst + g], velocityAccessors[g], x);
}

// The distances to the first collider and, with a second, to it.
float2 colliderDistances(float3 x)
{
    float2 d = float2(0.0, 0.0);
    [loop]
    for (uint g = 0u; g < colliderCount(); ++g)
        d[g] = sampleDistance(g, x);
    return d;
}

// The distance to the field at x, s, and in raw the distances to the first collider and, with a
// second, to it.
[noinline]
float fieldDistance(float3 x, float s, out float2 raw)
{
    raw = float2(0.0, 0.0);
    if (!flag(kHasFirst))
        return infinity();
    raw = colliderDistances(x);
    if (!flag(kHasSecond))
        return raw.x;
    const float w = weight(s);
    precise float blended = (1.0 - w) * raw.x + w * raw.y;
    return blended;
}

float groundDistance(float3 x)
{
    if (!flag(kGround))
        return infinity();
    return dot3(x - constFloat3(kConstGroundOrigin), constFloat3(kConstGroundNormal));
}

// When probe() finds the normal as well as the distance.
static const uint kNormalNever = 0u;
static const uint kNormalAlways = 1u;
// Where a particle is put back outside the surface.
static const uint kNormalBelowOffset = 2u;
// Where a stuck particle keeps to the surface.
static const uint kNormalNearSurface = 3u;

struct Probe
{
    // The distance to the nearest collider, and whether it is the ground.
    float d;
    bool onGround;
    // The field's distance alone, and its distances to each collider, as motion() takes them.
    float field;
    float2 raw;
    bool hasNormal;
    float3 n;
    // How far to move along n per unit of distance gained.
    float stretch;
};

// GeoSdfCollide.cpp's distance() at x, s and, as when asks, its normal() there: the centre and the
// six offsets the normal takes are sampled in one loop.
Probe probe(float3 x, float s, uint when, float3 fallback)
{
    Probe r;
    r.d = 0.0;
    r.onGround = false;
    r.field = 0.0;
    r.raw = float2(0.0, 0.0);
    r.hasNormal = false;
    r.n = float3(0.0, 0.0, 0.0);
    r.stretch = 1.0;
    const float h = 0.5 * constFloat(kConstVoxel);
    const float ground = groundDistance(x);
    float3 plus = float3(0.0, 0.0, 0.0);
    float3 minus = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint k = 0u; k < 7u; ++k)
    {
        float3 at = x;
        if (k > 0u)
        {
            float3 e = float3(0.0, 0.0, 0.0);
            e[(k - 1u) >> 1u] = h;
            at = (((k - 1u) & 1u) == 0u) ? x + e : x - e;
        }
        float2 raw;
        const float field = fieldDistance(at, s, raw);
        if (k == 0u)
        {
            r.field = field;
            r.raw = raw;
            r.onGround = ground < field;
            r.d = r.onGround ? ground : field;
            if (when == kNormalAlways)
                r.hasNormal = true;
            else if (when == kNormalBelowOffset)
                r.hasNormal = r.d < constFloat(kConstOffset);
            else if (when == kNormalNearSurface)
            {
                const float reach = r.onGround ? kGroundStickReach : kFieldStickReachVoxels * constFloat(kConstVoxel);
                r.hasNormal = isfinite(r.d) && !(abs(r.d) > reach);
            }
            if (!r.hasNormal || r.onGround || !flag(kHasFirst))
                break;
        }
        else if (((k - 1u) & 1u) == 0u)
            plus[(k - 1u) >> 1u] = field;
        else
            minus[(k - 1u) >> 1u] = field;
    }
    if (!r.hasNormal)
        return r;
    float3 n;
    if (r.onGround || !flag(kHasFirst))
        n = constFloat3(kConstGroundNormal);
    else if (!normalized(plus - minus, n) && !normalized(fallback, n))
        n = float3(0.0, 1.0, 0.0);
    r.n = n;
    if (flag(kPlanar))
    {
        const float inPlane = length3(float3(n.x, n.y, 0.0));
        if (inPlane <= kPlanarNormalTolerance)
            r.n = float3(0.0, 0.0, 0.0);
        else
        {
            r.n = float3(n.x, n.y, 0.0) * (1.0 / inPlane);
            r.stretch = min(1.0 / inPlane, kMaxPlanarStretch);
        }
    }
    return r;
}

float3 colliderVelocity(float3 x, float s, bool onGround)
{
    if (onGround)
        return float3(0.0, 0.0, 0.0);
    float3 v[2] = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0) };
    if (flag(kHasFirst))
    {
        [loop]
        for (uint g = 0u; g < colliderCount(); ++g)
        {
            if (flag(kFirstVelocity << g))
                v[g] = sampleVelocity(g, x);
        }
    }
    precise float3 blended = v[0];
    if (flag(kHasSecond))
    {
        const float w = weight(s);
        blended = v[0] * (1.0 - w) + v[1] * w;
    }
    if (flag(kPlanar))
        blended.z = 0.0;
    return blended;
}

// How far the surface can move towards the point the field's distances raw were sampled at.
float motion(float2 raw)
{
    if (!flag(kHasFirst) || !flag(kHasSecond))
        return 0.0;
    return abs(raw.y - raw.x) * abs(constFloat(kConstWeightEnd) - constFloat(kConstWeightStart));
}

// The part [s0, s1] of the chord from a to b inside the box where the field can give a distance
// below zero, grown by pad; false when the chord misses it.
bool fieldSpan(float3 a, float3 b, float pad, out float s0, out float s1)
{
    s0 = 0.0;
    s1 = 1.0;
    if (!flag(kHasFirst))
        return false;
    if (!flag(kBounded))
        return true;
    const float3 boxLo = constFloat3(kConstLo);
    const float3 boxHi = constFloat3(kConstHi);
    for (uint c = 0u; c < 3u; ++c)
    {
        const float lo = boxLo[c] - pad;
        const float hi = boxHi[c] + pad;
        const float d = b[c] - a[c];
        if (d == 0.0)
        {
            if ((a[c] < lo) || (a[c] > hi))
                return false;
            continue;
        }
        float enter = (lo - a[c]) / d;
        float leave = (hi - a[c]) / d;
        if (enter > leave)
        {
            const float swap = enter;
            enter = leave;
            leave = swap;
        }
        s0 = max(s0, enter);
        s1 = min(s1, leave);
        if (!(s0 <= s1))
            return false;
    }
    return true;
}

float3 pathAt(Particle q, float s)
{
    const float dt = constFloat(kConstDt);
    const float t = s * dt;
    const float3 shift = q.shift * (1.0 - s);
    const uint integrator = consts[kConstIntegrator];
    precise float3 x;
    if (integrator == kEuler)
        x = q.p + shift + q.v * t;
    else if (integrator == kConstantAcceleration)
        x = q.p + shift + q.v * t + q.a * (0.5 * t * t);
    else
        x = q.p + shift + (q.v + q.a * dt) * t;
    return x;
}

float pathBend(Particle q)
{
    if (consts[kConstIntegrator] != kConstantAcceleration)
        return 0.0;
    const float dt = constFloat(kConstDt);
    return 0.125 * length3(q.a) * dt * dt;
}

// The tangential velocity t slowed by up to amount, never reversed.
float3 slowed(float3 t, float amount)
{
    const float speed = length3(t);
    if (!(amount > 0.0) || !(speed > 0.0))
        return t;
    return (amount >= speed) ? float3(0.0, 0.0, 0.0) : t * ((speed - amount) / speed);
}

float groundAlong(Particle q, float s)
{
    return groundDistance(pathAt(q, s));
}

// The first s at which the path crosses below the ground plane, or -1.
float groundCrossing(Particle q)
{
    if (!flag(kGround))
        return -1.0;
    const float g0 = groundAlong(q, 0.0);
    const float gMid = groundAlong(q, 0.5);
    const float g1 = groundAlong(q, 1.0);
    if (g0 < 0.0)
        return -1.0;
    const float curve = 2.0 * (g1 - 2.0 * gMid + g0);
    const float slope = g1 - g0 - curve;
    float ends[2] = { 1.0, 1.0 };
    uint count = 1u;
    if (curve != 0.0)
    {
        const float turn = -slope / (2.0 * curve);
        if ((turn > 0.0) && (turn < 1.0))
        {
            ends[0] = turn;
            ends[1] = 1.0;
            count = 2u;
        }
    }
    float previous = 0.0;
    for (uint i = 0u; i < count; ++i)
    {
        if (groundAlong(q, ends[i]) < 0.0)
        {
            float lo = previous;
            float hi = ends[i];
            for (int k = 0; k < kBisections; ++k)
            {
                const float mid = 0.5 * (lo + hi);
                if (groundAlong(q, mid) < 0.0)
                    hi = mid;
                else
                    lo = mid;
            }
            return lo;
        }
        previous = ends[i];
    }
    return -1.0;
}

struct Outcome
{
    bool moved;
    float3 p;
    float3 v;
    bool hit;
    float s;
    float3 hitPos;
    float3 hitN;
    float3 hitV;
    bool kill;
    bool stuck;
};

// The phases of collideOne(): the distances at the start and end of the step, the march along the
// path and the bisection of its crossing, the point of contact and the pushes out of the collider
// that come before it, and where the step ends.
static const uint kPhaseEnds = 0u;
static const uint kPhaseMarch = 1u;
static const uint kPhaseContact = 2u;
static const uint kPhaseLast = 3u;

// geoSdfCollide()'s collision of one particle. Lavapipe inlines every call, and the time it takes to
// compile the kernel, inside the first submit, grows faster than the number of places a grid is
// sampled from; so every probe of the collider is one turn of a single loop, and every velocity
// sample one place in it, in the order GeoSdfCollide.cpp takes them.
Outcome collideOne(Particle q, bool stuck, int stuckId)
{
    Outcome out;
    out.moved = false;
    out.p = float3(0.0, 0.0, 0.0);
    out.v = float3(0.0, 0.0, 0.0);
    out.hit = false;
    out.s = 0.0;
    out.hitPos = float3(0.0, 0.0, 0.0);
    out.hitN = float3(0.0, 0.0, 0.0);
    out.hitV = float3(0.0, 0.0, 0.0);
    out.kill = false;
    out.stuck = false;
    const float dt = constFloat(kConstDt);
    const float offset = constFloat(kConstOffset);
    const float3 zero = float3(0.0, 0.0, 0.0);

    if (!finite3(q.p) || !finite3(q.v) || !finite3(q.a) || !finite3(q.shift))
        return out;
    const float3 start = q.p + q.shift;
    if (stuck)
    {
        const int colliderId = asint(consts[kConstColliderId]);
        if ((stuckId != 0) && (stuckId != colliderId))
            return out;
    }
    const float3 end = pathAt(q, 1.0);
    const float bend = pathBend(q);
    const float reach = length3(end - start) + bend;

    float startDistance = 0.0;
    float2 startRaw = float2(0.0, 0.0);
    bool inside = false;
    float ground = -1.0;
    // The march over [s0, s1] in n steps, the k-th next, then the bisection of [lo, hi].
    float s0 = 0.0;
    float s1 = 1.0;
    uint n = 1u;
    uint k = 0u;
    float previous = 0.0;
    bool bisecting = false;
    float lo = 0.0;
    float hi = 0.0;
    int bisections = 0;
    // The contact.
    float hitS = 0.0;
    float3 xh = start;
    float3 vh = zero;
    int pushes = 0;
    float3 vc = zero;
    // Where the step ends, and whether the particle keeps to the surface there.
    float3 target = zero;
    float3 fallback = zero;
    bool follow = true;
    float3 contactNormal = zero;
    float contactStretch = 1.0;
    float friction = 0.0;
    precise float3 v = zero;

    uint phase = stuck ? kPhaseContact : kPhaseEnds;
    [loop]
    for (;;)
    {
        float3 x = xh;
        float s = hitS;
        uint when = kNormalNever;
        float3 normalFallback = zero;
        if (phase == kPhaseEnds)
        {
            x = (k == 0u) ? start : end;
            s = (float)k;
        }
        else if (phase == kPhaseMarch)
        {
            s = bisecting ? 0.5 * (lo + hi) : s0 + (s1 - s0) * ((float)k / (float)n);
            x = pathAt(q, s);
        }
        else if (phase == kPhaseContact)
        {
            when = stuck ? kNormalNever : kNormalAlways;
            normalFallback = -vh;
        }
        else
        {
            x = target;
            s = 1.0;
            when = follow ? kNormalNearSurface : kNormalBelowOffset;
            normalFallback = fallback;
        }
        const Probe r = probe(x, s, when, normalFallback);

        // The march's crossing, -1 for none, once it is known.
        float crossing = -1.0;
        bool crossed = false;
        if (phase == kPhaseEnds)
        {
            if (k == 0u)
            {
                startDistance = r.d;
                startRaw = r.raw;
                inside = startDistance < 0.0;
                if (!inside)
                {
                    k = 1u;
                    continue;
                }
                crossing = 0.0;
                crossed = true;
            }
            else
            {
                const float endDistance = r.d;
                const float moving = max(motion(startRaw), motion(r.raw));
                const float h = flag(kHasFirst) ? 0.5 * constFloat(kConstVoxel) : 0.0;
                if ((endDistance >= 0.0) && (min(startDistance, endDistance) > reach + moving + h + offset))
                    return out;
                ground = groundCrossing(q);
                const float limit = (ground >= 0.0) ? ground : 1.0;
                if (fieldSpan(start, end, bend, s0, s1) && (s0 < limit))
                {
                    s1 = min(s1, limit);
                    const float steps = ceil((s1 - s0) * (reach + moving) / (0.5 * constFloat(kConstVoxel)));
                    n = kMaxMarchSteps;
                    if (isfinite(steps))
                        n = (uint)clamp(min(steps, (float)kMaxMarchSteps), 1.0, (float)kMaxMarchSteps);
                    k = 1u;
                    previous = s0;
                    phase = kPhaseMarch;
                    continue;
                }
                crossed = true;
            }
        }
        else if (phase == kPhaseMarch)
        {
            const bool below = r.field < 0.0;
            if (!bisecting)
            {
                if (below)
                {
                    bisecting = true;
                    lo = previous;
                    hi = s;
                }
                else
                    previous = s;
                ++k;
                crossed = !bisecting && (k > n);
            }
            else
            {
                if (below)
                    hi = s;
                else
                    lo = s;
                ++bisections;
                if (bisections >= kBisections)
                {
                    crossing = lo;
                    crossed = true;
                }
            }
            if (!crossed)
                continue;
        }
        if (crossed)
        {
            if (crossing >= 0.0)
                hitS = crossing;
            else if (ground >= 0.0)
                hitS = ground;
            else
                return out;
            vh = q.v + q.a * (hitS * dt);
            xh = pathAt(q, hitS);
            phase = kPhaseContact;
            continue;
        }

        float3 velocityAt = xh;
        float velocityS = hitS;
        precise float3 p = target;
        if (phase == kPhaseContact)
        {
            if (inside && (pushes < kPushOutIterations) && (r.d < offset))
            {
                xh += r.n * ((offset - r.d) * r.stretch);
                ++pushes;
                continue;
            }
        }
        else if (follow)
        {
            out.moved = true;
            out.stuck = true;
            out.v = vc;
            out.p = r.hasNormal ? target - r.n * ((r.d - offset) * r.stretch) : target;
            return out;
        }
        else
        {
            out.moved = true;
            if (!(r.d < offset))
            {
                out.p = p;
                out.v = v;
                return out;
            }
            p += r.n * ((offset - r.d) * r.stretch);
            velocityAt = p;
            velocityS = 1.0;
        }
        const float3 vr = colliderVelocity(velocityAt, velocityS, r.onGround);

        if (phase == kPhaseLast)
        {
            const float3 endRelative = v - vr;
            const float inward = dot3(endRelative, r.n);
            if (inward < 0.0)
                v = vr + slowed(endRelative - r.n * inward, friction * -inward);
            out.p = p;
            out.v = v;
            return out;
        }

        vc = vr;
        phase = kPhaseLast;
        if (stuck)
        {
            target = start + vc * dt;
            fallback = -q.v;
            continue;
        }
        contactNormal = r.n;
        contactStretch = r.stretch;
        out.hit = true;
        out.s = hitS;
        out.hitPos = xh;
        out.hitN = contactNormal;
        out.hitV = vc;

        const float rest = (1.0 - hitS) * dt;
        const uint response = consts[kConstResponse];
        if (response == kKill)
        {
            out.kill = true;
            return out;
        }
        if (response == kStick)
        {
            target = xh + vc * rest;
            fallback = -vh;
            continue;
        }
        follow = false;
        friction = max(0.0, constFloat(kConstFriction));
        const float3 relative = vh - vc;
        float normalSpeed = dot3(relative, contactNormal);
        float3 tangential = relative - contactNormal * normalSpeed;
        if (normalSpeed < 0.0)
        {
            const float restitution = (response == kBounce) ? max(0.0, constFloat(kConstRestitution)) : 0.0;
            const float bounced = -restitution * normalSpeed;
            tangential = slowed(tangential, friction * (bounced - normalSpeed));
            normalSpeed = bounced;
        }
        const float3 vd = vc + tangential + contactNormal * normalSpeed;
        precise float3 landed = xh + contactNormal * (offset * contactStretch) + vd * rest + q.a * (0.5 * rest * rest);
        target = landed;
        v = vd + q.a * rest;
        fallback = contactNormal;
    }
    return out;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particlecollide_main(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone)
        return;
    const float3 zero = float3(0.0, 0.0, 0.0);
    // The first collision of a substep clears the hits of the last one, dead particles included.
    if ((params.options & kClearHits) != 0u)
    {
        storeWord(params.colHitNum, e, 0u);
        storeWord(params.colHitTime, e, 0u);
        storeFloat3(params.colHitPos, e, zero);
        storeFloat3(params.colHitN, e, zero);
        storeFloat3(params.colHitV, e, zero);
        storeFloat3(params.colShift, e, zero);
    }
    if ((params.colDead != kNone) && (data[params.colDead * params.stride + e] != 0u))
        return;

    Particle q;
    q.p = loadFloat3(params.colP, e);
    q.v = loadFloat3(params.colV, e);
    const float3 f = loadFloat3(params.colForce, e);
    const float m = (params.colMass != kNone) ? loadFloat(params.colMass, e) : 1.0;
    // A massless particle coasts, as the integrator moves it.
    q.a = (m > 0.0) ? f / m : zero;
    q.shift = loadFloat3(params.colShift, e);
    if (flag(kPlanar))
    {
        q.p.z = 0.0;
        q.v.z = 0.0;
        q.a.z = 0.0;
        q.shift.z = 0.0;
    }
    const bool stuck = data[params.colStuck * params.stride + e] != 0u;
    const int stuckId = asint(data[params.colStuckId * params.stride + e]);
    initAccessors();

    const Outcome o = collideOne(q, stuck, stuckId);
    if (o.hit)
    {
        storeWord(params.colHitNum, e, 1u);
        precise float hitTime = constFloat(kConstStartFrame) + o.s * constFloat(kConstFrames);
        storeWord(params.colHitTime, e, asuint(hitTime));
        storeFloat3(params.colHitPos, e, o.hitPos);
        storeFloat3(params.colHitN, e, o.hitN);
        storeFloat3(params.colHitV, e, o.hitV);
    }
    if (o.kill && (params.colDead != kNone))
        storeWord(params.colDead, e, 1u);
    if (o.stuck)
    {
        storeWord(params.colStuck, e, 1u);
        storeWord(params.colStuckId, e, consts[kConstColliderId]);
    }
    if (!o.moved)
        return;
    // P and v are set so that the integrator ends the step at (o.p, o.v) under the particle's own
    // force; the shift keeps where the step really starts for the next collision.
    const float dt = constFloat(kConstDt);
    precise float3 v = o.v - q.a * dt;
    precise float3 start;
    const uint integrator = consts[kConstIntegrator];
    if (integrator == kEuler)
        start = o.p - v * dt;
    else if (integrator == kConstantAcceleration)
        start = o.p - v * dt - q.a * (0.5 * dt * dt);
    else
        start = o.p - o.v * dt;
    storeFloat3(params.colP, e, start);
    storeFloat3(params.colV, e, v);
    precise float3 shift = q.p + q.shift - start;
    storeFloat3(params.colShift, e, shift);
}
