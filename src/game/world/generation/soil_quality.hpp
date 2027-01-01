#pragma once

#include <cstdint>

// The regional field describes untouched surface soil only. Gameplay reads
// a specific supporting cell through ChunkManager.
namespace soil_quality {

// The surface is the original generated horizon, never the edited skyline.
// A separate horizon salt gives independent deposits their own distribution.
int natural(int regional, uint64_t seed, int64_t x, int y, int64_t z,
            int surfaceY, int periodX, int periodZ, bool sphere,
            uint32_t horizon = 0);
int placed(float fertility);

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
