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

// The words of consts, as PopCollide.cpp's CollideConsts writes them.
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

// The samplers are called from many places: inlined at each, they would make the kernel many
// times larger.
[noinline]
float sampleDistance(uint grid, float3 x)
{
    return nanoVdbSampleFloat(grids, grid, x);
}

[noinline]
float3 sampleVelocity(uint grid, float3 x)
{
    return nanoVdbSampleVec3(grids, grid, x);
}

float firstDistance(float3 x)
{
    return sampleDistance(consts[kConstGridFirst], x) - constFloat(kConstShellFirst);
}

float secondDistance(float3 x)
{
    return sampleDistance(consts[kConstGridSecond], x) - constFloat(kConstShellSecond);
}

[noinline]
float fieldDistance(float3 x, float s)
{
    if (!flag(kHasFirst))
        return infinity();
    const float d = firstDistance(x);
    if (!flag(kHasSecond))
        return d;
    const float w = weight(s);
    precise float blended = (1.0 - w) * d + w * secondDistance(x);
    return blended;
}

float groundDistance(float3 x)
{
    if (!flag(kGround))
        return infinity();
    return dot3(x - constFloat3(kConstGroundOrigin), constFloat3(kConstGroundNormal));
}

float distance(float3 x, float s, out bool onGround)
{
    const float field = fieldDistance(x, s);
    const float ground = groundDistance(x);
    onGround = ground < field;
    return onGround ? ground : field;
}

float3 normal(float3 x, float s, bool onGround, float3 fallback)
{
    if (onGround || !flag(kHasFirst))
        return constFloat3(kConstGroundNormal);
    const float h = 0.5 * constFloat(kConstVoxel);
    float3 g;
    for (uint c = 0u; c < 3u; ++c)
    {
        float3 e = float3(0.0, 0.0, 0.0);
        e[c] = h;
        g[c] = fieldDistance(x + e, s) - fieldDistance(x - e, s);
    }
    float3 n;
    if (normalized(g, n))
        return n;
    if (normalized(fallback, n))
        return n;
    return float3(0.0, 1.0, 0.0);
}

float3 colliderVelocity(float3 x, float s, bool onGround)
{
    if (onGround)
        return float3(0.0, 0.0, 0.0);
    const float3 a = flag(kFirstVelocity) ? sampleVelocity(consts[kConstVelocityFirst], x) : float3(0.0, 0.0, 0.0);
    if (!flag(kHasSecond))
        return a;
    const float3 b = flag(kSecondVelocity) ? sampleVelocity(consts[kConstVelocitySecond], x) : float3(0.0, 0.0, 0.0);
    const float w = weight(s);
    precise float3 blended = a * (1.0 - w) + b * w;
    return blended;
}

