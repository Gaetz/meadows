#include "game/SaveGame.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>

#include "data/forms/FormDatabase.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/core/Log.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/reflect/Fields.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/inventory/Inventory.hpp" // grave capture gate
#include "world/scene/Components.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace game {

namespace {

// Builds a full `creates` ReferenceForm record from a live entity (the
// prefab-derived-child path — those references exist in no plugin).
std::optional<data::Record> materializeReference(
    ecs::Entity entity, const data::FormDatabase& forms, bool enabled) {
    const auto& refId = entity.get<world::RefId>();
    world::ReferenceForm derived;
    derived.id = refId.referenceId;
    if (const data::Form* base = forms.get(refId.base)) {
        derived.baseForm = base->id;
    }
    if (refId.cell.isValid()) {
        if (const data::Form* cell = forms.get(refId.cell)) {
            derived.cell = cell->id;
        }
    }
    if (entity.has<world::Transform>()) {
        const auto& transform = entity.get<world::Transform>();
        derived.position = transform.position;
        derived.rotation = transform.rotation;
        derived.scale = transform.scale;
    }
    derived.enabled = enabled;
    data::Record record = gameplay::createRecord(derived, derived.id);
    if (!enabled) {
        // createRecord drops default-equal fields; enabled=false differs
        // from the default so it is already carried — this is just belt
        // and braces for a default change.
        record.fields.emplace(
            reflect::fieldId(world::ReferenceForm::staticTypeInfo(), "enabled"),
            reflect::Value { false });
    }
    return record;
}

} // namespace

std::optional<data::Record> captureReference(ecs::Entity entity,
                                             const data::FormDatabase& forms) {
    if (!entity.is_alive() || !entity.has<world::RefId>()) {
        return std::nullopt;
    }
    const auto& refId = entity.get<world::RefId>();
    const auto* reference =
        forms.find<world::ReferenceForm>(refId.referenceId);
    if (!reference) {
        // A prefab-derived child: no plugin creates its record, so a
        // patch would be an orphan the resolver drops. Materialize it as
        // a FULL `creates` record under its deterministic derived guid —
        // the Spawner's expansion steps aside when the record exists.
        return materializeReference(entity, forms, /*enabled=*/true);
    }
    const reflect::TypeInfo& type = world::ReferenceForm::staticTypeInfo();

    data::Record record;
    record.formId = refId.referenceId;
    record.typeId = type.id;
    record.creates = false;

    // Cell: the entity's current home vs the resolved record.
    core::Guid liveCell {};
    if (refId.cell.isValid()) {
        if (const data::Form* cellForm = forms.get(refId.cell)) {
            liveCell = cellForm->id;
        }
    }
    if (liveCell != reference->cell) {
        record.fields.emplace(reflect::fieldId(type, "cell"),
                              reflect::Value { liveCell });
    }

    // Position/rotation: actors only (see header note — capturing a
    // ground-snapped item/static Y would double the offset on reload)...
    if (entity.has<world::ActorMarker>() &&
        entity.has<world::Transform>()) {
        const auto& transform = entity.get<world::Transform>();
        if (transform.position != reference->position) {
            record.fields.emplace(reflect::fieldId(type, "position"),
                                  reflect::Value { transform.position });
        }
        if (transform.rotation != reference->rotation) {
            record.fields.emplace(reflect::fieldId(type, "rotation"),
                                  reflect::Value { transform.rotation });
        }
    }
    // ...and props a spirit displaced (a seized rock): Y goes in as the
    // offset over the ground, which is what the snap adds back.
    if (entity.has<world::Displaced>() && entity.has<world::Transform>()) {
        const auto& transform = entity.get<world::Transform>();
        const Vec3 snapped { transform.position.x,
                             entity.get<world::Displaced>().groundOffsetY,
                             transform.position.z };
        if (snapped != reference->position) {
            record.fields.emplace(reflect::fieldId(type, "position"),
                                  reflect::Value { snapped });
        }
        if (transform.rotation != reference->rotation) {
            record.fields.emplace(reflect::fieldId(type, "rotation"),
                                  reflect::Value { transform.rotation });
        }
    }
    // Scale: every entity — the ground snap never touches it, so the diff
    // is snap-safe, and the materialize path already carries it (without
    // this diff, a scale change on an existing reference is silently lost).
    if (entity.has<world::Transform>()) {
        const auto& transform = entity.get<world::Transform>();
        if (transform.scale != reference->scale) {
            record.fields.emplace(reflect::fieldId(type, "scale"),
                                  reflect::Value { transform.scale });
        }
    }

    if (record.fields.empty()) {
        return std::nullopt;
    }
    return record;
}

