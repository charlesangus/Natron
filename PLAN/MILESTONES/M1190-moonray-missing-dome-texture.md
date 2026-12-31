# M1190 - MoonRay Missing Dome Texture

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A dome light whose texture file is named but does not resolve renders in MoonRay's fatal colour, while Storm (since M1092 - Storm Untextured Dome Light), Cycles and Nucleon Utility light it as an even white environment scaled by the light's colour, intensity and exposure. USDLight already warns about the missing file. Found while adding untextured dome cases to DelegateLightLevels (MoonRay's EnvLight.cc falls back to the scene fatal colour for an unreadable image, and to white only for an empty filename). Decide whether MoonRay should match the others (for example by clearing an unresolved texture file before it reaches hdMoonray) or whether the fatal colour is the better signal there, then add the missing-file case to LightLevelsTestUtils.h lightCases for every renderer.

Blocked on: a user call on whether a missing dome texture should light evenly in MoonRay or keep the fatal colour.

Acceptance sketch:
- A dome with a missing texture file renders the same way in every renderer, or the docs say why MoonRay differs.
- DelegateLightLevels carries a missing-file dome case.
