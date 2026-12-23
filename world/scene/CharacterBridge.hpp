#pragma once

#include <map>
#include <optional>
#include <string_view>

#include "data/forms/FormDatabase.hpp"
#include "data/plugins/Record.hpp"
#include "engine/character/CharacterBake.hpp"

// Forms -> character runtime mapping (docs/PERSONNAGES.md §3.5). The
// engine's character module consumes plain structs; THIS is where an
// AppearanceForm, its AppearanceMorphForm children and the MorphSliderForms
// they point at become a character::CharacterShape.

namespace gameplay {
struct AppearanceForm;
struct MorphSliderForm;
}

namespace world {

// Adds what one slider at `value` (`valueRight` for the right side of a
// sided slider) contributes to `shape`. Values are clamped to the slider's
// range.
void applySlider(const gameplay::MorphSliderForm& slider, f32 value,
                 f32 valueRight, character::CharacterShape& shape);

// An appearance being edited, or about to be written: the slider values
// that differ from their defaults and the tints. What the character creator
// works on, what a preset and the player's saved look are made from.
struct CharacterDraft {
    struct Value {
        f32 value { 0.0f };
        f32 valueRight { 0.0f };
    };
    core::Guid character; // CharacterBaseForm
    // AppearanceForm's skin / eyes / hair / eyebrows / eyelashes: 0 = the
    // base's choice.
    core::Guid skin;
    core::Guid eyes;
    core::Guid hair;
    core::Guid eyebrows;
    core::Guid eyelashes;
    // By slider guid, ordered: a draft writes its records in one order.
    std::map<core::Guid, Value> values;
    Vec4 skinTint { 1.0f };
    Vec4 eyeTint { 0.35f, 0.24f, 0.16f, 1.0f };
    Vec4 hairTint { 0.20f, 0.12f, 0.07f, 1.0f };
    f32 variation { 0.0f }; // AppearanceForm.variation
};

// The draft an appearance and its AppearanceMorphForm children describe.
CharacterDraft draftOf(const data::FormDatabase& forms,
                       const gameplay::AppearanceForm& appearance);

// Random values for the sliders the draft leaves at their default, drawn
// around those defaults: `amount` in [0, 1] is how far they stray (1 = the
// slider's whole span for a macro slider; detail sliders stray less, a
// face must stay a face). A bimodal slider lands near one of its ends.
// Deterministic in `seed`; the sliders the draft sets are kept.
void varyDraft(const data::FormDatabase& forms, CharacterDraft& draft,
               f32 amount, u64 seed);

// Every slider of the database at its default, in load order, then the
// draft's values over them. Values naming a slider the database no longer
// holds (a removed mod) are ignored.
character::CharacterShape shapeOf(const data::FormDatabase& forms,
                                  const CharacterDraft& draft);

// The draft as records (§5): one AppearanceForm named `editorId` under
// `appearanceId`, and one AppearanceMorphForm per value that differs from
// its slider's default — each under a guid derived from the appearance and
// the slider, so writing the same draft twice gives the same records. What
// a preset plugin and the player's saved look hold.
vector<data::Record> recordsOf(const data::FormDatabase& forms,
                               const CharacterDraft& draft,
                               const core::Guid& appearanceId,
                               const str& editorId);

// shapeOf(draftOf(appearance)).
character::CharacterShape resolveCharacterShape(
    const data::FormDatabase& forms, const gameplay::AppearanceForm& appearance);

// The player's own look lives in the save under this guid (§2.4: a save
// is a patch layer — the look is an AppearanceForm it creates, plus a patch
// pointing the player's ActorForm at it).
inline constexpr core::Guid kPlayerAppearanceId { 0xC4A2AC7000004000ull,
                                                 0x8000000000000B0Bull };

// The records that give `actor` the draft as its appearance: recordsOf
// under kPlayerAppearanceId, then the one-field patch of the actor.
vector<data::Record> playerLookRecords(const data::FormDatabase& forms,
                                       const CharacterDraft& draft,
                                       const core::Guid& actor);

// What a morphed appearance draws with. nullopt = the appearance has no
// character base: it is drawn from its slot meshes.
struct CharacterLook {
    core::Guid baseForm;   // CharacterBaseForm: its MorphTargetForm children
    core::Guid base;       // .mchar asset
    core::Guid macroPack;  // .mmorph assets
    core::Guid detailPack;
    core::Guid eyeTexture; // the base's generated eye, for its own eyeballs
    core::Guid skinTexture; // asset; 0 = the tint alone
    // The fitted parts worn, in draw order: eyes, eyebrows, eyelashes, hair.
    struct Part {
        str slot;
        core::Guid mesh;   // .mfit asset
        core::Guid albedo;
        bool tinted { false };
        bool twoSided { false };
    };
    vector<Part> parts;
    character::CharacterShape shape;
    Vec4 skinTint { 1.0f };
    Vec4 eyeTint { 1.0f };
    Vec4 hairTint { 1.0f };
};
// What a base offers for a slot, in load order: its CharacterPartForms
// ("hair", "eyebrows", "eyelashes") or CharacterMaterialForms ("skin",
// "eyes"), as (form guid, display name).
vector<std::pair<core::Guid, str>> wearChoices(const data::FormDatabase& forms,
                                               const core::Guid& base,
                                               std::string_view slot);
// The draft's choice for a slot (0 = the base's choice), by reference.
core::Guid* wearSlot(CharacterDraft& draft, std::string_view slot);

// What a draft draws with: its shape, and the skin, eyes and parts it names
// or, where it names none, the base's choice (a skin suited to the gender,
// age and morphology sliders; the first eyes, eyebrows and eyelashes).
// nullopt when the draft's character base is no usable record.
std::optional<CharacterLook> lookOf(const data::FormDatabase& forms,
                                    const CharacterDraft& draft);

// `instanceSeed` feeds the appearance's variation: pass the placed
// reference's guid so an instance keeps its look; 0 = no variation.
std::optional<CharacterLook> resolveCharacterLook(
    const data::FormDatabase& forms, const gameplay::AppearanceForm& appearance,
    u64 instanceSeed = 0);

} // namespace world
