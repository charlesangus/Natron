# M1013 - MoonRay Emission From A Second VDB File

Follow-up from M893 - Volume Look In USDVolumeMaterial (user, 2026-12-23).

**Goal:** let MoonRay bind a volume's `field:emission` from a different .vdb file than its density/velocity fields, so the Blackbody material's constant ones grid (and any emission grid) can be served on its own, without the combined-file rewrite M893 adds for file-read volumes.

**Context:**
- hdMoonray's `Volume::syncAttributes` (`lib/hydramoonray/Volume.cc` in the openmoonray tree) requires every field from one .vdb file: on a mismatch it logs "all fields must use same vdb file" and stops.
- MoonRay core's `VdbGeometry` has a single `model` file attribute, so the change reaches into MoonRay core, not only the Hydra delegate.
- M893 works around it: served volumes carry an unbound constant-tile ones grid; volumes read from .vdb files get a combined file (grids + ones) written by the MoonRay field filter per volume and frame. Once this milestone lands, that rewrite can go.
- M897 - MoonRay In-Memory VDB Maps serves grids from memory to `OpenVdbMap` only, not to field files.

**Done when:** a volume renders in MoonRay with emission bound from a second file (or a served grid) and density from its own file, and M893's per-frame combined-file rewrite is removed.

Stub: elaborate at claim.
