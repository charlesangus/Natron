# GeoAttribRandomize

Tolerance: none recorded.

GeoAttribRandomize fills an attribute with random values. The values depend only on **Seed** and on each element's id, so they are the same on every run and every thread count.

## What gets values

**Attribute Class** picks points, vertices, primitives or the geometry as a whole, and **Group** limits the elements within that class. **Attribute** names the attribute to fill; it is created as a float attribute when it does not exist. An existing attribute keeps its own type and size, receiving as many components as it shares with the distribution. Text and array attributes are an error that names the attribute.

## Distribution

- Uniform: each component is drawn from **Minimum** up to, but not including, **Maximum**. **Dimensions** is the number of components of a created attribute.
- Gaussian: each component is normally distributed around **Mean** with standard deviation **Deviation**.
- Direction: a unit vector, evenly spread over the sphere. A created attribute has three components.
- Orientation: a unit quaternion (x, y, z, w), evenly spread over all rotations. A created attribute has four components.

Integer attributes round Uniform and Gaussian values; they cannot take Direction or Orientation.

## Stable values

**ID Attribute** names a numeric attribute of the class whose first component identifies each element. Elements with the same id and seed get the same values, whatever else is in the geometry, so deleting or adding elements does not reshuffle the rest. When there is no attribute of that name the element number is used, which changes when elements before it are deleted.
