#include <climits>
#include <cmath>
#include <map>

#include "test.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/sky/sky_diffuse_map.hpp"
#include "world/sky/sky_height_map.hpp"
#include "world/sky/sky_occlusion_map.hpp"
#include "world/structures/structure_voxels.hpp"
#include "world_fixture.hpp"

// Distant structure voxels (docs/handoff/structures.md): per-slab level
// planning and multi-block slabs.
namespace {
using namespace structure_voxels;

// Every tile of `bounds` lies in exactly one planned slab.
void expectExactCover(const TileBox& bounds, const std::vector<Planned>& plan) {
    size_t covered = 0;
    for (const auto& p : plan) covered += bounds.intersect(boxOf(p)).volume();
    EQUAL(covered, bounds.volume(), "planned slabs cover the box once");
    for (size_t i = 0; i < plan.size(); ++i)
        for (size_t j = i + 1; j < plan.size(); ++j)
            CHECK(boxOf(plan[i]).intersect(boxOf(plan[j])).empty());
}

std::unordered_set<ChunkCoord> keys(const std::vector<Planned>& plan) {
    std::unordered_set<ChunkCoord> out;
    for (const auto& p : plan) out.insert(p.key);
    return out;
}
}  // namespace

TEST(structure_voxels_plan_levels) {
    // A structure 2 km long on a world that does not wrap; the eye at its
    // west end.
    const TileBox bounds{0, 64, 0, 2048, 192, 64};
    const WorldWrap none{};
    const auto plan = structure_voxels::plan(bounds, 10, 100, 30, none, {});
    expectExactCover(bounds, plan);
    std::map<int, int> perLevel;
    for (const auto& p : plan) {
        ++perLevel[levelOf(p.key)];
        // Each slab is at the level its distance allows (no hysteresis on
        // a first plan): a slab of level L > 0 lies beyond Limits[L - 1],
        // and its parent's distance is below Limits[L] (else it would be
        // coarser).
        const int level = levelOf(p.key);
        if (level > 0) CHECK(p.distance >= Limits[level - 1] - 1);
    }
    CHECK(perLevel[0] > 0);
    CHECK(perLevel[1] > 0);
    CHECK(perLevel[2] > 0);
    // Nearest first, and full tiles at the eye.
    for (size_t i = 1; i < plan.size(); ++i)
        CHECK(plan[i - 1].distance <= plan[i].distance);
    EQUAL(levelOf(plan.front().key), 0, "full tiles at the eye");
    // Far slabs are coarse: a level 0 slab lies in a level 1 cell nearer
    // than the first limit.
    for (const auto& p : plan)
        if (levelOf(p.key) == 0) CHECK(p.distance < Limits[0] + spanOf(1));
}

TEST(structure_voxels_plan_hysteresis) {
    const TileBox bounds{0, 0, 0, 1024, 64, 64};
    const WorldWrap none{};
    // A level-1 cell starts at x = 576. Move the eye to both sides of
    // its refinement threshold.
    const double thresholdX = 576 - Limits[0];
    const auto at = [&](double eyeX,
                        const std::unordered_set<ChunkCoord>& previous) {
        return structure_voxels::plan(bounds, eyeX, 32, 32, none, previous);
    };
    const auto levelAt = [](const std::vector<Planned>& plan, int tileX) {
        for (const auto& p : plan) {
            const auto box = boxOf(p);
            if (tileX >= box.x0 && tileX < box.x1 && box.y0 == 0 && box.z0 == 0)
                return levelOf(p.key);
        }
        return -1;
    };
    // Coarse while clearly beyond the limit.
    const auto far = at(thresholdX - 100, {});
    EQUAL(levelAt(far, 576), 1, "coarse beyond the limit");
    // Approaching to just inside the limit: still coarse (margin).
    const auto closer = at(thresholdX + 20, keys(far));
    EQUAL(levelAt(closer, 576), 1, "kept coarse within the margin");
    // Well inside: full tiles.
    const auto near = at(thresholdX + 100, keys(closer));
    EQUAL(levelAt(near, 576), 0, "full tiles inside the band");
    // Backing off to just beyond the limit: stays fine (margin).
    const auto back = at(thresholdX - 20, keys(near));
    EQUAL(levelAt(back, 576), 0, "kept fine within the margin");
    expectExactCover(bounds, back);
}

