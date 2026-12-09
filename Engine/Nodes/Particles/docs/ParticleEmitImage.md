# ParticleEmitImage

Tolerance: none recorded.

ParticleEmitImage gives birth to particles from the pixels of the image on its Image input and
adds them to the particles on its Particles input. It belongs in the body of a particle solver,
between ParticleSolverBegin and ParticleSolverEnd, where it cooks once per substep and renders
the image at the substep's time, unless no particle is born on that substep. Outside a loop a
step is one frame. Set the ParticleSolverEnd's Space to 2D to keep the
particles on the image.

Particles are born where the pixel's alpha, or its luminance, is above Threshold, and more where
it is higher: a pixel of twice the value gives birth to twice the particles. Birth Rate is the
number per second over the whole image.

Each new particle gets:

- `P`: a random place inside its pixel, in canonical coordinates: pixels, with x scaled by the
  image's pixel aspect ratio. z is 0.
- `Cd`: the RGB of its pixel, unpremultiplied: divided by the pixel's alpha where that is above
  0, and as the image holds it where the alpha is 0. ParticleRender multiplies it by `Alpha` again
  when it draws.
- `Alpha`: the alpha of its pixel, with Write Alpha on.
- `id`, `age` and `life` as from ParticleEmit: ids are never reused, even after particles die.
- `v`: Initial Velocity, varied by Velocity Variance, plus, with a Velocity Layer, the first two
  channels of that layer at its pixel, read as pixels per frame, turned into canonical units per
  second and multiplied by Velocity Scale. In a loop whose Space is 2D, its z is 0.

`force` and `dead` start at 0 and `mass` at 1. Particles already in the stream keep living and
moving as before. When ParticleEmitImage adds `Cd` or `Alpha` they lack, they get 1, and they get the
values ParticleEmit gives for the particle attributes.

The count is exact over a simulation whatever the substeps, as on ParticleEmit, and the same seed
always gives the same particles.

Choosing **ParticleSolver** from the Nodes menu with an image selected builds this node between a
ParticleSolverBegin and a ParticleSolverEnd, with the image on Image, and sets the ParticleSolverEnd's
Space to 2D. ParticleSolverBegin describes the loop it builds. Add a ParticleRender to see the
particles.

## Controls

- **Emit From**: Alpha, the default, or Luminance (0.2126 R + 0.7152 G + 0.0722 B).
- **Threshold**: only pixels whose value is above it give birth. 0 by default, so every pixel
  that is not black, or not transparent, does.
- **Birth Rate**: particles born per second, 1000 by default.
- **Impulse Count**: particles born at once on the first substep of every frame.
- **Seed**: changes where particles are born and their random variations.
- **Life** and **Life Variance**: seconds each particle lives, plus or minus up to the variance. Life
  is 100 by default, so set it for particles that should die.
- **Initial Velocity** (0, 300, 0) and **Velocity Variance** (0, 0, 0): in canonical units, which
  are pixels, per second. The default sends particles up the image by 300 pixels in the first
  second, so they move visibly with no other node. There is no Pixel twin of these knobs, as
  they are in pixels already.
- **Velocity Layer**: a menu of the layers the image has, such as `forward` for forward motion
  vectors. None, the default, adds nothing; a chosen layer the image no longer has is an error.
- **Velocity Scale**: multiplies the velocity from Velocity Layer.
- **Write Alpha**: on by default.

When no pixel is above the threshold, nothing is born and the node shows a message saying so.

## Example

To make sparks fly off a title:

1. A Text node draws the title.
2. A ParticleSolverBegin starts the stream, with nothing on Initial Particles.
3. A ParticleEmitImage takes the stream on Particles and the Text on Image, with Life 1.
4. A ParticleWrangle blows them: `v@force += {30, 60, 0};`
5. A ParticleSolverEnd with Space 2D closes the loop.
