# M586 - USD Component Builder

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Asset publishing: a node set that writes a USD component, meaning a payload, geometry variants, a material layer, a class prim and a standard folder layout. Design reference: Solaris Component Builder (`.local/docs/houdini/solaris/component_builder.md`, `nodes/lop/component*.md`).

Member of F43 - USD Asset Pipeline. The component's material layer is a look layer from M582 - Look Layers, written through F27 - USD Layer Authoring's layer control.


Acceptance sketch:
- An asset built from native geometry and a material publishes as a component folder that USDReference loads with its variants.

## Decisions

- 2026-12-06 — **Go-ahead given (user):** the user asked to pick up F43 - USD Asset Pipeline; M582 - Look Layers is merged into the Feature branch and F27 - USD Layer Authoring has landed.
