# PyroDissipate

PyroDissipate is a pyro microsolver that fades fields of the smoke over time: it thins density, cools temperature, and fades colour toward a default. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each listed field moves toward its goal, Goal Value for a scalar field and Goal Color for a vector field, 0 by default, in the row's **Mode**:

- **Dissipation Rate** keeps (1 − r)^t of the gap to the goal after t seconds, whatever the substeps. A rate of 0.1 leaves 90% of the gap after one second and 81% after two; a rate of 1 or more reaches the goal at once.
- **Subtraction Rate** moves s × t toward the goal in t seconds, from above or below, and stops at it.
- **Lifespan** moves 1 / L per second, like a Subtraction Rate of 1 / L, so a value 1 away reaches the goal in L seconds. 0 reaches the goal at once.
- **Half-Life** halves the gap every H seconds, like a Dissipation Rate of 1 − 2^(−1/H), whatever the substeps. 0 reaches the goal at once.

In each voxel the rate is scaled by the control field's share and the bound's share, multiplied together. Then, in this order, a value within Goal Tolerance of the goal snaps to it, each value or component above Maximum Limit is capped at it, and Clamp Below zeroes density under Clamp Threshold. A vector field moves each component. A field the solve does not hold is left alone and never created, and the solver's message names it. With no rows and no colour dissipation, the node does nothing.

Temperature cools toward 0, the ambient temperature, so hot smoke cools as it rises away from the source while the source keeps the hot region topped up.

## Controls

- **Fields To Dissipate** is how many fields the node fades, each in its own **Dissipate** group. 2 by default.
- **Field** is the scalar or vector field the row fades. Several names, separated by spaces, fade each of them with the row's settings. An empty name skips the row. density in the first row, temperature in the second, empty after that.
- **Mode** is how the row moves toward its goal: Dissipation Rate, Subtraction Rate, Lifespan or Half-Life. Only the active mode's control shows. Dissipation Rate by default.
- **Dissipation Rate** is the share of the gap to the goal closed per second. 0.1 by default, 0.5 for temperature.
- **Subtraction Rate** is how far the field moves toward the goal per second. 0.1 by default.
- **Lifespan** is the seconds a value 1 away from the goal takes to reach it. 10 by default.
- **Half Life** is the seconds in which the gap to the goal halves. 5 by default.
- **Goal Value** is the value a scalar field moves toward. 0 by default.
- **Goal Color** is the value a vector field, such as Cd, moves toward, one component each. Black by default.
- **Use Goal Tolerance** snaps a value to the goal once it is within **Goal Tolerance** of it, after moving, so the field ends instead of approaching the goal forever. Off by default.
- **Goal Tolerance** is how close to the goal a value snaps. 0.001 by default.
- **Use Maximum Limit** caps each value, and each component of a vector field, at **Maximum Limit** after moving, even where the rate is 0. Off by default.
- **Maximum Limit** is the largest value the field keeps. 1 by default.
- **Use Control Field** scales the mode's rate in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the mode's rate. A field the solve does not hold leaves the rate at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the mode's rate a voxel gets, by its mapped Control Field value.
- **Use Bound Control** scales the mode's rate in each voxel by the world position of its centre along **Bound Direction**, mapped from **Bound Range** and passed through **Bound Control Ramp**. It multiplies the control field's share. Off by default.
- **Bound Direction** is the world axis, X, Y or Z, the bound follows. Y by default.
- **Bound Range** is the pair of world coordinates along Bound Direction mapped to 0 and 1. Coordinates outside are clamped. With the second at or below the first, coordinates from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Bound Control Ramp** is the share of the mode's rate a voxel gets, by its mapped coordinate. A straight line from 0 to 1 by default.
- **Clamp Below** zeroes density wherever it falls below **Clamp Threshold** after fading, so thin wisps end instead of lingering. Other fields, such as temperature, which may be negative, are never clamped. Off by default.
- **Clamp Threshold** is the value below which Clamp Below zeroes density. 0.001 by default.
- **Default Color** is the colour Cd fades toward while Only Dissipate Alpha is off. White by default.
- **Default Alpha** is the value alpha fades toward. 0 by default.
- **Color Dissipation** is the share of the gap to Default Alpha, and to Default Color, closed per second. 0 leaves Cd and alpha as they are. A Cd or alpha field the solve does not hold is left alone. 0 by default.
- **Only Dissipate Alpha** fades alpha only and leaves Cd as it is. On by default.
- **Remap Color Control Field** scales Color Dissipation by **Color Control Field**, mapped through **Color Control Range** and **Color Control Field Ramp**. Off fades everywhere at the full rate. Off by default.
- **Color Control Field** is the scalar field that scales Color Dissipation. density by default.
- **Color Control Range** is the pair of Color Control Field values mapped to 0 and 1. (0, 1) by default.
- **Compute Color Control Range** sets Color Control Range from the last frame the downstream PyroSolver solved and holds in memory.
- **Color Control Field Ramp** is the share of Color Dissipation a voxel gets, by its mapped Color Control Field value.
