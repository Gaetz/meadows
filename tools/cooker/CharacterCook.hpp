#pragma once

// cook-character — the MakeHuman sources (base mesh, vertex groups, mirror
// table, one rig with its weights, morph targets) -> the cooked character
// base and its morph packs. Sources, layout and the adult-only rule:
// docs/PERSONNAGES.md §3; formats: engine/character/CookedCharacter.hpp.
namespace cooker {

// Reads `sourceDir` (assets-src/characters as fetch_character_assets.py
// lays it out), writes human.mchar, human-macro.mmorph and
// human-detail.mmorph into `outDir`. `rig` names the rig.<rig>.json /
// weights.<rig>.json pair.
int cookCharacter(const char* sourceDir, const char* outDir, const char* rig);

// cook-fitted — a MakeHuman fitted asset (hair, eyebrows, eyelashes, eyes:
// a .mhclo and the .obj it names) -> one .mfit the character bake places on
// the morphed base (engine/character/FittedPart.hpp).
int cookFitted(const char* mhcloPath, const char* outPath);

} // namespace cooker
