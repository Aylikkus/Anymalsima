#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "world/chunk/chunk_manager.hpp"
#include "world/editing/world_editor.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/tile_pos.hpp"

class SkyHeightMap;

// Items a harvest yields (Flora "forage"). Names refer to the future items
// data type and are not resolved yet.
struct ForageYield {
    std::string item;
    int count = 0;
};

// Advances one chunk's plants to `today` (pure, docs/handoff/flora.md
// step 8): plants past their death age are removed (populations continue
// only through seeds), and harvested plants regrow once
// regrow_after_harvest_days have passed. Returns whether any plant changed.
// rateAt: optional soil growth-rate multiplier per plant; regrowth waits are
// divided by it. Death stays chronological.
using FloraGrowthRateAt = std::function<double(const FloraInstance&)>;
bool advanceFlora(FloraLayer& layer, const DataStorage<Flora>& species,
                  double today, const FloraGrowthRateAt& rateAt = {});

// Main-thread plant life over game time (steps 8 and 9). Growth stages are
// analytic (FloraRenderer evaluates them from WorldClock); this resolves
// what analytic stages cannot express, lazily and within a frame budget,
// when a chunk becomes ready and in a slow sweep over loaded chunks:
//   - dead plants are removed and harvests regrow (advanceFlora);
//   - seeding: once per seeding cycle passed since the chunk was last
//     resolved, at the end of its seed stage, a plant drops seeds within
//     its spread radius. A seed germinates (a few days later) on suitable,
//     unoccupied ground with probability germination * (1 - local / target),
//     where `local` counts the species within its crowding radius and
//     `target` is its generated density there (density and cluster
//     patches). This logistic rule refills gaps left by dead plants and
//     stops at the species' density, so populations neither thin into
//     hollows nor overgrow. Failed seeds cost nothing (never stored). Seeds
//     are deterministic (parent seed and cycle), so resolving again never
//     plants twice;
//   - a chunk unloaded for CatchUpDays or longer is not replayed generation
//     by generation: its plants are re-sampled at equilibrium, as
//     generation would place them in the current epoch (CatchUpDays long),
//     with ages spread over their lives. Bounded cost after any absence;
//   - ground cover recolonises exposed soil (after edits) while loaded: a
//     saved Regrowing event starts from tiny roots with no visible cover,
//     then blades and overlay rise together to the generated density over
//     the grass recipe's maturity (12 days by default).
// Harvesting is the hook for the future items system.
class TerrainEdits;
class FloraSimulation {
   public:
    static constexpr int LoadsPerUpdate = 16;
    // Re-sampled chunks per update (each runs plant generation, ~ms).
    static constexpr int RegenerationsPerUpdate = 2;
    static constexpr double CatchUpDays = ChunkManager::FloraEpochDays;
    // Seeding cycles replayed per plant and resolve (shorter absences).
    static constexpr int MaxCyclesPerResolve = 16;
    // Neighbourhood counted for crowding: at least CrowdRadius metres, and
    // wide enough to hold CrowdPlants of the species at full density.
    static constexpr double CrowdRadius = 2.5;
    static constexpr double CrowdPlants = 3;
    static constexpr int SweepsPerUpdate = 4;
    static constexpr int CoverChunksPerUpdate = 4;
    // Cover regrowth: fallback maturity when no dense-grass recipe matches,
    // and the growth fraction before roots/overlay become visible.
    static constexpr double CoverMaturityDays = 12;  // grass::Default
    static constexpr double CoverRootsGrowth = 0.05;

    FloraSimulation(ChunkManager& chunks, const IAssets& assets,
                    const World& world, const SkyHeightMap& sky);
    ~FloraSimulation();
    FloraSimulation(const FloraSimulation&) = delete;
    FloraSimulation& operator=(const FloraSimulation&) = delete;

    // Tiles changed by the editor may expose soil for cover regrowth.
    void setGrassEdits(TerrainEdits* e);
    void watch(WorldEditor& editor);
    void update(double today);

    // Harvests the plants on (standing on, or growing into) a tile:
    // plants in their forage stage yield items; plants that regrow after
    // harvest are marked Harvested, others are removed.
    std::vector<ForageYield> harvest(TilePos tile, double today);

