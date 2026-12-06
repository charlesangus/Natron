# GeoSmooth

Tolerance: none recorded.

GeoSmooth relaxes points toward the average of their neighbours, the points they share a polygon or polyline edge with. Every pass reads the values the previous pass left, so the result does not depend on point order. A point with no neighbours stays where it is.

## Group

The points to smooth. An empty group selects every point. Points outside the group never move, and they still count as neighbours, so they act as a boundary for the points inside.

## Attribute

The float point attribute to smooth. The default, P, smooths the shape. Any other float attribute is smoothed the same way, component by component.

## Method

**Laplacian** moves each point toward the average of its neighbours, which shrinks the shape. **Taubin** follows each pass with a second one of opposite sign, which cancels most of the shrinking and keeps the overall size.

## Strength

How far each point moves toward the average of its neighbours in a pass: 0 not at all, 1 all the way. It is the first weight of a Taubin iteration.

## Mu

Taubin only. The weight of the second pass, negative so that it moves points away from the average. Its size should be a little above Strength to cancel the shrinking.

## Iterations

How many times the smoothing repeats. A Taubin iteration is two passes.

## Lock Boundary

Keeps points on an open edge fixed: the edges only one polygon uses, and the ends of polylines. A polyline whose ends meet at one point is a loop and has no ends to keep.
