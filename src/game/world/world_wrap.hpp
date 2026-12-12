#pragma once

#include <cmath>
#include <cstdint>
#include <utility>

#include "world/consts.hpp"

// The world wraps on both horizontal axes. Tile (x, z) and
// (x + periodX, z + periodZ) are the same column. Stored coordinates
// (chunks, regions, edits, saves) are canonical, in [0, period). Rendering
// and distances use the copy nearest to a reference point (the eye), so the
// seams are invisible.
//
// A period of 0 disables wrapping on that axis (every helper returns its
// input). Map-less fixtures keep both periods at 0. Worlds saved before the
// Z-wrap generator version keep depth == 0, so their Z stays bounded.
struct WorldWrap {
    static constexpr int ChunkSize = 16;
    static constexpr int RegionSize = CHUNKS_PER_REGION * ChunkSize;
    // First generator whose world wraps on Z as well as X.
    static constexpr int ZWrapGeneratorVersion = 31;

    int tiles = 0;  // X period in tiles
    int depth = 0;  // Z period in tiles

    static WorldWrap fromRegions(int regions, int regionsZ = 0) {
        return {regions > 0 ? regions * RegionSize : 0,
                regionsZ > 0 ? regionsZ * RegionSize : 0};
    }
    bool enabled() const { return tiles > 0; }
    bool wrapsZ() const { return depth > 0; }
    bool empty() const { return tiles <= 0 && depth <= 0; }
    int chunks() const { return tiles / ChunkSize; }
    int chunksZ() const { return depth / ChunkSize; }
    int regions() const { return tiles / RegionSize; }
    int regionsZ() const { return depth / RegionSize; }

    // Floor modulo into [0, period).
    static int64_t mod(int64_t value, int64_t period) {
        if (period <= 0) return value;
        const int64_t r = value % period;
        return r < 0 ? r + period : r;
    }
    // Signed difference value - ref of the nearest copy, in [-period/2,
    // period/2).
    static int64_t delta(int64_t value, int64_t ref, int64_t period) {
        if (period <= 0) return value - ref;
        return mod(value - ref + period / 2, period) - period / 2;
    }
    static double modf(double value, double period) {
        if (period <= 0) return value;
        const double r = std::fmod(value, period);
        return r < 0 ? r + period : r;
    }
    static double deltaf(double value, double ref, double period) {
        if (period <= 0) return value - ref;
        return modf(value - ref + period / 2, period) - period / 2;
    }

    // X axis.
    int64_t wrapTile(int64_t x) const { return mod(x, tiles); }
    int64_t wrapChunk(int64_t x) const { return mod(x, chunks()); }
    int64_t wrapRegion(int64_t x) const { return mod(x, regions()); }
    double wrapX(double x) const { return modf(x, tiles); }
    int64_t deltaTile(int64_t x, int64_t ref) const {
        return delta(x, ref, tiles);
    }
    int64_t deltaChunk(int64_t x, int64_t ref) const {
        return delta(x, ref, chunks());
    }
    int64_t deltaRegion(int64_t x, int64_t ref) const {
        return delta(x, ref, regions());
    }
    double deltaX(double x, double ref) const { return deltaf(x, ref, tiles); }
    // The copy of tile x nearest to ref (may lie outside [0, tiles)).
    double imageX(double x, double ref) const { return ref + deltaX(x, ref); }

    // Z axis. When the world predates Z wrapping (depth == 0) these return
    // their input, matching the old bounded behavior.
    int64_t wrapTileZ(int64_t z) const { return mod(z, depth); }
    int64_t wrapChunkZ(int64_t z) const { return mod(z, chunksZ()); }
    int64_t wrapRegionZ(int64_t z) const { return mod(z, regionsZ()); }
    double wrapZ(double z) const { return modf(z, depth); }
    int64_t deltaTileZ(int64_t z, int64_t ref) const {
        return delta(z, ref, depth);
    }
    int64_t deltaChunkZ(int64_t z, int64_t ref) const {
        return delta(z, ref, chunksZ());
    }
    int64_t deltaRegionZ(int64_t z, int64_t ref) const {
        return delta(z, ref, regionsZ());
    }
    double deltaZ(double z, double ref) const { return deltaf(z, ref, depth); }
    double imageZ(double z, double ref) const { return ref + deltaZ(z, ref); }

    // Rebase a square texture or mesh window by its centre. Its minimum
    // corner can stay in the original image while a cached window is live.
    std::pair<double, double> relativeWindow(double x, double z, double extent,
                                             double refX, double refZ) const {
        const double half = extent * 0.5;
        return {deltaX(x + half, refX) - half, deltaZ(z + half, refZ) - half};
    }
};

// The creation preview keeps a sphere's *site* window inside the square atlas:
// its outer edges are a folded octahedral projection, not a repeat of the
// opposite edge. The regional view instead unfolds those edges into reflected
// blocks, so it is deliberately unbounded. A torus (including a legacy
// bounded-Z world) keeps its ordinary wrap.
inline WorldWrap previewMapWrap(bool sphere, const WorldWrap& worldWrap) {
    return sphere ? WorldWrap{} : worldWrap;
}
