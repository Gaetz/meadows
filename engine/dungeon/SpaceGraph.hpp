#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/dungeon/MissionGraph.hpp"

// Stage D2 of the dungeon pipeline (docs/DUNGEON-GEN.md §8) — the space
// graph: the mission graph laid out in space. A mission node becomes a
// STATION, a flat walkable floor. A station either stands alone (a closed
// bubble of rock) or sits on the rim of a SPACE: a void several slots long
// and several floors deep that a few stations share. Stations of one space
// see each other across it, and the mission edges between them cross it as
// bridges — the player reads the way ahead before walking it.
//
// Everything is placed on a coarse grid of slots, X x Z x floors (floors
// stack DOWN). Stations and the rim of a void live on the even sub-lattice;
// the odd rows and columns stay free as channels for the tunnels that carry
// the mission edges between spaces. Tunnels are routed through free cells
// and reserve them, so a tunnel never pierces an unrelated room: the lock
// topology of the mission survives the embedding.
//
// A void also connects what the mission did not: whoever steps off a bridge
// lands on the void's floor. Those falls are recorded as IMPLIED edges and
// the solvability check runs with them — a space the mission cannot afford
// (it would strand the player or open a way round a lock) is not built.

namespace dungeon {

struct GridPos {
    i32 x { 0 };
    i32 z { 0 };
    i32 floor { 0 };

    bool operator==(const GridPos&) const = default;
};

struct Station {
    u32 missionNode { 0 }; // back-reference into stage D1
    GridPos pos;
    Vec3 floor { 0.0f };   // world position, on the station's flat floor
    f32 radius { 4.0f };   // radius of its own pocket of air
    i32 space { -1 };      // the void it opens onto, -1 = a closed bubble
    // Unit XZ direction from the station to its void (zero for a bubble).
    Vec3 mouth { 0.0f };
};

enum class SpaceFamily : u8 {
    // A long narrow gorge. Its stations alternate between the two banks
    // and step down from one to the next; the bridges between them stack
    // at different heights.
    Chasm,
    // A wide cavern. Its stations open at floor level on its four sides
    // and reach each other across the open floor.
    Chamber,
};

struct Space {
    SpaceFamily family { SpaceFamily::Chasm };
    // Members, in the order the family laid them out. A GUEST comes last:
    // a station that opens on the void without any way across it — seen
    // from the others, reached another way.
    vector<u32> stations;
    i32 guest { -1 }; // station index, -1 = none
    // The air box, world coordinates. floorY is the void's own floor.
    Vec3 boxMin { 0.0f };
    Vec3 boxMax { 0.0f };
    f32 floorY { 0.0f };
    // Still water on the void's floor: its surface, kNoWater when dry. A
    // flooded void's floor lies below its lowest stations, which stay dry;
    // a shore climbs from the water to each of them.
    static constexpr f32 kNoWater = -1e9f;
    f32 waterY { kNoWater };
    bool flooded() const { return waterY > kNoWater * 0.5f; }
};

// How a mission edge is carried in space.
enum class LinkKind : u8 {
    Tunnel, // dug through the rock between two stations
    Bridge, // a deck across a void, between two stations of its rim
    Open,   // across the open floor of a void: nothing to build
};

struct Link {
    u32 a { 0 }; // station indices
    u32 b { 0 };
    EdgeKind kind { EdgeKind::Passage }; // carried from D1
    bool oneWay { false };
    u32 lockId { 0 };
    LinkKind via { LinkKind::Tunnel };
    // Tunnels: the grid cells the tunnel was routed through, endpoints
    // included. Segment slopes decide walkability: XZ moves are flat,
    // diagonal floor moves are ramps, pure-vertical moves are shafts — a
    // drop on a one-way link, a ladder on a two-way one.
    vector<GridPos> cells;
    // Every kind: the walkable line on the floor, world coordinates,
    // from station a to station b.
    vector<Vec3> points;
};

struct SpaceParams {
    u32 seed { 1337 };
    // Stations live on the interior even sub-lattice: usable slots per
    // floor are ((grid - 4) / 2 + 1)^2.
    i32 gridX { 10 };
    i32 gridZ { 10 };
    i32 floors { 3 };
    f32 cellSpacing { 14.0f };  // meters between slot centers, XZ
    f32 floorSpacing { 11.0f }; // meters between floors (floor i at -i * this)
    f32 roomRadiusMin { 6.0f };
    f32 roomRadiusMax { 8.0f };
    // Smooth per-slot height offset within a floor: bubbles tilt gently
    // against their neighbours and the tunnels joining them turn into
    // soft slopes. A void takes one offset for all its stations.
    f32 slotHeightJitter { 1.5f };
    i32 attempts { 96 }; // embedding retries before giving up

    // The voids. `spaces` is how many the layout tries to build; each
    // takes between spaceStationsMin and spaceStationsMax mission nodes.
    // chamberShare is the chance a void is a chamber rather than a chasm.
    i32 spaces { 2 };
    i32 spaceStationsMin { 2 };
    i32 spaceStationsMax { 4 };
    f64 chamberShare { 0.35 };
    f32 spaceHeadroom { 9.0f }; // air above a void's highest station
    // The chance a chasm holds water on its floor, and how deep.
    f64 waterShare { 0.0 };
    f32 waterDepth { 2.2f };
    // Ladders: a two-way tunnel may climb straight up a shaft from one
    // floor to the next. Off, floors are only joined by ramps.
    bool ladders { false };
    // Build the mission's sight lines: a gorge from the seeing end, the
    // seen end as its guest.
    bool sights { true };
};

struct SpaceGraph {
    vector<Station> stations; // one per mission node
    vector<Space> spaces;
    vector<Link> links; // one per mission edge, same order
    // What the voids connect beyond the mission's own edges (falls, open
    // floors), as edges between STATIONS.
    vector<MissionEdge> implied;
    // The mission's sight lines this layout built: both ends on one void.
    vector<SightLine> sights;
    u32 entrance { 0 };
    u32 goal { 0 };
    Vec3 entranceDir { -1.0f, 0.0f, 0.0f }; // toward the outside door
    SpaceParams params; // carried so later stages derive world positions

    bool empty() const { return stations.empty(); }
};

// Deterministic for (mission, params). Returns an empty graph if no attempt
// fits — callers treat that as "retune params", never as a crash.
SpaceGraph buildSpaceGraph(const MissionGraph& mission,
                           const SpaceParams& params);

// World-space center of a grid slot (entrance floor is 0, floors stack
// DOWN: y = -floor * floorSpacing, absolute interior coordinates).
Vec3 slotCenter(const SpaceParams& params, const GridPos& pos);

// The D1 invariant re-asserted after embedding: locks, one-ways and keys as
// embedded, plus the implied edges of the voids.
bool isSolvable(const MissionGraph& mission, const SpaceGraph& graph);

// The two ends of a built sight line: the eye at the mouth of `from`, the
// thing seen at the mouth of `to`.
void sightEnds(const SpaceGraph& graph, const SightLine& sight, Vec3& eye,
               Vec3& target);

// Top view, one map per floor — the debug view of stage D2.
str toAscii(const SpaceGraph& graph);

} // namespace dungeon
