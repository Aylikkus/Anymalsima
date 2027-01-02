#pragma once

#include <map>

#include "world/generation/caves/cave_sampler.hpp"
#include "world/generation/natural_shape.hpp"

namespace caves {
// A local height field for each walking elevation. Query in one chart,
// including the halo outside this chunk. Fields resolves sphere folds and
// torus seams before sampling the original, unshaped air intervals.
class FloorShapes {
   public:
    explicit FloorShapes(const Fields& fields) : fields(fields) {}

    FloorShapes(const FloorShapes&) = delete;
    FloorShapes& operator=(const FloorShapes&) = delete;

    TileShape at(int64_t x, int feet, int64_t z) {
        if (feet <= MinCarveY) return {};
        auto [it, inserted] = levels.try_emplace(
            feet,
            [this, feet](int64_t x, int64_t z) {
                const auto* room = nearby(x, feet, z);
                return room ? room->minY - 1 : feet + 1;
            },
            [this, feet](int64_t x, int64_t z) {
                const auto* room = nearby(x, feet, z);
                // Keep a continuous foundation below a sloping tile,
                // especially where two caves share a thin rock shelf.
                return room && room->height() >= 2 && room->minY > MinCarveY &&
                       !column(x, z).containsAir(room->minY - 2);
            },
            true, true);
        return it->second.at(x, z);
    }

   private:
    const CaveColumnAir& column(int64_t x, int64_t z) {
        const auto p =
            fields.planner().topology().canonicalTile(x, z).canonical;
        const int cx = p.x / WorldWrap::ChunkSize;
        const int cz = p.z / WorldWrap::ChunkSize;
        auto [it, inserted] = chunks.try_emplace(std::pair{cx, cz});
        if (inserted) it->second = fields.chunk(cx, cz);
        return it->second->column(p.x, p.z);
    }

    const CaveAirInterval* nearby(int64_t x, int feet, int64_t z) {
        // Only compare floors that open into this walking space. A deep
        // drop remains a drop, and solid rock acts as a high wall.
        for (const auto& room : column(x, z))
            if (room.contains(feet) || room.contains(feet + 1)) return &room;
        return nullptr;
    }

    const Fields& fields;
    std::map<std::pair<int, int>, std::shared_ptr<const CaveChunkField>> chunks;
    std::map<int, natural_shape::Field> levels;
};
}  // namespace caves
