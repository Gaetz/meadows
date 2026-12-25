#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"

// The convex SOLIDS the rock generators carve (Rock.cpp, Cliff.cpp): a
// box cut down by half-spaces, each cut closed by a new face, then welded
// watertight and written out as a mesh. Internal to engine/rock.
//
// The generators work in BED SPACE: x along the strike, y along the
// bedding normal, z down the dip. One turn of the dip about x takes a
// finished solid to the local frame (appendSolid).

namespace rock::solid {

inline constexpr f32 kPlaneEps = 1.0e-4f; // a vertex this near a plane is on it
inline constexpr f32 kWeld = 1.0e-3f;     // two points this near are one
inline constexpr f32 kSmoothCos = 0.82f;  // faces within ~35 degrees share normals

// The half-space dot(n, p) <= d.
struct Plane {
    Vec3 n;
    f32 d;
};

// A Bevel is a narrow face laid along an edge to round it: it shades with
// the normals of the two faces it joins, never its own.
// A Joint parts a block from its own neighbour: it shows only where one of
// the two stands further out.
enum class FaceKind : u8 { Side, Top, Bottom, Cut, Bevel, Joint };

// A convex polygon, counter-clockwise seen from outside.
struct Face {
    vector<Vec3> ring;
    Vec3 normal;
    FaceKind kind;
};

// A convex solid as its faces.
struct Solid {
    vector<Face> faces;
    f32 tint { 1.0f };
    // A stone in a wall: its steps are too narrow for soil (kBareBlue).
    bool bare { false };
};

// A vertex that holds no soil says so in its colour, whose blue is this
// share of its red; red and green make up for it, so the grey one reads
// (the luminance) is the tint all the same. prop_rock.glsl reads it.
inline constexpr f32 kBareBlue = 0.25f;

Solid makeBox(const Vec3& lo, const Vec3& hi);
bool samePoint(const Vec3& a, const Vec3& b);

// Keeps the part of the solid inside the plane. With `cap` the cut is
// closed by a new face of kind `capKind`; without it the solid is left
// open there (a side nobody sees).
void clip(Solid& solid, const Plane& plane, FaceKind capKind, bool cap);

// Rounds sharp edges between faces one can see — neither a Bottom nor
// turned away from `toward` — with one narrow face each. The ARETES,
// edges that run within 45 degrees of `up`, are cut `arete` inside the
// edge; the CROWN, edges between a face turned up and one that is not,
// `crown` inside. A depth of zero leaves its edges sharp, as are edges
// shorter than a few depths.
void bevelEdges(Solid& solid, const Vec3& toward, const Vec3& up, f32 arete,
                f32 crown);

bool isClosedEnough(const Solid& solid);

// Makes a solid watertight after its cuts. Points within a weld of each
// other — directly or through a chain of neighbours — become one point,
// the same in every face; then a point that lies on another face's edge
// joins that edge, so two faces always share an edge end to end.
void weldSolid(Solid& solid);

// Appends the solid's faces to the mesh, turned from bed space to the
// local frame by the dip. Shading normals are smoothed between faces
// that meet at a shallow angle, and a bevel takes those of the faces it
// joins; colour is the solid's tint, uv zero.
void appendSolid(render::MeshData& mesh, const Solid& solid, f32 cosDip,
                 f32 sinDip);

} // namespace rock::solid