// --- PendingSaveLayer ---------------------------------------------------------------

PendingSaveLayer::Entry& PendingSaveLayer::entryFor(
    const core::Guid& referenceId) {
    return entries[referenceId];
}

void PendingSaveLayer::captureEntity(ecs::Entity entity,
                                     const data::FormDatabase& forms,
                                     const gameplay::GameplayTagRegistry& tags) {
    if (!entity.is_alive() || !entity.has<world::RefId>()) {
        return;
    }
    const core::Guid refGuid = entity.get<world::RefId>().referenceId;
    if (!refGuid.isValid()) {
        return; // prefab-derived child without identity
    }
    Entry& entry = entryFor(refGuid);
    entry.referencePatch = captureReference(entity, forms);
    entry.materialized = false;
    entry.actorRecords.clear();
    // An Inventory-only entity — a grave —
    // captures too. captureActor skips every missing component and still
    // emits the SavedStatsForm sentinel + the SavedItemForm rows, so the
    // grave's content survives the flush/re-resolve round trip.
    if (entity.has<gameplay::AbilitySystem>() ||
        entity.has<gameplay::Inventory>()) {
        entry.actorRecords = gameplay::captureActor(entity, refGuid, tags);
    }
    if (!entry.referencePatch && entry.actorRecords.empty() &&
        !entry.disabled) {
        entries.erase(refGuid); // nothing worth remembering
    }
}

void PendingSaveLayer::captureCell(ecs::World& world,
                                   const data::FormDatabase& forms,
                                   ecs::Entity cellEntity,
                                   const gameplay::GameplayTagRegistry& tags) {
    // Unload-time event — building the query here is fine (never per
    // frame). Collect first: captureEntity mutates no structure, but keep
    // the iteration read-only anyway.
    vector<ecs::Entity> members;
    world.handle()
        .query_builder<const world::RefId>()
        .with<ecs::InCell>(cellEntity)
        .build()
        .each([&](flecs::entity e, const world::RefId&) {
            members.push_back(ecs::Entity { e });
        });
    for (ecs::Entity entity : members) {
        captureEntity(entity, forms, tags);
    }
}

void PendingSaveLayer::disableReference(const core::Guid& referenceId,
                                        const data::FormDatabase& forms,
                                        ecs::Entity entity) {
    Entry& entry = entryFor(referenceId);
    entry.disabled = true;
    if (!forms.find<world::ReferenceForm>(referenceId) &&
        entity.is_alive() && entity.has<world::RefId>()) {
        // Prefab-derived child: materialize the full disabled record (a
        // patch to a record no plugin creates is dropped as an orphan).
        if (auto record =
                materializeReference(entity, forms, /*enabled=*/false)) {
            entry.referencePatch = std::move(*record);
            return;
        }
    }
    data::Record patch;
    patch.formId = referenceId;
    patch.typeId = world::ReferenceForm::staticTypeInfo().id;
    patch.creates = false;
    patch.fields.emplace(
        reflect::fieldId(world::ReferenceForm::staticTypeInfo(), "enabled"),
        reflect::Value { false });
    entry.referencePatch = std::move(patch);
}

void PendingSaveLayer::createReference(const core::Guid& referenceId,
                                       const core::Guid& baseForm,
                                       const core::Guid& cell,
                                       const Vec3& position,
                                       const Quat& rotation) {
    // The materializeReference idiom without a live entity —
    // build the full ReferenceForm and diff it into a `creates` record
    // (createRecord drops default-equal fields; a null cell therefore
    // resolves back to the persistent set). Idempotent per guid: a second
    // call simply rewrites the same record.
    world::ReferenceForm created;
    created.id = referenceId;
    created.baseForm = baseForm;
    created.cell = cell;
    created.position = position;
    created.rotation = rotation;
    Entry& entry = entryFor(referenceId);
    entry.disabled = false;
    entry.referencePatch = gameplay::createRecord(created, created.id);
}

