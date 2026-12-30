// The stencil test on the GPU: a mirror of pyroStencilOpen() in Engine/Geo/Pyro/PyroControlField.h.
// A face is open when the stencil sampled there is strictly above 0.5; NaN fails the comparison,
// so it is closed, as on the CPU.
//
// A module: kernels import it, and it declares no bindings and no entry points.

import sparse_tiles;

static const float kPyroStencilThreshold = 0.5;

// Whether the stencil, sampled trilinearly at scalar index position p, lets the operation run.
bool pyroStencilOpenAt(SparseTileLattice lattice, SparseTileChannel stencil, float3 p)
{
    const float value = sparseTileSample(lattice, stencil, p, false);
    return value > kPyroStencilThreshold;
}