float motion(float3 x)
{
    if (!flag(kHasFirst) || !flag(kHasSecond))
        return 0.0;
    return abs(secondDistance(x) - firstDistance(x)) * abs(constFloat(kConstWeightEnd) - constFloat(kConstWeightStart));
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

float fieldAlong(Particle q, float s)
{
    return fieldDistance(pathAt(q, s), s);
}

// The first s in [s0, s1] at which the path enters the distance field, or -1.
float fieldCrossing(Particle q, float s0, float s1, float reach, float moving)
{
    const float h = 0.5 * constFloat(kConstVoxel);
    const float steps = ceil((s1 - s0) * (reach + moving) / h);
    uint n = kMaxMarchSteps;
    if (isfinite(steps))
        n = (uint)clamp(min(steps, (float)kMaxMarchSteps), 1.0, (float)kMaxMarchSteps);
    float previous = s0;
    for (uint k = 1u; k <= n; ++k)
    {
        const float s = s0 + (s1 - s0) * ((float)k / (float)n);
        if (fieldAlong(q, s) < 0.0)
        {
            float lo = previous;
            float hi = s;
            for (int i = 0; i < kBisections; ++i)
            {
                const float mid = 0.5 * (lo + hi);
                if (fieldAlong(q, mid) < 0.0)
                    hi = mid;
                else
                    lo = mid;
            }
            return lo;
        }
        previous = s;
    }
    return -1.0;
}

float3 pushOut(float3 x, float s, float3 fallback)
{
    const float offset = constFloat(kConstOffset);
    for (int i = 0; i < kPushOutIterations; ++i)
    {
        bool onGround = false;
        const float d = distance(x, s, onGround);
        if (!(d < offset))
            break;
        x += normal(x, s, onGround, fallback) * (offset - d);
    }
    return x;
}

float3 followSurface(float3 x, float3 fallback)
{
    bool onGround = false;
    const float d = distance(x, 1.0, onGround);
    const float reach = onGround ? kGroundStickReach : kFieldStickReachVoxels * constFloat(kConstVoxel);
    if (!isfinite(d) || (abs(d) > reach))
        return x;
    return x - normal(x, 1.0, onGround, fallback) * (d - constFloat(kConstOffset));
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

    if (!finite3(q.p) || !finite3(q.v) || !finite3(q.a) || !finite3(q.shift))
        return out;
    const float3 start = q.p + q.shift;
    if (stuck)
    {
        const int colliderId = asint(consts[kConstColliderId]);
        if ((stuckId != 0) && (stuckId != colliderId))
            return out;
        bool startOnGround = false;
        distance(start, 0.0, startOnGround);
        const float3 vc = colliderVelocity(start, 0.0, startOnGround);
        out.moved = true;
        out.stuck = true;
        out.v = vc;
        out.p = followSurface(start + vc * dt, -q.v);
        return out;
    }

    const float3 end = pathAt(q, 1.0);
    const float bend = pathBend(q);
    const float reach = length3(end - start) + bend;
    bool onGround = false;
    const float startDistance = distance(start, 0.0, onGround);
    const bool inside = startDistance < 0.0;
    float hitS = 0.0;

    if (!inside)
    {
        bool endOnGround = false;
        const float endDistance = distance(end, 1.0, endOnGround);
        const float moving = max(motion(start), motion(end));
        const float h = flag(kHasFirst) ? 0.5 * constFloat(kConstVoxel) : 0.0;
        if ((endDistance >= 0.0) && (min(startDistance, endDistance) > reach + moving + h + offset))
            return out;
        const float ground = groundCrossing(q);
        const float limit = (ground >= 0.0) ? ground : 1.0;
        float s0 = 0.0;
        float s1 = 1.0;
        float field = -1.0;
        if (fieldSpan(start, end, bend, s0, s1) && (s0 < limit))
            field = fieldCrossing(q, s0, min(s1, limit), reach, moving);
        if (field >= 0.0)
            hitS = field;
        else if (ground >= 0.0)
            hitS = ground;
        else
            return out;
    }

    const float3 vh = q.v + q.a * (hitS * dt);
    float3 xh = pathAt(q, hitS);
    if (inside)
        xh = pushOut(xh, 0.0, -vh);
    distance(xh, hitS, onGround);
    const float3 n = normal(xh, hitS, onGround, -vh);
    const float3 vc = colliderVelocity(xh, hitS, onGround);

    out.hit = true;
    out.s = hitS;
    out.hitPos = xh;
    out.hitN = n;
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
        out.moved = true;
        out.stuck = true;
        out.v = vc;
        out.p = followSurface(xh + vc * rest, -vh);
        return out;
    }

    const float friction = max(0.0, constFloat(kConstFriction));
    const float3 relative = vh - vc;
    float normalSpeed = dot3(relative, n);
    float3 tangential = relative - n * normalSpeed;
    if (normalSpeed < 0.0)
    {
        const float restitution = (response == kBounce) ? max(0.0, constFloat(kConstRestitution)) : 0.0;
        const float bounced = -restitution * normalSpeed;
        tangential = slowed(tangential, friction * (bounced - normalSpeed));
        normalSpeed = bounced;
    }
    const float3 vd = vc + tangential + n * normalSpeed;

    precise float3 p = xh + n * offset + vd * rest + q.a * (0.5 * rest * rest);
    precise float3 v = vd + q.a * rest;
    bool endOnGround = false;
    const float endDistance = distance(p, 1.0, endOnGround);
    if (endDistance < offset)
    {
        const float3 endNormal = normal(p, 1.0, endOnGround, n);
        p += endNormal * (offset - endDistance);
        const float3 endVelocity = colliderVelocity(p, 1.0, endOnGround);
        const float3 endRelative = v - endVelocity;
        const float inward = dot3(endRelative, endNormal);
        if (inward < 0.0)
            v = endVelocity + slowed(endRelative - endNormal * inward, friction * -inward);
    }
    out.moved = true;
    out.p = p;
    out.v = v;
    return out;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void popcollide_main(uint3 tid : SV_DispatchThreadID)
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
    const bool stuck = data[params.colStuck * params.stride + e] != 0u;
    const int stuckId = asint(data[params.colStuckId * params.stride + e]);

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