    struct PlantInfo {
        const Flora* species;
        FloraInstance plant;
        FloraStageState state;
    };
    // Plants occupying or standing on a tile (debug UI).
    std::vector<PlantInfo> plantsAt(TilePos tile, double today) const;

    size_t pendingLoads() const { return loaded.size(); }
    size_t coverChunks() const { return coverPending.size(); }

   private:
    TerrainEdits* grassEdits = nullptr;
    // Resolves a chunk: deaths, regrowth and seeding (or re-samples it after
    // a long absence).
    void resolve(const ChunkCoord& coord, double today);
    bool spread(const ChunkCoord& coord, const FloraLayer& layer, double since,
                double today,
                std::unordered_map<ChunkCoord, FloraLayer>& changed);
    // Adds an offspring if the ground at world (x, z) near anchor height
    // suits it. Returns whether it was added.
    // germination: the seed's chance on empty ground, before crowding;
    // roll: its deterministic draw in [0, 1).
    bool plant(const FloraSpeciesRule& rule, double x, double z, int nearY,
               int32_t birthDay, uint16_t seed, double roll, double germination,
               std::unordered_map<ChunkCoord, FloraLayer>& changed,
               bool& skyPending);
    // Same-species plants (and dormant seeds) within radius of (x, z).
    int crowd(const FloraSpeciesRule& rule, double x, double z, int y,
              double radius,
              const std::unordered_map<ChunkCoord, FloraLayer>& changed) const;
    // Re-samples a long-unloaded chunk at equilibrium.
    void regenerate(const ChunkCoord& coord, double today);
    bool regrowCover(const ChunkCoord& coord, double today);
    double growthRateAt(const ChunkCoord& coord,
                        const FloraInstance& plant) const;
    // Footprints of the large plants that can cover a tile near `coord`.
    // Rebuilt once per resolve; plants grown during it are appended.
    void indexNearby(const ChunkCoord& coord,
                     const std::unordered_map<ChunkCoord, FloraLayer>& changed);
    // Large-plant footprints over a tile.
    bool inFootprint(int64_t x, int y, int64_t z) const;
    const FloraLayer* layerOf(
        const ChunkCoord& coord,
        const std::unordered_map<ChunkCoord, FloraLayer>& changed) const;

    ChunkManager& chunks;
    const IAssets& assets;
    const World& world;
    const SkyHeightMap& sky;
    WorldEditor* editor = nullptr;
    std::vector<ChunkCoord> loaded;  // became ready, not yet resolved
    int regenerations = 0;           // this update
    std::vector<ChunkCoord> sweep;   // round robin over chunks with plants
    size_t sweepAt = 0;
    // One resolve's view of the large plants around it: (volume, chunk slab).
    struct LargeFootprint {
        FloraVolume volume;
        int chunkSlab = 0;
    };
    std::vector<LargeFootprint> largeFootprints;
    // One resolve's view of every plant within two chunks of it, so crowding
    // does not rescan neighbour layers (and their hash maps) per seed.
    struct NearbyPlant {
        int64_t originX, originZ;  // chunk origin, canonical
        float localX, localZ;      // position inside the chunk
        int16_t chunkY;            // chunk slab
        uint8_t species;
    };
    std::vector<NearbyPlant> nearbyPlants;
    // nearbyPlants binned by a small tile grid, so a crowding query visits
    // only the bins its radius reaches instead of every plant nearby.
    static constexpr int BinTiles = Chunk::SIZE_X;
    std::unordered_map<uint64_t, std::vector<uint32_t>> nearbyBins;
    ChunkCoord nearbyCentre{};
    // Appends a plant that was just placed to this resolve's neighbourhood.
    void addNearby(const ChunkCoord& coord, const FloraInstance& plant,
                   const FloraSpeciesRule& rule);
    static uint64_t binKey(int64_t binX, int64_t binZ) {
        return (uint64_t(uint32_t(binX)) << 32) | uint32_t(binZ);
    }
    std::unordered_set<ChunkCoord> coverPending;
    Signal<const ChunkCoord&>::Connection readyConnection, removedConnection,
        soilConnection;
    Signal<const BlockChange&>::Connection editConnection;
    double lastToday = 0;
};
