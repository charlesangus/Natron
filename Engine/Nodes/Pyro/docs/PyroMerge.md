# PyroMerge

PyroMerge joins several pyro microsolver chains into one. Wire the end of each chain into its own input and connect PyroMerge's output to the input of another microsolver, which continues the joined chain.

The chain on Input 1 runs first, then the chain on Input 2, and so on in input order, and then the nodes downstream of PyroMerge run.

PyroMerge takes pyro microsolvers, other PyroMerge nodes and Groups holding them. Any other node is refused when you connect it.

## Controls

PyroMerge has no controls of its own. Disabled, it runs Input 1 only.
