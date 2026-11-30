#include "world/terrain/MapRecords.hpp"

#include <cstdio>

#include "data/plugins/RecordStager.hpp"
#include "engine/core/Log.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace world {

namespace {

// Derived-identity family for one map: every record hangs off the map
// guid through the same combine the dungeon/cell contracts use.
core::Guid derived(const core::Guid& mapGuid, u64 index) {
    return core::Guid::combine(mapGuid,
                               core::Guid { index, 0x6d61707265637331ull });
}

// Fixed index bases per record family (stable across re-bakes).
constexpr u64 kLakeBase = 0x1000;
constexpr u64 kRiverBase = 0x2000;
constexpr u64 kRiverPointBase = 0x3000; // off the RIVER guid
constexpr u64 kSliceBase = 0x4000;
constexpr u64 kSettlementBase = 0x7000;
constexpr u64 kPathBase = 0x8000;
constexpr u64 kPathPointBase = 0x9000; // off the PATH guid

} // namespace

core::Guid mapWorldspaceGuid(u32 worldSeed, i32 mapX, i32 mapZ) {
    const u64 coords =
        (static_cast<u64>(static_cast<u32>(mapX)) << 32) |
        static_cast<u64>(static_cast<u32>(mapZ));
    return core::Guid::combine(
        core::Guid { worldSeed, 0x6d61707365656431ull },
        core::Guid { coords, 0x6d6170636f6f7264ull });
}

core::Guid mapSliceAssetGuid(const core::Guid& mapGuid, u32 sliceIndex) {
    return derived(mapGuid, 0x6000 + sliceIndex);
}

MapStageResult stageMapRecords(
    data::EditSession& session, const data::FormDatabase& forms,
    const core::Guid& mapGuid, const str& mapName, i32 mapX, i32 mapZ,
    f32 mapSize, u32 mapSeed, const vector<MapSliceRecord>& slices,
    const vector<render::terraingen::Lake>& lakes,
    const vector<render::terraingen::River>& rivers, f32 riverThin) {
    data::RecordStager st { session, forms };
    MapStageResult out;
    out.worldspace = mapGuid;

    // The worldspace IS the map (guid = mapGuid): identity + rect.
    {
        const reflect::TypeInfo& type =
            WorldspaceForm::staticTypeInfo();
        st.ensure(type, mapGuid, mapName);
        st.set(type, mapGuid, "bounded", true);
        st.set(type, mapGuid, "mapX", mapX);
        st.set(type, mapGuid, "mapZ", mapZ);
        st.set(type, mapGuid, "mapSize", mapSize);
        st.set(type, mapGuid, "mapSeed", mapSeed);
    }

    // One TerrainRegionForm per slice — the record set IS the slice
    // list (the runtime manifest stays a cache sidecar).
    {
        const reflect::TypeInfo& type =
            TerrainRegionForm::staticTypeInfo();
        for (size_t i = 0; i < slices.size(); ++i) {
            const MapSliceRecord& slice = slices[i];
            const core::Guid guid = derived(mapGuid, kSliceBase + i);
            char editorId[64];
            std::snprintf(editorId, sizeof(editorId), "%s_S%d_%d",
                          mapName.c_str(), slice.tx, slice.tz);
            st.ensure(type, guid, editorId);
            st.set(type, guid, "worldspace", mapGuid);
            st.set(type, guid, "asset", slice.asset);
            st.set(type, guid, "detailAmplitude",
                   slice.detailAmplitude);
            st.set(type, guid, "detailWavelength",
                   slice.detailWavelength);
            st.set(type, guid, "detailOctaves", slice.detailOctaves);
        }
        out.slices = static_cast<u32>(slices.size());
    }

    // Water: rect + level per lake (masks stay .twb-tier), the course
    // as child records per river (the §C.1 child-record convention).
    {
        const reflect::TypeInfo& type = WaterBodyForm::staticTypeInfo();
        for (size_t i = 0; i < lakes.size(); ++i) {
            const render::terraingen::Lake& lake = lakes[i];
            const core::Guid guid = derived(mapGuid, kLakeBase + i);
            char editorId[64];
            std::snprintf(editorId, sizeof(editorId), "%s_Lake%zu",
                          mapName.c_str(), i);
            st.ensure(type, guid, editorId);
            st.set(type, guid, "worldspace", mapGuid);
            st.set(type, guid, "surfaceLevel", lake.level);
            st.set(type, guid, "minX", lake.minX);
            st.set(type, guid, "minZ", lake.minZ);
            st.set(type, guid, "maxX", lake.maxX);
            st.set(type, guid, "maxZ", lake.maxZ);
        }
        out.lakes = static_cast<u32>(lakes.size());
    }
    {
        const reflect::TypeInfo& riverType =
            RiverForm::staticTypeInfo();
        const reflect::TypeInfo& pointType =
            RiverPointForm::staticTypeInfo();
        for (size_t r = 0; r < rivers.size(); ++r) {
            const render::terraingen::River& river = rivers[r];
            const core::Guid riverGuid =
                derived(mapGuid, kRiverBase + r);
            char editorId[64];
            std::snprintf(editorId, sizeof(editorId), "%s_River%zu",
                          mapName.c_str(), r);
            st.ensure(riverType, riverGuid, editorId);
            st.set(riverType, riverGuid, "worldspace", mapGuid);
            // The tier and its current survive the export (fords stay
            // bake-side: they are TERRAIN, carved into the slices).
            st.set(riverType, riverGuid, "tier",
                   static_cast<i32>(river.tier));
            st.set(riverType, riverGuid, "flowSpeed",
                   render::terraingen::riverFlowSpeedForTier(river.tier));
            // Thin the course to record-tier fidelity (ends kept).
            vector<render::terraingen::RiverPoint> kept;
            kept.reserve(river.points.size());
            for (size_t p = 0; p < river.points.size(); ++p) {
                const render::terraingen::RiverPoint& pt =
                    river.points[p];
                if (riverThin > 0.0f && !kept.empty() &&
                    p + 1 < river.points.size()) {
                    const f32 dx = pt.x - kept.back().x;
                    const f32 dz = pt.z - kept.back().z;
                    if (dx * dx + dz * dz < riverThin * riverThin) {
                        continue;
                    }
                }
                kept.push_back(pt);
            }
            for (size_t p = 0; p < kept.size(); ++p) {
                const render::terraingen::RiverPoint& pt = kept[p];
                const core::Guid pointGuid =
                    derived(riverGuid, kRiverPointBase + p);
                char ptId[80];
                std::snprintf(ptId, sizeof(ptId), "%s_River%zu_P%zu",
                              mapName.c_str(), r, p);
                st.ensure(pointType, pointGuid, ptId);
                st.set(pointType, pointGuid, "parent", riverGuid);
                st.set(pointType, pointGuid, "index",
                       static_cast<i32>(p));
                st.set(pointType, pointGuid, "position",
                       Vec3 { pt.x, pt.surface, pt.z });
                st.set(pointType, pointGuid, "halfWidth",
                       pt.halfWidth);
            }
        }
        out.rivers = static_cast<u32>(rivers.size());
    }

    LOG_INFO("Map '{}': staged {} slices, {} lakes, {} rivers "
             "(session drafts; Export ships the mod)",
             mapName, out.slices, out.lakes, out.rivers);
    return out;
}

