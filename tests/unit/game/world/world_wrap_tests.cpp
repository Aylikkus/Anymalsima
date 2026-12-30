#include <filesystem>
#include <set>

#include "render/renderer_api.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/climate/world_climate.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/world_generator.hpp"
#include "world/grounded_probe.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/save_catalog.hpp"
#include "world/weather/world_weather.hpp"
#include "world_fixture.hpp"

// The world wraps on X: x = W - 1 and x = 0 are adjacent columns.
namespace {
World wrappedWorld(int width, int depth, int height = 430) {
    World world{};
    world.width = width;
    world.height = depth;
    world.genSettings.width = width;
    world.genSettings.height = depth;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.regions.resize(width * depth);
    for (int z = 0; z < depth; ++z)
        for (int x = 0; x < width; ++x) {
            auto& r = world.regions[z * width + x];
            r = test::regionAt(height);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = LandType::HILLS;
            r.vegetation = VegetationType::GRASS;
        }
    test::bindSelector(world);
    return world;
}

// One region wide (8 chunk columns) without a map: chunks wrap at x = 128.
struct SeamFixture : test::SunlightFixture {
    SeamFixture() {
        world.width = 1;
        world.height = 1;
    }
    static constexpr int W = 128;
};
}  // namespace

TEST(wrap_helper_math) {
    const WorldWrap wrap = WorldWrap::fromRegions(2);  // 256 tiles, 16 chunks
    EQUAL(wrap.tiles, 256, "tiles");
    EQUAL(wrap.chunks(), 16, "chunks");
    EQUAL(wrap.wrapTile(-1), int64_t(255), "tile -1");
    EQUAL(wrap.wrapTile(256), int64_t(0), "tile W");
    EQUAL(wrap.wrapTile(255), int64_t(255), "tile W-1");
    EQUAL(wrap.wrapChunk(-1), int64_t(15), "chunk -1");
    EQUAL(wrap.wrapRegion(2), int64_t(0), "region wraps");
    EQUAL(wrap.deltaTile(255, 0), int64_t(-1), "nearest copy behind seam");
    EQUAL(wrap.deltaTile(0, 255), int64_t(1), "nearest copy past seam");
    EQUAL(wrap.deltaTile(128, 0), int64_t(-128), "half period");
    EQUAL(wrap.deltaChunk(15, 1), int64_t(-2), "chunk delta");
    CHECK(std::abs(wrap.imageX(250.5, 3) - -5.5) < 1e-9);
    CHECK(std::abs(wrap.wrapX(-0.25) - 255.75) < 1e-9);
    const WorldWrap off{};
    EQUAL(off.wrapTile(-5), int64_t(-5), "disabled wrap");
    EQUAL(off.deltaChunk(3, 10), int64_t(-7), "disabled delta");
}

TEST(wrap_noise_periodic) {
    constexpr int period = 2048;
    for (const int scale : {16, 21, 44, 64, 112, 173}) {
        for (const double x : {0.0, 3.5, 700.25, 2047.9}) {
            const double z = 91.5;
            const double here = SoilGenerator::field(x, z, scale, 7, period);
            CHECK(std::abs(here - SoilGenerator::field(x + period, z, scale, 7,
                                                       period)) < 1e-9);
            CHECK(std::abs(here - SoilGenerator::field(x - period, z, scale, 7,
                                                       period)) < 1e-9);
        }
        // Continuous across the seam.
        CHECK(
            std::abs(SoilGenerator::field(period - 1e-3, 5, scale, 7, period) -
                     SoilGenerator::field(0, 5, scale, 7, period)) < 1e-3);
    }
    // A scale dividing the period keeps the plain lattice, except in the
    // last cell, which blends into cell 0 across the seam.
    for (const double x : {0.0, 31.5, 1000.0, 1983.0})
        EQUAL(SoilGenerator::field(x, 3, 64, 9, period),
              SoilGenerator::field(x, 3, 64, 9), "unchanged inside period");
}

TEST(wrap_terrain_seam) {
    test::Assets assets;
    const auto world = wrappedWorld(16, 2);  // W = 2048
    const int W = world.wrap().tiles;
    EQUAL(W, 2048, "world tiles");
    const auto east = TerrainNeighborhood::capture(world, {15, 0}, assets);
    const auto west = TerrainNeighborhood::capture(world, {0, 0}, assets);
    const TerrainSampler eastSampler(east), westSampler(west);
    double interior = 0, seam = 0;
    for (int z = 8; z < 248; z += 8) {
        // Both sides of the seam agree on every column.
        EQUAL(eastSampler.surface(W, z), westSampler.surface(0, z),
              "same column from both neighborhoods");
        EQUAL(westSampler.surface(-1, z), eastSampler.surface(W - 1, z),
              "same column from both neighborhoods");
        seam = std::max(seam, std::abs(eastSampler.surface(W - 1, z) -
                                       westSampler.surface(0, z)));
        for (int x = 16; x < 112; ++x)
            interior =
                std::max(interior, std::abs(westSampler.surface(x, z) -
                                            westSampler.surface(x + 1, z)));
    }
    // The seam step looks like any other neighbouring column step.
    CHECK(seam <= interior + 1e-9);
    // Surface heights from the LOD sampler wrap the same way.
    SurfaceSampler surface(world, assets);
    for (int z : {10, 100, 200}) {
        EQUAL(surface.height(-1, z), surface.height(W - 1, z), "wrap -1");
        EQUAL(surface.height(W, z), surface.height(0, z), "wrap W");
    }
}

