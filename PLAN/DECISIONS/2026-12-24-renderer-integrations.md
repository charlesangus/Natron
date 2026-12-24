# 2026-12-24 — One integration per renderer

Shared code never checks a renderer's name (user). Each renderer has one integration object holding its facts (depth convention, AOVs, material contexts, limits) and its behaviour (start-up, engine creation, progress, warnings), and shared code asks that object. Before this, about 180 lines in 21 Engine and Gui files named a renderer id, so adding one such as Arnold or ProRender meant editing most of them, and a missed one usually gave wrong output with no error.

Support is layered: any Hydra plug-in renders sensibly by default; a JSON data file beside it, or in an environment-variable folder that wins, improves it without a rebuild; deep integration is a C++ adapter in our tree. There is no binary adapter interface, because its ABI would have to stay stable over code that still changes weekly. A renderer that crashes can still take the app down, as before.

All four bundled renderers move, the viewer included, and a CI check rejects renderer names in shared code. A test renderer with unusual conventions proves the generic path in CI, and M645 - Aurora Delegate Evaluation is the first real trial. The work ships as F66 - Renderer Integrations with one UAT; the renderer fix batches don't wait for it.

The same rule covers what nodes author (user, after a gap review the same day). Nodes fill in neutral descriptions of projections, volumes, materials and lights, and each integration writes them as its own shaders and attributes. Light filters get neutral types (Decay, Barn Door, Rod, Cookie) beside renderer-only ones, and `inputs:lightgroup` is the shared light-group attribute. The CI check also rejects renderer prefixes in string literals.
