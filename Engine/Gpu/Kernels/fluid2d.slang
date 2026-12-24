// The 2D fluid solver's advection and force kernels: Fluid2DAdvect.cpp and Fluid2DForces.cpp on
// device buffers laid out as Fluid2DGrid's arrays, density and temperature width x height, u
// (width + 1) x height, v width x (height + 1), each row-major from y = 0 with its own width as
// stride. Fluid2DGpu.cpp records them and mirrors Fluid2DPush.
//
// Every float expression keeps the CPU's operation order, and min and max are written as the
// std:: ones compare, so NaN goes the same way. The turbulence runs particleNoiseField()'s double
// arithmetic through softdouble.slang and the noise through noisecore.slang, as particlenoise.slang
// does, because its central difference over a 0.01 step magnifies any rounding of the coordinates.
//
// lavapipe compiles inside the first submit's wait and miscompiles loops bounded by push constants
// and local arrays written at a variable index, so the noise parameters live in a storage buffer,
// the noise has one call site in a loop of fixed length whose samples land in named variables, no
// helper returns early, and each advection pass samples at most four fields.

import noisecore;
import softdouble;

[[vk::binding(0, 0)]] RWStructuredBuffer<float> density;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> temperature;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> u;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> v;
// Advection: the field carried, the previous pass's result and this pass's output. Vorticity
// confinement: the curl writes dst and the force pass reads it as aux. Injection: the source
// field and the field it feeds. Combustion and collision: the fuel and the flame, and the
// divergence the burn writes. Source velocity: the weight in aux.
[[vk::binding(4, 0)]] RWStructuredBuffer<float> field;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> aux;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> dst;
// Cell-centred pairs: the velocity input's x and y, the confinement force's x and y, the source
// velocity or the collider velocity.
[[vk::binding(7, 0)]] RWStructuredBuffer<float> cellsX;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> cellsY;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> collision;
// The turbulence's NoiseParams then its doubles as pairs of words, low word first, at the kWord*
// indices.
[[vk::binding(10, 0)]] RWStructuredBuffer<uint> turbulenceWords;

struct Fluid2DPush
{
    // The grid, in cells.
    int width;
    int height;
    // The advected field's samples, and the grid position of sample (0, 0).
    int nx;
    int ny;
    float ox;
    float oy;
    // The trace's step for advection; the forces' time step.
    float dt;
    uint flags;
    // velocityScale, times dt when adding.
    float velocityGain;
    float buoyancy;
    float densityWeight;
    float densityKeep;
    float temperatureKeep;
    // The confinement or turbulence strength times dt.
    float strength;
    float noiseTime;
    // A collision cell is solid at or above this.
    float solidThreshold;
    // Combustion, as in Fluid2DForceParams, with the factors and 1 / dt from the host.
    float ignition;
    float burnKeep;
    float flameKeep;
    float heatOutput;
    float smokeOutput;
    float expansion;
    float invDt;
    // The wind velocity and exp(-windStrength * dt).
    float windX;
    float windY;
    float windKeep;
    // A source's scale, times dt when adding.
    float sourceGain;
};
[[vk::push_constant]] ConstantBuffer<Fluid2DPush> pushed;

static const uint kPadded = 1u;
static const uint kClosed = 2u;
static const uint kHasDensity = 4u;
static const uint kHasTemperature = 8u;
static const uint kHasCollision = 16u;
static const uint kSet = 32u;
// The advected field is u or v, whose domain-wall faces a Closed boundary zeroes.
static const uint kWallU = 64u;
static const uint kWallV = 128u;
// The back pass corrects the source rather than the forward result (BFECC).
static const uint kBackFromSource = 256u;
// The clamp pass resamples aux at the forward trace (BFECC) rather than reading it in place.
static const uint kResample = 512u;
// The injection mode; Max when neither is set.
static const uint kSourceAdd = 1024u;
static const uint kSourceReplace = 2048u;
// Combustion: the burn rate is above zero, and the divergence is written.
static const uint kBurns = 4096u;
static const uint kHasDivergence = 8192u;
// Collision: faces touching a solid take the collider velocity in cellsX and cellsY.
static const uint kMovingWalls = 16384u;

static const uint kWordNoise = 0u;
static const uint kWordFrequency = 14u;
static const uint kWordStep = 16u;
static const uint kWordTwoSteps = 18u;
static const uint kWordNormaliser = 20u;