TEST(structure_voxels_plan_wraps) {
    // A structure across the X seam of a 2048-tile world: keys canonical,
    // distances measured to the copy nearest the eye.
    const WorldWrap wrap{2048};
    const TileBox bounds{-100, 0, 0, 100, 32, 32};
    const auto plan = structure_voxels::plan(bounds, 2040, 16, 16, wrap, {});
    expectExactCover(bounds, plan);
    for (const auto& p : plan) {
        const auto base = baseOf(p.key);
        CHECK(base.x < unsigned(2048 / spanOf(levelOf(p.key))));
        EQUAL(levelOf(p.key), 0, "the eye is beside it across the seam");
    }
}

TEST(structure_voxels_plan_chunk_handover) {
    // The orbit eye is far from the loaded chunks. The tree crosses the
    // seam and the detail box is in the camera target's canonical image.
    const WorldWrap wrap{2048};
    const TileBox bounds{-384, 512, 0, 128, 640, 64};
    const TileBox detail{1984, 512, 0, 2112, 640, 64};
    const TileBox detailAtTree{-64, 512, 0, 64, 640, 64};
    const auto plan =
        structure_voxels::plan(bounds, 900, 600, 32, wrap, {}, nullptr, detail);
    expectExactCover(bounds, plan);
    size_t exact = 0, coarse = 0;
    for (const auto& slab : plan) {
        const auto box = boxOf(slab);
        if (!box.intersect(detailAtTree).empty()) {
            EQUAL(levelOf(slab.key), 0, "only exact slabs hand over to chunks");
            ++exact;
        }
        if (levelOf(slab.key) == MaxLevel) ++coarse;
    }
    CHECK(exact > 0);
    CHECK(coarse > 0);
}

TEST(structure_voxels_plan_far_light_casters) {
    const WorldWrap wrap{4096};
    const TileBox branch{-64, 512, 0, 128, 528, 16};
    // The lamp sits across the seam from the branch's unwrapped origin.
    const std::array lampDetail{TileBox{4064, 496, -16, 4112, 544, 32}};
    const TileBox lightAtBranch{-32, 496, -16, 16, 544, 32};
    const auto near = plan(branch, 4080, 520, 8, wrap, {});
    const auto far =
        plan(branch, 1024, 520, 8, wrap, keys(near), nullptr, {}, lampDetail);
    expectExactCover(branch, far);
    size_t retained = 0, coarse = 0;
    for (const auto& slab : far) {
        if (!boxOf(slab).intersect(lightAtBranch).empty()) {
            EQUAL(levelOf(slab.key), 0, "branch by the far lamp stays exact");
            ++retained;
        } else if (levelOf(slab.key) == MaxLevel) {
            ++coarse;
        }
    }
    CHECK(retained > 0);
    CHECK(coarse > 0);

    // Freeing the shadow slot lets the same slabs coarsen again.
    const auto withoutLamp = plan(branch, 1024, 520, 8, wrap, keys(far));
    for (const auto& slab : withoutLamp)
        EQUAL(levelOf(slab.key), MaxLevel, "far branch with no shadow slot");
}

