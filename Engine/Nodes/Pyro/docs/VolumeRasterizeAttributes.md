# VolumeRasterizeAttributes

Tolerance: none recorded.

VolumeRasterizeAttributes splats point attributes into volumes, one VDB primitive per attribute, named after it: a float grid for an attribute of one component and a vector grid for one of three. Each point is a sphere of radius `pscale` (1 for a point without one) times **Particle Scale**, shaped by **Filter**. Where points overlap, their values combine as the attribute rules say.

The output holds only the VDB primitives. A `v` attribute becomes a velocity grid.

## Input

- **Source** is the geometry holding the points, usually PyroSource's output.

## Controls

- **Group** chooses the points to splat. It is read as points: a point group or point numbers select those points, and a primitive, vertex or edge group selects the points it covers, so naming a primitive group splats the points of those primitives. Blank splats every point.
- **Attributes** are the point attributes to splat, each into a volume of its own name: space-separated globs, with `^` in front of one to leave out what it matches. Float attributes of one or three components convert; the others are skipped and named in the node's info. `density` by default.
- **Use Source Attribute** lets each point say which volumes it feeds, through Source Attribute. Off by default.
- **Source Attribute** is a string point attribute whose value, read as a name pattern, lists the volumes the point feeds. Without such an attribute every point feeds every volume. `name` by default.
- **Visible Volumes** are the float volumes the viewer draws as fog, by name pattern. The others are still output, but not drawn. `density` by default.

## Filter

- **Filter** is the shape each point is splatted with:
  - **Box** is a sphere of even weight.
  - **Gaussian** is a sphere whose weight falls off smoothly from the centre to 0 at its edge.
  - **Cubic Spline** spreads each point over the 4 x 4 x 4 voxels around it by a cubic B-spline, whatever its radius, so its value reads back at voxel centres.
  Gaussian by default.
- **Voxel Size** is the edge length of a voxel in world units. 0.1 by default.
- **Particle Scale** multiplies `pscale`, or 1 for points without one, to give each point's radius in world units. 1 by default.
- **Minimum Filter Size** is the smallest radius, in voxels, a Box or Gaussian point is splatted with. Smaller points are spread over a sphere this size, keeping their total, so they do not alias or vanish between voxels. 1 by default.

## Velocity Blur

- **Velocity Blur** smears each point with `v`, in units per second, over the shutter interval. Points without `v` are not blurred. Off by default.
- **Shutter** is how long the shutter is open, in frames. 0.5 by default.
- **Shutter Offset** is where the shutter interval sits around the frame: -1 ends at the frame, 0 centres on it, 1 starts at it. 0 by default.
- **Blur Samples** is how many copies of each point are splatted along the interval, sharing its weight. More is smoother and slower. 5 by default.

Shutter, Shutter Offset and Blur Samples are available only with Velocity Blur on.

## Coverage

- **Coverage Attribute** is the point attribute that weighs each point in the averages, its first component; points without it weigh 1. Its own volume is always accumulated. `density` by default.
- **Coverage Scale** multiplies each point's coverage, and so the values of the coverage attribute's own volume. 1 by default.
- **Normalize By Clamped Coverage** makes Covered Average the method of the volumes no rule names, so they fade out where the points thin out. Off by default.
- **Attribute Rules** is the number of rules that pick the method of the volumes they name, each with its own group of controls, **Rule 1**, **Rule 2** and so on. A volume takes the method of the first rule that names it; volumes no rule names are Weighted Average, or Covered Average with Normalize By Clamped Coverage on. The coverage volume is always Accumulated. 0 by default.
  - **Rule Attributes** are the volumes the rule applies to: space-separated name globs, with `^` in front of one to leave out what it matches.
  - **Rule Method** is how the points overlapping a voxel combine into its value:
    - **Weighted Average** averages the values of the overlapping points by coverage times filter weight.
    - **Covered Average** is the weighted average, faded towards 0 where the total coverage times filter weight is below 1.
    - **Accumulated** sums the values times filter weight, as for density.
    - **Stochastic** takes the value of one overlapping point, picked at random with odds by coverage times filter weight, for values that must not blend, such as ids.
    - **Maximum** takes the largest value of the overlapping points, per component.
    Weighted Average by default.

## In the 3D view

Float volumes that match Visible Volumes are drawn as fog; a volume's bounding box shows while it is selected.
