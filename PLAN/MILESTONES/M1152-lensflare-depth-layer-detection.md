# M1152 - LensFlare Depth Layer Detection

LensFlare's Depth Layer knob (`kLensFlareParamDepthLayer`, a `KnobChannelSelect` on the USD page, `Engine/Nodes/Generator/LensFlareUsdLights.cpp` ~638) lists and validates the layers of the node's Depth input, so a render with `depth.Z` connected to Depth clears the "not in input" flag, and the user can pick `depth.Z` again after setting the knob to None (user, F31 - Lens Flares UAT, 2026-12-28). Today occlusion works with `depth.Z` but the knob shows "not in input" and the menu doesn't offer the Depth input's layers.

Deps: none (member of F31 - Lens Flares).

## Scope

**In:**
- The Depth Layer selector reads its layer list from the Depth input (not the Source/main input), refreshes when Depth is connected, disconnected or its upstream layers change, and validates against it.
- An Xvfb GUI check (extend `Tests/gui/m470_lensflare_usd_lights.py` or a new script): connect a render with `depth.Z` to Depth → no "not in input" mark, menu offers `depth.Z`; set None → pick `depth.Z` again → renders occluded as before.

**Out:**
- Changes to how occlusion is computed.

## Phase 1152.1: Depth Layer reads the Depth input

- [ ] M1152.P1.T1 — Bind the Depth Layer selector to the Depth input
  - files: `Engine/Nodes/Generator/LensFlareUsdLights.{h,cpp}`, `Engine/Nodes/Generator/LensFlare.{h,cpp}` (input indices, any channel-selector input hook), `Tests/gui/m470_lensflare_usd_lights.py`
  - approach: find how other native nodes bind a `KnobChannelSelect` to a non-main input (the effect hook that names the selector's input, or the knob's input property) and how the layer menu and "not in input" state are refreshed on connection changes; apply it to the Depth Layer knob for LensFlare's Depth input. Add the GUI checks from ## Scope to the m470 script.
  - verify: the gate's `m470_lensflare_usd_lights.py` passes with the new checks; ctest green.
  - size: M

**Verification gate:** remote gate `release --tests --gui Tests/gui/m470_lensflare_usd_lights.py` green; GUI checks run locally with `gui-local.sh` first if they fail at the gate.

## Decisions

- 2026-12-28 (user, F31 UAT): depth.Z connected to Depth is shown as "not in input", and after None it can't be picked again.
