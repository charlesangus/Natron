// The per-particle maths of the particle force nodes (Engine/Nodes/Particles) and PopKill on
// particles held in device word columns, as Engine/Gpu/Kernels/particles.slang lays them out:
// column c of element e is data[c * stride + e], floats as their bits. PopGpuParams in
// Engine/Nodes/Particles/PopGpuForm.cpp mirrors PopParams and the selection program.
//
// Every entry point binds all four buffers, so one binding list serves them all.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// Word 0 is the live element count.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// The selection: tokens of kTokenWords words, then the bit planes of the static tokens, one bit per
// point of the uploaded detail, indexed by the origin column.
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> program;
// The scale per point of the uploaded detail, indexed by the origin column, when the scale
// attribute is not resident.
[[vk::binding(3, 0)]] RWStructuredBuffer<float> staticScales;

struct PopParams
{
    uint first;
    uint bound;
    uint stride;
    uint options;
    uint colP;
    uint colV;
    uint colForce;
    uint colMass;
    uint colScale;
    uint colOrigin;
    uint colDead;
    uint tokens;
    float4 a;
    float4 b;
    float4 c;
    uint4 u;
};
[[vk::push_constant]] ConstantBuffer<PopParams> params;

static const uint kMetaCount = 0;

static const uint kHasMass = 1u;
static const uint kScaleColumn = 2u;
static const uint kScaleInt = 4u;
static const uint kScaleStatic = 8u;

static const uint kTokenWords = 8u;
static const uint kTokenStatic = 0u;
static const uint kTokenFloat = 1u;
static const uint kTokenInt = 2u;
static const uint kTokenNegate = 1u;
static const uint kTokenRemove = 2u;
static const uint kTokenOutside = 4u;

static const uint kKillSelected = 0u;
static const uint kKillBox = 1u;
static const uint kKillSphere = 2u;

float loadFloat(uint column, uint e)
{
    return asfloat(data[column * params.stride + e]);
}

void storeFloat(uint column, uint e, float value)
{
    data[column * params.stride + e] = asuint(value);
}

float3 loadFloat3(uint column, uint e)
{
    return float3(loadFloat(column, e), loadFloat(column + 1, e), loadFloat(column + 2, e));
}

void storeFloat3(uint column, uint e, float3 value)
{
    storeFloat(column, e, value.x);
    storeFloat(column + 1, e, value.y);
    storeFloat(column + 2, e, value.z);
}

static const uint kNone = 0xFFFFFFFFu;

// The element of this thread, or kNone past the live ones.
uint element(uint3 tid)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || e >= meta[kMetaCount])
        return kNone;
    return e;
}

// The group pattern's tokens applied left to right as geoSelectElements() applies them. A dynamic
// token compares a resident column with an inclusive range, which the host derives from the
// comparison so that it decides as the double comparison does.
bool selected(uint e)
{
    if (params.tokens == 0u)
        return true;
    const uint origin = data[params.colOrigin * params.stride + e];
    bool chosen = false;
    for (uint t = 0; t < params.tokens; ++t)
    {
        const uint base = t * kTokenWords;
        const uint kind = program[base];
        const uint flags = program[base + 1];
        bool hit;
        if (kind == kTokenStatic)
        {
            const uint plane = program[base + 3];
            hit = ((program[plane + (origin >> 5)] >> (origin & 31u)) & 1u) != 0u;
        }
        else
        {
            const uint word = data[program[base + 2] * params.stride + e];
            bool inside;
            if (kind == kTokenFloat)
            {
                const float x = asfloat(word);
                inside = x >= asfloat(program[base + 4]) && x <= asfloat(program[base + 5]);
            }
            else
            {
                const int x = asint(word);
                inside = x >= asint(program[base + 4]) && x <= asint(program[base + 5]);
            }
            hit = inside != ((flags & kTokenOutside) != 0u);
            if ((flags & kTokenNegate) != 0u)
                hit = !hit;
        }
        if (hit)
            chosen = (flags & kTokenRemove) == 0u;
    }
    return chosen;
}

float scaleOf(uint e)
{
    if ((params.options & kScaleColumn) != 0u)
    {
        const uint word = data[params.colScale * params.stride + e];
        return (params.options & kScaleInt) != 0u ? float(asint(word)) : asfloat(word);
    }
    if ((params.options & kScaleStatic) != 0u)
        return staticScales[data[params.colOrigin * params.stride + e]];
    return 1.0;
}

