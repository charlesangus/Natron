# DeepMerge main input B; particle loop nodes in the Loop menu (user, 2026-12-07)

A disabled DeepMerge passes B, like the regular Merge, and B is its declared main input (`NodeSpec::mainInput`), so auto-connect targets B too.

ParticleLoopBegin and ParticleLoopEnd live in the Loop menu with the other loop nodes; the Particles menu keeps the Particle Loop convenience entry that builds Begin → ParticleEmit → End. Both changes ship with F19 - Particles.
