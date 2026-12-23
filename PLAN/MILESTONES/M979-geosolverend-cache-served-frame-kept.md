# M979 - GeoSolverEnd Reports A Cache-Served Frame As Kept

Stub. `Engine/Nodes/Loop/GeoSolverEnd.cpp` has the same `outputKeptFrame` logic PyroSolver had before M884 - PyroSolver Core With Forces Input (fix in 1edfb5911d on the F35 branch): it remembers the last solved frame as "just solved, not kept". When the viewer returns to that frame later and the engine's geometry cache serves it without calling the node, the frame is reported as not kept even though nothing was solved again. Port PyroSolver's fix (a flag set once any other frame is queried; after that the last solved frame counts as kept when the node's own cache holds it; cleared on each new output and on the before-Start-Frame path) and add a test that scrubs away and back to the last solved frame.

Blocked on: elaboration at claim time. The fix to port is 1edfb5911d on the F35 - Pyro branch; read it with `git show`, no F35 code is needed.
