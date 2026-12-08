# Release ctest step limit raised to 60 minutes (user, 2026-12-08)

With F26 - MaterialX Rendering merged with main, the remote gate's release ctest step ran past its 45-minute limit twice (all tests passing; 1353/1357 done at the cutoff), because F26's MaterialX parity sweeps (MoonRay ~6 min, Cycles ~4 min) joined a suite already near the limit. The user chose to raise the release step limit in `.github/workflows/remote-build.yml` from 45 to 60 minutes rather than slim the sweeps, keeping full per-node coverage at the cost of longer runner-slot holds. It ships to main with F26.
