import UtilityTypes;

// KernelCryptomatteParams in UtilityKernels.h mirrors this: count samples of a tile tileWidth pixels wide at
// (tileX, tileY) in a film filmWidth by filmHeight pixels, each pixel of which keeps slots ids.
struct CryptomatteParams
{
    uint count;
    uint tileX;
    uint tileY;
    uint tileWidth;
    uint filmWidth;
    uint filmHeight;
    uint slotCount;
    uint padding;
};

[[vk::binding(0, 0)]] StructuredBuffer<uint> hitGeometry;
[[vk::binding(1, 0)]] StructuredBuffer<float> weights;
[[vk::binding(2, 0)]] StructuredBuffer<uint> ids;
// The words of a slot: an id, the bits of the weight it is credited with, which counts the weight of the id it
// displaced, and the bits of that inherited weight; id 0 is an empty slot.
static const uint kSlotWords = 3;

// Per pixel, slots slots of kSlotWords words.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> slotTable;
// Per pixel, the weight of every sample of positive weight, misses included, which the ids' weights are coverages of.
[[vk::binding(4, 0)]] RWStructuredBuffer<float> totals;
[[vk::push_constant]] ConstantBuffer<CryptomatteParams> params;

/**
 * @brief Adds a sample's weight to the slot of its id. A new id takes an empty slot or, when there is none, that of
 * the id credited with the least weight, inheriting that credit as well as the sample's: an id is then never credited
 * with less than all it gathered, so one whose weight exceeds a slots-th of the pixel's total cannot be pushed out,
 * however late its samples come. What it gathered itself, its credit less what it inherited, is its coverage.
 **/
void gather(uint first, uint id, float weight)
{
    uint empty = params.slotCount;
    uint lightest = params.slotCount;
    float lightestCredit = 0.0;
    float lightestInherited = 0.0;
    uint lightestId = 0;

    for (uint slot = 0; slot < params.slotCount; ++slot) {
        const uint at = first + kSlotWords * slot;
        const uint held = slotTable[at];

        if (held == id) {
            slotTable[at + 1] = asuint(asfloat(slotTable[at + 1]) + weight);
            return;
        }
        if (held == 0) {
            if (empty == params.slotCount)
                empty = slot;
            continue;
        }

        const float credit = asfloat(slotTable[at + 1]);
        const float inherited = asfloat(slotTable[at + 2]);
        // Equal credits give way to the one that gathered the least itself, then to the larger id, so the slot
        // given up does not hang on where the ids happen to sit.
        const bool lighter = lightest == params.slotCount || credit < lightestCredit
            || (credit == lightestCredit && (inherited > lightestInherited || (inherited == lightestInherited && held > lightestId)));

        if (lighter) {
            lightest = slot;
            lightestCredit = credit;
            lightestInherited = inherited;
            lightestId = held;
        }
    }

    const uint taken = (empty != params.slotCount) ? empty : lightest;

    if (taken == params.slotCount)
        return;

    const float inherited = (empty != params.slotCount) ? 0.0 : lightestCredit;
    const uint at = first + kSlotWords * taken;

    slotTable[at] = id;
    slotTable[at + 1] = asuint(inherited + weight);
    slotTable[at + 2] = asuint(inherited);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityCryptomatte(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count || params.tileWidth == 0)
        return;

    const uint x = params.tileX + id.x % params.tileWidth;
    const uint y = params.tileY + id.x / params.tileWidth;

    if (x >= params.filmWidth || y >= params.filmHeight)
        return;

    const uint pixel = y * params.filmWidth + x;
    const float weight = weights[id.x];

    // A negative lobe of the filter would take coverage from ids it never added to, so it counts for none.
    if (!(weight > 0.0))
        return;
    totals[pixel] += weight;
    if (hitGeometry[id.x] == kNoHit || ids[id.x] == 0)
        return;
    gather(pixel * params.slotCount * kSlotWords, ids[id.x], weight);
}
