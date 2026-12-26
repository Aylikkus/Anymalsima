#pragma once

#include <array>
#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>

#include "world/sky/sky_column.hpp"
#include "world/topology/surface_topology.hpp"

namespace sky {

// One immutable geometry revision. Both lookups use canonical tiles. A
// missing slab falls back to the column, a missing column cannot certify sky.
// Keep the pointed-to columns alive for the lifetime of the sampler.
struct DiffuseInputs {
    SurfaceTopology topology;
    std::function<const Column*(int x, int z)> column;
    std::function<std::optional<voxel_light::Cell>(TilePos)> loaded;
    bool sunlit = true;
};

struct DiffuseSample {
    float visibility = 0;
    float bounce = 0;
    float exposure() const { return visibility + bounce; }
};

// Worker-local cache. Recreate with fresh inputs after geometry changes.
// Sample tile centres exactly, including between coarse probes at openings.
class DiffuseSkylight {
   public:
    explicit DiffuseSkylight(DiffuseInputs inputs)
        : inputs(std::move(inputs)) {}
    DiffuseSample sample(TilePos position);
    // Sample air at a local point in [0, 1]^3 inside a tile. Shaped and
    // compound cells use this to trace from their open portion instead of
    // the cell centre, which may lie inside the solid.
    DiffuseSample sampleAt(TilePos tile, Vec3 local);
    static constexpr int Spacing = 4;
    static constexpr int Reach = 48;
    // A horizontal chunk slice, anchored at its first tile, X fastest.
    using Grid = std::array<DiffuseSample, (Chunk::SIZE_X / Spacing) *
                                               (Chunk::SIZE_Z / Spacing)>;
    Grid slice(int chunkX, int y, int chunkZ);

   private:
    DiffuseInputs inputs;
    std::unordered_map<TilePos, float> visible;
    voxel_light::Cell cell(TilePos p, const Column* column) const;
    float trace(TilePos p, Vec3 local, Vec3 direction) const;
    float visibility(TilePos p);
};

}  // namespace sky
