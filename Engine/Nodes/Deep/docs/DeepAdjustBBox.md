# DeepAdjustBBox

Tolerance: none recorded.

## Behaviour

DeepAdjustBBox grows or shrinks the deep input's region of definition by **Add Pixels** on every
side. The samples themselves are never changed: growing the region adds empty pixels around it,
and shrinking it leaves the samples outside the new region unrendered. A negative count larger
than half the region empties it.
