# PyroWind

PyroWind is a pyro microsolver that blows the smoke along a wind. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep splits the velocity into the part along the wind and the part across it. With `d` the unit Wind Direction, `W` the Wind Speed, `dt` the substep and `w` the voxel's weight, the velocity `v` becomes

`v' = v·e^(-T) + d·((v·d)·(e^(-J) - e^(-T)) + W·(1 - e^(-J)))`, with `T = w·Turn Speed·dt` and `J = w·Join Speed·dt`.

So the velocity across the wind keeps `e^(-T)` of itself and the velocity along it closes on Wind Speed, keeping `e^(-J)` of the gap. With equal speeds this pulls the velocity straight toward the wind. Because the rates are per second, the result does not depend on how many substeps a frame takes.

The weight `w` is the control field's share times the bound's share, each 1 when its control is off. The air outside the simulated tiles moves with the wind times the control field's share of the field's value there; the bound does not change it. Smoke entering new tiles therefore already carries the wind. A change of the wind takes effect in the substep it happens.

## Controls

- **Wind Speed** is the wind's speed, in world units per second. 0, the default, blows nothing.
- **Wind Direction** is the direction the wind blows in. Its length does not matter. (1, 0, 0) by default.
- **Turn Speed** is how fast, per second, the velocity across the wind dies away, turning the flow to the wind's direction. 0 leaves the cross-wind velocity alone. 1 by default.
- **Join Speed** is how fast, per second, the velocity along the wind closes on Wind Speed. 0 leaves the along-wind speed alone. 1 by default.
- **Use Control Field** scales Turn Speed and Join Speed in each voxel by **Control Field**, and the wind outside the simulated tiles by the field's value there. Off by default.
- **Control Field** is the scalar field that scales the wind. A field the solve does not hold leaves the wind at full strength, and the solver says so. `density` by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the wind a voxel gets, by its mapped Control Field value.
- **Use Bound Control** scales Turn Speed and Join Speed at each velocity sample by its world position along **Bound Direction**, mapped from **Bound Range** and passed through **Bound Control Ramp**. It multiplies the control field's share and leaves the wind outside the simulated tiles alone. Off by default.
- **Bound Direction** is the world axis, X, Y or Z, the bound follows. Y by default.
- **Bound Range** is the pair of world coordinates along Bound Direction mapped to 0 and 1. Coordinates outside are clamped. With the second at or below the first, coordinates from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Bound Control Ramp** is the share of the wind a voxel gets, by its mapped coordinate. A straight line from 0 to 1 by default.
- **Stencil Field** names a scalar field that limits the wind to the velocity samples where it is open; closed samples keep their velocity. When the field's value outside the simulated tiles is closed, the wind leaves the air there alone too. Above 0.5 is open; at or below is closed. A field the solve does not hold, or a vector field, leaves the step running everywhere, and the solver says so. Empty by default, which runs everywhere.