// A force writer skips a selected point whose mass is not above 0, NaN included.
bool takesForce(uint e, out float mass)
{
    mass = (params.options & kHasMass) != 0u ? loadFloat(params.colMass, e) : 1.0;
    return mass > 0.0;
}

// PopForce: force += scale * (mass * gravity + force), gravity in a, force in b.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_force(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !selected(e))
        return;
    float mass;
    if (!takesForce(e, mass))
        return;
    const float scale = scaleOf(e);
    const float3 f = loadFloat3(params.colForce, e);
    storeFloat3(params.colForce, e, f + scale * (mass * params.a.xyz + params.b.xyz));
}

// PopWind: force += scale * airResistance * (wind - v), wind in a.xyz, airResistance in a.w.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_wind(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !selected(e))
        return;
    float mass;
    if (!takesForce(e, mass))
        return;
    const float k = scaleOf(e) * params.a.w;
    const float3 v = loadFloat3(params.colV, e);
    const float3 f = loadFloat3(params.colForce, e);
    storeFloat3(params.colForce, e, f + k * (params.a.xyz - v));
}

// PopDrag: force -= scale * drag * v, drag in a.x.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_drag(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !selected(e))
        return;
    float mass;
    if (!takesForce(e, mass))
        return;
    const float k = scaleOf(e) * params.a.x;
    const float3 v = loadFloat3(params.colV, e);
    const float3 f = loadFloat3(params.colForce, e);
    storeFloat3(params.colForce, e, f - k * v);
}

// 1 up to radius, easing to 0 over falloff beyond it.
float fade(float r, float radius, float falloff)
{
    if (r <= radius)
        return 1.0;
    if (!(falloff > 0.0))
        return 0.0;
    const float t = (r - radius) / falloff;
    if (t >= 1.0)
        return 0.0;
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

// PopAxisForce: center in a.xyz, the unit axis in b.xyz, radius in a.w, falloff in b.w, orbit,
// suction and lift speeds in c.xyz, airResistance in c.w.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_axis(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !selected(e))
        return;
    float mass;
    if (!takesForce(e, mass))
        return;
    const float3 axis = params.b.xyz;
    const float3 d = loadFloat3(params.colP, e) - params.a.xyz;
    const float along = dot(d, axis);
    const float3 radial = d - along * axis;
    const float r = length(radial);
    const float w = fade(r, params.a.w, params.b.w);
    if (!(w > 0.0))
        return;
    float3 wind = params.c.z * axis;
    if (r > 0.0)
    {
        const float3 outward = radial / r;
        wind += params.c.x * cross(axis, outward) - params.c.y * outward;
    }
    const float k = scaleOf(e) * params.c.w * w;
    const float3 v = loadFloat3(params.colV, e);
    const float3 f = loadFloat3(params.colForce, e);
    storeFloat3(params.colForce, e, f + k * (wind - v));
}

// PopSpeedLimit: v's length clamped between a.x and a.y, keeping its direction, blended in by
// clamp(scale, 0, 1). Massless points are limited too: it writes v, not force.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_speed_limit(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !selected(e))
        return;
    const float3 v = loadFloat3(params.colV, e);
    const float speed = length(v);
    if (!(speed > 0.0) || isinf(speed))
        return;
    const float blend = min(max(scaleOf(e), 0.0), 1.0);
    if (!(blend > 0.0))
        return;
    float target = speed;
    if (target < params.a.x)
        target = params.a.x;
    // The maximum wins when the limits cross.
    if (target > params.a.y)
        target = max(params.a.y, 0.0);
    if (target == speed)
        return;
    const float k = 1.0 + blend * (target / speed - 1.0);
    storeFloat3(params.colV, e, v * k);
}

// PopKill: u.x the test (kKillSelected, kKillBox, kKillSphere), u.y invert; the region's center in
// a.xyz, the sphere's squared radius in a.w and the box's half size in b.xyz.
[shader("compute")]
[numthreads(64, 1, 1)]
void popforces_kill(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone)
        return;
    bool hit;
    if (params.u.x == kKillSelected)
    {
        hit = selected(e);
    }
    else
    {
        const float3 delta = loadFloat3(params.colP, e) - params.a.xyz;
        if (params.u.x == kKillSphere)
            hit = dot(delta, delta) <= params.a.w;
        else
            hit = !any(abs(delta) > params.b.xyz);
    }
    if (hit != (params.u.y != 0u))
        data[params.colDead * params.stride + e] = 1u;
}
