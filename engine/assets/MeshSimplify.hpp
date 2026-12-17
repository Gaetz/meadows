#pragma once

#include "engine/assets/MeshData.hpp"

namespace assets {

// Decimates in place toward ~targetTriangles (meshoptimizer quadric
// simplifier; the sloppy variant takes over when topology resists), then
// compacts the vertex buffer to the surviving set. Scanned props arrive
// at 40-100k tris; clutter budgets are hundreds (docs/PAYSAGE.md §1.7).
void simplifyMesh(render::MeshData& mesh, u32 targetTriangles);

// Decimates a connected SURFACE (a sheet with open rims, no texture
// seams to keep) toward ~targetTriangles, positions only, whatever the
// error: the budget is the contract. Compacts the vertices; the
// caller recomputes its normals.
void simplifySurface(render::MeshData& mesh, u32 targetTriangles);

} // namespace assets
