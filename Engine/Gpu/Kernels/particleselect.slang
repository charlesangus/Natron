// The point selection and scale of the particle body nodes on particles held in device word
// columns (column c of element e is data[c * stride + e]), as ParticleGpu::recordSelection() in
// Engine/Nodes/Particles/ParticleGpuForm.cpp uploads them: the program holds tokens of kParticleTokenWords
// words, then the bit planes of the static tokens, one bit per point of the uploaded detail,
// indexed by the origin column; staticScales holds the scale per point of the uploaded detail when
// the scale attribute is not resident.

import softdouble;

// The scale bits of a kernel's options word; the kernel's own bits use others.
static const uint kParticleScaleColumn = 2u;
static const uint kParticleScaleInt = 4u;
static const uint kParticleScaleStatic = 8u;

static const uint kParticleTokenWords = 8u;
static const uint kParticleTokenStatic = 0u;
static const uint kParticleTokenFloat = 1u;
static const uint kParticleTokenInt = 2u;
static const uint kParticleTokenNegate = 1u;
static const uint kParticleTokenRemove = 2u;
static const uint kParticleTokenOutside = 4u;

// The group pattern's tokens applied left to right as geoSelectElements() applies them. A dynamic
// token compares a resident column with an inclusive range, which the host derives from the
// comparison so that it decides as the double comparison does.
bool particleSelected(RWStructuredBuffer<uint> data, RWStructuredBuffer<uint> program, uint stride, uint colOrigin, uint tokens, uint e)
{
    if (tokens == 0u)
        return true;
    const uint origin = data[colOrigin * stride + e];
    bool chosen = false;
    for (uint t = 0; t < tokens; ++t)
    {
        const uint base = t * kParticleTokenWords;
        const uint kind = program[base];
        const uint flags = program[base + 1];
        bool hit;
        if (kind == kParticleTokenStatic)
        {
            const uint plane = program[base + 3];
            hit = ((program[plane + (origin >> 5)] >> (origin & 31u)) & 1u) != 0u;
        }
        else
        {
            const uint word = data[program[base + 2] * stride + e];
            bool inside;
            if (kind == kParticleTokenFloat)
            {
                const float x = asfloat(word);
                inside = x >= asfloat(program[base + 4]) && x <= asfloat(program[base + 5]);
            }
            else
            {
                const int x = asint(word);
                inside = x >= asint(program[base + 4]) && x <= asint(program[base + 5]);
            }
            hit = inside != ((flags & kParticleTokenOutside) != 0u);
            if ((flags & kParticleTokenNegate) != 0u)
                hit = !hit;
        }
        if (hit)
            chosen = (flags & kParticleTokenRemove) == 0u;
    }
    return chosen;
}

float particleScale(RWStructuredBuffer<uint> data, RWStructuredBuffer<float> staticScales, uint stride, uint colOrigin, uint options, uint colScale, uint e)
{
    if ((options & kParticleScaleColumn) != 0u)
    {
        const uint word = data[colScale * stride + e];
        return (options & kParticleScaleInt) != 0u ? float(asint(word)) : asfloat(word);
    }
    if ((options & kParticleScaleStatic) != 0u)
        return staticScales[data[colOrigin * stride + e]];
    return 1.0;
}

// The scale as the double the CPU reads, exactly: staticDoubles holds a static scale as a double
// per point of the uploaded detail, low word first, where staticScales holds it as a float.
Dbl particleScaleDouble(RWStructuredBuffer<uint> data, RWStructuredBuffer<uint> staticDoubles, uint stride, uint colOrigin, uint options, uint colScale, uint e)
{
    if ((options & kParticleScaleColumn) != 0u)
    {
        const uint word = data[colScale * stride + e];
        return (options & kParticleScaleInt) != 0u ? dblFromInt(asint(word)) : dblFromFloat(asfloat(word));
    }
    if ((options & kParticleScaleStatic) != 0u)
    {
        const uint at = 2u * data[colOrigin * stride + e];
        return dblMake(staticDoubles[at], staticDoubles[at + 1u]);
    }
    return dblOne();
}
