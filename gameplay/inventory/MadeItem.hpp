#pragma once

#include <utility>

#include "data/forms/CoreForms.hpp"
#include "data/plugins/Record.hpp"
#include "engine/reflect/Reflect.hpp"

namespace data {
class FormDatabase;
class FormTypeRegistry;
}

// Items with an existence of their own: a sword found in one chest, with its
// own edge, its own wear, its own name (docs/ARCHITECTURE.md §2).
//
// An item in a bag, in a hand or on the ground is the guid of a Form, and so
// is a made one: it IS a Form, created at runtime from a base (CLAUDE.md
// §2.2), so every system that reads an item reads it with no special path.
// Two made items never stack, having two guids.

namespace gameplay {

// The fields a made item does not take from its base, by field id
// (reflect::fieldId).
using ItemFields = vector<std::pair<u32, reflect::Value>>;

// The guid of the `index`-th item made at `place` (a chest's reference, a
// dungeon, a quest): the same world makes the same items (CLAUDE.md §2.5).
core::Guid madeItemId(const core::Guid& place, u32 index);

// Makes the item, or returns the one that already carries `id`: a chest
// generated again finds what the save brought back, as the player left it.
// The base may itself be a made item; `madeFrom` then names the authored form
// they both come from. nullptr = `base` is not an item, or a field is not one
// of its type's.
// Adds a Form: not during a walk over the database.
const data::ItemForm* makeItem(data::FormDatabase& forms,
                               const data::FormTypeRegistry& types,
                               const core::Guid& base, const core::Guid& id,
                               const ItemFields& own);

// The authored form behind an item: `item` itself when it was not made.
core::Guid authoredItemOf(const data::FormDatabase& forms,
                          const core::Guid& item);

// A save's records name items by guid. Appends the whole record of every made
// item they name (and of the made items those name), so the save file stands
// alone: an item is kept as long as somebody or something holds it.
void appendMadeItems(const data::FormDatabase& forms,
                     vector<data::Record>& records);

} // namespace gameplay