TEST(wrap_chunks_tiles_ray_editor) {
    SeamFixture f;
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    test::fill(f.load({7, 0, 0}), 1);
    test::fill(f.load({0, 0, 0}), 0);
    const int local = 5, y = SeamFixture::BASE_Y + local;
    // Tiles past either X end resolve to the canonical column.
    CHECK(f.chunks.tileAt(-1, y, 3) == f.chunks.tileAt(127, y, 3));
    CHECK(f.chunks.tileAt(128, y, 3) == f.chunks.tileAt(0, y, 3));
    // A ray leaving x = 0 towards -X hits the solid column at x = 127.
    const auto hit = castTileRay(f.chunks, 0.5f, y + .5f, 3.5f, -1, 0, 0, 8);
    CHECK(hit.has_value());
    EQUAL(hit->tx, 127, "hit reported canonically");
    EQUAL(hit->placementOffset.x, 1, "hit face");
    // Placing against that face from the other side lands in chunk 0.
    f.tile(127, local, 3).block_id = 0;
    std::vector<BlockChange> changes;
    editor.blockChanged.connect(
        [&](const BlockChange& c) { changes.push_back(c); });
    EQUAL(int(editor.placeBlock({-1, y, 3}, 2)), int(EditStatus::Applied),
          "place past the seam");
    EQUAL(int(f.tile(127, local, 3).block_id), 2, "placed at canonical tile");
    EQUAL(changes.size(), size_t(1), "one change");
    EQUAL(changes[0].pos.x, 127, "change reported canonically");
    EQUAL(int(editor.placeBlock({128, y, 3}, 2)), int(EditStatus::Applied),
          "place past the far end");
    EQUAL(int(f.tile(0, local, 3).block_id), 2, "placed at x = 0");
}

TEST(wrap_sunlight_crosses_seam) {
    // Same tunnel as sunlight_cross_pos_x, from chunk 7 into chunk 0.
    SeamFixture f;
    for (unsigned y = 0; y < 2; ++y) {
        test::fill(f.load({7, y, 0}), 1);
        test::fill(f.load({0, y, 0}), 1);
    }
    const int source = 7 * 16 + 14;
    for (int y = 20; y < 32; ++y) f.tile(source, y, 8).block_id = 0;
    for (int x = source; x <= source + 17; ++x) f.tile(x, 20, 8).block_id = 0;
    f.light();
    for (int distance = 0; distance <= 17; ++distance)
        f.expectSun(source + distance, 20, 8, std::max(0, 15 - distance));
}

TEST(wrap_lod_selection_across_seam) {
    constexpr int period = 8192, depth = 4096;
    constexpr float view = 2048;
    CHECK(TerrainLod::wrapsExactly(period, view));
    CHECK(!TerrainLod::wrapsExactly(6 * 128, view));
    const Vec3 eye{period - 10.f, 500, 2000};
    const auto layout = TerrainLod::select(
        period, depth, eye, 1080, [](const auto& p) { return p.spacing * .4f; },
        false, 2, 128, eye, view, period);
    CHECK(!layout.empty());
    std::set<TerrainLod::Patch> unique(layout.begin(), layout.end());
    EQUAL(unique.size(), layout.size(), "no patch twice");
    const auto owner = [&](int x, int z) {
        int found = -1, count = 0;
        for (size_t i = 0; i < layout.size(); ++i) {
            const auto& p = layout[i];
            if (x >= p.x && x < p.x + p.size() && z >= p.z &&
                z < p.z + p.size()) {
                found = int(i);
                ++count;
            }
        }
        CHECK(count <= 1);
        return found;
    };
    for (const auto& p : layout) {
        CHECK(p.x >= 0 && p.x + p.size() <= period);
        CHECK(p.z >= 0 && p.z < depth);
    }
    // Both sides of the seam are covered, finely next to the eye.
    for (const int x : {period - 1000, period - 1, 0, 1000})
        for (const int z : {1500, 2000, 2500}) CHECK(owner(x, z) >= 0);
    EQUAL(layout[owner(0, 2000)].spacing, 1, "exact next to the eye");
    // 2:1 balance holds between patches touching across the seam.
    for (int z = 0; z < depth; z += 32) {
        const int a = owner(period - 1, z), b = owner(0, z);
        if (a < 0 || b < 0) continue;
        const int sa = layout[a].spacing, sb = layout[b].spacing;
        CHECK(sa <= 2 * sb && sb <= 2 * sa);
    }
    // Without a period nothing past x = 0 is selected.
    const auto bounded = TerrainLod::select(
        period, depth, eye, 1080, [](const auto& p) { return p.spacing * .4f; },
        false, 2, 128, eye, view);
    for (const auto& p : bounded) CHECK(p.x + p.size() > eye.x - view);
}

TEST(wrap_lod_build_has_no_seam_walls) {
    test::Assets assets;
    const auto world = wrappedWorld(16, 4);
    SurfaceSampler sampler(world, assets);
    std::atomic_bool running{false};
    const TerrainLod::Patch patch{0, 128, 4};
    const auto lowestAtX0 = [&](bool wrapX) {
        const auto mesh = TerrainLod::build(patch, sampler, running, 8, wrapX);
        float low = 1e9f;
        for (const auto& v : mesh.vertices)
            if (v.x == 0) low = std::min(low, v.y);
        return low;
    };
    // Bounded: a wall down to the floor closes the world edge.
    EQUAL(lowestAtX0(false), 0.f, "edge wall");
    // Wrapped: only a skirt, like any inner edge.
    CHECK(lowestAtX0(true) > 300);
}

