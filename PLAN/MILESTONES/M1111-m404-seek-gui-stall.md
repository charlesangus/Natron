# M1111 - m404 Seek GUI Stall

**Goal:** `Tests/gui/m404_geo_solver.py`'s "[seek] the GUI thread never stalls for 100 ms or more" passes on CI runners on the first try.

> Stub: elaborate at claim.
Blocked on: M1015 - Gate Flakes Round 3 landing (its seek fix restores the sync on a seek back to a kept frame).

Follow-up from M1015 - Gate Flakes Round 3. With the kept-frame sync fixed (a226fdb714), the M1015 gate (run 51993998431) showed the kept frame in 0.12 s, but the longest GUI heartbeat gap during [seek] was 119.4 ms against the 100 ms bound. The same check failed at 106 ms on main before the fix (M873 repro gate, run 51482684504), so the stall predates M1015. Locally under equal load the fixed build and a pre-F11 build (m577) stall about the same (320-630 ms on this slow host), so this host can't measure it; profile on CI or a quiet machine. Find what runs on the GUI thread during the seek back while the jump solve is cooking (viewport sync, stage lock, timeline) and move it off, keeping the 100 ms bound.
