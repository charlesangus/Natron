# M1155 - USDDiff Node

**Status:** stub (follow-up from F38 - Scene Authoring And Lighting UAT, 2026-12-28)

Blocked on: nothing external; waiting for a lane and an elaboration pass.

## Goal

A USDDiff node with the same functionality as the scene diff inspector and writer from M578 - Scene Diff Inspector And Writer: compare two scene inputs, show the differences, and write the difference as a layer. The user said in UAT that this is better as a node than as the current tool; the current tool stays for now.

## Context

- The user accepted the current diff inspect/write UI for F38 and asked for this node as a follow-up.
- Reuse the engine code M578 added rather than duplicating it.
