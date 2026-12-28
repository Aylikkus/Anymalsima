#pragma once

#include <cstdint>

// Soil quality is a property of the horizontal column, not of the block that
// happens to be on it. It is a pure baseline field of the world seed, the
// generator version and canonical tile X/Z, so it is available for columns
// that are unloaded, full of rock, or air.
//
// The effective lookup is World::soilQualityAt (or the TerrainNeighborhood
// method for workers). A later gameplay modifier can replace that single
// lookup with a sparse override without touching terrain generation; the
// baseline itself needs no save bytes.
namespace soil_quality {

// Integer percent 0-100. Worlds older than WorldMeta::SoilQualityVersion
// return the neutral 50, preserving their generated cover and growth.
int baseline(uint64_t worldSeed, int generatorVersion, int64_t x, int64_t z,
             int periodX = 0, int periodZ = 0, bool sphere = false);

// Map one blended field value (0..1) to the integer percent. Exposed so the
// mirror symmetry around the midpoint can be checked directly.
int percentFromValue(double value);

// Potential ground-cover density 0-15 on eligible topsoil. Values from 50
// through 100 all reach full cover; below 50 the column is progressively
// barer. The curve is nearest integer to 15 * min(q, 50) / 50.
int coverDensity(int quality);

// Growth-rate multiplier for soil-rooted plants and trees. 1.0 through 50,
// then linear to 1.5 at 100. Apply it to progress toward maturity and to
// regrowth, not to chronological lifespans or saved dates.
double growthRate(int quality);

}  // namespace soil_quality
