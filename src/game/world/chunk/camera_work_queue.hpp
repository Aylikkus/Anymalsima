#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "core/geometry.hpp"
#include "world/chunk/chunk.hpp"
#include "world/chunk/chunk_coord.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

// Pending work stays outside the worker pool so a new focus changes its order
// immediately. Sequence numbers survive duplicate requests and
// reprioritization.
class CameraWorkQueue {
   public:
    void insert(ChunkCoord coord) {
        if (!ages.contains(coord)) ages.emplace(coord, ++sequence);
    }
    void erase(ChunkCoord coord) { ages.erase(coord); }
    bool contains(ChunkCoord coord) const { return ages.contains(coord); }
    bool empty() const { return ages.empty(); }
    size_t size() const { return ages.size(); }
    template <typename F>
    void forEach(F&& fn) const {
        for (const auto& [coord, age] : ages) fn(coord);
    }

    // periodX: world width in tiles when X wraps (0: no wrapping). The X
    // distance is measured to the chunk copy nearest to the focus.
    void setPeriodX(int value) { periodX = value; }
    // Shape-aware distance. A sphere measures to the nearest signed chunk
    // image in the caller's chart instead of wrapping X and Z independently.
    void setTopology(SurfaceTopology value) { topology = std::move(value); }
    double distance(ChunkCoord coord, Vec3 focus) const {
        if (topology.isSphere()) return sphereDistance(coord, focus);
        return distance(coord, focus, periodX);
    }
    static double distance(ChunkCoord coord, Vec3 focus, int periodX) {
        auto axis = [](unsigned c, int size, double p) {
            const double lo = double(c) * size;
            const double d = std::max({lo - p, p - (lo + size), 0.0});
            return d * d;
        };
        const double lo = double(coord.x) * Chunk::SIZE_X;
        const double fx =
            periodX > 0 ? lo + Chunk::SIZE_X / 2.0 +
                              WorldWrap::deltaf(
                                  focus.x, lo + Chunk::SIZE_X / 2.0, periodX)
                        : focus.x;
        return axis(coord.x, Chunk::SIZE_X, fx) +
               axis(coord.y, Chunk::SIZE_Y, focus.y) +
               axis(coord.z, Chunk::SIZE_Z, focus.z);
    }
    // Signed image of a canonical chunk nearest to the focus, in chunks.
    ChunkImage imageOf(ChunkCoord coord, Vec3 focus) const {
        if (!topology.isSphere()) {
            return {coord,
                    {int(coord.x), int(coord.y), int(coord.z)},
                    SurfaceTurn::Identity};
        }
        const int64_t fx = focusChunk(focus.x), fz = focusChunk(focus.z);
        return topology.nearestChunkImage(coord, fx, fz);
    }

    template <typename Eligible, typename Anchor>
    std::optional<ChunkCoord> best(Vec3 focus, bool oldest, Eligible eligible,
                                   Anchor anchor) const {
        std::optional<ChunkCoord> result;
        Rank bestRank{};
        for (const auto& [coord, age] : ages) {
            if (!eligible(coord)) continue;
            const Rank rank = rankOf(anchor(coord), age, focus, oldest);
            if (!result || less(rank, bestRank)) {
                result = coord;
                bestRank = rank;
            }
        }
        return result;
    }

    std::vector<ChunkCoord> ordered(Vec3 focus, bool oldest) const {
        return ordered(focus, oldest, [](ChunkCoord coord) { return coord; });
    }
    // Same order as repeated best() calls with the same anchor, computed once.
    template <typename Anchor>
    std::vector<ChunkCoord> ordered(Vec3 focus, bool oldest,
                                    Anchor anchor) const {
        struct Entry {
            ChunkCoord coord;
            Rank rank;
        };
        std::vector<Entry> entries;
        entries.reserve(ages.size());
        for (const auto& [coord, age] : ages)
            entries.push_back(
                {coord, rankOf(anchor(coord), age, focus, oldest)});
        std::sort(
            entries.begin(), entries.end(),
            [&](const auto& a, const auto& b) { return less(a.rank, b.rank); });
        std::vector<ChunkCoord> result;
        result.reserve(entries.size());
        for (const auto& entry : entries) result.push_back(entry.coord);
        return result;
    }

    // The `limit` first entries of ordered(focus, false, anchor), without
    // sorting the rest: a queue of tens of thousands stays cheap.
    template <typename Anchor>
    std::vector<ChunkCoord> nearest(Vec3 focus, Anchor anchor,
                                    size_t limit) const {
        struct Entry {
            ChunkCoord coord;
            Rank rank;
        };
        std::vector<Entry> entries;
        entries.reserve(ages.size());
        for (const auto& [coord, age] : ages)
            entries.push_back(
                {coord, rankOf(anchor(coord), age, focus, false)});
        const auto lessRank = [&](const Entry& a, const Entry& b) {
            return less(a.rank, b.rank);
        };
        if (entries.size() > limit) {
            std::nth_element(entries.begin(), entries.begin() + limit,
                             entries.end(), lessRank);
            entries.resize(limit);
        }
        std::sort(entries.begin(), entries.end(), lessRank);
        std::vector<ChunkCoord> result;
        result.reserve(entries.size());
        for (const auto& e : entries) result.push_back(e.coord);
        return result;
    }

   private:
    struct Rank {
        double distance = 0;
        int64_t imageX = 0;
        int64_t imageZ = 0;
        int turn = 0;
        uint64_t age = 0;
        unsigned x = 0, y = 0, z = 0;
    };

    static int64_t focusChunk(double value) {
        return int64_t(std::floor(value / Chunk::SIZE_X));
    }

    double sphereDistance(ChunkCoord coord, Vec3 focus) const {
        const ChunkImage image = imageOf(coord, focus);
        auto axis = [](double lo, double size, double p) {
            const double d = std::max({lo - p, p - (lo + size), 0.0});
            return d * d;
        };
        return axis(double(image.unwrapped.x) * Chunk::SIZE_X, Chunk::SIZE_X,
                    focus.x) +
               axis(double(coord.y) * Chunk::SIZE_Y, Chunk::SIZE_Y, focus.y) +
               axis(double(image.unwrapped.z) * Chunk::SIZE_Z, Chunk::SIZE_Z,
                    focus.z);
    }

    Rank rankOf(ChunkCoord coord, uint64_t age, Vec3 focus, bool oldest) const {
        Rank rank;
        rank.age = age;
        rank.x = coord.x;
        rank.y = coord.y;
        rank.z = coord.z;
        if (oldest) return rank;
        rank.distance = distance(coord, focus);
        if (topology.isSphere()) {
            const ChunkImage image = imageOf(coord, focus);
            rank.imageX = image.unwrapped.x;
            rank.imageZ = image.unwrapped.z;
            rank.turn = image.turn == SurfaceTurn::Rotate180 ? 1 : 0;
        }
        return rank;
    }

    bool less(const Rank& a, const Rank& b) const {
        if (a.distance != b.distance) return a.distance < b.distance;
        if (topology.isSphere()) {
            if (a.imageX != b.imageX) return a.imageX < b.imageX;
            if (a.imageZ != b.imageZ) return a.imageZ < b.imageZ;
            if (a.turn != b.turn) return a.turn < b.turn;
        }
        if (a.age != b.age) return a.age < b.age;
        return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
    }

    std::unordered_map<ChunkCoord, uint64_t> ages;
    uint64_t sequence = 0;
    int periodX = 0;
    SurfaceTopology topology;
};
