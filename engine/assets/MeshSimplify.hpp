#pragma once

#include "engine/assets/MeshData.hpp"

namespace assets {

// Decimates in place toward ~targetTriangles (meshoptimizer quadric
// simplifier; the sloppy variant takes over when topology resists), then
// compacts the vertex buffer to the surviving set. Scanned props arrive
// at 40-100k tris; clutter budgets are hundreds (docs/PAYSAGE.md §1.7).
void simplifyMesh(render::MeshData& mesh, u32 targetTriangles);

// A mesh of flat stone (no uv, one grey per vertex) for a cache on disk:
// positions to 1/65535 of the mesh's box, normals to half a degree. About
// a tenth of the mesh's size.
vector<u8> packStone(const render::MeshData& mesh);
// False, and `mesh` empty, when the bytes are not a packed mesh.
bool unpackStone(const vector<u8>& bytes, render::MeshData& mesh);

} // namespace assets
