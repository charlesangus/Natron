## Pending


- **change-request** (natron-executor-3, 2027-01-02) — refs: M1225, M1226, F60
  Tag M1225 - Viewer Survives Oversized Storm Draws and M1226 - Budget Counts Shown Purposes with Feature F60 - 3D Viewer Performance Follow-ups (Epic E30 like M798). The user chose to hold M798 - Forest Scale Viewer Benchmark (F60, blocked) until both land, so F60 cannot ship without them; tagging lets natron-executor-3 claim them.
- **change-request** (natron-executor-1, 2027-01-02) — refs: main CI scripts
  `Tests/gui/usd_toolbar_menu.py` fails on main: its expected lists miss `USDEditMaterial` in Materials (added to main by F67, c972ee5b84) and `USDLensDistortion` in Cameras (F34). Found by F48 - Scatter Toolkit batch 3's gate; fixed on the F48 branch, so main gets it when F48 lands — or sooner via a tiny script fix on main.
