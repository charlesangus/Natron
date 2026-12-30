# M1168 - Gate Flakes Round 5

Fix the tests that still pass only on retry after M1096 - Gate Flakes Round 4. Start with a scan of gate and PR CI logs since M1096 merged and work only on what still fails.

Follow-up of M1096 - Gate Flakes Round 4.

## Sightings
- PyroCollisionTest failed and passed on retry in gate 52680955271 (2026-12-30, fast shard 1, branch milestone/m1096-gate-flakes-round-4 on main 2f3be6c8a0). First sighting; F35 - Pyro merged shortly before.
