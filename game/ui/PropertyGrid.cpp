#include "game/ui/PropertyGrid.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sstream>

#include <imgui.h>

#include "engine/reflect/Visit.hpp"
#include "game/ui/EventPicker.hpp"
#include "game/ui/FieldWidgets.hpp"
#include "game/ui/FormPicker.hpp"
#include "game/ui/Keywords.hpp"

namespace game {

// (valueToString / valueFromString live in engine/reflect/ValueText —
// the CSV importer, the console and this grid share one codec.)

const char* rangeFormat(const reflect::FieldRange& range,
                        const char* fallback) {
    static constexpr const char* kFixed[] = { "%.0f", "%.1f", "%.2f", "%.3f",
                                              "%.4f", "%.5f", "%.6f" };
    if (range.decimals < 0 ||
        range.decimals >= static_cast<i8>(std::size(kFixed))) {
        return fallback;
    }
    return kFixed[range.decimals];
}

namespace {

// A ranged numeric field draws as a slider over its reflected interval;
// the drag box stays for the unbounded ones. Both grids share these.
bool rangedFloat(f32& v, const reflect::FieldRange& range) {
    return ImGui::SliderFloat(
        "##v", &v, range.lo, range.hi, rangeFormat(range, "%.4g"),
        range.logarithmic ? ImGuiSliderFlags_Logarithmic : 0);
}
bool rangedInt(i32& v, const reflect::FieldRange& range) {
    return ImGui::SliderInt("##v", &v, static_cast<int>(range.lo),
                            static_cast<int>(range.hi));
}

} // namespace

namespace {

bool isColour(const str& field);

// The widget of one field, in the current cell. True when it was committed.
bool drawFieldWidget(data::EditSession& session, const core::Guid& id,
                     const data::Form* form, const reflect::TypeInfo* type,
                     const reflect::FieldInfo& field) {
    bool committed = false;
    ImGui::PushID(static_cast<int>(field.id));
    ImGui::SetNextItemWidth(-1.0f);
    const reflect::Value current = field.get(form);
    const auto commit = [&](const reflect::Value& value) {
        if (session.setField(id, field.id, value)) {
            committed = true;
        }
    };
    // Commit a numeric/vector widget only once editing ends (one undo step).
    const auto commitOnDeactivate = [&](const reflect::Value& value) {
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            commit(value);
        }
    };
    // Str and Guid share the FieldWidgets text core (one active-edit
    // cache for the whole editor); parse on deactivate (bad guids are
    // dropped silently).
    const auto drawText = [&] {
        str edited;
        if (rawTextField(id, field.id, "##v", valueToString(current),
                         edited)) {
            if (const auto value =
                    valueFromString(field.kind, edited)) {
                commit(*value);
            }
        }
    };

