## Pending


- **change-request** (natron-executor-1, 2027-01-02) — refs: main CI scripts
  `Tests/gui/usd_toolbar_menu.py` fails on main: its expected lists miss `USDEditMaterial` in Materials (added to main by F67, c972ee5b84) and `USDLensDistortion` in Cameras (F34). Found by F48 - Scatter Toolkit batch 3's gate; fixed on the F48 branch, so main gets it when F48 lands — or sooner via a tiny script fix on main.