TEST(structure_voxels_slab_merge) {
    // Two structures overlapping in one slab: the first keeps its cells,
    // the second fills the rest with its own block.
    Slab wood;
    wood.block = 9;
    wood.bits.set(cellIndex(1, 1, 1));
    wood.bits.set(cellIndex(2, 1, 1));
    Slab stone;
    stone.block = 4;
    stone.bits.set(cellIndex(2, 1, 1));
    stone.bits.set(cellIndex(3, 1, 1));
    const auto wall = TileShape::make(TileShapeProfile::Wall10);
    stone.setShape(cellIndex(2, 1, 1), wall);
    stone.setShape(cellIndex(3, 1, 1), wall.rotated(1));
    wood.merge(stone);
    EQUAL(int(wood.bits.count()), 3, "union of cells");
    EQUAL(int(wood.blockAt(cellIndex(1, 1, 1))), 9, "own cell");
    EQUAL(int(wood.blockAt(cellIndex(2, 1, 1))), 9, "first keeps overlap");
    EQUAL(int(wood.blockAt(cellIndex(3, 1, 1))), 4, "other block");
    CHECK(wood.shapeAt(cellIndex(2, 1, 1)) == TileShape{});
    CHECK(wood.shapeAt(cellIndex(3, 1, 1)) == wall.rotated(1));
    // Same single block: no per-cell ids needed.
    Slab a, b;
    a.block = b.block = 9;
    b.bits.set(5);
    a.merge(b);
    CHECK(a.blocks.empty());
    CHECK(a.bits.test(5));

    Slabs enclosed;
    const ChunkCoord center{3, 3, 3}, neighbor{4, 3, 3};
    for (const ChunkCoord c : {center,
                               neighbor,
                               {2, 3, 3},
                               {3, 4, 3},
                               {3, 2, 3},
                               {3, 3, 4},
                               {3, 3, 2}})
        enclosed[c].bits.set();
    markEnclosed(enclosed, {});
    CHECK(enclosed.at(center).enclosed);
    enclosed.at(neighbor).setShape(cellIndex(0, 8, 8), wall);
    markEnclosed(enclosed, {});
    CHECK(!enclosed.at(center).enclosed);
}

namespace {
// Two separated levels with an empty slab in between. The bounds are
// deliberately conservative in Y and the void is absent from occupancy.
class SparseStructure final : public Source {
   public:
    SparseStructure(uint64_t id, uint64_t version, int x, uint8_t block)
        : sx(x / Side), block(block) {
        key = id;
        revision = version;
        bounds = {x, 640, 0, x + 2, 900, 1};
        auto out = std::make_shared<Occupancy>();
        out->add(sx, 40, 0);
        out->add(sx, 50, 0);
        occupied = std::move(out);
    }
    OccupancyPtr occupancy() const override { return occupied; }
    std::optional<Slab> rasterize(int level, int x, int y,
                                  int z) const override {
        CHECK(level == 0);
        if (x != sx || z != 0) return std::nullopt;
        CHECK(y == 40 || y == 50);
        Slab slab;
        const size_t a = cellIndex(0, 0, 0), b = cellIndex(1, 7, 0);
        slab.bits.set(a);
        slab.bits.set(b);
        slab.blocks.assign(Cells, block);
        slab.blocks[b] = 1;
        return slab;
    }

   private:
    int sx;
    uint8_t block;
    OccupancyPtr occupied;
};
}  // namespace

