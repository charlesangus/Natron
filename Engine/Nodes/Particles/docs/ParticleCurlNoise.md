# ParticleCurlNoise

Tolerance: the field's divergence is 0 to float rounding; the test allows 1% of the summed partial derivatives plus 0.02.

ParticleCurlNoise swirls the particles with a curl noise field. Put it in the body of a particle
loop, between a ParticleLoopBegin and a ParticleLoopEnd.

The field is the curl of a smooth vector noise. A curl has no divergence: the field has no
sources or sinks, so particles carried by it follow its eddies without bunching up in some places
and thinning out in others. The noise is a fractal sum of Perlin octaves, sampled at each
particle's `P` and at the time of the loop's substep, so an animated field changes smoothly
between frames rather than jumping at each one.

## Controls

- **Enable** turns the node on and off. It can be animated, to apply the node over some frames only.
- **Group** is a pattern over the points that picks the particles it acts on: point numbers and
  ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute` comparisons
  (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^` (remove the
  term's points). Blank is every particle.
- **Scale Attribute** names a point attribute with one component, such as a float, that multiplies
  the node's effect particle by particle: 0 turns it off for that particle, 2 doubles it. Blank
  applies it in full everywhere. An attribute that does not exist, or one with more than one
  component, is an error naming it.
- **Mode** chooses how the field moves the particles.
  - **Force** adds scale * Amplitude * field to `force`. The particles speed up along the field
    and keep their momentum, so they drift across eddies; heavier particles respond more slowly.
  - **Velocity** moves `v` toward Amplitude * field by Blend each substep. The particles follow
    the field closely whatever their mass.
- **Amplitude** multiplies the field. The field is a rate of change of the noise per unit of
  distance, so its strength also grows with Frequency. It starts at 1. It is used in a loop
  whose Space is 3D.
- **Pixel Amplitude** (`pixelAmplitude`) is Amplitude for a loop whose Space is 2D. It starts at 10000: with Pixel
  Frequency at 0.01 the field moves particles by pixels per second, not by fractions of one.
- **Blend** is, in Velocity mode, how far `v` moves toward the field each substep: 1 sets it to
  the field, 0 leaves it. It is multiplied by the scale and clamped to 0 to 1. The same Blend
  steers harder with more substeps. It starts at 1 and is hidden in Force mode.
- **Frequency** is how many eddies there are per unit along each axis. It starts at 1. It is used
  in a loop whose Space is 3D.
- **Pixel Frequency** (`pixelFrequency`) is how many eddies there are per pixel along each axis, used in a loop
  whose Space is 2D. It starts at (0.01, 0.01, 0.01), one eddy per 100 pixels.
- **Offset** moves the field, in noise units, to pick another part of it.
- **Animation Speed** is how fast the field changes, in noise units per second. 0 freezes it. It
  starts at 1.
- **Octaves** is how many layers of finer noise are summed. 1 is the smoothest field. It starts
  at 3.
- **Lacunarity** is how much finer each octave is than the one before. It starts at 2.
- **Roughness** is the strength of each octave against the one before. It starts at 0.5.
- **Seed** picks another field of the same character.

## Notes

- In Force mode a particle without a `mass` attribute has a mass of 1, and a particle whose mass
  is 0 or less takes no force; the node shows a warning with the number of such particles.
  Velocity mode does not read `mass`.
- The node never adds or removes points, and it leaves no attribute of its own on them. It adds
  `v` and `force` (float vectors) when they are absent; a `v`, `force` or `mass` of another type
  is an error naming it.
