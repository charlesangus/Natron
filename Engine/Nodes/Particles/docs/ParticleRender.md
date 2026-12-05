# ParticleRender

Tolerance: none recorded.

ParticleRender draws the particles on its Particles input into an image of the format its Format
control gives. The output is RGBA, premultiplied.

## Inputs

- **Particles**: the particles, with `P` in canonical image coordinates: pixels, with x scaled
  by the pixel aspect ratio. z is ignored. A ParticleSolverEnd with Space 2D keeps them there.
- **Sprite** (optional): an image drawn in place of the Shape at every particle.
- **Camera** (optional): not used yet.

## What each particle draws

Each particle reads these attributes, each with a default when it is missing:

- `pscale`: the radius in pixels, at full scale: a particle with pscale 5 is a disc 10 pixels
  across. 1 by default.
- `Cd`: the colour, unpremultiplied, as PopSourceImage writes it. A single value is grey. 1 by
  default.
- `Alpha`: the opacity. 1 by default. The particle draws `Cd` times `Alpha` in RGB and `Alpha` in
  alpha, times its shape.
- `angle`: degrees counter-clockwise the sprite is turned by. 0 by default.
- `v`: the velocity in canonical units per second, for motion blur. 0 by default.
- `id`: the order of Over. The point number by default.

Without a Sprite, the Shape is a disc, its edge smoothed over one pixel, or a gaussian, soft,
fading to nearly nothing at the radius. A sprite is fitted so its longer side spans the
particle's diameter, keeping its proportions, turned by `angle` and multiplied by `Cd` and
`Alpha`. The sprite is taken as premultiplied; a single-channel sprite is used as alpha and grey.

Particles whose footprint misses the rendered region are skipped, so a render of a small region
of a large stream costs what that region holds. At a proxy scale, positions and sizes scale with
it.

## Controls

- **Format**: the size and pixel aspect ratio of the image.
- **Shape**: Disc, the default, or Gaussian, when no Sprite is connected.
- **Blend**: Over, the default, composites each particle over the ones before it in `id` order,
  the higher id on top, so the image is the same on every render. Additive sums them, as light
  adds up: nothing holds out what is behind, not even a sprite's alpha.
- **Motion Blur Samples**: how many times each particle is drawn along `v` over the shutter,
  each at an equal share, so blur spreads a particle without changing its total. With Over, a
  particle's samples are summed before it is composited. 1, the default, draws each particle
  once, where it is.
- **Shutter Open** and **Shutter Close**: in frames from the rendered frame, -0.25 and 0.25 by
  default.

## Example

To render sparks flying off a title, end the PopSourceImage example's solver with a
ParticleSolverEnd set to Space 2D, connect it to ParticleRender's Particles, set Blend to Additive
and Motion Blur Samples to 8, and merge the result over the title.
