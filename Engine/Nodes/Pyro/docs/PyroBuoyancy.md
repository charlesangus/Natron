# PyroBuoyancy

PyroBuoyancy is a pyro microsolver that lifts hot smoke against gravity and can make dense smoke fall. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

The lift comes from the `temperature` field. A temperature value T stands for Ambient Temp + T * (Reference Temp - Ambient Temp) kelvin, and pushes against gravity by Buoyancy Scale * Gravity Acceleration * T * (Reference Temp - Ambient Temp) / Ambient Temp. A simulation with no `temperature` field gets one filled with 0, so nothing lifts, and the solver notes it.

## Controls

- **Buoyancy Scale** scales the lift of hot smoke. 1 by default.
- **Ambient Temp** is the temperature of the surrounding air, in kelvin: what a temperature value of 0 stands for. 295 by default.
- **Reference Temp** is the temperature, in kelvin, a temperature value of 1 stands for. 590 by default.
- **Gravity Acceleration** is the strength of gravity, in world units per second squared. 9.81 by default.
- **Gravity Direction** is the direction gravity pulls in; buoyancy lifts the other way. Its length does not matter. (0, -1, 0) by default.
- **Enable Density Influences Gravity** makes dense smoke fall: gravity pulls each voxel by Gravity Scale * Gravity Acceleration * Density Ramp of its density remapped from Density Range. Off by default. The controls below take effect only when it is on.
- **Gravity Scale** scales the pull of gravity on dense smoke. 1 by default.
- **Density Field** is the field whose value gravity weighs. `density` by default.
- **Density Range** is the densities remapped to 0 and 1 before Density Ramp reads them. (0, 1) by default.
- **Compute Range** sets Density Range to the smallest and largest density of the last frame solved and held in memory by the PyroSolver this node's chain feeds. Without such a solver, or before it has solved a frame, the range is kept and a message says why.
- **Density Ramp** is the share of gravity a voxel feels, by its remapped density. A straight line from 0 to 1 by default.
- **Terminal Velocity** is the speed along gravity, in world units per second, past which gravity stops pulling dense smoke. 0, the default, has no limit.
- **Stencil Field** names a scalar field that limits buoyancy and gravity to the velocity samples where it is open; closed samples keep their velocity. Above 0.5 is open; at or below is closed. A field the solve does not hold, or a vector field, leaves the step running everywhere, and the solver says so. Empty by default, which runs everywhere.
