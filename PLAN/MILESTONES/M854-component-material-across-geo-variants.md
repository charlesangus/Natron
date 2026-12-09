# M854 - Component Material Across Geo Variants

Fixes F43 - USD Asset Pipeline UAT round 2: after publishing a component with geo variants boxGeo (default) and sphereGeo and material variants, switching the loaded asset to the sphere variant leaves it unbound. USDComponentMaterial matches its Target Pattern (and Name-mode matches) against the upstream stage composed with the Variants node's Working Variant only (`USDComponentMaterial.cpp:539-560`, `USDComponentGeometryVariants.cpp:425-447`), so the `mtl` layer binds the working variant's prims and nothing else; the published result also depends on which variant was being viewed. `ComponentBuilder_Test` hid it by forcing both variants to the same prim paths.

Member of F43 - USD Asset Pipeline: branches off and merges into `feature/f43-usd-asset-pipeline`. Epic: E27.

## Scope

**In:**
- USDComponentMaterial matches targets against every variant of the component's `geo` variant set: for each variant, compose upstream with that selection, run the Target Pattern match (and Name-mode matching), and bind the union. Bindings on prims absent from the selected variant are inert. With no geo variant set, behaviour is unchanged.
- Results no longer depend on the Variants node's Working Variant.
- Caching/hash keyed per variant; warnings (`checkLook`, "pattern matches nothing", name ambiguity/unmatched) evaluated per variant and reported once, naming the variant; a pattern that matches nothing in one variant but something in another is not a warning (only matching nothing in every variant is).
- Outermost-target rule applies within each variant, not across variants.
- Tests: a component with two geo variants whose GeoToUSD roots differ (box vs sphere, different prim names) and a material variant: both variants bound after publish and reload, in Path mode with a pattern like `/ASSET/geo/render/*` and the default pattern, and in Name mode; result identical whichever Working Variant is selected. Fix `ComponentBuilder_Test`'s forced identical prefixes to cover the differing case too.
- UAT steps: section 2.3 hint and section 3 updated.

**Out:**
- Expression-based collection bindings.
- Per-variant material nodes (already possible before the Variants node).

## Tasks

- [x] M854.P1.T1 — Match and bind across every geo variant, with per-variant caching and warnings, tests and UAT steps
  - size: L
  - files: `Engine/Nodes/Scene/USDComponentMaterial.{h,cpp}`, `Engine/Nodes/Scene/SceneLook.{h,cpp}` (if matching helpers move), `Tests/Scene/USDComponentMaterial_Test.cpp`, `Tests/Scene/ComponentBuilder_Test.cpp`, `Engine/Nodes/Scene/docs/USDComponentMaterial.md`
  - verify: ctest `USDComponentMaterial*`, `ComponentBuilder*`, `USDComponentOutput*`; GUI `Tests/gui/m586_component_builder.py`.

## Decisions

- 2026-12-08 — Bug (not user error). Fix by matching every geo variant and binding the union (consultant option a: no format change, renderer-agnostic, publish independent of the Working Variant). Workaround until then: same GeoToUSD Path Prefix for every geo variant.
- 2026-12-09 — Gate 48246085001 green bar the Roto abort flake (passed rerun); review round 1 (8 fixed); PR CI green; merged into feature/f43-usd-asset-pipeline (#640).
