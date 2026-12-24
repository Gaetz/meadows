#include <doctest/doctest.h>

#include <algorithm>

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/reflect/Fields.hpp"
#include "game/SaveGame.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/inventory/MadeItem.hpp"
#include "gameplay/save/SaveForms.hpp"
#include "gameplay/save/SaveState.hpp"

// Items with an existence of their own (gameplay/inventory/MadeItem.hpp).

namespace {

core::Guid guid(const char* text) { return *core::Guid::fromString(text); }

const core::Guid kSword = guid("40000000-0000-4000-8000-0000000000b1");
const core::Guid kArrow = guid("40000000-0000-4000-8000-0000000000b2");
const core::Guid kChest = guid("40000000-0000-4000-8000-0000000000b3");
const core::Guid kActor = guid("40000000-0000-4000-8000-0000000000b4");

constexpr const char* kItemsToml = R"([plugin]
id = "40000000-0000-4000-8000-0000000000b0"
name = "items"

[[records]]
form = "40000000-0000-4000-8000-0000000000b1"
type = "WeaponForm"
new = true
[records.fields]
editorId = "IronSword"
displayName = "Iron sword"
damage = 12.0
weight = 3.0

[[records]]
form = "40000000-0000-4000-8000-0000000000b2"
type = "MiscItemForm"
new = true
[records.fields]
editorId = "Arrow"
)";

struct Items {
    data::FormTypeRegistry types;
    data::Plugin plugin;
    data::FormDatabase forms;

    Items() {
        data::registerCoreFormTypes(types);
        gameplay::registerSaveFormTypes(types);
        plugin = *data::parsePluginToml(kItemsToml, types, "items");
        data::resolve({ &plugin }, types, forms);
    }
    static u32 field(const char* name) {
        return reflect::fieldId(data::WeaponForm::staticTypeInfo(), name);
    }
};

data::Record carried(const core::Guid& item) {
    gameplay::SavedItemForm row;
    row.parent = kActor;
    row.item = item;
    row.count = 1;
    return gameplay::createRecord(row, core::Guid::combine(kActor, item));
}

} // namespace

TEST_CASE("a made item is a form of its own over its base") {
    Items w;
    const core::Guid id = gameplay::madeItemId(kChest, 0);
    const data::ItemForm* made =
        gameplay::makeItem(w.forms, w.types, kSword, id,
                           { { Items::field("damage"), 17.5f },
                             { Items::field("weight"), 2.5f } });
    REQUIRE(made != nullptr);
    // Found like any weapon, the rest taken from the base, the base intact.
    const auto* weapon = w.forms.find<data::WeaponForm>(id);
    REQUIRE(weapon != nullptr);
    CHECK(weapon->damage == 17.5f);
    CHECK(weapon->weight == 2.5f);
    CHECK(weapon->displayName == "Iron sword");
    CHECK(weapon->madeFrom == kSword);
    CHECK(weapon->editorId != "IronSword");
    CHECK(w.forms.find<data::WeaponForm>(kSword)->damage == 12.0f);
    CHECK(gameplay::authoredItemOf(w.forms, id) == kSword);
    CHECK(gameplay::authoredItemOf(w.forms, kSword) == kSword);

    // Two of them do not stack with each other nor with the base.
    const core::Guid other = gameplay::madeItemId(kChest, 1);
    CHECK(other != id);
    REQUIRE(gameplay::makeItem(w.forms, w.types, kSword, other, {}));
    gameplay::Inventory bag;
    for (const core::Guid& item : { kSword, id, other, kSword }) {
        gameplay::addItem(bag, item);
    }
    CHECK(bag.items.size() == 3);

    // Made from a made one: the authored form behind both.
    const core::Guid third = gameplay::madeItemId(kChest, 2);
    const auto* again = gameplay::makeItem(w.forms, w.types, id, third, {});
    REQUIRE(again != nullptr);
    CHECK(again->madeFrom == kSword);
    CHECK(static_cast<const data::WeaponForm*>(again)->damage == 17.5f);
}

TEST_CASE("making an item twice gives the first, a wrong ask gives none") {
    Items w;
    const core::Guid id = gameplay::madeItemId(kChest, 0);
    CHECK(gameplay::madeItemId(kChest, 0) == id); // the place decides
    const auto* first = gameplay::makeItem(
        w.forms, w.types, kSword, id, { { Items::field("damage"), 20.0f } });
    const u32 count = w.forms.count();
    CHECK(gameplay::makeItem(w.forms, w.types, kSword, id,
                             { { Items::field("damage"), 99.0f } }) == first);
    CHECK(w.forms.count() == count);
    CHECK(w.forms.find<data::WeaponForm>(id)->damage == 20.0f);

    const core::Guid none = gameplay::madeItemId(kChest, 7);
    CHECK(gameplay::makeItem(w.forms, w.types, kChest, none, {}) == nullptr);
    CHECK(gameplay::makeItem(w.forms, w.types, kSword, none,
                             { { 0x1234u, 1.0f } }) == nullptr);
    CHECK_FALSE(w.forms.handleOf(none).isValid());
}

TEST_CASE("a save carries the made items somebody holds, and only them") {
    Items w;
    const core::Guid held = gameplay::madeItemId(kChest, 0);
    const core::Guid left = gameplay::madeItemId(kChest, 1);
    const core::Guid quiver = gameplay::madeItemId(kChest, 2);
    REQUIRE(gameplay::makeItem(w.forms, w.types, kArrow, quiver, {}));
    // A made bow that shoots made arrows: both must follow.
    REQUIRE(gameplay::makeItem(w.forms, w.types, kSword, held,
                               { { Items::field("damage"), 21.0f },
                                 { Items::field("ammo"), quiver } }));
    REQUIRE(gameplay::makeItem(w.forms, w.types, kSword, left, {}));

    vector<data::Record> records { carried(kSword), carried(held),
                                   carried(held) };
    gameplay::appendMadeItems(w.forms, records);
    CHECK(records.size() == 5);
    const auto writes = [&](const core::Guid& id) {
        return std::count_if(records.begin(), records.end(),
                             [&](const data::Record& r) {
                                 return r.creates && r.formId == id;
                             });
    };
    CHECK(writes(held) == 1);
    CHECK(writes(quiver) == 1);
    CHECK(writes(left) == 0);

    // The file, then a session that never saw the chest.
    data::Plugin save;
    save.id = guid("40000000-0000-4000-8000-0000000000bf");
    save.name = "save";
    save.records = records;
    const auto parsed = data::parsePluginToml(
        game::serializeSave(save, w.types), w.types, "save");
    REQUIRE(parsed.has_value());
    data::FormDatabase later;
    data::resolve({ &w.plugin, &*parsed }, w.types, later);
    const auto* weapon = later.find<data::WeaponForm>(held);
    REQUIRE(weapon != nullptr);
    CHECK(weapon->damage == 21.0f);
    CHECK(weapon->weight == 3.0f); // inherited fields are written too
    CHECK(weapon->madeFrom == kSword);
    CHECK(weapon->ammo == quiver);
    CHECK(later.find<data::ItemForm>(quiver) != nullptr);

    // The chest generated again gives back the saved sword, and a second
    // save writes the same thing.
    CHECK(gameplay::makeItem(later, w.types, kSword, held, {}) == weapon);
    vector<data::Record> second { carried(kSword), carried(held),
                                  carried(held) };
    gameplay::appendMadeItems(later, second);
    save.records = second;
    const str once = game::serializeSave(save, w.types);
    save.records = records;
    CHECK(once == game::serializeSave(save, w.types));
}