TEST(structure_chunk_stamping) {
    test::WorldFixture f;
    f.world.width = 4;
    f.world.height = 1;
    f.world.regions.assign(4, test::regionAt(SEA_LEVEL_Y + 24));
    for (unsigned x = 0; x < 4; ++x) f.world.regions[x].coord = {x, 0};
    const auto& region = f.world.regions.front();
    const auto acrossSeam = std::make_shared<SparseStructure>(1, 1, 512, 5);
    const auto local = std::make_shared<SparseStructure>(2, 1, 0, 6);
    f.chunks.setGeneratedStructureKinds(
        {Kind(1, {{local, 0, 0}}), Kind(256, {{acrossSeam, 257, 0, true}})});
    std::vector<SourcePtr> landmarks;
    f.chunks.appendStructureLandmarks(landmarks, {0, 640, 0}, 16);
    EQUAL(landmarks.size(), size_t(1), "only the landmark across the seam");
    EQUAL(landmarks.front()->key, acrossSeam->key, "landmark source");

    const ChunkCoord lower{0, 40, 0}, gap{0, 45, 0}, upper{0, 50, 0};
    for (const auto coord : {ChunkCoord{0, 0, 0}, lower, gap, upper})
        f.chunks.registerChunk(coord, {}, &region);
    f.chunks.request(lower);
    f.chunks.update();
    f.wait();
    f.chunks.update();
    CHECK(f.chunks.isReady(lower));
    EQUAL(f.tile(0, 640, 0).block_id, 5, "lowest key wins across kinds");
    EQUAL(f.tile(1, 647, 0).block_id, 1, "per-cell block id");
    EQUAL(f.chunks.getColumnTopY(0, 0), 807, "highest occupied tile");

    f.chunks.request(gap);
    f.chunks.update();
    CHECK(f.chunks.isReady(gap));
    EQUAL(f.chunks.generationInFlight(), size_t(0), "known air uses no job");
    CHECK(f.tile(0, 720, 0).isAir());

    // Update after a worker has read the old revision but before collection.
    f.chunks.request(upper);
    f.chunks.update();
    f.wait();
    const auto revised = std::make_shared<SparseStructure>(1, 2, 512, 4);
    f.chunks.setGeneratedStructureKinds({Kind(256, {{revised, 257, 0, true}})});
    f.chunks.update();
    CHECK(!f.chunks.isReady(upper));
    f.wait();
    f.chunks.update();
    CHECK(f.chunks.isReady(upper));
    EQUAL(f.tile(0, 800, 0).block_id, 4, "retried against the new source");

    TerrainEdits edits;
    SkyHeightMap sky(f.chunks, edits, f.assets.getStorage<Block>(), f.pool);
    sky.request(0, 0);
    sky.update();
    f.wait();
    sky.update();
    EQUAL(sky.top(0, 0).value_or(INT_MIN), 800, "first tile's top");
    EQUAL(sky.top(1, 0).value_or(INT_MIN), 807, "neighbour's own top");

    // Saved chunks remain authoritative, including air where the source
    // still has blocks. Stage 4 will decide which edits to save.
    Chunk saved;
    saved.tiles[0][0][0].block_id = 1;
    f.chunks.registerChunk(
        upper, {}, &region,
        std::make_shared<const Bytes>(chunk_codec::encode(saved)));
    f.chunks.request(upper);
    f.chunks.update();
    f.wait();
    f.chunks.update();
    EQUAL(f.tile(0, 800, 0).block_id, 1, "saved tile wins");
    CHECK(f.tile(1, 807, 0).isAir());
}

TEST(structure_stamp_only_fills_air) {
    Chunk chunk;
    chunk.tiles[0][0][0].block_id = 1;
    chunk.tiles[0][0][1].liquid = LiquidType::Water;
    Slab slab;
    slab.block = 5;
    for (int x = 0; x < 3; ++x) slab.bits.set(cellIndex(x, 0, 0));
    const auto slabShape = TileShape::make(TileShapeProfile::Slab);
    slab.setShape(cellIndex(1, 0, 0), slabShape);
    slab.setShape(cellIndex(2, 0, 0), slabShape);
    EQUAL(stamp(chunk, slab), 1, "only one air tile");
    EQUAL(chunk.tiles[0][0][0].block_id, 1, "keeps existing terrain");
    CHECK(chunk.tiles[0][0][1].isLiquid());
    EQUAL(chunk.tiles[0][0][1].block_id, 0, "keeps liquid");
    EQUAL(chunk.tiles[0][0][2].block_id, 5, "fills air");
    CHECK(chunk.cellAt(1, 0, 0).shape == TileShape{});
    CHECK(chunk.cellAt(2, 0, 0).shape == slabShape);
}

