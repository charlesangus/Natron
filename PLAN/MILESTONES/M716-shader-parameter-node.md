# M716 - Shader Parameter Node

A typed Parameter node (float, int, bool, vector, colour, string) for shader networks, authored as a `UsdShadeMaterial` interface input (`inputs:<name>`). Each wired shader input, in any renderer's network, connects to that input. The value is animatable as time samples. A "Show on builder panel" toggle exposes it on the USDMaterialBuilder, sharing M352.P2.T2's promotion path. It declares every shader target and authors nothing renderer-specific. It stays a separate registration from M482 - Geometry VOP Node's kernel Parameter. Decided in M621 - Shader Constant Nodes Decision (user, 2026-11-30).

## Scope

**In:**
- The Parameter node, its interface-input authoring, time samples, and the builder-panel toggle.

**Out:**
- The kernel Parameter of M482 - Geometry VOP Node.

## Phase 716.1: Spike

- [x] M716.P1.T1 — Spike: confirm Storm, hdCycles and hdMoonRay resolve interface-input connections
  - files: a throwaway USD stage under build/ and the existing delegate render tests (Tests/Scene/USDRender*_Test.cpp)
  - approach: Author a material whose shader inputs connect to a `UsdShadeMaterial` `inputs:` interface input with a time-sampled value; render with each delegate and record whether the connection resolves. Write the result into this milestone under `## Decisions`.
  - verify: A recorded result per delegate; any delegate that fails names the workaround before P2 starts.
  - size: M

## Phase 716.2: Node

- [ ] M716.P2.T1 — Add the Parameter node with typed value knobs and interface-input authoring
  - files: Engine/Nodes/Scene (shader node family from M351 and M352), node registration, Tests/Scene
  - approach: Register a Parameter node with a type choice and one value knob per type, animatable; on export author `inputs:<name>` on the owning UsdShadeMaterial and connect each wired shader input to it; declare every shader target.
  - verify: gtest: a float Parameter wired into two shader inputs authors one interface input with both connections and keyed time samples.
  - size: L

- [ ] M716.P2.T2 — Add the Show-on-builder-panel toggle through the M352 promotion path
  - files: USDMaterialBuilder promotion code from M352.P2.T2, Parameter node knobs, Tests/Scene
  - approach: Reuse the promotion path rather than a second one; the toggle exposes the Parameter on the builder panel and toggling it off removes the promoted control.
  - verify: gtest: toggling on adds the control, editing it changes the Parameter, toggling off removes it.
  - size: M

**Verification gate:** the new gtests pass, the spike result is recorded, and the Parameter renders in each delegate that the spike confirmed; PR CI green.

## Decisions

- 2026-12-02 — **Spike result (M716.P1.T1):** Storm, hdCycles and hdMoonRay all resolve a shader input connected to a time-sampled `UsdShadeMaterial` `inputs:<name>`. `AnInterfaceInputDrivesAShaderInputOverTime` in USDRenderStorm_Test, USDRenderCyclesShaders_Test and USDRenderMoonRayShaders_Test render red at frame 1 and green at frame 2 (gate run 47017932609, e189b949da). UsdImaging's `dataSourceMaterial.cpp` resolves the connection with `GetValueProducingAttributes()` and hands each delegate a plain time-varying parameter, so no workaround is needed.
