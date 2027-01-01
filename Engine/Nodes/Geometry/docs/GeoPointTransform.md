# GeoPointTransform

Tolerance: none recorded.

GeoPointTransform orients the points in **Group** and randomises their position, rotation and scale, ready for GeoCopyToPoints: it writes `N` and `up`, the frame GeoCopyToPoints turns each copy's +Z and +Y to, and `pscale` or `scale`. Each point works in its own frame of three axes: side (X), up (Y, the growth axis) and forward (Z). See [Scattering](Scattering.md) for a whole scattering setup.

## Direction

With **Initialize Direction** on, each point's growth axis blends from its surface normal `N` to the **Up** vector: **Direction** 0 follows the normal, 1 points along Up, -1 points the opposite way, and values between blend. With **Use Up Attribute**, each point's up vector comes from its **Up Attribute** (default `up`) instead of Up. Forward is world +Z made perpendicular to the growth axis, or +X when the two are nearly parallel.

With Initialize Direction off, the incoming `up` and `N` are kept, made perpendicular.

A point without `N` uses up as its surface normal, and the node warns with the number of such points. A point's incoming `orient` stands for its `N` and `up`; since GeoCopyToPoints would prefer `orient` to them, the node replaces `orient` with `N` and `up` on every point, including those outside Group.

## Randomness

Each point gets three random numbers from 0 to 1, used by every section below, one per axis. **Method** Random makes them from the bits of the point's **Seed Attribute** value (default `P`), so equal values give equal numbers. Noise reads them from an evenly spread noise at the Seed Attribute value divided by **Noise Size**, so nearby points get similar numbers. **Visualize Noise** writes them to `Cd`. These numbers are not the ones GeoPrune or GeoCluster draw from the same attribute, so a chain of them on `P` keeps the transforms of the surviving points as varied as the rest.

In each section, the use-ramp switch (**Translate Use Ramp** in Translation) maps the random numbers through its probability curve (**Translate Probability** in Translation), from the horizontal axis to the vertical one. The default straight line leaves them as they are; a curve that is 0 everywhere gives every point the section's minimum.

## Translation

Each point moves by **Translate** plus a random amount up to half of **Translate Variance** either side, along its side, up and forward axes.

With **Snap To Surface**, the sideways part of the move is made first, then the point is put at the average of the up to **Maximum Points** nearest input points within **Maximum Distance**, so it stays on the scattered surface; the move along up is added after. A point with no input point in range keeps its position before the move along up.

## Rotation

Each point turns about its own side, up and forward axes, in that order, by **Rotation** plus a random amount up to half of **Variance** either side, in degrees. A **Step** above 0 rounds that axis's angle down to a multiple of it, so a Variance of 360 about up with a Step of 90 gives four headings.

## Scale

Each point's `pscale` is multiplied by **Scale**. **Lock Ratio** says how the random factors, each 1 plus a random fraction of its Variance, are applied:

- XYZ: one factor, multiplying `pscale`.
- XZ: one factor for X and Z and another for Y (**Variance XZY**), multiplying `scale`.
- None: one factor per axis (**Variance XYZ**), multiplying `scale`.

A `pscale` or `scale` the input lacks starts at 1.

## Errors

A missing or non-numeric Seed Attribute is an error that names it, and so is an Up Attribute that is missing or has fewer than three numeric components while Use Up Attribute is on.
