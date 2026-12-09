## Pending

### 2026-12-09T17:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp:603`) fails in parallel ctest runs on CI runners and passes on the serial rerun. It failed in M861 - Photo Default Raw Take's gates 48320354000 and 48343612350: the unfiltered 100k query took 554 ms against a 200 ms budget, while the filtered query took 184 ms. A wall-clock budget on shared runners is a timing gate. Measure it in a bench instead, or check the query plan or complexity rather than milliseconds.
