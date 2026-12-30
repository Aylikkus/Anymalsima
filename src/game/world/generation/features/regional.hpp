#pragma once

#include <functional>

#include "context.hpp"
#include "generation/perlin_noise.hpp"
#include "world/topology/surface_field.hpp"

namespace features {
// Bound once for a regional pass. Tags extend the native water exclusions
// without treating marine decoration or surface ice as standing bodies.
class StandingWater {
   public:
    explicit StandingWater(const World& world);
    bool tagged(const Region& region) const;
    bool contains(const Region& region) const;

   private:
    std::shared_ptr<const Context> context;
    std::span<const Id> taggedIds;
};

// Create one per worker for a regional pass. Reuse the same field value
// across rules without clearing a table for every new coordinate.
class RegionalNoise {
   public:
    explicit RegionalNoise(const World& world);
    double sample(Id field, int x, int z);

   private:
    struct Sample {
        int x = -1, z = -1;
        double value = 0;
    };
    std::shared_ptr<const Context> context;
    int width, height;
    SurfaceField surface;
    std::vector<std::optional<PerlinNoise>> perlin;
    std::vector<Sample> cache;
};

// Scratch results are valid until the next evaluation on this worker.
class RegionalEvaluator {
   public:
    explicit RegionalEvaluator(const World& world,
                               const std::vector<bool>* oceans = nullptr);
    // Runs every stage through `through`, starting from empty memberships.
    VegetationType evaluate(Region region, bool ocean,
                            Stage through = LastStage);
    bool contains(Id id) const { return membership.at(id) != 0; }

    void publish(World& target, Stage stage,
                 const std::function<bool()>& cancelled);

   private:
    void load(const Region& region, const Pool& pool);
    bool eligible(const Rule& rule, const Region& region, bool ocean);
    void write(const Rule& rule, Region& region, bool match);
    void collect(Region& region, Members& result);
    void apply(const Rule& rule, Region& region, bool ocean);
    const World& world;
    const std::vector<bool>* oceans;
    RegionalNoise noise;
    std::shared_ptr<const Context> context;
    std::vector<uint8_t> membership;
};
void publishRegional(World& world, Stage stage,
                     const std::function<bool()>& cancelled,
                     const std::vector<bool>& ocean = {});
}  // namespace features