// ---------------------------------------------------------------------------
// Z wrapping, the Ice Grave and rectangular topology.

namespace {
World rectangularWorld(int width, int depth, int surface = 430) {
    World world{};
    world.width = width;
    world.height = depth;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    world.genSettings.width = width;
    world.genSettings.height = depth;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.regions.resize(width * depth);
    for (int z = 0; z < depth; ++z)
        for (int x = 0; x < width; ++x) {
            auto& r = world.regions[z * width + x];
            r = test::regionAt(surface);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = LandType::HILLS;
            r.vegetation = VegetationType::GRASS;
        }
    test::bindSelector(world);
    return world;
}

struct SeamZFixture : test::WorldFixture {
    SeamZFixture() {
        world.width = 1;
        world.height = 1;
        world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    }
    static constexpr int D = 128;
};

struct SeamZSunlightFixture : test::SunlightFixture {
    SeamZSunlightFixture() {
        world.width = 1;
        world.height = 1;
        world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    }
};
}  // namespace

TEST(wrap_helper_math_rectangular) {
    const WorldWrap wrap = WorldWrap::fromRegions(2, 3);
    EQUAL(wrap.tiles, 256, "x period");
    EQUAL(wrap.depth, 384, "z period");
    EQUAL(wrap.chunks(), 16, "x chunks");
    EQUAL(wrap.chunksZ(), 24, "z chunks");
    EQUAL(wrap.regions(), 2, "x regions");
    EQUAL(wrap.regionsZ(), 3, "z regions");
    EQUAL(wrap.wrapTileZ(-1), int64_t(383), "tile z -1");
    EQUAL(wrap.wrapTileZ(384), int64_t(0), "tile z D");
    EQUAL(wrap.wrapTileZ(384 * 3 + 5), int64_t(5), "multi-period z");
    EQUAL(wrap.wrapChunkZ(-1), int64_t(23), "chunk z -1");
    EQUAL(wrap.wrapRegionZ(-1), int64_t(2), "region z -1");
    EQUAL(wrap.deltaTileZ(383, 0), int64_t(-1), "nearest z behind seam");
    EQUAL(wrap.deltaTileZ(0, 383), int64_t(1), "nearest z past seam");
    EQUAL(wrap.deltaTileZ(192, 0), int64_t(-192), "z half period");
    EQUAL(wrap.deltaChunkZ(23, 1), int64_t(-2), "z chunk delta");
    CHECK(std::abs(wrap.imageZ(382.5, 3) - -1.5) < 1e-9);
    CHECK(std::abs(wrap.wrapZ(-0.25) - 383.75) < 1e-9);
    // A diagonal corner wraps on both axes at once.
    const int64_t cx = wrap.wrapTile(-1), cz = wrap.wrapTileZ(-1);
    EQUAL(cx, int64_t(255), "diagonal x");
    EQUAL(cz, int64_t(383), "diagonal z");
    EQUAL(wrap.deltaTile(cx, 0), int64_t(-1), "diagonal x delta");
    EQUAL(wrap.deltaTileZ(cz, 0), int64_t(-1), "diagonal z delta");
    const WorldWrap legacy = WorldWrap::fromRegions(2);
    CHECK(!legacy.wrapsZ());
    EQUAL(legacy.wrapTileZ(-5), int64_t(-5), "disabled z wrap");
}

TEST(wrap_world_versions_select_topology) {
    World world;
    world.width = 8;
    world.height = 4;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion - 1;
    CHECK(!world.wrap().wrapsZ());
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    CHECK(world.wrap().wrapsZ());
    EQUAL(world.wrap().depth, 4 * WorldWrap::RegionSize, "wrapped depth");
}

TEST(wrap_z_chunks_tiles_ray_editor) {
    SeamZFixture f;
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    test::fill(f.load({0, 0, 7}), 1);
    test::fill(f.load({0, 0, 0}), 0);
    const int x = 3, y = 5, local = 5;
    CHECK(f.chunks.tileAt(x, y, -1) == f.chunks.tileAt(x, y, 127));
    CHECK(f.chunks.tileAt(x, y, 128) == f.chunks.tileAt(x, y, 0));
    // A ray leaving z = 0 towards -Z hits the solid column at z = 127.
    const auto hit = castTileRay(f.chunks, x + .5f, y + .5f, .5f, 0, 0, -1, 8);
    CHECK(hit.has_value());
    EQUAL(hit->tz, 127, "hit reported canonically");
    EQUAL(hit->placementOffset.z, 1, "hit face");
    f.tile(x, local, 127).block_id = 0;
    std::vector<BlockChange> changes;
    editor.blockChanged.connect(
        [&](const BlockChange& c) { changes.push_back(c); });
    EQUAL(int(editor.placeBlock({x, y, -1}, 2)), int(EditStatus::Applied),
          "place past the pole");
    EQUAL(int(f.tile(x, local, 127).block_id), 2, "placed at canonical tile");
    EQUAL(changes.size(), size_t(1), "one change");
    EQUAL(changes[0].pos.z, 127, "change reported canonically");
    EQUAL(int(editor.placeBlock({x, y, 128}, 2)), int(EditStatus::Applied),
          "place past the far end");
    EQUAL(int(f.tile(x, local, 0).block_id), 2, "placed at z = 0");
    // The diagonal corner behaves like the X seam only.
    CHECK(f.chunks.tileAt(-1, y, -1) == f.chunks.tileAt(127, y, 127));
}

