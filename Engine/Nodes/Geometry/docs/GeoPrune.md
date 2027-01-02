# GeoPrune

Tolerance: none recorded.

GeoPrune removes points by a mask. Each point in **Group** whose **Attribute** value (default `mask`, its first component) is less than or equal to its threshold is removed. A mask of 0 always removes a point and a mask of 1 always keeps it, so a painted or computed mask thins scattered points smoothly: a mask of 0.3 keeps about 30% of the points. See [Scattering](Scattering.md) for a whole scattering setup.

## Thresholds

**Method** says where each point's threshold comes from:

- Random: a random number from 0 to 1, made from the bits of the point's **Seed Attribute** value (default `P`).
- Noise: a noise value at the Seed Attribute value divided by **Noise Size**, spread evenly from 0 to 1, so points are removed in patches about Noise Size across. The share of points kept still follows the mask.
- Threshold: the **Threshold** value for every point, so exactly the points whose mask is above it are kept.

Because the Random and Noise thresholds depend only on each point's own seed value, removing other points upstream does not change which of the remaining points are kept. The numbers are not the ones GeoPointTransform or GeoCluster draw from the same attribute, so the points kept carry no bias into them.

## Primitives

Removed points leave the primitives that use them; those that keep some points lose only the removed ones, and a primitive left with too few points to be valid (a polygon with fewer than three, a line with fewer than two) is deleted.

## Errors

A missing or non-numeric Attribute, or Seed Attribute for Random and Noise, is an error that names it; nothing is removed then.
