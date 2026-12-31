# M1189 - Anamorphic LensFlare Starburst

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

LensFlare's starburst is placed and scaled from the f-number and sensor size alone (`Engine/Nodes/Generator/LensFlareStarburst*`), while M1151 - LensFlare Biconic Surfaces made the ghost light direction use the anamorphic x-z focal length (`focalLengthX`, `Engine/Nodes/Generator/LensFlare.cpp` ~2428). On an anamorphic lens the starburst should pick up the squeeze too, so it stretches with the rest of the flare. Deferred from F31 - Lens Flares' round-2 Feature review (PR #870, finding 2).

Blocked on: F31 - Lens Flares landing on main, so this branches off code that has the biconic surfaces.

Acceptance sketch:
- On an anamorphic lens (e.g. Panavision/c50-50mm-t2.3) the starburst is stretched by the lens squeeze, on CPU and GPU alike.
- Spherical-lens starbursts are bit-identical to before.