TEST(wrap_z_sunlight_crosses_seam) {
    SeamZSunlightFixture f;
    for (unsigned y = 0; y < 2; ++y) {
        test::fill(f.load({0, y, 7}), 1);
        test::fill(f.load({0, y, 0}), 1);
    }
    const int source = 7 * 16 + 14;
    for (int y = 20; y < 32; ++y) f.tile(8, y, source).block_id = 0;
    for (int z = source; z <= source + 17; ++z) f.tile(8, 20, z).block_id = 0;
    f.light();
    for (int distance = 0; distance <= 17; ++distance)
        f.expectSun(8, 20, source + distance, std::max(0, 15 - distance));
}

TEST(wrap_z_lod_partial_root) {
    constexpr int depth = 300 * 128;  // 300 regions
    constexpr float view = 4096;
    constexpr int periodX = 16384;
    const Vec3 eye{500, 500, 10};
    const auto layout = TerrainLod::select(
        periodX, depth, eye, 1080,
        [](const auto& p) { return p.spacing * .4f; }, false, 2, 128, eye, view,
        periodX, depth);
    CHECK(!layout.empty());
    std::set<TerrainLod::Patch> unique(layout.begin(), layout.end());
    EQUAL(unique.size(), layout.size(), "no patch twice");
    for (const auto& p : layout) {
        CHECK(p.z >= 0);
        CHECK(p.z + p.zExtent() <= depth);
        CHECK(p.x >= 0 && p.x + p.size() <= periodX);
    }
    const auto owner = [&](int x, int z) {
        int found = -1, count = 0;
        for (size_t i = 0; i < layout.size(); ++i) {
            const auto& p = layout[i];
            if (x >= p.x && x < p.x + p.size() && z >= p.z &&
                z < p.z + p.zExtent()) {
                found = int(i);
                ++count;
            }
        }
        CHECK(count <= 1);
        return found;
    };
    for (const int z : {depth - 1000, depth - 1, 0, 1000})
        for (const int x : {300, 500, 1200}) CHECK(owner(x, z) >= 0);
    // Both sides refine across the seam. The southern tiles still belong
    // to a root covering the 12 real regions, including during fallback.
    auto south = layout[owner(500, depth - 2)];
    const auto north = layout[owner(500, 2)];
    EQUAL(south.spacing, 1, "southern detail");
    EQUAL(north.spacing, 1, "northern detail");
    while (south.spacing < TerrainLod::RootSpacing)
        south = TerrainLod::parent(south, depth);
    EQUAL(south.z, 18 * 2048, "final root start");
    EQUAL(south.zExtent(), 12 * 128, "final root extent");
}

TEST(wrap_z_surface_and_climate_continuous) {
    test::Assets assets;
    auto world = rectangularWorld(2, 4);  // 256 x 512 tiles
    const int depth = world.wrap().depth;
    SurfaceSampler surface(world, assets);
    for (int x : {0, 37, 127, 128, 255}) {
        EQUAL(surface.height(x, 0), surface.height(x, depth), "wrapped depth");
        EQUAL(surface.height(x, -1), surface.height(x, depth - 1),
              "wrapped -1");
    }
    // The last and first tiles behave like adjacent samples of one field.
    for (int x : {3, 57, 130}) {
        double interior = 0;
        for (int z = 1; z < depth; ++z)
            interior =
                std::max(interior, std::abs(double(surface.height(x, z)) -
                                            double(surface.height(x, z - 1))));
        const double seam = std::abs(double(surface.height(x, 0)) -
                                     double(surface.height(x, depth - 1)));
        CHECK(seam <= interior + .5);
        // The Ice Grave's margin is continuous across the same step.
        auto grave = rectangularWorld(2, 4);
        for (int gx = 0; gx < 2; ++gx) {
            grave.regions[gx].addFeature(FeatureMask::ICE_GRAVE);
            grave.regions[3 * 2 + gx].addFeature(FeatureMask::ICE_GRAVE);
        }
        const int gDepth = grave.wrap().depth;
        CHECK(std::abs(ice_grave::weightAt(grave, x % 128, gDepth - 1) -
                       ice_grave::weightAt(grave, x % 128, 0)) < .01f);
    }
    for (int x : {0, 64, 128}) {
        CHECK(std::abs(world_climate::at(world, x + .3, .001, 90.0).seasonalC -
                       world_climate::at(world, x + .3, depth - .001, 90.0)
                           .seasonalC) < .01f);
        const auto before = world_weather::at(world, x + .3, .001, 7.3, 70.0);
        const auto after =
            world_weather::at(world, x + .3, depth - .001, 7.3, 70.0);
        CHECK(std::abs(before.temperatureC - after.temperatureC) < .01f);
        CHECK(std::abs(before.cloudCover - after.cloudCover) < .01f);
        CHECK(std::abs(before.precipitationRate - after.precipitationRate) <
              .01f);
    }
}