bool PendingSaveLayer::isEnabled(const core::Guid& referenceId) const {
    const auto it = entries.find(referenceId);
    return it == entries.end() || !it->second.disabled;
}

bool PendingSaveLayer::isRehomed(const core::Guid& referenceId) const {
    // Read the answer off the captured patch itself — a
    // `cell` diff means the reference lives somewhere else now (see the
    // header). No parallel state to keep in sync with captureEntity; a
    // later capture that homes it back (dismiss) lifts the veto.
    const auto it = entries.find(referenceId);
    if (it == entries.end() || !it->second.referencePatch) {
        return false;
    }
    const u32 cellFieldId =
        reflect::fieldId(world::ReferenceForm::staticTypeInfo(), "cell");
    return it->second.referencePatch->fields.contains(cellFieldId);
}

void PendingSaveLayer::applyReferenceOverrides(
    ecs::Entity entity, const core::Guid& referenceId) const {
    const auto it = entries.find(referenceId);
    if (it == entries.end() || !it->second.referencePatch ||
        !entity.is_alive() || !entity.has<world::Transform>()) {
        return;
    }
    const data::Record& patch = *it->second.referencePatch;
    const reflect::TypeInfo& type = world::ReferenceForm::staticTypeInfo();
    auto& transform = entity.get_mut<world::Transform>();
    if (const reflect::FieldInfo* field = type.findField("position")) {
        if (const auto f = patch.fields.find(field->id);
            f != patch.fields.end()) {
            if (const Vec3* p = std::get_if<Vec3>(&f->second)) {
                transform.position = *p;
            }
        }
    }
    if (const reflect::FieldInfo* field = type.findField("rotation")) {
        if (const auto f = patch.fields.find(field->id);
            f != patch.fields.end()) {
            if (const Quat* q = std::get_if<Quat>(&f->second)) {
                transform.rotation = *q;
            }
        }
    }
    if (const reflect::FieldInfo* field = type.findField("scale")) {
        if (const auto f = patch.fields.find(field->id);
            f != patch.fields.end()) {
            if (const Vec3* s = std::get_if<Vec3>(&f->second)) {
                transform.scale = *s;
            }
        }
    }
}

bool PendingSaveLayer::hasActorState(const core::Guid& referenceId) const {
    const auto it = entries.find(referenceId);
    return it != entries.end() && !it->second.actorRecords.empty();
}

