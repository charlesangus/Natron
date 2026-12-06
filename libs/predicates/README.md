# predicates

Robust adaptive geometric predicates for `double` coordinates: `pred_orient2d`,
`pred_orient3d` and `pred_incircle`. Each one evaluates its determinant in
floating point behind a forward error bound and, when the bound cannot settle
the sign, recomputes the determinant exactly with floating-point expansion
arithmetic, so the returned sign is always exact.

## Source

The algorithms, the error bounds and the expansion arithmetic (`Two_Sum`,
`Two_Diff`, `Split`, `Two_Product`, `Grow_Expansion`, `Scale_Expansion`)
follow Jonathan Richard Shewchuk, "Adaptive Precision Floating-Point Arithmetic
and Fast Robust Geometric Predicates", Discrete & Computational Geometry
18(3):305-363, 1997, and its reference implementation `predicates.c`
(<https://www.cs.cmu.edu/~quake/robust.html>), which its author placed in the
public domain.

This is a compact re-implementation rather than a verbatim copy: it keeps the
reference's first-stage error bounds (`ccwerrboundA`, `o3derrboundA`,
`iccerrboundA`) and falls back to a fully exact expansion evaluation instead
of the reference's intermediate adaptive stages. The constants are computed at
compile time for IEEE 754 binary64, so no `exactinit()` call is needed.

## Status

Public domain, like the reference implementation. No copyright is claimed.

## Build requirements

IEEE 754 binary64 with round-to-nearest-even, no x87 extended precision, no
fast-math and no FMA contraction. `CMakeLists.txt` compiles the file with
`-ffp-contract=off -fno-fast-math`, and the source refuses to build under
`__FAST_MATH__` or a non-zero `FLT_EVAL_METHOD`.
