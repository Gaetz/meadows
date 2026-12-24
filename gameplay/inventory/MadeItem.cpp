#include "gameplay/inventory/MadeItem.hpp"

#include <format>
#include <set>
#include <variant>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/RecordDiff.hpp"
#include "engine/core/Log.hpp"
#include "engine/reflect/Fields.hpp"

namespace gameplay {

core::Guid madeItemId(const core::Guid& place, u32 index) {
    constexpr u64 kMade = 0x6d6164656974656dull; // "madeitem"
    return core::Guid::combine(place, core::Guid { kMade, index + 1ull });
}

const data::ItemForm* makeItem(data::FormDatabase& forms,
                               const data::FormTypeRegistry& types,
                               const core::Guid& base, const core::Guid& id,
                               const ItemFields& own) {
    if (const auto* made = forms.find<data::ItemForm>(id)) {
        return made;
    }
    const auto* source = forms.find<data::ItemForm>(base);
    if (!source || !id.isValid()) {
        LOG_ERROR("makeItem: {} is not an item", base.toString());
        return nullptr;
    }
    const reflect::TypeInfo& type = *forms.typeOf(forms.handleOf(base));
    uptr<data::Form> form = types.instantiate(type.id);
    if (!form) {
        LOG_ERROR("makeItem: type {} cannot be made", type.name);
        return nullptr;
    }
    reflect::copyFields(type, source, form.get());
    for (const auto& [fieldId, value] : own) {
        const reflect::FieldInfo* field = type.findField(fieldId);
        if (!field || !field->set(form.get(), value)) {
            LOG_ERROR("makeItem: {} has no such field ({:08x})", type.name,
                      fieldId);
            return nullptr;
        }
    }
    auto* item = static_cast<data::ItemForm*>(form.get());
    item->id = id;
    item->madeFrom = authoredItemOf(forms, base);
    // Unlike the base's: an editorId finds ONE form. For the logs only, the
    // player reads displayName.
    item->editorId =
        std::format("{}#{}", source->editorId, id.toString().substr(0, 8));
    return static_cast<const data::ItemForm*>(
        forms.get(forms.add(std::move(form), type)));
}

core::Guid authoredItemOf(const data::FormDatabase& forms,
                          const core::Guid& item) {
    const auto* form = forms.find<data::ItemForm>(item);
    return form && form->madeFrom.isValid() ? form->madeFrom : item;
}

void appendMadeItems(const data::FormDatabase& forms,
                     vector<data::Record>& records) {
    static const u32 kId = core::fnv1a("id");
    std::set<core::Guid> known; // written already, by whoever
    for (const data::Record& record : records) {
        if (record.creates) {
            known.insert(record.formId);
        }
    }
    // Ordered: the file must not depend on a hash map's walk.
    std::set<core::Guid> wanted;
    const auto namesOf = [&](const data::Record& record) {
        for (const auto& [fieldId, value] : record.fields) {
            const auto* guid = std::get_if<core::Guid>(&value);
            if (!guid || known.contains(*guid)) {
                continue;
            }
            const auto* item = forms.find<data::ItemForm>(*guid);
            if (item && item->madeFrom.isValid()) {
                wanted.insert(*guid);
            }
        }
    };
    for (const data::Record& record : records) {
        namesOf(record);
    }
    while (!wanted.empty()) {
        const core::Guid id = *wanted.begin();
        wanted.erase(wanted.begin());
        known.insert(id);
        const data::FormHandle handle = forms.handleOf(id);
        data::Record record;
        record.formId = id;
        record.typeId = forms.typeOf(handle)->id;
        record.creates = true;
        // Every field, the defaults too: a default changed by a later
        // version of the game must not change an item already found.
        data::diffToRecord(*forms.typeOf(handle), forms.get(handle), nullptr,
                           record, /*includeInherited=*/true);
        record.fields.erase(kId); // the record's own identity
        namesOf(record);
        records.push_back(std::move(record));
    }
}

} // namespace gameplay
