# ParticleRender

Tolerance: none recorded.

ParticleRender draws the particles on its Particles input into an image of the format its Format
control gives. The output is RGBA, premultiplied.

## Inputs

- **Particles**: the particles. With Space 2D, `P` is in canonical image coordinates: pixels,
  with x scaled by the pixel aspect ratio, and z is ignored; a ParticleLoopEnd with Space 2D
  keeps them there. With Space 3D, `P` is in world space and the particles are seen through the
  camera on Camera.
- **Sprite** (optional): an image drawn in place of the Shape at every particle.
- **Camera** (optional): the scene holding the camera, used with Space 3D. Connecting one does not
  turn Space to 3D by itself: nothing on the particles says whether they are in pixels or in world
  space. With Space 2D and a camera connected, the node says the camera is ignored.

## What each particle draws

Each particle reads these attributes, each with a default when it is missing:

- `pscale`: the radius, at full scale: in pixels with Space 2D, so a particle with pscale 5 is a
  disc 10 pixels across; in world units with Space 3D, so a particle twice as far away is drawn
  half as large. 1 by default.
- `Cd`: the colour, unpremultiplied, as ParticleEmitImage writes it. A single value is grey. 1 by
  default.
- `Alpha`: the opacity. 1 by default. The particle draws `Cd` times `Alpha` in RGB and `Alpha` in
  alpha, times its shape.
- `angle`: degrees counter-clockwise the sprite is turned by. 0 by default.
- `v`: the velocity per second, in canonical units with Space 2D and world units with Space 3D,
  for motion blur. 0 by default.
- `id`: the order of Over among particles at the same depth. The point number by default.

Without a Sprite, the Shape is a disc, its edge smoothed over one pixel, or a gaussian, soft,
fading to nearly nothing at the radius. A sprite is fitted so its longer side spans the
particle's diameter, keeping its proportions in square pixels (its pixel aspect ratio is
honoured), turned by `angle` and multiplied by `Cd` and `Alpha`. The sprite is taken as
premultiplied; a single-channel sprite is used as alpha and grey. A sprite with another number of
channels is not used: the node warns and draws the Shape.

With Space 3D, a particle is drawn where the camera sees `P`, at the size its radius has there
across the camera's view. With motion blur, each sample, at `P` plus `v` times its time, is seen
through the camera on its own, and a sample behind the camera, or at its centre, is not drawn. A
particle is drawn when the camera sees it at the rendered frame or at any of its samples; its radius
is the one it has at the rendered frame, or, when it is behind the camera there, at its first
sample in front. The camera is taken at the rendered frame.

Particles whose footprint misses the rendered region are not drawn, so the drawing of a small
region of a large stream costs what that region holds. Preparing the particles, reading them,
projecting them through the camera and sorting them into tiles, still costs the whole stream on
every render. At a proxy scale, positions and sizes scale with it.

## Controls

- **Format**: the size and pixel aspect ratio of the image.
- **Shape**: Disc, the default, or Gaussian, when no Sprite is connected.
- **Blend**: Over, the default, composites each particle over the ones before it in `id` order,
  the higher id on top, so the image is the same on every render. With Space 3D the farther
  particles are drawn first, so the nearer is on top, and `id` orders those at the same depth. Additive sums them, as light
  adds up: nothing holds out what is behind, not even a sprite's alpha.
- **Motion Blur Samples**: how many times each particle is drawn along `v` over the shutter,
  each at an equal share, so blur spreads a particle without changing its total. With Over, a
  particle's samples are summed before it is composited. 1, the default, draws each particle
  once, where it is.
- **Shutter Open** and **Shutter Close**: in frames from the rendered frame, -0.25 and 0.25 by
  default.
- **Space**: 2D, the default, draws `P` as canonical image coordinates. 3D sees it through the
  camera on Camera; without a camera connected, the render fails and says so.
- **Camera Path**: the camera in the Camera input's scene to look through. Empty takes the
  scene's first camera.
- **Fit Mode**: how the camera's aperture is fitted to the Format when their proportions differ:
  Fill, Horizontal or Vertical.

## GPU

On a GPU the node draws the same image, within float rounding: the particles are seen through the
camera and sorted into tiles on the CPU, and the GPU draws each tile's pixels in the same order.
With a Sprite connected, the node renders on the CPU.

## Example

To render sparks flying off a title, end the ParticleEmitImage example's solver with a
ParticleLoopEnd set to Space 2D, connect it to ParticleRender's Particles, set Blend to Additive
and Motion Blur Samples to 8, and merge the result over the title.