    // One widget per kind; adding a FieldKind without a widget is a
    // compile error (not a silently un-editable field). Widgets edit a
    // local copy, then commit through the reflected setter (§2.9-clean).
    reflect::visit(current, reflect::overloaded {
        [&](bool b) {
            if (ImGui::Checkbox("##v", &b)) commit(reflect::Value { b });
        },
        [&](i32 v) {
            if (field.enumeration) { // an enum stored as its ordinal
                const str current { field.enumeration->name(
                    v < 0 ? 0u : static_cast<u32>(v)) };
                str picked;
                if (drawKeywordCombo("##v", *field.enumeration, current,
                                     picked)) {
                    if (const auto index =
                            field.enumeration->indexOf(picked)) {
                        commit(reflect::Value { static_cast<i32>(*index) });
                    }
                }
                return;
            }
            if (field.range) {
                rangedInt(v, *field.range);
            } else {
                ImGui::InputInt("##v", &v);
            }
            commitOnDeactivate(reflect::Value { v });
        },
        [&](u32 v) {
            ImGui::InputScalar("##v", ImGuiDataType_U32, &v);
            commitOnDeactivate(reflect::Value { v });
        },
        [&](f32 v) {
            if (field.range) {
                rangedFloat(v, *field.range);
            } else {
                ImGui::DragFloat("##v", &v, 0.05f);
            }
            commitOnDeactivate(reflect::Value { v });
        },
        [&](f64 v) {
            ImGui::InputDouble("##v", &v);
            commitOnDeactivate(reflect::Value { v });
        },
        [&](Vec2 v) {
            ImGui::DragFloat2("##v", &v.x, 0.05f);
            commitOnDeactivate(reflect::Value { v });
        },
        [&](Vec3 v) {
            if (isColour(field.name)) {
                ImGui::ColorEdit3("##v", &v.x,
                                  ImGuiColorEditFlags_Float |
                                      ImGuiColorEditFlags_HDR);
            } else {
                ImGui::DragFloat3("##v", &v.x, 0.05f);
            }
            commitOnDeactivate(reflect::Value { v });
        },
        [&](Vec4 v) {
            ImGui::DragFloat4("##v", &v.x, 0.05f);
            commitOnDeactivate(reflect::Value { v });
        },
        [&](Quat q) {
            f32 v[4] = { q.x, q.y, q.z, q.w };
            ImGui::DragFloat4("##v", v, 0.01f);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                q.x = v[0]; q.y = v[1]; q.z = v[2]; q.w = v[3];
                commit(reflect::Value { q });
            }
        },
        [&](const str& s) {
            // Closed vocabularies get a dropdown (keywords are not
            // typed by heart), Capitalized + blue;
            // the CANONICAL value is what commits. Event-name fields
            // get the scanned event vocabulary instead — an
            // OPEN list with inline creation.
            if (field.enumeration) {
                str picked;
                if (drawKeywordCombo("##v", *field.enumeration, s,
                                     picked)) {
                    commit(reflect::Value { picked });
                }
            } else if (isEventField(type->name, field.name)) {
                str picked;
                if (drawEventCombo("##v", session, s, picked)) {
                    commit(reflect::Value { picked });
                }
            } else {
                drawText();
            }
        },
        [&](const core::Guid& g) {
            // Item guid fields pick from the four item
            // categories; single-type guid fields (clip, cue
            // particles/sound, ability effects, schedule package)
            // get the typed picker. Raw text stays the fallback.
            if (isItemField(type->name, field.name)) {
                core::Guid picked;
                if (drawItemPicker("##v", session, g, picked)) {
                    commit(reflect::Value { picked });
                }
            } else if (const auto* pickType =
                           pickerTypeFor(type->name, field.name)) {
                core::Guid picked;
                if (drawFormPicker("##v", session, pickType->id, g,
                                   picked)) {
                    commit(reflect::Value { picked });
                }
            } else {
                drawText();
            }
        },
    });
    ImGui::PopID();
    return committed;
}

bool isColour(const str& field) {
    return field.ends_with("olour") || field.ends_with("olor") ||
           field.ends_with("Tint");
}

} // namespace