TEST(ice_grave_weight_margin) {
    auto world = rectangularWorld(8, 8);
    world.min_temp_c = -40;
    world.max_temp_c = 50;
    // A cold stretch on the north pole, with one warm neighbour in the
    // middle so the taper also follows an X boundary.
    for (int x = 0; x < 8; ++x)
        world.regions[x].addFeature(FeatureMask::ICE_GRAVE);
    world.regions[3 * 8 + 3].addFeature(FeatureMask::ICE_GRAVE);
    const double size = WorldWrap::RegionSize;
    const auto at = [&](int x, int z) {
        return ice_grave::weightAt(world, (x + .5) * size, (z + .5) * size);
    };
    EQUAL(at(0, 0), 1.f, "core is full strength");
    EQUAL(at(6, 5), 0.f, "far interior stays ordinary");
    // Row 7 is the southern pole and row 0 the northern: wrapped neighbours.
    CHECK(at(0, 7) > .0f);
    // The taper runs over one region: row 1 is warm, but its northern edge
    // touches row 0 and its southern edge does not.
    const float northEdge =
        ice_grave::weightAt(world, 1.5 * size, 1 * size + .01);
    const float southEdge =
        ice_grave::weightAt(world, 1.5 * size, 2 * size - .01);
    CHECK(northEdge > .9f);
    CHECK(southEdge < .1f);
    CHECK(northEdge > southEdge);
    // The middle stretch ends sideways with the same continuous margin.
    const float inside = ice_grave::weightAt(world, 3.5 * size, 3.5 * size);
    const float outside = ice_grave::weightAt(world, 4.5 * size, 3.5 * size);
    const float farther = ice_grave::weightAt(world, 5.5 * size, 3.5 * size);
    EQUAL(inside, 1.f, "flagged cell");
    CHECK(outside > 0.f && outside < 1.f);
    EQUAL(farther, 0.f, "taper ends after one region");
    // The final outdoor sample cools toward the configured minimum, and a
    // zero-weight column keeps its ordinary climate.
    const double day = 90;
    const auto core = world_climate::at(world, .5 * size, .5 * size, day, 430);
    const auto warm =
        world_climate::at(world, 6.5 * size, 5.5 * size, day, 430);
    CHECK(core.temperatureC < warm.temperatureC);
    CHECK(std::abs(warm.temperatureC - (warm.meanC + warm.seasonalC +
                                        warm.dailyC + warm.elevationC)) < .01f);
}

TEST(ice_grave_deep_water_column) {
    test::Assets assets;
    World world;
    world.width = 1;
    world.height = 1;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    world.min_temp_c = -40;
    world.genSettings = WorldGenSettings::fromSeed(77);
    world.regions.resize(1);
    auto& region = world.regions[0];
    region = test::regionAt(40);  // well below sea level
    region.coord = {0, 0};
    region.land = LandType::DEEP_WATER;
    region.addFeature(FeatureMask::ICE_GRAVE);
    test::bindSelector(world);
    const auto terrain = TerrainNeighborhood::capture(world, {0, 0}, assets);
    const auto columns = TerrainSampler(terrain).columns(0, 0);
    int deepest = 0;
    for (const auto& column : columns.columns) {
        deepest = std::max(deepest, int(column.iceDepth));
        CHECK(column.iceDepth > 0);
        CHECK(column.generatedWet);
        // Any water deeper than 127 m must not saturate the old int8 cap.
        if (column.water.topTile() - column.surface_y > 127)
            CHECK(column.iceDepth > 127);
    }
    CHECK(deepest > 127);
    // Every cell below the waterline is frozen, and the column reports the
    // full snow stock to air-chunk culling.
    const ChunkCoord above{0, 25, 0};
    CHECK(!LocationGenerator{}.isAirChunk(above, columns));
    for (const auto& column : columns.columns)
        EQUAL(int(column.snowDepth), ice_grave::SnowDepth, "core snow stock");
    // Generate the containing slab: the deepest column is solid ice from the
    // first free cell above the bed to the waterline, with no water left.
    const auto& deepestColumn = *std::max_element(
        columns.columns.begin(), columns.columns.end(),
        [](const auto& a, const auto& b) { return a.iceDepth < b.iceDepth; });
    const int index = int(&deepestColumn - columns.columns.begin());
    const int lx = index % Chunk::SIZE_X, lz = index / Chunk::SIZE_X;
    const ChunkCoord slab{0u, unsigned(deepestColumn.surface_y / Chunk::SIZE_Y),
                          0u};
    std::vector<RegionLayer> layers = {
        {RegionLayerType::Rock, 1, 1024, 0, 0, 1}};
    Chunk chunk;
    LocationGenerator{}.generateChunk(chunk, slab, {0, 0, 0}, region, layers,
                                      {}, &columns, 4, 5);
    int frozen = 0;
    for (int y = deepestColumn.surface_y + 1;
         y < deepestColumn.water.topTile() + 1; ++y) {
        const int ly = y - int(slab.y) * Chunk::SIZE_Y;
        if (ly < 0 || ly >= Chunk::SIZE_Y) continue;
        const auto& tile = chunk.tiles[lz][ly][lx];
        EQUAL(int(tile.block_id), 4, "full-depth ice solid");
        EQUAL(int(tile.liquid), int(LiquidType::None),
              "frozen cell has no liquid");
        CHECK(tile.isSolid());
        ++frozen;
    }
    CHECK(frozen > 0);
    CHECK(frozen <= Chunk::SIZE_Y);
}

