# F35 UAT round 1: pyro redesign

2026-12-18, natron-executor-8 with the user. F35 - Pyro was not accepted at its first UAT. It works, but the user rejects the "uber node" shape. Supersedes the "One PyroSolver geometry node … No microsolver block" and "Menu" lines of [2026-11-22-vdb-pyro-solver.md](2026-11-22-vdb-pyro-solver.md).

- **Microsolver block (user).** The solver becomes a block, a PyroSolver Begin/End loop whose per-substep behaviour comes from microsolver body nodes (the DOP-level model; Particles' ParticleSolverBegin/End and GPU-resident body nodes are the in-tree precedent). Chosen over a slimmed uber solver and over a hybrid of standalone force nodes feeding the existing solver. Known costs that the user accepted: each body node needs a GPU form over the resident sparse tile field, per-substep cooks add overhead, and hashing and checkpoints get harder.
- **Restructure inside F35 (user).** The redesign becomes new F35 members; F35 lands once, in its final shape, with one more UAT. No backward compatibility with the round-1 nodes.
- **Field guides become a general node** that visualises any VDB, not a solver page.
- **PyroPostProcess is deleted** for general-purpose volume nodes (blur, sharpen, resample, activate/cull, vector merge, precision).
- **PyroBakeVolume is deleted.** Its look controls move to `USDVolumeMaterial`.
- **Presets are toolbar entries**, not in-node menus. They build node networks. Light, camera and render-stage creation is removed.
- **Pyro is a top-level toolbar entry with its own icon**, replacing the "VDB/Pyro" submenu.
- **Round-1 defects to fix in the new shape:** the smoke setup has no temperature, so nothing rises; explosion is barely different from fire; fire and explosion make no smoke; the viewer's default volume shading turns any `temperature` field into glow (and ignores `flame`); there is no density/velocity sharpening; a checkpoint write or resume gives no feedback. Diagnosis in `.local/tmp/f35/uat-feedback-diagnosis.md` on natron-executor-8's host.