bool drawPropertyGrid(data::EditSession& session, const core::Guid& id) {
    const data::Form* form = session.view(id);
    const reflect::TypeInfo* type = session.viewType(id);
    if (!form || !type) {
        ImGui::TextDisabled("(no form selected)");
        return false;
    }

    bool committed = false;
    ImGui::Text("%s%s", type->name.c_str(),
                session.isDirty(id) ? " *" : "");
    ImGui::TextDisabled("%s", id.toString().c_str());
    ImGui::Separator();

    if (!ImGui::BeginTable("fields", 2,
                           ImGuiTableFlags_SizingStretchProp)) {
        return false;
    }
    reflect::forEachField(*type, [&](const reflect::FieldInfo& field) {
        if (field.flags & (reflect::Transient | reflect::Deprecated)) {
            return;
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(field.name.c_str());
        ImGui::TableNextColumn();
        committed |= drawFieldWidget(session, id, form, type, field);
    });
    ImGui::EndTable();
    return committed;
}

bool drawPropertyFields(data::EditSession& session, const core::Guid& id,
                        std::span<const GridField> fields) {
    const data::Form* form = session.view(id);
    const reflect::TypeInfo* type = session.viewType(id);
    if (!form || !type ||
        !ImGui::BeginTable("fields", 2, ImGuiTableFlags_SizingStretchProp)) {
        return false;
    }
    bool committed = false;
    for (const GridField& shown : fields) {
        const reflect::FieldInfo* field = type->findField(shown.name);
        if (field == nullptr) {
            ENGINE_ASSERT_MSG(false, "{} has no field '{}'", type->name,
                              shown.name);
            continue;
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(shown.label);
        if (shown.hint != nullptr && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", shown.hint);
        }
        ImGui::TableNextColumn();
        committed |= drawFieldWidget(session, id, form, type, *field);
    }
    ImGui::EndTable();
    return committed;
}

bool drawReflectedStruct(void* object, const reflect::TypeInfo& type,
                         const char* filter) {
    if (!ImGui::BeginTable("fields", 2, ImGuiTableFlags_SizingStretchProp)) {
        return false;
    }
    bool changed = false;
    const str needle = filter ? filter : "";
    reflect::forEachField(type, [&](const reflect::FieldInfo& field) {
        if (field.flags & reflect::Transient) {
            return;
        }
        if (!needle.empty()) {
            bool match = field.name.size() >= needle.size();
            for (size_t i = 0; match && i < needle.size(); ++i) {
                match = std::tolower(static_cast<unsigned char>(
                            field.name[i])) ==
                        std::tolower(static_cast<unsigned char>(needle[i]));
            }
            if (!match) {
                return;
            }
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(field.name.c_str());
        ImGui::TableNextColumn();
        ImGui::PushID(static_cast<int>(field.id));
        ImGui::SetNextItemWidth(-1.0f);
        const reflect::Value current = field.get(object);
        const auto commit = [&](const reflect::Value& value) {
            if (field.set(object, value)) {
                changed = true;
            }
        };
        const auto commitOnDeactivate = [&](const reflect::Value& value) {
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                commit(value);
            }
        };
        const auto drawText = [&] {
            char buffer[256];
            const str text = valueToString(current);
            std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
            ImGui::InputText("##v", buffer, sizeof(buffer));
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                if (const auto value =
                        valueFromString(field.kind, buffer)) {
                    commit(*value);
                }
            }
        };
        reflect::visit(current, reflect::overloaded {
            [&](bool b) {
                if (ImGui::Checkbox("##v", &b)) commit(reflect::Value { b });
            },
            [&](i32 v) {
                if (field.range) {
                    rangedInt(v, *field.range);
                } else {
                    ImGui::InputInt("##v", &v);
                }
                commitOnDeactivate(reflect::Value { v });
            },
            [&](u32 v) {
                ImGui::InputScalar("##v", ImGuiDataType_U32, &v);
                commitOnDeactivate(reflect::Value { v });
            },
            [&](f32 v) {
                if (field.range) {
                    rangedFloat(v, *field.range);
                } else {
                    // Drag speed scales with the magnitude: a wavelength
                    // of 3 000 m and an edge of 0.05 both drag usefully.
                    const f32 speed = glm::max(std::abs(v) * 0.01f, 0.001f);
                    ImGui::DragFloat("##v", &v, speed, 0.0f, 0.0f, "%.4g");
                }
                commitOnDeactivate(reflect::Value { v });
            },
            [&](f64 v) {
                ImGui::InputDouble("##v", &v);
                commitOnDeactivate(reflect::Value { v });
            },
            [&](Vec2 v) {
                ImGui::DragFloat2("##v", &v.x, 0.05f);
                commitOnDeactivate(reflect::Value { v });
            },
            [&](Vec3 v) {
                ImGui::DragFloat3("##v", &v.x, 0.05f);
                commitOnDeactivate(reflect::Value { v });
            },
            [&](Vec4 v) {
                ImGui::DragFloat4("##v", &v.x, 0.05f);
                commitOnDeactivate(reflect::Value { v });
            },
            [&](Quat q) {
                f32 v[4] = { q.x, q.y, q.z, q.w };
                ImGui::DragFloat4("##v", v, 0.01f);
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    q.x = v[0]; q.y = v[1]; q.z = v[2]; q.w = v[3];
                    commit(reflect::Value { q });
                }
            },
            [&](const str&) { drawText(); },
            [&](const core::Guid&) { drawText(); },
        });
        ImGui::PopID();
    });
    ImGui::EndTable();
    return changed;
}

} // namespace game