TEST(ice_grave_feature_and_warm_world) {
    test::Assets assets;
    // Synthetic whole-world generation needs a base rock for every crust:
    // the default fixture only carries a continental intrusive rock.
    auto& rocks = const_cast<DataStorage<Rock>&>(assets.getStorage<Rock>());
    for (const auto category :
         {RockType::IGNEOUS_EXTRUSIVE, RockType::SEDIMENTARY}) {
        Rock rock = rocks.items.front();
        rock.id = rocks.items.size() + 1;
        rock.name = category == RockType::IGNEOUS_EXTRUSIVE
                        ? "test_extrusive"
                        : "test_sedimentary";
        rock.category = category;
        rocks.indexByName[rock.name] = rocks.items.size();
        rocks.items.push_back(rock);
    }
    const auto build = [&](float minC, float maxC) {
        auto settings = WorldGenSettings::fromSeed(20241128);
        settings.width = 4;
        settings.height = 8;
        settings.min_temp_c = minC;
        settings.max_temp_c = maxC;
        return WorldGenerator{}.generate(settings, &assets,
                                         [] { return false; });
    };
    const auto cold = build(-40, 50);
    const auto warm = build(10, 30);
    int coldFlags = 0, warmFlags = 0;
    for (int z = 0; z < warm.height; ++z)
        for (int x = 0; x < warm.width; ++x) {
            coldFlags += cold.regions[z * cold.width + x].hasFeature(
                             FeatureMask::ICE_GRAVE)
                             ? 1
                             : 0;
            warmFlags += warm.regions[z * warm.width + x].hasFeature(
                             FeatureMask::ICE_GRAVE)
                             ? 1
                             : 0;
        }
    CHECK(coldFlags > 0);
    EQUAL(warmFlags, 0, "a warm world has no Ice Grave");
    // Candidate rows only: every flagged region really is below the cutoff.
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 4; ++x) {
            const auto& r = cold.regions[z * 4 + x];
            if (r.hasFeature(FeatureMask::ICE_GRAVE))
                CHECK(ice_grave::eligible(r.temperature_c));
        }
    // The same tile samples repeat at Z + world depth even in the warm
    // world, and the Ice Grave is the only difference.
    SurfaceSampler coldSurface(cold, assets), warmSurface(warm, assets);
    const int depth = warm.wrap().depth;
    for (int x : {0, 100, 255, 300}) {
        EQUAL(warmSurface.height(x, 3), warmSurface.height(x, 3 + depth),
              "warm terrain repeats");
        EQUAL(warmSurface.height(x, 3), coldSurface.height(x, 3),
              "ordinary terrain is unchanged");
    }
    // A zero Ice Grave weight leaves the vegetation and feature rules alone.
    CHECK(ice_grave::weightAt(warm, 64, 64) == 0.f);
}

TEST(ice_grave_transition_strips_and_seasons) {
    auto world = rectangularWorld(2, 300, SEA_LEVEL_Y + 20);
    world.min_temp_c = -40;
    world.max_temp_c = 50;
    for (int x = 0; x < 2; ++x)
        for (const int z : {0, 1, 2, 297, 298, 299}) {
            auto& r = world.regions[size_t(z) * 2 + x];
            r.addFeature(FeatureMask::ICE_GRAVE);
            r.temperature_c = -30.f;
            r.land = LandType::PLAINS;
            r.vegetation = VegetationType::NONE;
        }
    const double size = WorldWrap::RegionSize;
    const auto weight = [&](int rz, double edge) {
        return ice_grave::weightAt(world, .5 * size, (rz + edge) * size);
    };
    // Complete bands: the inland transition rows are 3 and 296.
    CHECK(weight(3, .01) > .98f);
    CHECK(weight(3, .99) < .03f);
    CHECK(weight(296, .01) < .03f);
    CHECK(weight(296, .99) > .98f);
    // Both seasons: full weight reaches the configured minimum at both
    // transition endpoints, while the ordinary side keeps its seasonal
    // swing.
    for (const double day : {0.0, 180.0}) {
        const auto frozen =
            world_climate::at(world, size, .5 * size, day, SEA_LEVEL_Y + 20);
        CHECK(std::abs(frozen.temperatureC - world.min_temp_c) < .01f);
        const auto ordinary =
            world_climate::at(world, size, 150.5 * size, day, SEA_LEVEL_Y + 20);
        CHECK(ordinary.temperatureC > world.min_temp_c + 5.f);
    }
    // A dry sloping column in the core still accepts the full pack; the
    // transition exposes the ordinary slope retention.
    test::Assets assets;
    const auto coreTerrain =
        TerrainNeighborhood::capture(world, {0, 1}, assets);
    const auto core = TerrainSampler(coreTerrain).columns(0, 1);
    for (const auto& column : core.columns)
        if (!column.generatedWet)
            EQUAL(int(column.snowDepth), ice_grave::SnowDepth, "core dry snow");
}

TEST(wrap_z_edit_save_reload) {
    SeamZFixture f;
    test::fill(f.load({0, 0, 7}), 1);
    test::fill(f.load({0, 0, 0}), 0);
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    f.tile(3, 5, 127).block_id = 0;
    EQUAL(int(editor.placeBlock({3, 5, -1}, 2)), int(EditStatus::Applied),
          "edit past the pole");
    EQUAL(int(f.tile(3, 5, 127).block_id), 2, "canonical edit");
    const auto* saved = f.chunks.getChunk({0, 0, 7});
    CHECK(saved != nullptr);
    const auto bytes = chunk_codec::encode(*saved);
    Chunk chunk;
    chunk_codec::decode(bytes, chunk);
    EQUAL(int(chunk.tiles[127 % Chunk::SIZE_Z][5][3].block_id), 2,
          "edit survives a reload");
    // The saved column is keyed canonically: z = 0 and z = 128 are the same.
    const auto* seam = f.chunks.tileAt(3, 5, 128);
    const auto* origin = f.chunks.tileAt(3, 5, 0);
    CHECK(seam && origin);
    EQUAL(int(seam->block_id), int(origin->block_id), "z = 128 is z = 0");
}

