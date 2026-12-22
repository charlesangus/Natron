# PyroDissipate

PyroDissipate is a pyro microsolver that fades fields of the smoke over time: it thins density, cools temperature, and fades colour toward a default. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each listed field keeps (1 − Rate)^t of its value after t seconds, whatever the substeps. A rate of 0.1 leaves 90% after one second and 81% after two; a rate of 1 or more empties the field at once. A vector field fades each component. A field the solve does not hold is left alone and never created, and the solver's message names it. With no rows and no colour dissipation, the node does nothing.

Temperature cools toward 0, the ambient temperature, so hot smoke cools as it rises away from the source while the source keeps the hot region topped up.

## Controls

- **Fields To Dissipate** is how many fields the node fades, each in its own **Dissipate** group. 2 by default.
- **Field** is the scalar or vector field the row fades. Several names, separated by spaces, fade each of them with the row's settings. An empty name skips the row. density in the first row, temperature in the second, empty after that.
- **Rate** is the share of the field lost per second. 0.1 by default, 0.5 for temperature.
- **Use Control Field** scales Rate in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales Rate. A field the solve does not hold leaves the rate at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of Rate a voxel gets, by its mapped Control Field value.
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
