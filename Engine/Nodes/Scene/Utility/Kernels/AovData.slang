module AovData;

// The UtilityAov indices in UtilityAovs.h of the AOVs ShadeSurface writes into its aovOut binding.
// KernelShadeParams::aovs holds them as a mask of these bits, which wavefrontDataAovs() checks match.
public static const uint kAovZlinear = 2;
public static const uint kAovZdistance = 3;
public static const uint kAovP = 4;
public static const uint kAovPeye = 5;
public static const uint kAovN = 6;
public static const uint kAovNg = 7;
public static const uint kAovNeye = 8;
public static const uint kAovUv = 9;
public static const uint kAovSt = 10;
public static const uint kAovMotionFwd = 11;
public static const uint kAovMotionBwd = 12;
public static const uint kAovAlbedo = 15;
public static const uint kAovCoverage = 16;
public static const uint kAovPrimvar = 17;

public bool aovWanted(uint mask, uint aov)
{
    return ((mask >> aov) & 1u) != 0;
}

// The floats of one pixel of an AOV, as utilityAovComponents() counts them.
public uint aovComponents(uint aov)
{
    if (aov == kAovZlinear || aov == kAovZdistance || aov == kAovCoverage)
        return 1;
    if (aov == kAovUv || aov == kAovSt || aov == kAovMotionFwd || aov == kAovMotionBwd)
        return 2;
    return 3;
}

// aovOut holds each wanted AOV whole in turn, in the order of their bits, its pixels' components
// together as a film tile's plane holds them; this is the first float of aov's, for count rays.
public uint aovStart(uint mask, uint aov, uint count)
{
    uint floats = 0;
    for (uint below = 0; below < aov; ++below) {
        if (aovWanted(mask, below))
            floats += aovComponents(below);
    }
    return floats * count;
}

// The value every pixel nothing covers keeps: the farthest depth, zero for the rest.
public float aovCleared(uint aov)
{
    return (aov == kAovZlinear || aov == kAovZdistance) ? asfloat(0x7F800000u) : 0.0;
}
