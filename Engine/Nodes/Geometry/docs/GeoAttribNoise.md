# GeoAttribNoise

Tolerance: none recorded.

GeoAttribNoise sets or combines attributes with procedural noise. Each selected element samples the noise at its position, so neighbouring elements get related values and the same geometry always gets the same values.

## What gets noise

**Attribute Class** picks points, vertices, primitives or the geometry as a whole, and **Group** limits the elements within that class. **Attributes** lists the attribute names, separated by spaces. An attribute that does not exist is created as a float attribute with **Size** components, starting at zero. An existing attribute keeps its own type and size: integer attributes round the result, and text or array attributes are an error that names the attribute. Naming `P` on points moves the points.

Every component of every attribute gets its own independent noise.

## Where the noise is sampled

**Position Attribute** names the attribute read as the sample position, `P` by default. Vertices and primitives that have no attribute of that name read the point attribute through their points (the mean of them for a primitive). The geometry as a whole samples at the origin.

**Frequency** is how many noise cells fit in one unit along each axis, and **Offset** moves the pattern. **Animation Speed** moves the pattern through a fourth noise dimension by that much per frame; 0 holds it still. **Seed** selects a different pattern.

## Noise

**Noise Type** is Perlin, Simplex, Worley (distance to the nearest feature point) or Curl. Curl is the curl of a vector field built from three Perlin fields, so its vectors are smooth and divergence free; every group of three components of an attribute is one such vector, and **Range** does not apply to it.

**Range** is Zero Centred (-1 to 1) or Positive (0 to 1). **Amplitude** scales the noise, and **Component Amplitude** scales each of the first four components on top of it.

## Fractal

**Fractal** sums octaves of the noise: fBm, Billow, Ridged or Hybrid. **Octaves** is how many are summed, **Lacunarity** the frequency ratio between one octave and the next, and **Roughness** the amplitude ratio.

## Operation

**Operation** says how the noise meets the attribute's current value: Set replaces it, Add, Subtract and Multiply combine them, Minimum and Maximum keep one of the two.
