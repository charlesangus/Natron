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
// The ids, which only a deep frame's fragments carry, as the bits of an int.
public static const uint kAovPrimId = 13;
public static const uint kAovInstanceId = 14;
public static const uint kAovAlbedo = 15;
public static const uint kAovCoverage = 16;
public static const uint kAovPrimvar = 17;
// The lighting lobes, which ShadeSurface and ShadeLights add to at every bounce.
public static const uint kAovDiffuse = 18;
public static const uint kAovSpecular = 19;
public static const uint kAovReflection = 20;
public static const uint kAovRefraction = 21;
public static const uint kAovEmission = 22;
public static const uint kAovShadow = 23;
public static const uint kAovCryptoObject = 25;
public static const uint kAovCryptoMaterial = 26;
public static const uint kAovCryptoAsset = 27;
public static const uint kCryptoAovs = (1u << kAovCryptoObject) | (1u << kAovCryptoMaterial) | (1u << kAovCryptoAsset);
public static const uint kLightingAovs = (1u << kAovDiffuse) | (1u << kAovSpecular) | (1u << kAovReflection) | (1u << kAovRefraction)
    | (1u << kAovEmission) | (1u << kAovShadow);

// The lobe a path's light goes to: direct until its first bend, then that bend's kind for good.
public static const uint kPathDirect = 0;
public static const uint kPathReflected = 1;
public static const uint kPathRefracted = 2;

// Where nothing groups a light, as the light group table and AovLayout::z hold it.
public static const uint kNoLightGroup = 0xffffffffu;

public bool aovWanted(uint mask, uint aov)
{
    return ((mask >> aov) & 1u) != 0;
}

// The floats of one pixel of an AOV, as utilityAovComponents() counts them.
public uint aovComponents(uint aov)
{
    if (aov == kAovZlinear || aov == kAovZdistance || aov == kAovCoverage || aov == kAovPrimId || aov == kAovInstanceId || aovWanted(kCryptoAovs, aov))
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

// The first float of light group plane group, which follows every AOV of mask, in an aovOut of rays camera rays.
public uint lightGroupStart(uint mask, uint group, uint rays)
{
    return aovStart(mask, 32, rays) + 3 * group * rays;
}

// The lobe a path's emitted light, background included, goes to.
public uint emittedAov(uint path)
{
    if (path == kPathReflected)
        return kAovReflection;
    if (path == kPathRefracted)
        return kAovRefraction;
    return kAovEmission;
}

// The value every pixel nothing covers keeps: the farthest depth, zero for the rest.
public float aovCleared(uint aov)
{
    return (aov == kAovZlinear || aov == kAovZdistance) ? asfloat(0x7F800000u) : 0.0;
}