float stdMin(float a, float b)
{
    return (b < a) ? b : a;
}

float stdMax(float a, float b)
{
    return (a < b) ? b : a;
}

bool hasFlag(uint flag)
{
    return (pushed.flags & flag) != 0u;
}

uint at(int i, int j, int stride)
{
    return uint(j) * uint(stride) + uint(i);
}

bool uWall(int i)
{
    return hasFlag(kClosed) && (i == 0 || i == pushed.width);
}

bool vWall(int j)
{
    return hasFlag(kClosed) && (j == 0 || j == pushed.height);
}

struct Sample
{
    float value;
    float lo;
    float hi;
};

// Beyond the edge Padded reads empty space; the others repeat the edge sample.
float fetch(RWStructuredBuffer<float> buf, int nx, int ny, int ix, int iy)
{
    const bool inside = ix >= 0 && ix < nx && iy >= 0 && iy < ny;
    const float value = buf[at(clamp(ix, 0, nx - 1), clamp(iy, 0, ny - 1), nx)];
    return (hasFlag(kPadded) && !inside) ? 0.0f : value;
}

Sample bilinear(RWStructuredBuffer<float> buf, int nx, int ny, float ox, float oy, float px, float py)
{
    const float x = px - ox;
    const float y = py - oy;
    const float fx0 = floor(x);
    const float fy0 = floor(y);
    const float tx = x - fx0;
    const float ty = y - fy0;
    const int ix = int(fx0);
    const int iy = int(fy0);
    const float a = fetch(buf, nx, ny, ix, iy);
    const float b = fetch(buf, nx, ny, ix + 1, iy);
    const float c = fetch(buf, nx, ny, ix, iy + 1);
    const float d = fetch(buf, nx, ny, ix + 1, iy + 1);
    Sample s;
    s.lo = stdMin(stdMin(a, b), stdMin(c, d));
    s.hi = stdMax(stdMax(a, b), stdMax(c, d));
    s.value = (a * (1.0f - tx) + b * tx) * (1.0f - ty) + (c * (1.0f - tx) + d * tx) * ty;
    return s;
}

float2 traceTo(float px, float py, float step)
{
    const float su = bilinear(u, pushed.width + 1, pushed.height, 0.0f, 0.5f, px, py).value;
    const float sv = bilinear(v, pushed.width, pushed.height + 1, 0.5f, 0.0f, px, py).value;
    return float2(px - step * su, py - step * sv);
}

Sample sampleField(RWStructuredBuffer<float> buf, float2 q)
{
    return bilinear(buf, pushed.nx, pushed.ny, pushed.ox, pushed.oy, q.x, q.y);
}

float withWalls(int i, int j, float value)
{
    const bool wall = hasFlag(kClosed) &&
                      ((hasFlag(kWallU) && (i == 0 || i == pushed.nx - 1)) ||
                       (hasFlag(kWallV) && (j == 0 || j == pushed.ny - 1)));
    return wall ? 0.0f : value;
}

// dst = field at the trace of the sample's position over dt, which is negative for a backward
// trace: the semi-Lagrangian step, and the forward pass of MacCormack and BFECC.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_advect_trace(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.nx && j < pushed.ny)
    {
        const float2 q = traceTo(float(i) + pushed.ox, float(j) + pushed.oy, pushed.dt);
        dst[at(i, j, pushed.nx)] = withWalls(i, j, sampleField(field, q).value);
    }
}

// dst = base + 0.5 * (field - aux at the backward trace), base being aux in place (MacCormack) or
// field (BFECC); aux holds the forward pass.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_advect_back(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.nx && j < pushed.ny)
    {
        const uint k = at(i, j, pushed.nx);
        const float2 b = traceTo(float(i) + pushed.ox, float(j) + pushed.oy, -pushed.dt);
        const float back = sampleField(aux, b).value;
        const float s = field[k];
        const float base = hasFlag(kBackFromSource) ? s : aux[k];
        dst[k] = base + 0.5f * (s - back);
    }
}

// dst = the corrected value clamped to the range of the four field samples at the forward trace:
// aux in place (MacCormack) or aux resampled there (BFECC).
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_advect_clamp(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.nx && j < pushed.ny)
    {
        const uint k = at(i, j, pushed.nx);
        const float2 q = traceTo(float(i) + pushed.ox, float(j) + pushed.oy, pushed.dt);
        const Sample range = sampleField(field, q);
        const float resampled = sampleField(aux, q).value;
        const float value = hasFlag(kResample) ? resampled : aux[k];
        dst[k] = withWalls(i, j, stdMin(stdMax(value, range.lo), range.hi));
    }
}

