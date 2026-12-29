#pragma once

#include <BS_thread_pool.hpp>
#include <queue>
#include <span>

#include "core/assets_api.hpp"
#include "items/rock.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/world.hpp"

class WorldGenerator {
   public:
    // `progress` is optional so headless callers and save loading keep the
    // original synchronous contract. Each invoked stage owns its pixels and
    // is published only after the workers for its fields have finished.
    World generate(const WorldGenSettings& settings, IAssets* assets,
                   std::function<bool()> shouldCancel,
                   PreviewStageSink progress = {},
                   std::shared_ptr<const features::Catalog> catalog = {});

   private:
    // SphereOctahedral world map. The atlas is square and every region scalar
    // is evaluated from the shared unit-sphere direction; neighbour searches
    // use the topology's joint parity rule instead of independent X/Z modulo.
    World generateSphere(const WorldGenSettings& settings, IAssets* assets,
                         const std::function<bool()>& shouldCancel,
                         const PreviewStageSink& progress);
    void selectSphereWetlands(const WorldGenSettings& settings, IAssets* assets,
                              const std::function<bool()>& shouldCancel);
    void classifyStandingWater(std::span<const uint16_t> lakeCoverage,
                               const std::function<bool()>& shouldCancel);
    void generateHeight(const WorldGenSettings& settings,
                        std::function<bool()> shouldCancel);
    void generateHumidity(const WorldGenSettings& settings,
                          std::function<bool()> shouldCancel);
    void generateRivers(const std::function<bool()>& shouldCancel,
                        preview_river_clip::Inputs* clips, int previewWidth,
                        int previewHeight);
    void generateTemperature(const WorldGenSettings& settings,
                             std::function<bool()> shouldCancel);
    void generateFeatures(const WorldGenSettings& settings, IAssets* assets,
                          std::function<bool()> shouldCancel);
    // Shared seam-safe landmark selection for a sphere. The sphere baseline
    // pass writes climate, ice and ordinary biome flags first; this pass then
    // applies the same eligibility and relief selection a Torus uses, before
    // hydrology samples the shaped base.
    void generateSphereLandmarks(const WorldGenSettings& settings,
                                 IAssets* assets,
                                 const std::function<bool()>& shouldCancel);
    void computeDistanceToWater(World& world, std::queue<int>& waterQ,
                                const std::function<bool()>& shouldCancel);

    template <typename Row>
    void parallelRows(int first, int end,
                      const std::function<bool()>& shouldCancel, Row row) {
        try {
            auto jobs = workers->submit_blocks(
                first, end,
                [row, shouldCancel](int begin, int finish) {
                    for (int y = begin; y < finish && !shouldCancel(); ++y)
                        row(y);
                },
                workers->get_thread_count() * 4);
            jobs.wait();
            jobs.get();
        } catch (...) {
            // Even a partial submission must finish before the pass's input
            // and output buffers go out of scope.
            workers->wait();
            throw;
        }
    }

    World tempWorld;
    std::unique_ptr<BS::thread_pool<>> workers;
};