// Footprints and sky occlusion (docs/handoff/structures.md, step 2).
namespace {
// A structure made of boxes of one block (a castle in miniature): cells of
// coarse levels are solid when at least a quarter of their tiles are.
class BoxSource : public Source {
   public:
    BoxSource(std::vector<TileBox> parts, uint64_t rev = 1,
              std::optional<TileBox> change = std::nullopt)
        : parts(std::move(parts)), change(change) {
        key = 7;
        revision = rev;
        bounds = this->parts.front();
        for (const auto& p : this->parts)
            bounds = {std::min(bounds.x0, p.x0), std::min(bounds.y0, p.y0),
                      std::min(bounds.z0, p.z0), std::max(bounds.x1, p.x1),
                      std::max(bounds.y1, p.y1), std::max(bounds.z1, p.z1)};
    }
    std::optional<Slab> rasterize(int level, int sx, int sy,
                                  int sz) const override {
        const int c = 1 << level, s = spanOf(level);
        Slab slab;
        slab.block = 3;
        for (int z = 0; z < Side; ++z)
            for (int y = 0; y < Side; ++y)
                for (int x = 0; x < Side; ++x) {
                    const TileBox cell{
                        sx * s + x * c,       sy * s + y * c,
                        sz * s + z * c,       sx * s + (x + 1) * c,
                        sy * s + (y + 1) * c, sz * s + (z + 1) * c};
                    size_t solid = 0;
                    for (const auto& p : parts)
                        solid += p.intersect(cell).volume();
                    if (solid * 4 >= cell.volume())
                        slab.bits.set(cellIndex(x, y, z));
                }
        if (slab.bits.none()) return std::nullopt;
        return slab;
    }
    std::optional<TileBox> changedSince(const Source&) const override {
        return change;
    }

   private:
    std::vector<TileBox> parts;
    std::optional<TileBox> change;
};
}  // namespace

TEST(structure_footprint_tops) {
    // A roof one tile thick on a pillar: the roof casts, at its top cell.
    const BoxSource castle({{0, 100, 0, 64, 101, 64}, {0, 0, 0, 4, 100, 4}});
    const auto fp = footprint(castle, nullptr);
    EQUAL(fp->tops.size(), size_t(16 * 16), "one column per 4x4 cell");
    for (const auto& [key, top] : fp->tops) EQUAL(top, 104, "roof cell top");
}

TEST(structure_footprint_incremental) {
    // A new tower on one corner of a wide roof: only its slab columns are
    // rasterized again, and the result equals a full rebuild.
    const std::vector<TileBox> roof{{0, 100, 0, 256, 104, 256}};
    auto grown = roof;
    grown.push_back({200, 104, 200, 208, 300, 208});
    const BoxSource before(roof, 1);
    const BoxSource after(grown, 2, TileBox{200, 104, 200, 208, 300, 208});
    const auto old = footprint(before, nullptr);
    const auto full = footprint(after, nullptr);
    const auto partial =
        footprint(after, nullptr, old.get(), after.changedSince(before));
    CHECK(*partial == *full);
    EQUAL(full->tops.at(Footprint::packColumn(50, 50)), 300, "tower top");
    EQUAL(full->tops.at(Footprint::packColumn(10, 10)), 104, "roof top");
}

namespace {
void buildOcclusion(SkyOcclusionMap& map, const Source& source, int eyeX,
                    int eyeZ, int period) {
    const auto& box = source.bounds;
    std::vector<int> tops;
    source.skyTops(box, tops);
    map.build(eyeX, eyeZ, [&](int x0, int z0, std::vector<float>& heights) {
        constexpr int Cell = SkyOcclusionMap::TilesPerTexel;
        for (int z = box.z0; z < box.z1; ++z)
            for (int x = box.x0; x < box.x1; ++x) {
                const int top =
                    tops[size_t(z - box.z0) * (box.x1 - box.x0) + x - box.x0];
                if (top == INT_MIN) continue;
                const int tx =
                    int((eyeX + WorldWrap::delta(x, eyeX, period) - x0) / Cell);
                const int tz = (z - z0) / Cell;
                auto& height =
                    heights.at(size_t(tz) * SkyOcclusionMap::Size + tx);
                height = std::max(height, float(top + 1));
            }
    });
}
}  // namespace

