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
    uint slots;
    uint padding;
};

[[vk::binding(0, 0)]] StructuredBuffer<uint> hitGeometry;
[[vk::binding(1, 0)]] StructuredBuffer<float> weights;
[[vk::binding(2, 0)]] StructuredBuffer<uint> ids;
// Per pixel, slots pairs of an id and the bits of the weight it has gathered; id 0 is an empty slot.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> slots;
// Per pixel, the weight of every sample of positive weight, misses included, which the ids' weights are coverages of.
[[vk::binding(4, 0)]] RWStructuredBuffer<float> totals;
[[vk::push_constant]] ConstantBuffer<CryptomatteParams> params;

/**
 * @brief Adds a sample's weight to the slot of its id. A new id takes an empty slot or, when there is none,
 * that of the lightest id so far if it is lighter than the sample: with as many slots as ranks kept, an id
 * whose first samples land after the slots fill would never be kept, so the table has room past the depth
 * and the lightest ids, which the ranks would drop, make way.
 **/
void gather(uint first, uint id, float weight)
{
    uint empty = params.slots;
    uint lightest = params.slots;
    float lightestWeight = 0.0;

    for (uint slot = 0; slot < params.slots; ++slot) {
        const uint at = first + 2 * slot;
        const uint held = slots[at];

        if (held == id) {
            slots[at + 1] = asuint(asfloat(slots[at + 1]) + weight);
            return;
        }
        if (held == 0) {
            if (empty == params.slots)
                empty = slot;
            continue;
        }

        const float heldWeight = asfloat(slots[at + 1]);

        if (lightest == params.slots || heldWeight < lightestWeight) {
            lightest = slot;
            lightestWeight = heldWeight;
        }
    }

    const uint taken = (empty != params.slots) ? empty : ((lightest != params.slots && lightestWeight < weight) ? lightest : params.slots);

    if (taken == params.slots)
        return;
    slots[first + 2 * taken] = id;
    slots[first + 2 * taken + 1] = asuint(weight);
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
    gather(pixel * params.slots * 2, ids[id.x], weight);
}