TEST(ice_grave_h300_core) {
    test::Assets assets;
    auto& rocks = const_cast<DataStorage<Rock>&>(assets.getStorage<Rock>());
    for (const auto category :
         {RockType::IGNEOUS_EXTRUSIVE, RockType::SEDIMENTARY}) {
        Rock rock = rocks.items.front();
        rock.id = rocks.items.size() + 1;
        rock.name = category == RockType::IGNEOUS_EXTRUSIVE
                        ? "test_extrusive"
                        : "test_sedimentary";
        rock.category = category;
        rocks.indexByName[rock.name] = rocks.items.size();
        rocks.items.push_back(rock);
    }
    const auto build = [&](float minC, float maxC) {
        auto settings = WorldGenSettings::fromSeed(9001);
        settings.width = 4;
        settings.height = 300;
        settings.min_temp_c = minC;
        settings.max_temp_c = maxC;
        return WorldGenerator{}.generate(settings, &assets,
                                         [] { return false; });
    };
    const auto cold = build(-40, 50);
    const auto warm = build(10, 30);
    EQUAL(cold.height, 300, "300 rows");
    int warmFlags = 0;
    int coldFlags = 0;
    for (int z = 0; z < 300; ++z)
        for (int x = 0; x < 4; ++x) {
            const auto& r = cold.regions[size_t(z) * 4 + x];
            const auto& w = warm.regions[size_t(z) * 4 + x];
            warmFlags += w.hasFeature(FeatureMask::ICE_GRAVE) ? 1 : 0;
            if (r.hasFeature(FeatureMask::ICE_GRAVE)) {
                ++coldFlags;
                const bool candidate = z < ice_grave::coreRegions(300) ||
                                       z >= 300 - ice_grave::coreRegions(300);
                CHECK(candidate);
                CHECK(ice_grave::eligible(r.temperature_c));
            }
        }
    EQUAL(warmFlags, 0, "no Ice Grave in a warm 300-row world");
    CHECK(coldFlags > 0);
    SurfaceSampler warmSurface(warm, assets);
    const int depth = warm.wrap().depth;
    EQUAL(depth, 300 * 128, "wrapped depth");
    for (int x : {0, 64, 255, 400}) {
        EQUAL(warmSurface.height(x, 0), warmSurface.height(x, depth),
              "warm pole repeats");
        CHECK(ice_grave::weightAt(warm, x, 0) == 0.f);
    }
}

TEST(wrap_z_grounded_probe_crosses_pole) {
    SeamZFixture f;
    for (unsigned y = 0; y < 2; ++y) {
        test::fill(f.load({0, y, 0}), 0);
        test::fill(f.load({0, y, 7}), 0);
    }
    for (int z : {0, 1, 126, 127}) f.tile(3, 5, z).block_id = 1;
    const auto probe = GroundedProbe::spawn(f.chunks, {3.5f, 6.f, .5f});
    CHECK(probe.has_value());
    EQUAL(probe->feet().z, .5, "spawn z");
    auto moving = *probe;
    moving.update(f.chunks, {0.f, -20.f}, .1f);
    CHECK(moving.feet().z > 126.f && moving.feet().z < 128.f);
    EQUAL(moving.feet().y, 6.f, "grounded across the pole");
    CHECK(moving.grounded());
}

TEST(wrap_z_hydrology_save_roundtrip) {
    test::Assets assets;
    auto& rocks = const_cast<DataStorage<Rock>&>(assets.getStorage<Rock>());
    for (const auto category :
         {RockType::IGNEOUS_EXTRUSIVE, RockType::SEDIMENTARY}) {
        Rock rock = rocks.items.front();
        rock.id = rocks.items.size() + 1;
        rock.name = category == RockType::IGNEOUS_EXTRUSIVE
                        ? "test_extrusive"
                        : "test_sedimentary";
        rock.category = category;
        rocks.indexByName[rock.name] = rocks.items.size();
        rocks.items.push_back(rock);
    }
    auto settings = WorldGenSettings::fromSeed(4242);
    settings.width = 4;
    settings.height = 8;
    const auto world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    CHECK(world.hydrology != nullptr);
    const auto root = std::filesystem::path(TEST_SCRATCH_DIR) / "wrap_z_map";
    std::filesystem::remove_all(root);
    const auto slot = save_catalog::create(world, {0, 0}, root);
    const auto reopened = save_catalog::readWorldMap(slot);
    std::filesystem::remove_all(root);
    CHECK(reopened != nullptr);
    CHECK(reopened->wrap().wrapsZ());
    EQUAL(reopened->generatorVersion, world.generatorVersion, "version");
    const int depth = world.wrap().depth;
    for (int x : {0, 63, 127, 255}) {
        for (int z : {0, 50, 127, 500}) {
            const auto before = world.hydrology->waterAt(x, z);
            EQUAL(reopened->hydrology->waterAt(x, z).surfaceY, before.surfaceY,
                  "saved hydrology surface");
            EQUAL(reopened->hydrology->waterAt(x, z + depth).surfaceY,
                  before.surfaceY, "wrapped hydrology surface");
        }
    }
}