TEST(sky_occlusion_matches_sunlight) {
    // Under a 256x256 roof the voxel sunlight is 15 - d, d the 4-neighbour
    // distance to the nearest open column; the map gives the same within a
    // light level at texel centres, independent of the roof's height.
    const BoxSource roof({{0, 400, 0, 256, 404, 256}});
    SkyOcclusionMap map;
    buildOcclusion(map, roof, 128, 128, 0);
    EQUAL(map.occluded(), size_t(64 * 64), "roof texels");
    for (int k = 0; k < 8; ++k)
        for (int z : {130, 2 + 4 * k}) {
            const int x = 2 + 4 * k;  // texel centre, tile column x
            const int d = std::min({x + 1, 256 - x, z + 1, 256 - z});
            const float expected = std::max(0, 15 - d) / 15.f;
            const float got = map.sky(x + 0.5, 64, z + 0.5);
            CHECK(std::abs(got - expected) <= 1.f / 15 + 1e-4f);
        }
    CHECK(map.sky(128, 64, 128) < 1.f / 15);  // dark well under the roof
    EQUAL(map.sky(128, 420, 128), 1.f, "full sky above it");
    EQUAL(map.sky(-10, 64, 128), 1.f, "full sky beside it");
    EQUAL(map.sky(128, 64, 300), 1.f, "full sky beside it");
}

TEST(sky_occlusion_by_height) {
    // Light reaches a point from columns whose occluders all lie below it:
    // a low roof (top 100) beside a high one (top 400). Between the two
    // heights, the edge of the high roof is lit from the low side; below
    // both, the whole covered area is one roof.
    const BoxSource roofs(
        {{0, 96, 0, 128, 100, 256}, {128, 396, 0, 256, 400, 256}});
    SkyOcclusionMap map;
    buildOcclusion(map, roofs, 128, 128, 0);
    const int x = 130, z = 128;  // first texel under the high roof
    const float lit = map.sky(x + 0.5, 200, z + 0.5);
    CHECK(std::abs(lit - (15 - 3) / 15.f) <= 1.f / 15 + 1e-4f);
    CHECK(map.sky(x + 0.5, 50, z + 0.5) < 1.f / 15);
    // Deep under the high roof at that height: dark.
    CHECK(map.sky(200, 200, z) < 1.f / 15);
    // A tower on a wide plinth (a trunk on its flared base): beside the
    // tower above the plinth there is full sky.
    const BoxSource tower({{0, 0, 0, 64, 8, 64}, {24, 0, 24, 40, 300, 40}});
    SkyOcclusionMap towerMap;
    buildOcclusion(towerMap, tower, 32, 32, 0);
    EQUAL(towerMap.sky(20, 150, 32), 1.f, "beside the tower");
    // Inside it, two texels from the open side.
    CHECK(std::abs(towerMap.sky(32, 150, 32) -
                   SkyOcclusionMap::skyAtDistance(2)) < 1e-4f);
}

TEST(sky_occlusion_wraps) {
    // An overhang across the X seam of a 2048-tile world shades both sides
    // of the seam as seen from the eye.
    const BoxSource bridge({{-64, 200, 0, 64, 204, 128}});
    SkyOcclusionMap map;
    buildOcclusion(map, bridge, 2040, 64, 2048);
    CHECK(map.sky(2040, 50, 64) < 0.5f);
    CHECK(map.sky(2050, 50, 64) < 0.5f);  // x = 2 past the seam
    EQUAL(map.sky(1900, 50, 64), 1.f, "open beyond it");
}

