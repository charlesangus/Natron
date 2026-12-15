# ParticleInteract

Tolerance: exact to float rounding; the tests check one step to 1e-5, the sum of the forces over 100,000 particles to a millionth of their total size, and bit-identical results at 1 and 8 threads.

ParticleInteract makes particles keep their distance from each other, and optionally cling together.
Put it in the body of a particle solver, between a ParticleSolverBegin and a ParticleSolverEnd.
For every pair of particles at a distance d, each takes a force along the line between them:

    away from the other:  w * Separation * (1 - d / r)                       when d < r
    toward the other:     w * Attraction * (1 - |2 (d - r) / (R - r) - 1|)   when r <= d < R

where r is Radius and R is Attraction Radius, both multiplied by the mean pscale of the two
particles when Use Pscale is on, and w is the mean of the two particles' Scale Attribute values
(1 without one). The push is strongest when the particles touch and fades to nothing at r; the
pull rises from nothing at r to Attraction halfway to R and fades back to nothing at R.

The two forces of a pair are always equal and opposite, so the interaction never moves the
particles' centre of mass or changes their total momentum: it only rearranges them. Two
particles at exactly the same place part along a direction chosen from the pair.

## Controls

- **Enable** turns the node on and off. It can be animated, to apply the node over some frames only.
- **Group** is a pattern over the points that picks the particles that interact: point numbers
  and ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute`
  comparisons (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^`
  (remove the term's points). Blank is every particle. Particles outside the group neither push
  nor are pushed.
- **Scale Attribute** names a point attribute with one component, such as a float, that
  multiplies the interaction. A pair takes the mean of its two values, so the forces stay equal
  and opposite. Blank applies it in full everywhere. An attribute that does not exist, or one with
  more than one component, is an error naming it.
- **Radius** is the distance under which two particles push apart, in multiples of the pair's
  mean `pscale` while Use Pscale is on, so it follows the particle size in 3D (scene units)
  and in 2D (pixels) alike. It starts at 2: `pscale` is the radius of each particle, so two
  particles push apart once they overlap. With Use Pscale off it is in scene units, or in
  pixels in a loop whose Space is 2D. 0 turns the interaction off.
- **Separation** is the push between two particles at the same place. It starts at 10. Values
  large against mass / substep length make the particles jitter: use more substeps on
  ParticleSolverEnd, or add a ParticleDrag.
- **Attraction** is the strongest pull between two particles in the band from Radius to
  Attraction Radius. It starts at 0, which leaves only the push. A negative value pushes in the
  band as well.
- **Attraction Radius** is the outer edge of that band, in multiples of the mean `pscale` as
  Radius is. It starts at 4. At or below Radius there is no band.
- **Use Pscale** multiplies both distances by the mean `pscale` of each pair, so that larger
  particles keep farther apart; this is what makes them multiples of the particle size. It
  starts on. A particle without `pscale` counts as 1.

## Notes

- Neighbours are found each substep with a uniform grid whose cells are as wide as the widest
  interaction distance times the largest pscale. One very large pscale makes every cell large and
  the node slow.
- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force and exerts none, and the node shows a warning with the number of such particles.
  Particles with a negative or non-finite pscale, or a non-finite position, do not interact.
- The result is the same whatever the number of threads.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it, as is a `pscale` that is
  text.
