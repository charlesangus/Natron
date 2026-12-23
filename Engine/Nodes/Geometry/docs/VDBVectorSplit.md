# VDBVectorSplit

Tolerance: none recorded.

VDBVectorSplit splits each vector VDB primitive on its Source input into three scalar VDBs, one per component, named after it with `.x`, `.y` and `.z`: a `vel` grid becomes `vel.x`, `vel.y` and `vel.z`. Use it to edit or write one component of a velocity or colour field on its own, or to hand a vector field to a tool that only reads scalar grids. VDBVectorMerge puts the components back together.

Each component grid has the vector grid's topology, transform and metadata, and holds that component of every value, active or not, including the background. Float vectors give float grids, double vectors double grids and integer vectors int32 grids. The new primitives share the vector primitive's point.

## Inputs

- **Source** is the geometry holding the vector VDBs to split. Other geometry passes through untouched.

## Parameters

- **Group** chooses the VDB primitives to split by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. Grids it picks that do not hold vectors are left as they are, with a warning when named exactly and a note otherwise. `*` by default.
- **Keep Vector** keeps each vector VDB beside its components. Off by default, which replaces it with them.
