#pragma once

#include <filesystem>
#include <optional>
#include <unordered_map>

#include "data/plugins/Record.hpp"
#include "engine/ecs/World.hpp"
#include "gameplay/save/SaveState.hpp"

// Save-game runtime plumbing — the world/scene half of the
// save layer: reference diffs, the PENDING in-memory layer (the memory of
// unloaded cells), and the save files. The gameplay half (actor
// state capture/apply) lives in gameplay/save/SaveState. A save stays an
// ORDINARY plugin (§5).

namespace data {
class FormDatabase;
class FormTypeRegistry;
}
namespace gameplay {
class GameplayTagRegistry;
}

namespace game {

// Diffs a spawned reference's live state against its resolved
// ReferenceForm and returns a field-level PATCH record (or nullopt when
// nothing changed). Diffed fields:
//  - `cell` — always (a null target = persistent: the follower
//    contract; a different cell = re-homing);
//  - `position`/`rotation` — ACTORS only (their Y is re-derived from the
//    terrain at build; item/static positions never change at runtime, and
//    capturing snapped world Y would double the ground offset on reload);
//  - `scale` — every entity (the ground snap never touches it).
std::optional<data::Record> captureReference(ecs::Entity entity,
                                             const data::FormDatabase& forms);

// The pending save layer: the RUNTIME memory of what changed, per
// reference, captured when a cell unloads (CellLoader::beforeUnload) or
// immediately (item pickups). Looted crates stay looted when their cell
// reloads — no disk involved; a disk save just flushes this plus a
// capture of the still-loaded cells into one ordinary plugin.
class PendingSaveLayer {
public:
    // Captures every (InCell cellEntity) entity's deltas; replaces any
    // previous capture of the same references.
    void captureCell(ecs::World& world, const data::FormDatabase& forms,
                     ecs::Entity cellEntity,
                     const gameplay::GameplayTagRegistry& tags);
    // Captures one entity immediately (the player at save time, an NPC
    // about to despawn).
    void captureEntity(ecs::Entity entity, const data::FormDatabase& forms,
                       const gameplay::GameplayTagRegistry& tags);

    // Marks a reference disabled (picked-up item): its spawn is vetoed
    // (CellLoader::spawnFilter + prefab expansion) and the flush emits
    // enabled = false. For a prefab-derived child (no record in any
    // plugin — a patch would be an orphan), pass the still-alive entity:
    // the layer materializes a full disabled `creates` record instead.
    void disableReference(const core::Guid& referenceId,
                          const data::FormDatabase& forms,
                          ecs::Entity entity = {});
    bool isEnabled(const core::Guid& referenceId) const;

    // The disableReference materialization GENERALIZED (§2.11,
    // docs/FOLLOWERS.md): a RUNTIME-CREATED persistent reference (a
    // follower's grave)
    // becomes a full `creates` ReferenceForm record in this layer. The
    // flush carries it into the disk save like any §5 record; re-resolving
    // on load creates the real reference, and a null `cell` puts it in the
    // persistent set (spawnInitialWorld's pass — the player's own idiom).
    // Callers pick a DETERMINISTIC guid (Guid::combine of the source
    // reference and a namespace) so re-burials never mint a second grave.
    // The caller live-spawns the same ReferenceForm through the Spawner.
    void createReference(const core::Guid& referenceId,
                         const core::Guid& baseForm, const core::Guid& cell,
                         const Vec3& position,
                         const Quat& rotation = { 1.0f, 0.0f, 0.0f, 0.0f });

    // The re-home veto (docs/FOLLOWERS.md). True when this reference's
    // captured patch carries a `cell` diff: its live home differs from the
    // resolved record (recruited follower -> cell 0 / the persistent set,
    // exactly like the player). The cell loader only
    // ever spawns a reference from its AUTHORED cell, so "the patch moves
    // it elsewhere" means "do not respawn it here": the live entity
    // travels with the player. The scene's spawnFilter ANDs this with
    // isEnabled. Derived from the captured patch — no parallel state; a
    // later capture that re-homes it back (dismiss) lifts the veto.
    bool isRehomed(const core::Guid& referenceId) const;