TEST(wrap_render_frame_at_million_tiles) {
    const WorldWrap wrap = WorldWrap::fromRegions(8000, 8000);
    Camera camera;
    camera.position = {-0.00390625, 486.25, 0.0078125};
    camera.distance = 0;
    const auto expected = relativeTransform(camera, 0, 480, 0);
    const auto expectedPhase = surfaceEye(camera.eyeD(), 8192);
    // Keep the texture in the image it was originally built in.
    const auto expectedWindow = wrap.relativeWindow(
        -256, -256, 512, camera.position.x, camera.position.z);
    for (int x : {-1, 0, 1})
        for (int z : {-1, 0, 1}) {
            Camera copy = camera;
            copy.position.x += x * wrap.tiles;
            copy.position.z += z * wrap.depth;
            const auto eye = copy.eyeD();
            const auto transform = relativeTransform(
                copy, wrap.imageX(0, eye.x), 480, wrap.imageZ(0, eye.z));
            CHECK(transform == expected);
            CHECK(surfaceEye(eye, 8192) == expectedPhase);
            CHECK(wrap.relativeWindow(-256, -256, 512, eye.x, eye.z) ==
                  expectedWindow);
        }

    const WorldWrap legacy{wrap.tiles, 0};
    const auto oldWindow =
        legacy.relativeWindow(-256, -256, 512, camera.position.x + wrap.tiles,
                              camera.position.z + wrap.depth);
    CHECK(oldWindow.first == expectedWindow.first);
    CHECK(oldWindow.second == expectedWindow.second - wrap.depth);
}

TEST(wrap_z_lod_detail_join) {
    test::Assets assets;
    const auto world = rectangularWorld(2, 2);
    const auto wrap = world.wrap();
    SurfaceSampler sampler(world, assets);
    const auto edits = std::make_shared<EditMap>();
    auto edited = std::make_shared<ColumnEdit>();
    edited->groundY.fill(480);
    edited->groundBlock.fill(1);
    edited->waterY.fill(-1);
    (*edits)[editKey(1, 0)] = std::move(edited);
    sampler.setEdits(edits);
    const std::array layout{
        TerrainLod::Patch{0, wrap.depth - 64, 2},
    };
    const std::array columns{TerrainLod::SurfaceBand{1, 0, 30, 30}};
    const auto detailed = [](int, int z) { return z >= 0; };
    const auto bounded = TerrainLod::joinDetails(layout, columns, sampler,
                                                 detailed, wrap.tiles, 0);
    CHECK(bounded.vertices.empty());
    const auto wrapped = TerrainLod::joinDetails(
        layout, columns, sampler, detailed, wrap.tiles, wrap.depth);
    CHECK(!wrapped.vertices.empty());
    for (const auto& v : wrapped.vertices) CHECK(v.z == 0);

    const std::array otherImage{
        TerrainLod::SurfaceBand{1, wrap.chunksZ(), 30, 30}};
    const auto rebased = TerrainLod::joinDetails(
        layout, otherImage, sampler, [](int, int z) { return z >= 16; },
        wrap.tiles, wrap.depth, {0, wrap.depth});
    CHECK(rebased.indices == wrapped.indices);
    CHECK(rebased.vertices.size() == wrapped.vertices.size());
    for (size_t i = 0; i < wrapped.vertices.size(); ++i) {
        CHECK(rebased.vertices[i].x == wrapped.vertices[i].x);
        CHECK(rebased.vertices[i].y == wrapped.vertices[i].y);
        CHECK(rebased.vertices[i].z == wrapped.vertices[i].z);
    }
}

TEST(wrap_lod_patch_local_at_million_tiles) {
    test::Assets assets;
    const auto world = rectangularWorld(8000, 1, 350);
    const auto wrap = world.wrap();
    SurfaceSampler sampler(world, assets);
    const TerrainLod::Patch patch{wrap.tiles - 64, 32, 2};
    const std::atomic_bool running{false};
    const auto worldMesh =
        TerrainLod::build(patch, sampler, running, 16, true, false, true);
    const auto localMesh =
        TerrainLod::build(patch, sampler, running, 16, true, false, true, true);
    CHECK(!localMesh.vertices.empty());
    CHECK(!localMesh.water.vertices.empty());
    CHECK(localMesh.bounds.minX == 0);
    CHECK(localMesh.bounds.maxX == patch.size());
    CHECK(localMesh.bounds.minZ == 0);
    for (const auto& v : localMesh.water.vertices) {
        CHECK(v.x >= 0 && v.x <= patch.size());
        CHECK(v.z >= 0 && v.z <= patch.zExtent());
    }
    // Normals still sample the canonical terrain, including in local mode.
    EQUAL(localMesh.vertices.size(), worldMesh.vertices.size(),
          "ground vertices");
    for (size_t i = 0; i < localMesh.vertices.size(); ++i) {
        const auto& local = localMesh.vertices[i];
        const auto& absolute = worldMesh.vertices[i];
        CHECK(std::abs(double(local.x) + patch.x - absolute.x) <= 0.03125);
        CHECK(std::abs(local.z + patch.z - absolute.z) < 1e-4);
        CHECK(local.nx == absolute.nx && local.nz == absolute.nz);
    }
}
