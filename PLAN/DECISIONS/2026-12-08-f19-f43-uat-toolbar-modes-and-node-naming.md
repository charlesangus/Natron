# F19 / F43 UAT follow-ups: toolbar modes, gallery node naming, USDReference File first

Date: 2026-12-08. Source: the user, F19 - Particles and F43 - USD Asset Pipeline UAT.

- Particles and VDB are native geometry types: the Geometry (native geo) toolbar mode shows the VDB and Particles groups, after Geometry (user). Fixed on feature/f19-particles before its ship.
- Nodes are always named by their node class so the user knows what they are: asset-gallery creation makes `USDReference<N>` with the asset name as the label shown under the name, never a node named after the asset (user). Fixed on feature/f43-usd-asset-pipeline.
- USDReference lists its File knob first, as is conventional for file-reading nodes (user). Fixed on feature/f43-usd-asset-pipeline.
- F43 UAT 2.3 (a look from section 1 did not apply through USDComponentMaterial on a differently shaped hierarchy) is under diagnosis; the design answer goes to the user with options.