gameplay::SavedActorRecords PendingSaveLayer::actorState(
    const core::Guid& referenceId) {
    gameplay::SavedActorRecords saved;
    const auto it = entries.find(referenceId);
    if (it == entries.end()) {
        return saved;
    }
    Entry& entry = it->second;
    if (!entry.materialized) {
        entry.effects.clear();
        entry.items.clear();
        entry.injuries.clear();
        entry.abilities.clear();
        entry.skills.clear();
        entry.bounties.clear();
        entry.scriptVars.clear();
        bool hasStats = false;
        for (const data::Record& record : entry.actorRecords) {
            if (record.typeId ==
                gameplay::SavedStatsForm::staticTypeInfo().id) {
                entry.stats =
                    gameplay::formFromRecord<gameplay::SavedStatsForm>(
                        record);
                hasStats = true;
            } else if (record.typeId ==
                       gameplay::SavedEffectForm::staticTypeInfo().id) {
                entry.effects.push_back(
                    gameplay::formFromRecord<gameplay::SavedEffectForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedItemForm::staticTypeInfo().id) {
                entry.items.push_back(
                    gameplay::formFromRecord<gameplay::SavedItemForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedInjuryForm::staticTypeInfo().id) {
                entry.injuries.push_back(
                    gameplay::formFromRecord<gameplay::SavedInjuryForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedAbilityForm::staticTypeInfo().id) {
                entry.abilities.push_back(
                    gameplay::formFromRecord<gameplay::SavedAbilityForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedSkillForm::staticTypeInfo().id) {
                entry.skills.push_back(
                    gameplay::formFromRecord<gameplay::SavedSkillForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedBountyForm::staticTypeInfo().id) {
                entry.bounties.push_back(
                    gameplay::formFromRecord<gameplay::SavedBountyForm>(
                        record));
            } else if (record.typeId ==
                       gameplay::SavedScriptVarForm::staticTypeInfo()
                           .id) {
                entry.scriptVars.push_back(
                    gameplay::formFromRecord<
                        gameplay::SavedScriptVarForm>(record));
            }
        }
        entry.materialized = hasStats;
    }
    if (entry.materialized) {
        saved.stats = &entry.stats;
        for (const auto& effect : entry.effects) {
            saved.effects.push_back(&effect);
        }
        for (const auto& item : entry.items) {
            saved.items.push_back(&item);
        }
        for (const auto& injury : entry.injuries) {
            saved.injuries.push_back(&injury);
        }
        for (const auto& ability : entry.abilities) {
            saved.abilities.push_back(&ability);
        }
        for (const auto& skill : entry.skills) {
            saved.skills.push_back(&skill);
        }
        for (const auto& bounty : entry.bounties) {
            saved.bounties.push_back(&bounty);
        }
        for (const auto& var : entry.scriptVars) {
            saved.scriptVars.push_back(&var);
        }
    }
    return saved;
}

namespace {

// The actor a child record belongs to; nullopt = not an actor's record (the
// quest log, the clock: the scene writes those afresh at every save).
std::optional<core::Guid> actorOf(const data::Record& record) {
    static const u32 kChildTypes[] = {
        gameplay::SavedStatsForm::staticTypeInfo().id,
        gameplay::SavedEffectForm::staticTypeInfo().id,
        gameplay::SavedItemForm::staticTypeInfo().id,
        gameplay::SavedInjuryForm::staticTypeInfo().id,
        gameplay::SavedAbilityForm::staticTypeInfo().id,
        gameplay::SavedSkillForm::staticTypeInfo().id,
        gameplay::SavedBountyForm::staticTypeInfo().id,
        gameplay::SavedScriptVarForm::staticTypeInfo().id,
    };
    static const u32 kParent = core::fnv1a("parent");
    if (std::find(std::begin(kChildTypes), std::end(kChildTypes),
                  record.typeId) == std::end(kChildTypes)) {
        return std::nullopt;
    }
    const auto field = record.fields.find(kParent);
    if (field == record.fields.end()) {
        return std::nullopt;
    }
    const auto* parent = std::get_if<core::Guid>(&field->second);
    return parent ? std::optional { *parent } : std::nullopt;
}

} // namespace

void PendingSaveLayer::restartFrom(const data::Plugin& loadedSave) {
    clear();
    for (const data::Record& record : loadedSave.records) {
        if (record.typeId == world::ReferenceForm::staticTypeInfo().id) {
            loaded[record.formId].reference = record;
        } else if (const auto actor = actorOf(record)) {
            loaded[*actor].actorRecords.push_back(record);
        }
    }
}

vector<data::Record> PendingSaveLayer::flush() const {
    // Deterministic order (§8): by reference guid, patches first.
    std::set<core::Guid> keys;
    for (const auto& [key, entry] : entries) {
        keys.insert(key);
    }
    for (const auto& [key, before] : loaded) {
        keys.insert(key);
    }
    static const Loaded kNothing;
    static const Entry kUntouched;
    vector<data::Record> records;
    for (const core::Guid& key : keys) {
        const auto then = loaded.find(key);
        const auto now = entries.find(key);
        const Loaded& before = then != loaded.end() ? then->second : kNothing;
        const Entry& entry = now != entries.end() ? now->second : kUntouched;
        // The session's patch says what differs from the RESOLVED reference,
        // the loaded save included: what it leaves out still stands.
        if (entry.referencePatch && entry.referencePatch->creates) {
            records.push_back(*entry.referencePatch);
        } else if (before.reference) {
            data::Record merged = *before.reference;
            if (entry.referencePatch) {
                for (const auto& [fieldId, value] :
                     entry.referencePatch->fields) {
                    merged.fields.insert_or_assign(fieldId, value);
                }
            }
            records.push_back(std::move(merged));
        } else if (entry.referencePatch) {
            records.push_back(*entry.referencePatch);
        }
        // An actor is captured whole: his new rows replace the old ones.
        const vector<data::Record>& rows = entry.actorRecords.empty()
                                               ? before.actorRecords
                                               : entry.actorRecords;
        records.insert(records.end(), rows.begin(), rows.end());
    }
    return records;
}

void PendingSaveLayer::clear() {
    entries.clear();
    loaded.clear();
}

// --- Save files ---------------------------------------------------------------------

std::filesystem::path savesDirectory() {
    return platform::executableDir() / "saves";
}

std::filesystem::path savePath(const str& slot) {
    return savesDirectory() / (slot + ".toml");
}

vector<SaveSlotInfo> listSaveSlots() {
    struct Slot {
        str name;
        std::filesystem::file_time_type time;
    };
    vector<Slot> slots;
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator { savesDirectory(), ec }) {
        if (!entry.is_regular_file() ||
            entry.path().extension() != ".toml") {
            continue;
        }
        slots.push_back({ entry.path().stem().string(),
                          entry.last_write_time(ec) });
    }
    std::sort(slots.begin(), slots.end(),
              [](const Slot& a, const Slot& b) { return a.time > b.time; });
    vector<SaveSlotInfo> infos;
    infos.reserve(slots.size());
    for (Slot& slot : slots) {
        str stamp;
        // std::chrono::clock_cast is unimplemented in Apple's libc++, so the
        // file clock is rebased on the system clock by shifting through both
        // clocks' "now" (the portable idiom). Sub-second drift only — this
        // timestamp is display-only, for the save-slot list.
        const auto system =
            std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                slot.time - std::filesystem::file_time_type::clock::now() +
                std::chrono::system_clock::now());
        const std::time_t t = std::chrono::system_clock::to_time_t(system);
        // platform::localTime — localtime_s is MSVC-only (glibc
        // has localtime_r with reversed arguments).
        const std::tm local = platform::localTime(t);
        char buffer[24];
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local);
        stamp = buffer;
        infos.push_back({ std::move(slot.name), std::move(stamp) });
    }
    return infos;
}

str serializeSave(const data::Plugin& plugin,
                  const data::FormTypeRegistry& types) {
    // Pure — this is the seam the async save runs on a worker.
    return data::writePluginToml(plugin, types);
}

bool writeSaveText(const str& slot, const str& text) {
    std::error_code ec;
    std::filesystem::create_directories(savesDirectory(), ec);
    const std::filesystem::path target = savePath(slot);
    std::filesystem::path tmp = target;
    tmp += ".tmp"; // saves/<slot>.toml.tmp
    std::ofstream out { tmp, std::ios::binary };
    if (!out) {
        LOG_ERROR("save: cannot write {}", tmp.string());
        return false;
    }
    out << text;
    out.close(); // flush BEFORE the publish — the rename is the commit
    if (out.fail()) {
        LOG_ERROR("save: write failed for {}", tmp.string());
        std::filesystem::remove(tmp, ec);
        return false;
    }
    // Atomic publish. std::filesystem::rename replaces an existing target
    // on POSIX; on Windows it can refuse when the target exists — fall
    // back to remove + rename (a crash between the two loses only the OLD
    // file while the new one is complete in .tmp).
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::error_code removeEc;
        std::filesystem::remove(target, removeEc);
        ec.clear();
        std::filesystem::rename(tmp, target, ec);
        if (ec) {
            LOG_ERROR("save: cannot publish {} ({})", target.string(),
                      ec.message());
            std::filesystem::remove(tmp, removeEc);
            return false;
        }
    }
    return true;
}

bool writeSave(const str& slot, const data::Plugin& plugin,
               const data::FormTypeRegistry& types) {
    if (!writeSaveText(slot, serializeSave(plugin, types))) {
        return false;
    }
    LOG_INFO("Saved: {} ({} records)", savePath(slot).string(),
             plugin.records.size());
    return true;
}

// --- SaveFlightGate ---------------------------------------------------------------

bool SaveFlightGate::requestStart(const str& slot) {
    if (inFlight) {
        deferred = slot; // last wins — F5 spam never grows a queue
        return false;
    }
    inFlight = true;
    return true;
}

std::optional<str> SaveFlightGate::onComplete() {
    inFlight = false;
    std::optional<str> next;
    std::swap(next, deferred);
    return next;
}

std::optional<data::Plugin> readSave(const str& slot,
                                     const data::FormTypeRegistry& types) {
    std::ifstream in { savePath(slot), std::ios::binary };
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << in.rdbuf();
    auto parsed = data::parsePluginToml(text.str(), types, slot);
    if (!parsed) {
        // A corrupt save says WHY it will not load.
        LOG_ERROR("save '{}' unreadable: {}", slot, parsed.error());
        return std::nullopt;
    }
    return std::move(*parsed);
}

} // namespace game
