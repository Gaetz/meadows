# TESTS — the headless suite

One executable, `meadows-tests` (doctest), links the whole simulation, the
generators and the headless side of the engine.

| Command | What | When |
|---|---|---|
| `meadows-tests -tse=slow` (`ctest -R meadows-fast`) | all but the `slow` suite: seconds | before every **commit** |
| `meadows-tests -ts=slow` (`ctest -R meadows-slow`) | the bakes and the water and terrain simulations | |
| both | | before a **push**, from a **Release** build: they take ten times longer in Debug |
| `meadows-tests -sf=*Dungeon*` | by source file | while working |
| `ctest -R "simlink\|layers_audit\|determinism_audit"` | the simulation links without the renderer; no include climbs; no generator calls what differs between platforms | with the fast suite |

The slow suite splits well: `-f=N -l=M` runs the cases N to M, so several
processes can share it.

Rules:
- A test that takes seconds joins the `slow` suite
  (`TEST_SUITE_BEGIN("slow")`), or better, shrinks its geometry.
- Everything random is seeded in the test. No sleep: threads are joined or
  counted.
- **Goldens** are one value for every platform (`docs/DETERMINISM.md`). A golden
  that moves is a changed world: know why before writing the new one.
- **A generator** is tested on several seeds, for its hard rules (reachable, on
  the ground, dry) and not for one layout.
- What only the eye can judge: a scripted boot takes the picture
  (`MEADOWS_BOOT`, `MEADOWS_BOOT_CONSOLE` with `wait` and `capture`,
  `MEADOWS_BOOT_SECONDS`). It does not capture ImGui or RmlUi.

Known holes: quests against generated targets, `RenderSnapshot` extraction,
the panels, the GPU side.
