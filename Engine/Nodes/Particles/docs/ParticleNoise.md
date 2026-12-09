# ParticleNoise

Tolerance: the GPU form matches the CPU bit for bit; the tests check the curl's divergence to 1e-3 of the field's size and the gradient against finite differences.

ParticleNoise moves the particles with a noise field. Put it in the body of a particle solver,
between a ParticleSolverBegin and a ParticleSolverEnd. It is in the Nodes menu under Particles, in the
Forces submenu. Every basis, fractal, cellular option and domain warp of the Noise generator is
available, and the field animates smoothly through the substeps because it is sampled at each
substep's own time.

The field at a particle's position P is read from the noise at q = P * frequency + offset, with
the animation time as the noise's fourth coordinate. The result has a size of about 1, and each
selected particle takes

    Force mode:     force += scale * Amplitude * field
    Velocity mode:  v     += (Amplitude * field - v) * clamp(scale * Blend, 0, 1)

where scale is the value of Scale Attribute, 1 without one.

## Controls

- **Enable** (`enable`) turns the node on and off. It can be animated, to apply the node over some frames only.
- **Group** (`group`) is a pattern over the points that picks the particles it acts on: point numbers and
  ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute` comparisons
  (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^` (remove the
  term's points). Blank is every particle.
- **Scale Attribute** (`scaleAttribute`) names a point attribute with one component, such as a float, that multiplies
  the node's effect particle by particle: 0 turns it off for that particle, 2 doubles it. Blank
  applies it in full everywhere. An attribute that does not exist, or one with more than one
  component, is an error naming it.
- **Mode** (`mode`) picks how the field moves the particles.
  - **Force** adds Amplitude times the field to the particles' force. They speed up along it,
    heavier ones more slowly, and keep their momentum. A particle whose mass is 0 or less takes no
    force.
  - **Velocity** moves the particles' velocity toward Amplitude times the field, whatever their
    mass. Mass is not used.
- **Blend** (`blend`) is shown in Velocity mode. It is how far the velocity moves toward the field
  each substep: 1 sets it to the field, 0 leaves it. It is multiplied by Scale Attribute and
  clamped to 0 to 1. The result depends on the number of substeps on ParticleSolverEnd.
- **Field** (`field`) picks how the noise is read as a direction.
  - **Curl** is the curl of three noise channels: a field without sources or sinks, so the
    particles swirl without bunching up or thinning out.
  - **Vector** is three independent noise channels, one per axis: the particles drift in a random
    direction that changes from place to place. Each channel is the noise at the Seed plus 1013
    times its channel number.
  - **Gradient** is the gradient of one noise channel: the particles head toward higher noise
    values and gather on its peaks.

  Curl and Gradient are divided by the largest of the absolute Frequency values, so Amplitude
  means the same for every Field and every Frequency. In a 2D loop only the x and y Frequency
  count. Vector is not divided.
- **Amplitude** (`amplitude`) multiplies the field in a loop whose Space is 3D: a force in Force
  mode, a velocity in scene units per second in Velocity mode. It starts at 1.
- **Pixel Amplitude** (`pixelAmplitude`) is the same in a loop whose Space is 2D, in pixels. It
  starts at 100.
- **Frequency** (`frequency`) is the number of noise cells per scene unit along each axis, in a
  3D loop. Higher values give smaller, faster-changing features; a negative value mirrors the
  pattern. It starts at (1, 1, 1).
- **Pixel Frequency** (`pixelFrequency`) is the number of noise cells per pixel along each axis,
  in a 2D loop. It starts at (0.01, 0.01, 0.01).
- **Offset** (`offset`) moves the field, in noise cells, to pick another part of it.
- **Animation Speed** (`animationSpeed`) is how fast the field changes over time, in noise cells
  per second. 0 freezes it. It starts at 1.
- **Type** (`type`) is the basis noise: Perlin, Simplex, Value, Cellular, White or Cubic. Curl and
  Gradient differentiate it, so the smooth bases (Perlin, Simplex, Value, Cubic) give smooth
  fields, while White and Cellular give spikes or zeros at their cell edges. Perlin is the default.
- **Fractal** (`fractal`) is how octaves of the basis are combined: None (one octave), fBm,
  Turbulence, Ridged or Hybrid. fBm is the default.
- **Octaves** (`octaves`) is the number of octaves the fractal sums, up to 16. It starts at 3. It
  is shown when Fractal is not None.
- **Lacunarity** (`lacunarity`) is the frequency ratio between one octave and the next. It starts
  at 2. It is shown when Fractal is not None.
- **Gain** (`gain`) is the amplitude ratio between one octave and the next. It starts at 0.5. It
  is shown when Fractal is not None.
- **Weighted Strength** (`weightedStrength`) is, for fBm, Turbulence and Ridged, how much a low
  value of one octave damps the next, from 0 to 1. It is shown when Fractal is fBm, Turbulence or
  Ridged.
- **Metric** (`metric`) is the distance used by Cellular: Euclidean, Manhattan, Chebyshev or Natural.
  It is shown when Type is Cellular.
- **Output** (`output`) is what Cellular's value is made of: F1, F2, F2 - F1, Cell Value, Distance
  to Edge, Smooth F1, or one of the ranked forms F[Rank 1], F[Rank 0] + F[Rank 1], F[Rank 1] -
  F[Rank 0], F[Rank 0] * F[Rank 1] and F[Rank 0] / F[Rank 1]. It is shown when Type is Cellular.
- **Rank 0** (`rank0`) and **Rank 1** (`rank1`) are the ranks of the feature distances the ranked
  outputs use, 0 being the nearest. The lower of the two is always read as Rank 0. They are shown
  when Type is Cellular and Output is a ranked form.
- **Jitter** (`jitter`) is how far Cellular's feature points stray from their cell centres, from 0
  (a regular grid) to 1. It is shown when Type is Cellular.
- **Smoothness** (`smoothness`) is the width of the smooth minimum of Smooth F1, in noise cells.
  It is shown when Type is Cellular and Output is Smooth F1.
- **Warp Type** (`warpType`) displaces each sample point by another noise field first: None,
  Perlin or Simplex.
- **Warp Amount** (`warpAmount`) is the largest displacement of the warp, in noise cells. It
  starts at 0.5. It is shown when Warp Type is not None.
- **Warp Frequency** (`warpFrequency`) is the frequency of the warp field relative to the noise.
  It is shown when Warp Type is not None.
- **Seed** (`seed`) is the random seed: each value gives a different field of the same character.

## CPU-only options

The GPU noise does not offer these options: Type Cubic, the Natural Metric, and the ranked Outputs
(F[Rank 1] and the four others using Rank 0 and Rank 1). Their tooltips say "CPU only". While one
is chosen in a node that is on, the whole particle solver runs on the CPU, and the loop's report
names ParticleNoise and the option. The result is the same noise, only slower on large clouds.
Every other option runs on the GPU and matches the CPU bit for bit.

## 2D loops

In a loop whose Space is 2D, the pixel controls (Pixel Amplitude and Pixel Frequency) are used in
place of Amplitude and Frequency, and the field has no z component. Curl is then the curl of a
single noise channel, a stream function: the field is (dn/dy, -dn/dx), which has no sources or
sinks in the plane. Gradient is the gradient of one channel in x and y. Vector gives two channels.
Both the 3D and the pixel controls are always shown, because a node in the body of a loop is not
told when the loop's Space changes; only the ones that match the loop's Space are used.

## Notes

- A particle without a `mass` attribute has a mass of 1. In Force mode, a particle whose mass is 0
  or less takes no force, as in the loop, and the node shows a warning with the number of such
  particles.
- Not-finite positions give a field of 0, not an error. A Frequency of 0 on every axis gives 0 for
  Curl and Gradient, and for Vector one uniform vector, the noise at Offset.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
