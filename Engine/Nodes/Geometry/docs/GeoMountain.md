# GeoMountain

Tolerance: none recorded.

GeoMountain displaces points with fractal noise, for terrain and rough surfaces. The same geometry and parameters always give the same result.

## Direction

**Direction** is Along Normal or Fixed Vector. Along Normal moves each point along its `N` point attribute, or along the normal of the polygons around it when there is no `N`; no `N` is added to the geometry. A point with no normal does not move. Fixed Vector moves every point along **Direction Vector**, which need not be unit length. **Group** limits which points move; empty is every point.

## Noise

**Height** is the distance a point moves where the noise is at its strongest. **Element Size** is the size of the largest features in the units of the position, and **Offset** moves the pattern. **Seed** selects a different pattern, and **Animation Speed** moves the pattern through a fourth noise dimension by that much per frame.

**Noise Type** is Perlin, Simplex, Value, Cellular or White. **Fractal** sums octaves: fBm, Billow, Ridged or Hybrid; None uses a single octave. **Octaves** is how many are summed, **Lacunarity** the frequency ratio between one octave and the next, and **Roughness** the amplitude ratio.

**Center Noise** keeps the noise between -1 and 1 so points move both ways along the direction. Off, it runs from 0 to 1 and points only move forward.
