#pragma once

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "BS_thread_pool.hpp"
#include "test.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/physics/voxel_collision.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/weather/polar_snow.hpp"
#include "world/weather/snow_settlement.hpp"
#include "world/weather/world_weather.hpp"

namespace test {

// Production full-chunk and derived-query records. This stream is additive:
// the original feature-v1 tiles remain the frozen LocationGenerator baseline.
class FeatureDetailStream {
    std::ostream& full;
    std::ostream& queries;

    static uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }
    static uint64_t bits(double v) { return std::bit_cast<uint64_t>(v); }

    template <typename... Args>
    static void row(std::ostream& out, const char* tag, const Args&... fields) {
        out << tag;
        ((out << ' ' << fields), ...);
        out << '\n';
    }

    struct ColumnsSnow final : snow::SnowTerrain {
        const World& world;
        const std::unordered_map<
            uint64_t, std::shared_ptr<const ChunkColumnInputs>>& columns;
        snow::polar::Baselines polar;
        int season;

        ColumnsSnow(const World& w,
                    const std::unordered_map<
                        uint64_t, std::shared_ptr<const ChunkColumnInputs>>& c)
            : world(w),
              columns(c),
              polar(w),
              season(snow::polar::seasonDay(0)) {}

        const ColumnGenerationInput* generationAt(int x, int z) const {
            const auto cx = unsigned(std::floor(double(x) / Chunk::SIZE_X));
            const auto cz = unsigned(std::floor(double(z) / Chunk::SIZE_Z));
            const auto key = (uint64_t(cx) << 32) | cz;
            const auto it = columns.find(key);
            if (it == columns.end() || !it->second) return nullptr;
            return &it->second
                        ->columns[size_t(z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                                  size_t(x % Chunk::SIZE_X)];
        }

        std::optional<tile_geometry::CellGeometry> cell(
            TilePos) const override {
            return tile_geometry::CellGeometry{};
        }
        int wrapX(int x) const override {
            return world.wrap().enabled() ? int(world.wrap().wrapTile(x)) : x;
        }
        int wrapZ(int z) const override {
            return world.wrap().wrapsZ() ? int(world.wrap().wrapTileZ(z)) : z;
        }
        void canonicalize(int& x, int& z) const override {
            if (world.isSphere()) {
                const auto image = world.topology().canonicalTile(x, z);
                x = image.canonical.x;
                z = image.canonical.z;
                return;
            }
            x = wrapX(x);
        }
        void canonicalizeQuery(int& x, int& z) const override {
            if (world.isSphere()) {
                const auto image = world.topology().canonicalTile(x, z);
                x = image.canonical.x;
                z = image.canonical.z;
                return;
            }
            x = wrapX(x);
            z = wrapZ(z);
        }
        bool inBounds(int x, int z) const override {
            if (world.width <= 0 || world.height <= 0) return x >= 0 && z >= 0;
            const auto wrap = world.wrap();
            return x >= 0 && x < wrap.tiles && z >= 0 &&
                   (wrap.wrapsZ() || z < world.height * WorldWrap::RegionSize);
        }
        int minY() const override { return 0; }
        int maxY() const override { return WORLD_HEIGHT_Y; }
        bool mayHaveInitialPack(int x, int z) const override {
            return snow::polar::supported(world) &&
                   (ice_grave::weightAt(world, x, z) > 0.f ||
                    polar.depth(x, z, season) > 0.);
        }
        std::optional<snow::PackRun> initialPack(int x, int z) const override {
            if (!snow::polar::supported(world)) return std::nullopt;
            const auto* ground = generationAt(x, z);
            return ground ? polar.at(x, z, *ground, season) : std::nullopt;
        }
        snow::Volume initialPackCapacity(int x, int z) const override {
            if (const auto* ground = generationAt(x, z))
                return snow::polar::capacity(*ground);
            return snow::MaximumVolume;
        }
    };

