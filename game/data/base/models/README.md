# Authored models

- `UAL1_Standard.glb` (chantier 1, B6) — Quaternius "Universal Animation
  Library" mannequin, CC0. 65-joint rig, 43 IN-PLACE clips (idle/walk/jog/
  sprint locomotion + sitting/interact/sword/spell/swim/death — fuel for
  the coming chantiers), authored in meters, feet at y = 0. Downloaded by
  the dev from quaternius.com; the NPC records in `adventure.toml` point
  at it (asset guid ...e0).
- `UAL2_Standard.glb` — Quaternius "Universal Animation Library 2"
  (Standard, in-place export), CC0, downloaded by the dev from
  quaternius.itch.io. Same 65-joint skeleton (names, order, bind pose) as
  UAL1, so its 43 clips play on the UAL1 mannequin (asset guid ...101):
  knockdown / get-up, sword combos, shield, block, farming, zombie...
- `fp_sword.glb` — the player's own sword clips, made for the eye:
  guard, cuts, thrust, heavy, block, parry, draw, sheathe; `fp_bow.glb` —
  the same for a bow: idle, pull, loose, draw, sheathe. Written by
  `tools/scripts/gen_first_person_anims.py` (its keys are the source: edit
  them, not the file); the rig, the closed fingers and the standing legs are
  taken from UAL1 (CC0).
- `character_cc0.glb` (chantier 1, B2) — "Fox" by PixelMannen (model, CC0),
  rig + animations by @tomkranis (CC-BY 4.0), from
  KhronosGroup/glTF-Sample-Assets. Rigged sample with embedded clips
  (Survey/Walk/Run) proving the skinned pipeline; the demo's real humanoid
  NPC (Quaternius CC0 pack, dev's pick) replaces it in brick B6. Its
  embedded texture is ignored (flat tint — the stylized look).
- `rock_cc0.gltf` + `moon_rock_02.bin` — "Moon Rock 02" by James Ray Cock,
  Poly Haven (https://polyhaven.com/a/moon_rock_02), CC0. Geometry only: the
  landscape pipeline is untextured (vertex colors), so the referenced
  `textures/*.jpg` are intentionally not shipped and never fetched.
  Loaded in `LandscapeScene::onEnter` as rock variant 0 via
  `assets::loadGltfMesh` + `VegetationSystem::overrideVariantMesh`;
  if the file is missing the procedural rock silently takes its place.
