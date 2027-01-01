# GeoCluster

Tolerance: none recorded.

GeoCluster gives each point in **Group** one row of the **Probabilities** list, in natural clumps, and writes it to the point **Attribute** (default `index`). Use it to decide which plant, rock or prototype grows where before GeoPrototypes and GeoCopyToPoints: points near each other get the same row, and across the whole input each row gets its share of the points. See [Scattering](Scattering.md) for a whole scattering setup.

## Rows

Each row has a **Probability** and a **Value**. A row's share of the points is its Probability over the sum of all of them, so rows of 1, 2 and 1 take a quarter, a half and a quarter. A row with a Probability of 0 gets no points; at least one row needs a Probability above 0.

With **Attribute Type** Integer the row number is written, counting from 0. With String the row's Value is written, and Value is shown on each row. An existing attribute of the other kind is an error.

## Clumps

The clumps come from noise at each point's position divided by **Size**, in scene units. Each row has its own noise, spread evenly from 0 to 1 whatever the settings, which keeps the shares exact on average. **Roughness** adds finer noise that breaks up the clump edges; 0 gives smooth blobs.

**Blur Radius** scatters points across the clump edges: a **Blur Amount** share of the points looks the noise up Blur Radius away, each in its own random direction, so points near an edge may take the neighbouring clump's row.

## Visualize

**Visualize** writes a random colour per value to `Cd`, the same for every point with that value. **Seed** picks a different set of colours.