bool solidAt(int i, int j)
{
    const bool inside = i >= 0 && i < pushed.width && j >= 0 && j < pushed.height;
    const float c = collision[at(clamp(i, 0, pushed.width - 1), clamp(j, 0, pushed.height - 1), pushed.width)];
    return hasFlag(kHasCollision) && inside && c >= pushed.solidThreshold;
}

// The mean of the two cells either side of u face (i, j); a face on the domain edge has one.
float cellsToU(RWStructuredBuffer<float> cells, int i, int j)
{
    const int w = pushed.width;
    const float left = cells[at(max(i - 1, 0), j, w)];
    const float right = cells[at(min(i, w - 1), j, w)];
    const float mean = 0.5f * (left + right);
    return (i <= 0) ? right : ((i >= w) ? left : mean);
}

float cellsToV(RWStructuredBuffer<float> cells, int i, int j)
{
    const int w = pushed.width;
    const float below = cells[at(i, max(j - 1, 0), w)];
    const float above = cells[at(i, min(j, pushed.height - 1), w)];
    const float mean = 0.5f * (below + above);
    return (j <= 0) ? above : ((j >= pushed.height) ? below : mean);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_inject(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float src = field[k];
        const float cur = dst[k];
        const float added = cur + pushed.sourceGain * src;
        const float replaced = (src > 0.0f) ? pushed.sourceGain * src : cur;
        const float held = stdMax(cur, pushed.sourceGain * src);
        const float result = hasFlag(kSourceAdd) ? added : (hasFlag(kSourceReplace) ? replaced : held);
        if (!solidAt(i, j))
        {
            dst[k] = result;
        }
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_combustion(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float fuel = field[k];
        const float heat = temperature[k];
        const bool burning = hasFlag(kBurns) && (heat >= pushed.ignition) && (fuel > 0.0f);
        const float left = fuel * pushed.burnKeep;
        const float burned = burning ? fuel - left : 0.0f;
        field[k] = burning ? left : fuel;
        temperature[k] = heat + pushed.heatOutput * burned;
        density[k] = density[k] + pushed.smokeOutput * burned;
        const float rate = burned * pushed.invDt;
        aux[k] = stdMax(aux[k] * pushed.flameKeep, rate);
        if (hasFlag(kHasDivergence))
        {
            dst[k] = pushed.expansion * rate;
        }
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_source_velocity(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (j < pushed.height && i <= pushed.width && !uWall(i))
    {
        const uint k = at(i, j, pushed.width + 1);
        const float cur = u[k];
        const float a = stdMin(stdMax(cellsToU(aux, i, j), 0.0f), 1.0f);
        u[k] = cur + a * (cellsToU(cellsX, i, j) - cur);
    }
    if (i < pushed.width && j <= pushed.height && !vWall(j))
    {
        const uint k = at(i, j, pushed.width);
        const float cur = v[k];
        const float a = stdMin(stdMax(cellsToV(aux, i, j), 0.0f), 1.0f);
        v[k] = cur + a * (cellsToV(cellsY, i, j) - cur);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_wind(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (j < pushed.height && i <= pushed.width && !uWall(i))
    {
        const uint k = at(i, j, pushed.width + 1);
        u[k] = pushed.windX + (u[k] - pushed.windX) * pushed.windKeep;
    }
    if (i < pushed.width && j <= pushed.height && !vWall(j))
    {
        const uint k = at(i, j, pushed.width);
        v[k] = pushed.windY + (v[k] - pushed.windY) * pushed.windKeep;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_velocity_input(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    const bool set = hasFlag(kSet);
    if (j < pushed.height && i <= pushed.width && !uWall(i))
    {
        const uint k = at(i, j, pushed.width + 1);
        const float input = pushed.velocityGain * cellsToU(cellsX, i, j);
        u[k] = set ? input : u[k] + input;
    }
    if (i < pushed.width && j <= pushed.height && !vWall(j))
    {
        const uint k = at(i, j, pushed.width);
        const float input = pushed.velocityGain * cellsToV(cellsY, i, j);
        v[k] = set ? input : v[k] + input;
    }
}

// Over (width + 1) x (height + 1), as fluid2d_velocity_input.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_collision(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    const int w = pushed.width;
    const int h = pushed.height;
    const bool moving = hasFlag(kMovingWalls);
    if (i < w && j < h && solidAt(i, j))
    {
        const uint k = at(i, j, w);
        density[k] = 0.0f;
        temperature[k] = 0.0f;
        field[k] = 0.0f;
        aux[k] = 0.0f;
    }
    const bool behind = solidAt(i - 1, j);
    const bool ahead = solidAt(i, j);
    if (j < h && i <= w && (behind || ahead))
    {
        const float a = cellsX[at(max(i - 1, 0), j, w)];
        const float b = cellsX[at(min(i, w - 1), j, w)];
        const float wall = (behind && ahead) ? 0.5f * (a + b) : (behind ? a : b);
        const bool edge = (i == 0) || (i == w);
        u[at(i, j, w + 1)] = (moving && !edge) ? wall : 0.0f;
    }
    const bool below = solidAt(i, j - 1);
    const bool above = solidAt(i, j);
    if (i < w && j <= h && (below || above))
    {
        const float a = cellsY[at(i, max(j - 1, 0), w)];
        const float b = cellsY[at(i, min(j, h - 1), w)];
        const float wall = (below && above) ? 0.5f * (a + b) : (below ? a : b);
        const bool edge = (j == 0) || (j == h);
        v[at(i, j, w)] = (moving && !edge) ? wall : 0.0f;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_buoyancy(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j <= pushed.height && !vWall(j))
    {
        const uint k = at(i, j, pushed.width);
        const float t = cellsToV(temperature, i, j);
        const float d = cellsToV(density, i, j);
        v[k] = v[k] + pushed.dt * (pushed.buoyancy * t - pushed.densityWeight * d);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_dissipation(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        density[k] = density[k] * pushed.densityKeep;
        temperature[k] = temperature[k] * pushed.temperatureKeep;
    }
}

// The cell-centred velocity, edge cells clamped for the central differences.
float centreU(int i, int j)
{
    const int ci = clamp(i, 0, pushed.width - 1);
    const int cj = clamp(j, 0, pushed.height - 1);
    const uint k = at(ci, cj, pushed.width + 1);
    return 0.5f * (u[k] + u[k + 1u]);
}

float centreV(int i, int j)
{
    const int ci = clamp(i, 0, pushed.width - 1);
    const int cj = clamp(j, 0, pushed.height - 1);
    return 0.5f * (v[at(ci, cj, pushed.width)] + v[at(ci, cj + 1, pushed.width)]);
}

// dst = the vorticity of each cell.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_curl(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        dst[at(i, j, pushed.width)] = 0.5f * (centreV(i + 1, j) - centreV(i - 1, j)) - 0.5f * (centreU(i, j + 1) - centreU(i, j - 1));
    }
}

float absVorticity(int i, int j)
{
    return abs(aux[at(clamp(i, 0, pushed.width - 1), clamp(j, 0, pushed.height - 1), pushed.width)]);
}

// cellsX, cellsY = the confinement acceleration of each cell before the strength and dt, from
// the vorticity in aux.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_confinement_force(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float gx = 0.5f * (absVorticity(i + 1, j) - absVorticity(i - 1, j));
        const float gy = 0.5f * (absVorticity(i, j + 1) - absVorticity(i, j - 1));
        const float len = sqrt(gx * gx + gy * gy);
        const float inv = (len > 1e-9f) ? 1.0f / len : 0.0f;
        const float o = aux[k];
        cellsX[k] = gy * inv * o;
        cellsY[k] = -gx * inv * o;
    }
}

// Over (width + 1) x (height + 1), as fluid2d_velocity_input: each face gains the strength times
// the mean force of the cells either side.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_confinement_apply(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (j < pushed.height && i <= pushed.width && !uWall(i))
    {
        const uint k = at(i, j, pushed.width + 1);
        u[k] = u[k] + pushed.strength * cellsToU(cellsX, i, j);
    }
    if (i < pushed.width && j <= pushed.height && !vWall(j))
    {
        const uint k = at(i, j, pushed.width);
        v[k] = v[k] + pushed.strength * cellsToV(cellsY, i, j);
    }
}

Dbl constantAt(uint index)
{
    return dblMake(turbulenceWords[index], turbulenceWords[index + 1u]);
}

Dbl pick(bool condition, Dbl a, Dbl b)
{
    return dblMake(condition ? a.lo : b.lo, condition ? a.hi : b.hi);
}

NoiseParams turbulenceNoise()
{
    NoiseParams n;
    n.type = asint(turbulenceWords[kWordNoise + 0u]);
    n.seed = turbulenceWords[kWordNoise + 1u];
    n.fractal = asint(turbulenceWords[kWordNoise + 2u]);
    n.octaves = asint(turbulenceWords[kWordNoise + 3u]);
    n.lacunarity = asfloat(turbulenceWords[kWordNoise + 4u]);
    n.gain = asfloat(turbulenceWords[kWordNoise + 5u]);
    n.weightedStrength = asfloat(turbulenceWords[kWordNoise + 6u]);
    n.cellularMetric = asint(turbulenceWords[kWordNoise + 7u]);
    n.cellularOutput = asint(turbulenceWords[kWordNoise + 8u]);
    n.jitter = asfloat(turbulenceWords[kWordNoise + 9u]);
    n.smoothness = asfloat(turbulenceWords[kWordNoise + 10u]);
    n.warpType = asint(turbulenceWords[kWordNoise + 11u]);
    n.warpAmount = asfloat(turbulenceWords[kWordNoise + 12u]);
    n.warpFrequency = asfloat(turbulenceWords[kWordNoise + 13u]);
    return n;
}

// (float)(d / m) for the derivative d = ((double)high - (double)low) / (2 h) * frequency.
float noiseDerivative(float high, float low)
{
    const Dbl d = dblMul(dblDiv(dblSub(dblFromFloat(high), dblFromFloat(low)), constantAt(kWordTwoSteps)), constantAt(kWordFrequency));
    return dblToFloat(dblDiv(d, constantAt(kWordNormaliser)));
}

// Over (width + 1) x (height + 1), as fluid2d_velocity_input. particleNoiseField()'s planar curl
// is (d/dy, -d/dx) of channel 0, so u face (i, j + 0.5) needs only the y derivative and v face
// (i + 0.5, j) only the x one: samples 0 and 1 are u's above and below, 2 and 3 v's right and left.
// A sample point too far out for a float gets no curl, as on the CPU.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_turbulence(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i <= pushed.width && j <= pushed.height)
    {
        const NoiseParams noise = turbulenceNoise();
        const Dbl frequency = constantAt(kWordFrequency);
        const Dbl step = constantAt(kWordStep);
        float uHigh = 0.0f;
        float uLow = 0.0f;
        float vHigh = 0.0f;
        float vLow = 0.0f;
        bool uFinite = true;
        bool vFinite = true;
        [loop]
        for (uint s = 0u; s < 4u; ++s)
        {
            const bool vFace = s >= 2u;
            const bool below = (s & 1u) != 0u;
            const Dbl qx = dblMul(dblFromFloat(vFace ? float(i) + 0.5f : float(i)), frequency);
            const Dbl qy = dblMul(dblFromFloat(vFace ? float(j) : float(j) + 0.5f), frequency);
            const float moved = dblToFloat(dblAdd(pick(vFace, qx, qy), pick(below, dblNeg(step), step)));
            const float x = vFace ? moved : dblToFloat(qx);
            const float y = vFace ? dblToFloat(qy) : moved;
            const float n = noise4(noise, coordFromFloats(x, y, 0.0f, pushed.noiseTime));
            const bool finite = !isinf(dblToFloat(qx)) && !isinf(dblToFloat(qy));
            uFinite = (s == 0u) ? finite : uFinite;
            vFinite = (s == 2u) ? finite : vFinite;
            uHigh = (s == 0u) ? n : uHigh;
            uLow = (s == 1u) ? n : uLow;
            vHigh = (s == 2u) ? n : vHigh;
            vLow = (s == 3u) ? n : vLow;
        }
        if (j < pushed.height && !uWall(i))
        {
            const uint k = at(i, j, pushed.width + 1);
            const float curl = uFinite ? noiseDerivative(uHigh, uLow) : 0.0f;
            u[k] = u[k] + pushed.strength * curl;
        }
        if (i < pushed.width && !vWall(j))
        {
            const uint k = at(i, j, pushed.width);
            const float curl = vFinite ? -noiseDerivative(vHigh, vLow) : 0.0f;
            v[k] = v[k] + pushed.strength * curl;
        }
    }
}