TEST(sky_diffuse_map_geometry) {
    constexpr int N = SkyDiffuseMap::FineSize;
    constexpr int Words = SkyDiffuseMap::FineWords;
    constexpr int BranchY = 28;  // tiles 112..116
    std::vector<float> ground(size_t(N) * N, 100.f);
    std::vector<float> top(size_t(N) * N, 100.f);
    std::vector<uint64_t> solid(size_t(N) * N * Words, 0);
    const double eye = 1000;
    const double origin =
        std::floor(eye / SkyDiffuseMap::Snap) * SkyDiffuseMap::Snap +
        SkyDiffuseMap::Snap / 2.0 - SkyDiffuseMap::Extent / 2.0;
    const double centre = origin + SkyDiffuseMap::Extent / 2.0;
    const int fine0 = int(SkyDiffuseMap::FineSize / 2 - 8);
    const int fine1 = int(SkyDiffuseMap::FineSize / 2 + 8);
    auto bit = [&](int fx, int fz, int cy) {
        solid[(size_t(fz) * N + fx) * Words + (cy >> 6)] |= uint64_t{1}
                                                            << (cy & 63);
    };
    SkyDiffuseMap map;
    map.build(eye, eye, ground, top, solid);
    CHECK(map.valid());
    CHECK(map.exposure(centre, 100, centre) > .95f);
    CHECK(map.exposure(centre, 90, centre) == 0.f);
    CHECK(map.exposure(centre, 99, centre) > .9f);
    CHECK(map.exposure(-1e6, 100, -1e6) == 0.f);
    CHECK(SkyDiffuseMap{}.exposure(centre, 100, centre) == 0.f);

    for (int fz = fine0; fz < fine1; ++fz)
        for (int fx = fine0; fx < fine1; ++fx) {
            top[size_t(fz) * N + fx] = 116;
            bit(fx, fz, BranchY);
        }
    map.build(eye, eye, ground, top, solid);
    const float branch = map.exposure(centre, 100, centre);
    CHECK(branch > .1f && branch < .95f);
    // Above the branch reference height the fill approaches open sky.
    CHECK(map.exposure(centre, 140, centre) > branch);

    // A high, broad suspended limb: steep rays end underneath it.
    // Extending every ring 48 tiles horizontally would let all escape.
    std::fill(solid.begin(), solid.end(), 0);
    for (int z = fine0; z < fine1; ++z)
        for (int x = fine0; x < fine1; ++x) {
            top[size_t(z) * N + x] = 184;
            bit(x, z, 45);
        }
    map.build(eye, eye, ground, top, solid);
    const auto high = map.exposure(centre, 100, centre);
    CHECK(high > branch && high < .85f);
    for (int z = fine0; z < fine1; ++z)
        for (int x = fine0; x < fine1; ++x) top[size_t(z) * N + x] = 116;

    // The same footprint as a solid pillar to the same top height is dark.
    std::fill(solid.begin(), solid.end(), 0);
    for (int cy = 25; cy <= BranchY; ++cy)
        for (int fz = fine0; fz < fine1; ++fz)
            for (int fx = fine0; fx < fine1; ++fx) bit(fx, fz, cy);
    map.build(eye, eye, ground, top, solid);
    const float pillar = map.exposure(centre, 100, centre);
    CHECK(pillar < branch * .5f);

    // A wide suspended roof also blocks the horizontal horizon path.
    std::fill(solid.begin(), solid.end(), 0);
    std::fill(top.begin(), top.end(), 116.f);
    for (int fz = 0; fz < N; ++fz)
        for (int fx = 0; fx < N; ++fx) bit(fx, fz, BranchY);
    map.build(eye, eye, ground, top, solid);
    CHECK(map.exposure(centre, 100, centre) < .05f);
}
