/*
 * Robust adaptive geometric predicates for double-precision coordinates.
 *
 * Public domain. No copyright is claimed. See README.md for the source of the
 * algorithms.
 */

#ifndef NATRON_LIBS_PREDICATES_H
#define NATRON_LIBS_PREDICATES_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Positive when pa, pb, pc occur in counterclockwise order, negative when
 * clockwise, zero when collinear. The value approximates twice the signed
 * area; its sign is always exact.
 */
double pred_orient2d(const double* pa, const double* pb, const double* pc);

/*
 * Positive when pd lies below the plane through pa, pb, pc, where "below" is
 * the side from which pa, pb, pc appear clockwise; negative above; zero when
 * coplanar. The value approximates six times the signed volume of the
 * tetrahedron; its sign is always exact.
 */
double pred_orient3d(const double* pa, const double* pb, const double* pc, const double* pd);

/*
 * Positive when pd lies inside the circle through pa, pb, pc (which must be in
 * counterclockwise order, else the sign is reversed), negative outside, zero
 * when cocircular. The sign is always exact.
 */
double pred_incircle(const double* pa, const double* pb, const double* pc, const double* pd);

#ifdef __cplusplus
}
#endif

#endif