    static const ColumnGenerationInput* columnAt(
        const ChunkColumnInputs& inputs, int x, int z) {
        return &inputs.columns[size_t(z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                               size_t(x % Chunk::SIZE_X)];
    }

    void writeChunk(
        ChunkManager& manager, const ChunkCoord& coord, const World& world,
        const std::unordered_map<
            uint64_t, std::shared_ptr<const ChunkColumnInputs>>& snowColumns,
        snow::SnowSettlement* snowSettlement) {
        Chunk* chunk = manager.getChunk(coord);
        CHECK(chunk != nullptr);
        const auto& c = *chunk;
        const auto stamp = manager.treeStamp(coord);
        size_t roots = c.rootTerrain ? c.rootTerrain->roots.size() : 0;
        size_t edits = c.rootTerrain ? c.rootTerrain->edited.size() : 0;
        size_t pieceRows = 0;
        if (c.pieceCellCount())
            c.forEachPieceCell([&](uint16_t, const SolidCellSnapshot& snap) {
                pieceRows += snap.pieces().size();
            });
        row(full, "fullchunk", coord.x, coord.y, coord.z,
            chunk_codec::highestSolidY(c), roots, edits, c.pieceCellCount(),
            c.removedStructurePieces().size(), stamp.day, stamp.version,
            pieceRows);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int y = 0; y < Chunk::SIZE_Y; ++y)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const auto cell = c.cellAt(x, y, z);
                    const auto index = Chunk::cell(x, y, z);
                    const auto& t = cell.tile;
                    const auto* root = c.rootAt(index);
                    const bool pieceEntry = c.hasPieceEntry(index);
                    size_t pieceCount = 0;
                    if (pieceEntry) {
                        const auto solid = c.solidCellAt(index);
                        pieceCount = solid.pieces().size();
                    }
                    row(full, "tile", x, y, z, +t.block_id, +cell.shape.code(),
                        int(t.liquid), int(t.waterOrigin), +t.liquidLevel,
                        +t.lightLevel.sun_exposure,
                        +t.lightLevel.artificial_light, +t.cover, +t.coverState,
                        root ? root->owner : 0, root ? +root->block : 0,
                        root ? +root->cover : 0, root ? +root->coverState : 0,
                        root ? +root->shape.code() : 0, c.rootEdited(index),
                        pieceEntry, pieceCount);
                }
        if (c.pieceCellCount()) {
            std::vector<std::string> records;
            c.forEachPieceCell([&](uint16_t cell,
                                   const SolidCellSnapshot& snap) {
                const int x = cell % Chunk::SIZE_X;
                const int y = (cell / Chunk::SIZE_X) % Chunk::SIZE_Y;
                const int z = cell / (Chunk::SIZE_X * Chunk::SIZE_Y);
                for (const auto& piece : snap.pieces()) {
                    std::ostringstream out;
                    const auto& g = piece.geometry;
                    out << "piece " << coord.x << ' ' << coord.y << ' '
                        << coord.z << ' ' << x << ' ' << y << ' ' << z << ' '
                        << g.id << ' ' << +g.blockId << ' ' << +g.shape.code()
                        << ' ' << bits(g.offset.x) << ' ' << bits(g.offset.y)
                        << ' ' << bits(g.offset.z) << ' ' << int(g.fill) << ' '
                        << bits(g.ceiling) << ' ' << int(piece.origin.kind)
                        << ' ' << piece.origin.owner;
                    records.push_back(out.str());
                }
            });
            std::sort(records.begin(), records.end());
            for (const auto& line : records) full << line << '\n';
        }
        const auto flora = manager.flora(coord);
        row(full, "flora", coord.x, coord.y, coord.z,
            flora ? flora->resolvedDay : 0, stamp.day, stamp.version,
            flora ? flora->instances.size() : size_t{0});
        if (flora) {
            std::vector<std::tuple<uint8_t, uint8_t, uint8_t, uint8_t, uint8_t,
                                   uint8_t, uint16_t, int32_t, int32_t>>
                instances;
            for (const auto& p : flora->instances)
                instances.emplace_back(p.x, p.z, p.y, p.species, p.flags,
                                       p.rotation, p.seed, p.birthDay,
                                       p.harvestDay);
            std::sort(instances.begin(), instances.end());
            for (const auto& [px, pz, py, species, flags, rotation, seed, birth,
                              harvest] : instances)
                row(full, "plant", coord.x, coord.y, coord.z, +px, +pz, +py,
                    +species, +flags, seed, +rotation, birth, harvest);
        }
        row(full, "snowheader", coord.x, coord.y, coord.z,
            snow::polar::supported(world));
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const int wx = int(coord.x) * Chunk::SIZE_X + x;
                const int wz = int(coord.z) * Chunk::SIZE_Z + z;
                const auto& ground =
                    snowColumns.at((uint64_t(coord.x) << 32) | coord.z);
                CHECK(ground != nullptr);
                const auto& column =
                    ground->columns[size_t(z) * Chunk::SIZE_X + size_t(x)];
                const auto pack = snowSettlement
                                      ? snowSettlement->surfacePack(wx, wz)
                                      : std::optional<snow::PackRun>{};
                row(full, "snow", coord.x, coord.y, coord.z, x, z, wx, wz,
                    pack ? 1 : 0, pack ? pack->bottom : 0, pack ? pack->top : 0,
                    snow::polar::capacity(column), +column.snowDepth,
                    bits(column.snowSlope), +column.generatedWet,
                    +column.iceDepth, int(column.glacier),
                    int(column.groundShape.profile()),
                    int(column.groundShape.facing()));
            }
    }

    static void writeQueryColumns(std::ostream& out, SurfaceSampler& sampler,
                                  const ChunkCoord& coord) {
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const int lx = x, lz = z;
                const int wx = int(coord.x) * Chunk::SIZE_X + lx;
                const int wz = int(coord.z) * Chunk::SIZE_Z + lz;
                const auto column = sampler.column(wx, wz);
                const int groundY = sampler.height(wx, wz);
                const int floorY = sampler.groundBed(wx, wz);
                const int roofY = column.roofUnderY;
                const int floorMaterialY =
                    std::clamp(floorY, 0, WORLD_HEIGHT_Y - 1);
                const int roofMaterialY =
                    roofY >= 0 ? std::clamp(roofY, 0, WORLD_HEIGHT_Y - 1) : -1;
                const auto floorCover =
                    sampler.materialAt(wx, floorMaterialY, wz);
                const auto roofMaterial =
                    roofMaterialY >= 0
                        ? sampler.materialAt(wx, roofMaterialY, wz)
                        : uint16_t(0);
                const auto cover = sampler.cover(wx, wz);
                const auto initial = sampler.initialSurface(wx, wz);
                const auto water = sampler.waterAt(wx, wz);
                row(out, "surface", coord.x, coord.y, coord.z, lx, lz, wx, wz,
                    groundY, floorY, column.surfaceY, column.floorY,
                    column.roofUnderY, +column.groundShape.code(),
                    column.material, column.rockMaterial, bits(column.snowTop),
                    int(column.glacier), column.water.surfaceY,
                    column.water.body, column.water.reach,
                    bits(column.water.flow.x), bits(column.water.flow.y),
                    column.water.edited, +column.water.topFill,
                    +column.water.riverDepth, column.water.gradedRiver,
                    floorCover, roofMaterial, +cover.layer, +cover.density,
                    +cover.tint, +initial.coverType, bits(initial.height),
                    bits(initial.waterDepth), bits(initial.snowDepth),
                    initial.material, +initial.cover.layer,
                    +initial.cover.density, +initial.cover.tint, initial.ice,
                    initial.iceSheet, initial.glacier, initial.lava,
                    sampler.structureTop(wx, wz), sampler.hasCliffRoof(wx, wz),
                    sampler.hasCliffCell(wx, wz),
                    sampler.needsSteppedGeometry(wx, wz, wx + 1, wz + 1),
                    int(column.groundShape.profile()) == 0, +water.surfaceY,
                    water.body, water.reach);
            }
    }

   public:
    FeatureDetailStream(std::ostream& fullOut, std::ostream& queryOut)
        : full(fullOut), queries(queryOut) {}

    void write(World& world, IAssets& assets,
               const std::vector<ChunkCoord>& chunks, int workers,
               bool reverseOrder) {
        CHECK(!chunks.empty());
        if (!world.reservoirs)
            world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        const std::string shape = world.isSphere() ? "sphere" : "torus";
        row(full, "details-v1", shape, world.genSettings.seed, world.width,
            world.height, world.generatorVersion, world.projectionVersion,
            chunks.size());
        row(queries, "queries-v1", shape, world.genSettings.seed, world.width,
            world.height, world.generatorVersion, world.projectionVersion,
            chunks.size());
        BS::thread_pool<BS::tp::priority> pool(size_t(std::max(workers, 1)));
        LocationGenerator generator;
        ChunkManager manager(generator, pool, nullptr, world, &assets);
        for (const auto& coord : chunks) {
            const auto rx = coord.x / CHUNKS_PER_REGION;
            const auto rz = coord.z / CHUNKS_PER_REGION;
            CHECK(rx < unsigned(world.width) && rz < unsigned(world.height));
            const auto& region = world.regions[size_t(rz) * world.width + rx];
            manager.registerChunk(
                coord, {rx * CHUNKS_PER_REGION, 0, rz * CHUNKS_PER_REGION},
                &region);
        }
        auto requestOrder = chunks;
        if (reverseOrder)
            std::reverse(requestOrder.begin(), requestOrder.end());
        for (const auto& coord : requestOrder) manager.request(coord);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(120);
        for (int pass = 0; pass < 100000; ++pass) {
            manager.update();
            bool ready = true;
            for (const auto& coord : chunks) ready &= manager.isReady(coord);
            if (ready && !manager.hasGenerationWork()) break;
            if (std::chrono::steady_clock::now() > deadline)
                throw std::runtime_error("full chunk generation timed out");
            if (!pool.wait_for(std::chrono::seconds(5)))
                throw std::runtime_error("chunk worker wait timed out");
        }
        for (const auto& coord : chunks) CHECK(manager.isReady(coord));
        std::unordered_map<uint64_t, std::shared_ptr<const ChunkColumnInputs>>
            snowColumns;
        for (const auto& coord : chunks) {
            const uint64_t key = (uint64_t(coord.x) << 32) | coord.z;
            if (snowColumns.contains(key)) continue;
            const auto rx = coord.x / CHUNKS_PER_REGION;
            const auto rz = coord.z / CHUNKS_PER_REGION;
            const auto halo =
                TerrainNeighborhood::capture(world, {rx, rz}, assets);
            const TerrainSampler sampler(halo);
            snowColumns.emplace(key, std::make_shared<const ChunkColumnInputs>(
                                         sampler.columns(coord.x, coord.z)));
        }
        ColumnsSnow snowTerrain(world, snowColumns);
        snow::SnowSettlement snowSettlement(snowTerrain);
        snowSettlement.beginWeather(0);
        for (const auto& coord : chunks)
            writeChunk(manager, coord, world, snowColumns, &snowSettlement);

        auto shared = std::make_shared<SurfaceInputCache>();
        auto sampler = std::make_unique<SurfaceSampler>(world, assets, shared);
        const bool cold = std::getenv("ANYM_FEATURE_COLD_CACHE") != nullptr;
        const auto snapshot = world.reservoirs->snapshot();
        physics::World physicsWorld;
        VoxelCollision collision(manager);
        for (const auto& coord : chunks) {
            std::unique_ptr<SurfaceSampler> temp;
            SurfaceSampler* query = sampler.get();
            if (cold) {
                temp = std::make_unique<SurfaceSampler>(world, assets);
                query = temp.get();
            }
            writeQueryColumns(queries, *query, coord);
            const auto bands =
                TerrainLod::sampleBands(coord.x, coord.z, *query);
            row(queries, "bands", coord.x, coord.y, coord.z, bands.ground.x,
                bands.ground.z, bands.ground.minY, bands.ground.maxY,
                bands.ground.partial, bands.water ? 1 : 0,
                bands.water ? bands.water->minY : 0,
                bands.water ? bands.water->maxY : 0,
                bands.water ? bands.water->partial : false);
            for (const auto& [lx, lz] : std::array<std::pair<int, int>, 5>{
                     std::pair{0, 0}, {15, 0}, {0, 15}, {15, 15}, {8, 8}}) {
                const int wx = int(coord.x) * 16 + lx;
                const int wz = int(coord.z) * 16 + lz;
                for (const int spacing : {1, 2, 4}) {
                    const TerrainLod::Patch patch{wx - spacing * 8,
                                                  wz - spacing * 8, spacing};
                    const float h = TerrainLod::meshHeight(
                        patch, *query, float(wx) + .5f, float(wz) + .5f);
                    row(queries, "lod", coord.x, coord.y, coord.z, lx, lz,
                        spacing, bits(h));
                }
            }
            // Signed/rotated atlas aliases of one canonical point.
            const double px = double(coord.x) * 16 + 8.5;
            const double pz = double(coord.z) * 16 + 8.5;
            const auto topology = world.topology();
            const double periodX = double(world.width) * WorldWrap::RegionSize;
            const double periodZ = double(world.height) * WorldWrap::RegionSize;
            auto images = topology.pointImages(px, pz, -periodX, -periodZ,
                                               2 * periodX, 2 * periodZ);
            std::sort(images.begin(), images.end(),
                      [](const auto& a, const auto& b) {
                          return std::tie(a.x, a.z, a.turn) <
                                 std::tie(b.x, b.z, b.turn);
                      });
            row(queries, "aliasheader", coord.x, coord.y, coord.z,
                images.size());
            for (const auto& image : images) {
                const int ax = int(std::floor(image.x));
                const int az = int(std::floor(image.z));
                const auto qc = query->column(ax, az);
                row(queries, "alias", coord.x, coord.y, coord.z, bits(image.x),
                    bits(image.z), int(image.turn), ax, az, qc.surfaceY,
                    qc.material, qc.rockMaterial, qc.water.surfaceY,
                    qc.water.body, qc.water.reach, +qc.groundShape.code(),
                    bits(qc.snowTop), qc.roofUnderY >= 0);
            }
            const Chunk* c = manager.getChunk(coord);
            CHECK(c != nullptr);
            const int high = chunk_codec::highestSolidY(*c);
            if (high >= 0) {
                const double wx = double(coord.x) * 16 + 8.5;
                const double wz = double(coord.z) * 16 + 8.5;
                const double top = double(coord.y) * 16 + high;
                const physics::Vec3 start{wx, top + 4.0, wz};
                collision.refresh(physicsWorld, start, 1);
                const auto ray = physicsWorld.castRay(start, {0, -1, 0}, 32);
                if (ray) {
                    const auto hitCell =
                        collision.cellAt(ray->userData, ray->point);
                    row(queries, "collision", coord.x, coord.y, coord.z, 1, 1,
                        bits(ray->distance), bits(ray->point.x),
                        bits(ray->point.y), bits(ray->point.z),
                        bits(ray->normal.x), bits(ray->normal.y),
                        bits(ray->normal.z), int(hitCell.valid), hitCell.pos.x,
                        hitCell.pos.y, hitCell.pos.z, hitCell.piece);
                } else {
                    row(queries, "collision", coord.x, coord.y, coord.z, 1, 0,
                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
                }
                const physics::Shape shape =
                    physics::Shape::box({.25, .85, .25});
                physics::BodySettings body;
                body.type = physics::BodyType::Static;
                body.shapes = {physics::SubShape{shape, {}}};
                body.pose.position = {0, 0, 0};
                const physics::Pose pose{{start.x, start.y + 2, start.z}, {}};
                const auto land =
                    physicsWorld.castShape(body.shapes, pose, {0, -1, 0}, 32);
                row(queries, "landing", coord.x, coord.y, coord.z, 1,
                    land ? 1 : 0, land ? bits(land->fraction) : 0,
                    land ? bits(land->point.x) : 0,
                    land ? bits(land->point.y) : 0,
                    land ? bits(land->point.z) : 0,
                    land ? bits(land->normal.x) : 0,
                    land ? bits(land->normal.y) : 0,
                    land ? bits(land->normal.z) : 0);
            } else {
                row(queries, "collision", coord.x, coord.y, coord.z, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
                row(queries, "landing", coord.x, coord.y, coord.z, 0, 0, 0, 0,
                    0, 0, 0, 0, 0);
            }
            std::vector<std::string> poolRows, waterRows;
            for (const auto& [id, pool] : snapshot->pools) {
                const bool intersects =
                    pool.footprint &&
                    pool.footprint->intersects(
                        int(coord.x) * 16, int(coord.z) * 16,
                        int(coord.x) * 16 + 15, int(coord.z) * 16 + 15,
                        world.width * WorldWrap::RegionSize);
                if (!intersects) continue;
                std::ostringstream out;
                row(out, "pool", coord.x, coord.y, coord.z, id, pool.level,
                    +pool.fill, pool.parent, pool.closedCrest);
                poolRows.push_back(out.str());
            }
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    const int wx = int(coord.x) * 16 + x;
                    const int wz = int(coord.z) * 16 + z;
                    snapshot->cells.visitRow(
                        wx, wz, wz, [&](TilePos p, uint8_t fill) {
                            std::ostringstream out;
                            row(out, "localwater", coord.x, coord.y, coord.z,
                                p.x, p.y, p.z, +fill);
                            waterRows.push_back(out.str());
                        });
                }
            row(queries, "reservoirheader", coord.x, coord.y, coord.z,
                poolRows.size(), waterRows.size());
            for (const auto& line : poolRows) queries << line;
            for (const auto& line : waterRows) queries << line;
            const auto sample = world_weather::at(
                world, double(coord.x) * 16 + 8.5, double(coord.z) * 16 + 8.5,
                snow::polar::StartingDay);
            row(queries, "weather", coord.x, coord.y, coord.z,
                bits(sample.cloudCover), bits(sample.precipitationRate),
                bits(sample.visualDensity), bits(sample.temperatureOffsetC),
                bits(sample.baselineC), bits(sample.temperatureC),
                bits(sample.windX), bits(sample.windZ), bits(sample.windSpeed),
                bits(sample.snowFraction), int(sample.condition),
                bits(sample.daylight));
        }
        row(full, "end", chunks.size());
        row(queries, "end", chunks.size());
        pool.wait();
    }
};
}  // namespace test
