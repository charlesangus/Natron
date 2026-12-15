# ParticleKill

Tolerance: none recorded.

ParticleKill marks particles dead. Put it in the body of a particle solver, between a
ParticleSolverBegin and a ParticleSolverEnd: the end node removes every particle whose `dead` is
set once the substep is done, so a particle killed in a substep is gone from the next one.
Outside a loop ParticleKill only sets `dead`; the points stay where they are.

ParticleKill sets the point attribute `dead` (int) to 1, adding it when it is absent. It never clears
`dead`, and it leaves every other attribute alone.

## Controls

**Mode** chooses what selects the particles to kill. It starts on Group with a blank pattern, so a
new ParticleKill kills nothing. It is a choice rather than a set of tests
that combine: to kill by two tests, chain two ParticleKill nodes. Each node's Invert then reads the same
way whatever its mode.

- **Group** kills the points a group pattern selects.
  - **Group** is a pattern over the points: point numbers and ranges (`0-10`, `0-20:2`), group
    names or globs, `*` for everything, `@attribute` comparisons (`@P.x<0`), and the prefixes `!`
    (everything the term does not select) and `^` (remove the term's points). Blank kills nothing, so a
    new ParticleKill does nothing until it is given a pattern; `*` kills every point.
- **Region** kills the points inside a shape.
  - **Shape** is a Box or a Sphere.
  - **Center** is the middle of the shape.
  - **Size** is the extent of the box along each axis, so the box reaches half of it either side of
    Center. A point on the surface is inside.
  - **Radius** is the radius of the sphere. A point on the surface is inside.
  - **Pixel Center** (`pixelCenter`), **Pixel Size** (`pixelSize`) and **Pixel Radius** (`pixelRadius`) are the shape's Center, Size and
    Radius for a loop whose Space is 2D, in pixels. They start at (0, 0, 0), (100, 100, 1) and
    100; the 3D defaults would be a fraction of a pixel on an image. Center, Size and Radius are
    used in a loop whose Space is 3D.
- **Attribute** kills the points for which a comparison is true.
  - **Attribute** is the point attribute to compare, with a component for a vector (`P.y`). The
    default, `age`, is the seconds since the particle's birth. An attribute that does not exist is
    an error naming it.
  - **Operator** is one of `<`, `<=`, `>`, `>=`, `==` and `!=`.
  - **Value** is the number the attribute is compared with.

  The comparison starts at `age >= 1`, which kills every particle one second old or more once
  the Attribute mode is chosen. To kill particles at the
  end of their life, give them a `life` attribute: the loop does that itself.

**Invert** kills the points the mode does not select, keeping the ones it does: a box with Invert
kills everything outside the box.

## Notes

- Positions are read as they are at that point of the body, in the units of the geometry.
- Particles already marked dead are not counted again, and stay marked whatever Invert says.
