# PyroMerge

PyroMerge joins several pyro microsolver chains into one. Wire the end of each chain into its own input and connect PyroMerge's output to a microsolver input of PyroSolver, or to the input of another microsolver.

PyroSolver runs the chain on Input 1 first, then the chain on Input 2, and so on in input order, and then continues with the nodes downstream of PyroMerge.

PyroMerge takes pyro microsolvers, other PyroMerge nodes and Groups holding them. Any other node is refused when you connect it.

## Controls

PyroMerge has no controls of its own. Disabled, it runs Input 1 only.
