## Pending


- 2026-12-05 (natron-executor-5, from M258 - MoonRay Deep Output): MoonRay fork volume deep segments convert the union of the samples' ray distances to depth with the mean ray direction (`DeepBuffer.cc` ~708–762, 1362), so slanted pixels' fog segments overreach the volume by up to ~3% of depth. Fix: convert each sample's t-range to z before merging. Candidate small follow-up milestone in F24 or later.