MapSettlementStage stageMapSettlements(
    data::EditSession& session, const data::FormDatabase& forms,
    const core::Guid& mapGuid, const str& mapName,
    const vector<render::terraingen::Village>& villages,
    const vector<render::terraingen::MapPath>& paths, f32 pathThin) {
    data::RecordStager st { session, forms };
    MapSettlementStage out;
    {
        const reflect::TypeInfo& type = SettlementForm::staticTypeInfo();
        for (size_t i = 0; i < villages.size(); ++i) {
            const render::terraingen::Village& v = villages[i];
            const core::Guid guid = derived(mapGuid, kSettlementBase + i);
            char editorId[64];
            std::snprintf(editorId, sizeof(editorId), "%s_%s%zu",
                          mapName.c_str(), v.hamlet ? "Hamlet" : "Village", i);
            st.ensure(type, guid, editorId);
            st.set(type, guid, "worldspace", mapGuid);
            st.set(type, guid, "kind", str { v.hamlet ? "hamlet" : "village" });
            st.set(type, guid, "position", Vec3 { v.x, v.level[0], v.z });
            st.set(type, guid, "heading", v.theta);
            st.set(type, guid, "radius", v.radius);
            st.set(type, guid, "levels", static_cast<i32>(v.levels));
            st.set(type, guid, "level1", v.levels > 1 ? v.level[1] : 0.0f);
            st.set(type, guid, "level2", v.levels > 2 ? v.level[2] : 0.0f);
            st.set(type, guid, "mound", v.mound);
        }
        out.villages = static_cast<u32>(villages.size());
    }
    {
        const reflect::TypeInfo& pathType = PathForm::staticTypeInfo();
        const reflect::TypeInfo& pointType = PathPointForm::staticTypeInfo();
        for (size_t r = 0; r < paths.size(); ++r) {
            const render::terraingen::MapPath& path = paths[r];
            const core::Guid pathGuid = derived(mapGuid, kPathBase + r);
            char editorId[64];
            std::snprintf(editorId, sizeof(editorId), "%s_Path%zu",
                          mapName.c_str(), r);
            st.ensure(pathType, pathGuid, editorId);
            st.set(pathType, pathGuid, "worldspace", mapGuid);
            st.set(pathType, pathGuid, "tier", static_cast<i32>(path.tier));
            st.set(pathType, pathGuid, "from",
                   derived(mapGuid, kSettlementBase + path.from));
            st.set(pathType, pathGuid, "to",
                   derived(mapGuid, kSettlementBase + path.to));
            st.set(pathType, pathGuid, "length", path.length);
            size_t kept = 0;
            Vec3 last { 0.0f };
            for (size_t p = 0; p < path.points.size(); ++p) {
                const Vec3& pt = path.points[p];
                if (pathThin > 0.0f && kept > 0 && p + 1 < path.points.size()) {
                    const f32 dx = pt.x - last.x;
                    const f32 dz = pt.z - last.z;
                    if (dx * dx + dz * dz < pathThin * pathThin) {
                        continue;
                    }
                }
                const core::Guid pointGuid =
                    derived(pathGuid, kPathPointBase + kept);
                char ptId[80];
                std::snprintf(ptId, sizeof(ptId), "%s_Path%zu_P%zu",
                              mapName.c_str(), r, kept);
                st.ensure(pointType, pointGuid, ptId);
                st.set(pointType, pointGuid, "parent", pathGuid);
                st.set(pointType, pointGuid, "index", static_cast<i32>(kept));
                st.set(pointType, pointGuid, "position", pt);
                last = pt;
                ++kept;
            }
        }
        out.paths = static_cast<u32>(paths.size());
    }
    LOG_INFO("Map '{}': staged {} villages, {} paths", mapName, out.villages,
             out.paths);
    return out;
}

} // namespace world
