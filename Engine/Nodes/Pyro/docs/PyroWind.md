# PyroWind

PyroWind is a pyro microsolver that blows the smoke along a wind. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep pulls the velocity toward the wind, closing 1 - 1/e of the gap per second. The air outside the simulated tiles moves with the wind, so smoke entering new tiles already carries it. A change of the wind takes effect in the substep it happens.

## Controls

- **Wind Speed** is the wind's speed, in world units per second. 0, the default, blows nothing.
- **Wind Direction** is the direction the wind blows in. Its length does not matter. (1, 0, 0) by default.
