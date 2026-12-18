# M483 - Particle VOP Node

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

`ParticleKernelGraph` is the graph twin of `PopWrangle`. It reuses M482 - Geometry VOP Node's kernel node library and code generator on M406 - Particle Forces And Wrangle's particle binding, adding particle globals (age, life, `@v`, `@force`, `@TimeInc`) as Context node outputs. It takes the GPU path when M409 - Particle GPU Path keeps particles resident.

Blocked on: M482 - Geometry VOP Node and M406 - Particle Forces And Wrangle (the particle binding, and how PopWrangle sits in the solver).

Acceptance sketch:
- A ParticleKernelGraph adding curl noise to `@force` matches the equivalent PopWrangle snippet.
- ParticleKernelGraph runs inside the particle solver wherever PopWrangle can.

## Scope

**In:**
- The `ParticleKernelGraph` node, particle globals and the particle-specific nodes the binding offers.

**Out:**
- New kernel operators: M482 - Geometry VOP Node owns the library.

## Decisions

- 2026-12-14 — (user) Kernel graph containers are `<Context>KernelGraph`: `ParticleKernelGraph` (not PopVOP), `ImageKernelGraph`, `ChannelKernelGraph`. Inner nodes use plain names (Read Attribute, Write Attribute, Read From Input, Context, Code, Select, Group, If, For Loop, While Loop), so the particle globals appear as outputs of the Context node, not Global. Decided in M482 - Geometry VOP Node. The milestone title still says "VOP"; consider renaming it.
