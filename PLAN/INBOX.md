## Pending


### 2027-01-01T12:20:00Z — info
- refs: M1191
- For M1191 - Gate Flakes Round 6 (CI reliability): the hosted runner is being killed for running out of memory during the **release** build's Engine compile, with `ninja -j4` (`NATRON_BUILD_JOBS: 4` in `remote-build.yml`/`ci.yml`). It happened three times today, at a different file each time:
  - PR CI 53097577937 attempt 1 (job 164423114588): "The hosted runner lost communication with the server" at [1153/3850].
  - Remote gate 53127779323 attempt 1 (job 164517341640): the same message at [1156/3853], on VectorFollow*/TrackerContextPrivate.
  - Attempt 2 (job 164541438938): exit 137 at [1382/3853], on the Nodes/Geometry/VDB*.cpp TUs.
  - The re-run of PR CI 53097577937 passed. Possible fix: a lower `NATRON_BUILD_JOBS` for the release preset, or a memory-aware job pool for the OpenVDB and Eigen-heavy TUs. (from natron-executor-2)
