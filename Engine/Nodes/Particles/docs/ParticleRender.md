# ParticleRender

Tolerance: none recorded.

ParticleRender draws the particles on its Particles input into an image of the format its Format
control gives. The output is RGBA, premultiplied.

## Inputs

- **Particles**: the particles. With Space 2D, `P` is in canonical image coordinates: pixels,
  with x scaled by the pixel aspect ratio, and z is ignored; a ParticleSolverEnd with Space 2D
  keeps them there. With Space 3D, `P` is in world space and the particles are seen through the
  camera on Camera.
- **Sprite** (optional): an image drawn in place of the Shape at every particle.
- **Camera** (optional): the scene holding the camera, used with Space 3D. Connecting one does not
  turn Space to 3D by itself: nothing on the particles says whether they are in pixels or in world
  space. With Space 2D and a camera connected, the node says the camera is ignored.

## What each particle draws

Each particle reads these attributes, each with a default when it is missing:

- `pscale`: the radius, at full scale, when Size Mode uses it: in pixels with Space 2D, so a
  particle with pscale 5 is a disc 10 pixels across; in world units with Space 3D, so a
  particle twice as far away is drawn half as large. 1 by default. By default Size Mode does
  not use it: see Size Mode.
- `Cd`: the colour, unpremultiplied, as ParticleEmitImage writes it. A single value is grey. 1 by
  default.
- `Alpha`: the opacity. 1 by default. The particle draws `Cd` times `Alpha` in RGB and `Alpha` in
  alpha, times its shape.
- `angle`: degrees counter-clockwise the sprite is turned by; the attribute Rotation Attribute
  names. 0 by default.
- `v`: the velocity per second, in canonical units with Space 2D and world units with Space 3D,
  for motion blur. 0 by default.
- `id`: the order of Over among particles at the same depth. The point number by default.
- `orient`, `N` and `up`: the rotation of a card, with Sprite Orientation Card. See Cards.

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
- **Size Mode** (`sizeMode`): what sets the size each particle is drawn at.
  - **Auto**, the default: Point Size without a Sprite, or with one whose channels cannot be
    used; Pscale with a usable Sprite.
  - **Point Size** (`pointSize`): every particle is Point Size pixels across, whatever its `pscale` and, with
    Space 3D, its distance from the camera.
  - **Pscale**: each particle's radius is its `pscale`, in pixels with Space 2D and in world
    units with Space 3D, shrinking with distance.
  Cards are always their `pscale` in world units, whatever Size Mode says.
- **Point Size** (1): the diameter of every particle in Point Size mode, in pixels of the
  full-resolution image, so it scales with the render scale. At 1 a particle is a single pixel
  dot, enough to see the whole simulation at once; raise it for larger points.
- **Blend**: Additive, the default, sums the particles, as light adds up: nothing holds out
  what is behind, not even a sprite's alpha, and overlapping particles brighten. Over
  composites each particle over the ones before it in `id` order, the higher id on top, so the
  image is the same on every render. With Space 3D the farther particles are drawn first, so
  the nearer is on top, and `id` orders those at the same depth.
- **Rotation Attribute** (`rotationAttribute`, `angle`): the point attribute holding each screen-facing sprite's
  angle, in degrees counter-clockwise. Empty, or an attribute the particles lack, turns none.
- **Sprite Rotation** (`spriteRotation`, 0): degrees counter-clockwise added to every sprite's angle, or spun
  about every card's normal.
- **Rotation Random** (`rotationRandom`, 0): turns each sprite or card by its own amount, up to half this many
  degrees either way. The amount comes from the particle's `id`, so it stays with the particle
  from frame to frame.
- **Align To Velocity** (`alignToVelocity`, off): turns each screen-facing sprite further, at every motion blur
  sample, so its x axis points along its motion on the image. A particle that does not move on
  the image keeps its angle.
- **Sprite Orientation** (`spriteOrientation`): Screen Facing, the default, draws each sprite flat on the image,
  turned by the rotation controls. Card turns each into a square in 3D; see Cards.
- **Orient Attribute** (`orientAttribute`, `orient`), **Normal Attribute** (`normalAttribute`, `N`) and **Up Attribute** (`upAttribute`, `up`): the
  point attributes that orient a card.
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

## Cards

With Sprite Orientation Card, Space 3D and a camera, each particle is a square of side twice
its `pscale` in world units, turned in 3D and seen through the camera in perspective, so it
foreshortens as it turns away and a card seen edge-on draws nothing. Its sprite is mapped across
the square; without a Sprite it is the Shape in the card's own plane.

The card turns by the first of these the particles have:

1. the rotation `orient`, a quaternion of 4 values x, y, z, w turning the card's x and y axes
   from world X and Y;
2. the direction `N` the card faces, with `up` the direction its y axis leans toward. Without
   `up`, or when it lies along `N`, world +Y is up, or +Z for a card facing along Y;
3. neither: the card faces the camera.

Sprite Rotation and Rotation Random spin the card about its normal; the Rotation Attribute and
Align To Velocity do not apply to cards, as `orient` carries the full rotation. Each motion blur
sample projects the card's corners again. A card with a corner behind the camera at a sample is
not drawn at that sample.

With Space 2D, or without a camera, Card behaves as Screen Facing and the node says so.

## Motion blur

When Motion Blur Samples is above 1 but the longest streak, the projected velocity times the
shutter's length in seconds, is under a pixel, the node shows an information message with its
length: the blur cannot be seen at that speed. Widen the shutter or speed the particles up. The
message clears once a streak is a pixel long, and is never shown with one sample.

## GPU

On a GPU the node draws the same image, within float rounding: the particles are seen through the
camera and sorted into tiles on the CPU, and the GPU draws each tile's pixels in the same order.
Size Mode, Point Size, the Additive default and the motion blur message apply to both. With a
Sprite connected the node renders on the CPU, as it does with Card chosen in Space 3D: the GPU
draws no sprites, so sprite rotation is a CPU feature.

## Example

To render sparks flying off a title, end the ParticleEmitImage example's loop with a
ParticleSolverEnd set to Space 2D, connect it to ParticleRender's Particles, set Motion Blur
Samples to 8, and merge the result over the title. Blend is Additive by default and the
particles are 1 pixel points; set Size Mode to Pscale for discs.