    // Applies any captured instance-field overrides (position/rotation) for
    // this reference onto a freshly (re)spawned entity — the within-session
    // equivalent of re-resolving the reference patch over the authored record.
    // Without this a moved/killed actor reloads at its AUTHORED spawn point
    // (the cell loader spawns the resolved record; only the enabled veto and
    // the actor stats are applied elsewhere). No capture for the reference =>
    // no change. Actors only carry Transform patches today (see captureReference).
    void applyReferenceOverrides(ecs::Entity entity,
                                 const core::Guid& referenceId) const;

    // Materialized saved-actor records for finalizeActorSpawn — valid
    // until the next capture of the same reference. Null stats = this
    // layer holds nothing for that actor.
    bool hasActorState(const core::Guid& referenceId) const;
    gameplay::SavedActorRecords actorState(const core::Guid& referenceId);

    // Starts over from a loaded save: its word on every reference is kept,
    // to be written again by the next save. The resolve has played it
    // already, so it answers none of the queries above; what is captured in
    // this session goes over it, field by field.
    void restartFrom(const data::Plugin& loadedSave);

    // Every record of the layer (reference patches + actor children), over
    // those of the save it started from, deterministically ordered (§8) —
    // the flush the disk save appends.
    vector<data::Record> flush() const;

    void clear();
    u32 trackedCount() const { return static_cast<u32>(entries.size()); }

private:
    struct Entry {
        std::optional<data::Record> referencePatch;
        vector<data::Record> actorRecords; // SavedX children (raw records)
        bool disabled { false };
        // Materialized views (actorState) — rebuilt on demand.
        gameplay::SavedStatsForm stats;
        vector<gameplay::SavedEffectForm> effects;
        vector<gameplay::SavedItemForm> items;
        vector<gameplay::SavedInjuryForm> injuries;
        vector<gameplay::SavedAbilityForm> abilities;
        vector<gameplay::SavedSkillForm> skills;
        vector<gameplay::SavedBountyForm> bounties;
        vector<gameplay::SavedScriptVarForm> scriptVars;
        bool materialized { false };
    };
    Entry& entryFor(const core::Guid& referenceId);

    std::unordered_map<core::Guid, Entry> entries;
    // The loaded save's own records, by reference (restartFrom).
    struct Loaded {
        std::optional<data::Record> reference;
        vector<data::Record> actorRecords;
    };
    std::unordered_map<core::Guid, Loaded> loaded;
};

// --- Save files. A slot = saves/<name>.toml next to the exe — a
// save file IS a plugin file (writePluginToml/parsePluginToml); the
// binary cooked path is a future option (the cooker already knows the
// save form types).
std::filesystem::path savesDirectory();
std::filesystem::path savePath(const str& slot);
struct SaveSlotInfo {
    str name;
    str timestamp; // "YYYY-MM-DD HH:MM" local time, for the list screen
};
vector<SaveSlotInfo> listSaveSlots(); // newest first
// The disk write is split so the frame never blocks on it.
// serializeSave is PURE (worker-safe: touches only its arguments);
// writeSaveText does the file IO ATOMICALLY — saves/<slot>.toml.tmp then
// rename over the final path, so a killed process never leaves a
// truncated save. writeSave stays the synchronous composition of the two
// (tests / one-shot tools).
str serializeSave(const data::Plugin& plugin,
                  const data::FormTypeRegistry& types);
bool writeSaveText(const str& slot, const str& text);
bool writeSave(const str& slot, const data::Plugin& plugin,
               const data::FormTypeRegistry& types);

// The single-flight save gate — at most ONE async save in flight.
// A request while busy remembers the LAST slot (F5 spam = last wins, no
// queue growth); the completion pump relaunches it with a FRESH capture.
// Pure state machine (main thread only) so it doctests headless.
class SaveFlightGate {
public:
    // true = start this save now (the gate is yours until onComplete);
    // false = one is in flight — the slot is remembered instead.
    bool requestStart(const str& slot);
    // The in-flight save finished: the gate reopens; returns the deferred
    // slot to relaunch (nullopt when none was requested meanwhile).
    std::optional<str> onComplete();
    bool busy() const { return inFlight; }

private:
    bool inFlight { false };
    std::optional<str> deferred;
};
std::optional<data::Plugin> readSave(const str& slot,
                                     const data::FormTypeRegistry& types);

} // namespace game
