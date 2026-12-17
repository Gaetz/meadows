// SSDM constants shared by the fragment chain and the scatter compute.

const float kSsdmMaxPx = 10.0;
// Displacements shorter than this (chain pixels) count as none.
const float kSsdmStillPx = 0.3;
// How far from a pixel's centre a displaced source may land and still
// cover it; the bounds pad it by the half-float rounding of a pixel
// coordinate (up to 0.5 past 1024).
const float kSsdmLandPx = 0.8;
const float kSsdmBoundsPad = kSsdmLandPx + 0.5;
