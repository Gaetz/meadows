#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Guid.hpp"

namespace data {
struct WeaponForm;
}

namespace game {

// The procedural sword (the VISIBLE blade is what hits).
// Grip at the ORIGIN, blade along +Y up to `bladeLength`
// meters at the tip, its edges along ±Z; vertex colors carry the look
// (ground steel, black iron, leather) and the uv metalness and roughness:
// drawn under a MaterialForm with `metal`, matte otherwise. Built on any
// thread, headless-testable.
render::MeshData makeSwordMesh(f32 bladeLength);

// The guid the default sword is injected under at scene boot
// (MeshCache::injectProcedural) — WeaponForms without a `model` fall
// back to it.
const core::Guid& swordMeshGuid();
// The blade length it is injected at. WeaponForm.bladeLength defaults to the
// same: a weapon that says nothing hits with the sword it shows.
constexpr f32 kSwordBladeLength = 1.10f;

// The MaterialForm of the default sword (combat.toml).
const core::Guid& weaponSteelGuid();

// What a weapon in hand is drawn with: its own model and material, the
// default sword in steel where it names no model.
struct WeaponVisual {
    core::Guid model;
    core::Guid material;
};
WeaponVisual weaponVisual(const data::WeaponForm& weapon);

// The procedural club (a wooden shaft with a
// bigger metal head) — same conventions: grip at the origin, business
// end along +Y up to `length`. BanditClub points its `model` at
// clubMeshGuid in data.
render::MeshData makeClubMesh(f32 length);
const core::Guid& clubMeshGuid();

// The bow: grip at the origin, limbs along ±Y, the target toward +Z, the
// string behind (-Z). `length` = tip to tip along the stave. `pull` 0..1 =
// how far the string is drawn: the limbs bend by what a string of one length
// asks of them. HuntingBow points its `model` here. Under a metal
// MaterialForm the oiled wood has its shine.
render::MeshData makeBowMesh(f32 length, f32 pull = 0.0f);
constexpr f32 kBowLength = 1.36f;
// Grip to string at rest and fully drawn, and the nocking point's height
// over the middle of the fist, m (gen_first_person_anims.py: BRACE,
// FULL_DRAW, ARROW_REST).
constexpr f32 kBowBrace = 0.17f;
constexpr f32 kBowDraw = 0.55f;
constexpr f32 kArrowRest = 0.05f;
// Of the string of that bow, from tie to tie by way of the nock: it does not
// stretch (the test of the shape above).
f32 bowStringLength(f32 length, f32 pull);
// The bow is injected once per step of its draw, 0 (what data names) to
// kBowSteps: at this many a step moves no tip by more than a few mm.
constexpr u32 kBowSteps = 24;
const core::Guid& bowMeshGuid(u32 step = 0);
u32 bowStep(f32 pull);

// The arrow: nock at the origin, tip at +Y `length` — the same +Y
// convention as every weapon, so the flight code orients ONE way.
render::MeshData makeArrowMesh(f32 length);
constexpr f32 kArrowLength = 0.70f;
const core::Guid& arrowMeshGuid();

// The crude pony — box body, four legs, neck,
// head, saddle. Feet at y = 0 (ground the origin like kit statics), nose
// toward +Z (the NPC facing convention). `shoulderHeight` scales the whole
// animal (canonical pony = 1.2 m at the withers). The "Poney" furniture
// form points its `model` here — there is no horse rig yet, so the mount
// rides the same injectProcedural path as the sword.
render::MeshData makeHorseMesh(f32 shoulderHeight);
const core::Guid& horseMeshGuid();

// Every guid the RUNTIME injects a procedural mesh under (the
// injectProcedural set above): data may reference them (WeaponForm.model,
// FurnitureForm.model) though no plugin declares them as assets. The mod
// lint (cooker validate) treats them as known — keep this list in sync
// when a new procedural mesh joins.
vector<core::Guid> runtimeMeshGuids();

} // namespace game
