#pragma once

#include <algorithm>
#include <bit>
#include <fstream>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "feature_geometry.hpp"
#include "test.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace test {
// Emit the owners seen from each canonical region's own halo. The same
// ravine strip is deliberately recorded for every member. A dry province
// retains both its member key and its shared reference region.
class FeatureOwnerStream {
    std::ofstream output;
    const IAssets* assets = nullptr;

    static auto value(double v) { return std::bit_cast<uint64_t>(v); }
    template <typename T>
    static auto value(T v) {
        return +v;
    }

    template <typename... Fields>
    void row(const char* tag, Fields... fields) {
        output << tag;
        ((output << ' ' << value(fields)), ...);
        output << '\n';
    }

    void landmark(const char* tag, const landforms::LandmarkOwner& o) {
        static constexpr const char* kinds[] = {
            "oasis",  "swamp",    "marsh",      "plateau",
            "crater", "badlands", "salt_flats", "permafrost"};
        CHECK(size_t(o.kind) < std::size(kinds));
        const auto x = o.region.x, z = o.region.y;
        const auto& w = o.cluster;
        row(tag, x, z, o.key, kinds[size_t(o.kind)], o.centerX, o.centerZ,
            o.radius, o.baseY, o.rimY, o.floorY, o.seed, o.wetlandBase,
            o.wetlandNeighbors, w.active, w.centerX, w.centerZ, w.radius,
            w.strength, o.depressionSalt, o.clusterShape.active, o.pocketCount);
        const auto& c = o.clusterShape;
        if (c.active)
            row("province", x, z, o.key, int(c.family), c.referenceRegionX,
                c.referenceRegionZ, c.cellStartX, c.cellStartZ, c.cellSize,
                c.cellSizeX, c.cellSizeZ, c.centerX, c.centerZ, c.radiusX,
                c.radiusZ, c.exponent, c.maxLift, c.edgeFade, c.seed);
        CHECK(o.pocketCount >= 0 && size_t(o.pocketCount) <= o.pockets.size());
        for (int i = 0; i < o.pocketCount; ++i) {
            const auto& p = o.pockets[i];
            row("pocket", x, z, o.key, p.body, p.x, p.z, p.radius, p.bedY,
                p.levelY);
        }
    }

    void region(const World& world, const TerrainNeighborhood& halo) {
        using Probe = landforms::FeatureGeometryProbe;
        const TerrainSampler sampler(halo);
        const auto x = halo.center.x, z = halo.center.y;
        row("region", x, z, landforms::regionCeiling(world, x, z, true));
        for (const auto& o : Probe::landmarks(sampler))
            if (o.region.x == x && o.region.y == z) landmark("landmark", o);
        for (const auto& v : Probe::volcanoes(sampler))
            if (v.region.x == x && v.region.y == z)
                row("volcano", x, z, v.key, v.centerX, v.centerZ, v.outerRadius,
                    v.rimInner, v.rimOuter, v.ventRadius, v.baseY, v.peakY,
                    v.bedY, v.lavaY, v.basaltBlock, v.ventBlock);
        for (const auto& r : Probe::ravines(sampler))
            if (r.containsRegion(x, z))
                row("ravine", x, z, r.key, r.selector, r.axis, r.cellX, r.cellZ,
                    r.startRegionX, r.startRegionZ, r.endRegionX, r.endRegionZ,
                    r.regionCount, r.startX, r.startZ, r.dirX, r.dirZ, r.length,
                    r.curveAmplitude, r.curvePhase, r.floorHalfWidth,
                    r.wallWidth, r.rimHalfWidth, r.headFade, r.mouthFade,
                    r.seed);
        for (const auto& g : Probe::glaciers(sampler))
            if (int(g.centerX / WorldWrap::RegionSize) == int(x) &&
                int(g.centerZ / WorldWrap::RegionSize) == int(z))
                row("glacier", x, z, int(g.shape), g.centerX, g.centerZ,
                    g.extent, g.halfWidth, g.dirX, g.dirZ, g.bend, g.rise,
                    g.pointed, g.seed);
        const auto cell =
            landforms::cliffCellAt(x, z, world.width, world.height);
        const auto c = Probe::cliff(sampler, cell);
        if (c.active ||
            world.regions.at(size_t(cell.centerZ) * world.width + cell.centerX)
                .hasFeature(FeatureMask::CLIFF))
            row("cliff", x, z, cell.startX, cell.startZ, cell.endX, cell.endZ,
                c.centerRegionX, c.centerRegionZ, c.active, c.centerX,
                c.centerZ, c.dirX, c.dirZ, c.halfLength, c.halfWidth, c.rise);
    }

    void water(const World& world) {
        landforms::LandmarkField field;
        field.buildWater(world);
        const auto owners = landforms::FeatureGeometryProbe::water(field);
        std::vector<const landforms::LandmarkOwner*> ordered;
        for (const auto& o : owners) ordered.push_back(&o);
        std::ranges::sort(ordered, {}, [](const auto* o) {
            return std::pair{o->region.y, o->region.x};
        });
        for (const auto* o : ordered) landmark("water", *o);
        CHECK(world.hydrology);
        std::vector<const GeneratedHydrology::DeltaFan*> fans;
        for (const auto& fan : world.hydrology->deltaFans())
            fans.push_back(&fan);
        std::ranges::sort(fans, {}, [](const auto* f) {
            return std::tuple{f->z, f->x, f->reach, f->seed};
        });
        for (const auto* f : fans) {
            row("fan", f->x, f->z, f->reach, f->seed, f->dirX, f->dirZ,
                f->length, f->halfWidth, f->stage, f->outlets.size());
            // Cross-shore order is significant for splitDischarge.
            for (const auto& o : f->outlets)
                row("outlet", f->reach, o.inlet.x, o.inlet.y, o.mouth.x,
                    o.mouth.y, o.capacity);
        }
    }

   public:
    void open(const std::string& path, const IAssets& data) {
        assets = &data;
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.open(path);
    }

    void snapshot(const World& world, bool published) {
        if (!output.is_open()) return;
        row(published ? "published" : "owners-v1", world.genSettings.seed,
            world.width, world.height, world.generatorVersion,
            world.projectionVersion);
        // Cache just one scanline's neighbourhood. Repeated canonical images
        // still receive their own rotation from assemble().
        for (int z = 0; z < world.height; ++z) {
            std::unordered_map<size_t, TerrainRegion> cache;
            const auto capture = [&](int rx, int rz) -> const TerrainRegion& {
                auto [entry, inserted] =
                    cache.try_emplace(size_t(rz) * world.width + rx);
                if (inserted)
                    entry->second = TerrainNeighborhood::captureRegion(
                        world, rx, rz, *assets);
                return entry->second;
            };
            for (int x = 0; x < world.width; ++x)
                region(world, TerrainNeighborhood::assemble(
                                  world, {unsigned(x), unsigned(z)}, capture));
        }
        if (published) {
            water(world);
            row("end", world.regions.size());
            output.close();
        }
    }
};
}  // namespace test
