#include "gameplay_state.hpp"

#include <bx/math.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <unordered_map>

#include "items/ground_cover.hpp"
#include "main_menu_state.hpp"
#include "render/frustrum.hpp"
#include "world/flora/grass_action.hpp"
#ifdef ANYM_DEV_BUILD
#include "states/dev_panel.hpp"
#endif
#include "composite/text_button.hpp"
#include "core/profiling.hpp"
#include "gettext_wrapper.hpp"
#include "ui_manager.hpp"
#include "widgets/text.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/precipitation.hpp"
#include "world/placeables/chunk_placement_terrain.hpp"
#include "world/placeables/composites.hpp"
#include "world/placeables/construction.hpp"
#include "world/placeables/item_presentation.hpp"
#include "world/placeables/world_items.hpp"
#include "world/save/falling_codec.hpp"
#include "world/sky/day_night.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/weather/polar_snow.hpp"
#include "world/weather/world_weather.hpp"

namespace {
constexpr unsigned LavaContactDamage = 10;
constexpr float LavaDamageInterval = .5f;

using Profile = TileShapeProfile;
// Each row lists run 1, both pieces of run 2, and all three of run 3.
constexpr Profile RampProfiles[][6] = {
    {Profile::Ramp, Profile::RampHalfLow, Profile::RampHalfHigh,
     Profile::RampThirdLow, Profile::RampThirdMiddle, Profile::RampThirdHigh},
    {Profile::OuterCorner, Profile::OuterHalfLow, Profile::OuterHalfHigh,
     Profile::OuterThirdLow, Profile::OuterThirdMiddle,
     Profile::OuterThirdHigh},
    {Profile::InnerCorner, Profile::InnerHalfLow, Profile::InnerHalfHigh,
     Profile::InnerThirdLow, Profile::InnerThirdMiddle,
     Profile::InnerThirdHigh},
};
constexpr auto LayerSizes = std::array{
    tile_geometry::LayerThickness::Cm5,  tile_geometry::LayerThickness::Cm10,
    tile_geometry::LayerThickness::Cm25, tile_geometry::LayerThickness::Cm50,
    tile_geometry::LayerThickness::Cm75, tile_geometry::LayerThickness::Cm100};

std::string pieceEditLabel(CellPieceEdit status) {
    switch (status) {
        case CellPieceEdit::Applied:
            return "Ready";
        case CellPieceEdit::Overlap:
            return "Pieces overlap";
        case CellPieceEdit::Blocked:
            return "Blocked by a plant";
        case CellPieceEdit::NotLoaded:
            return "Tile unavailable";
        case CellPieceEdit::Stale:
            return "Tile changed";
        case CellPieceEdit::TooMany:
            return "Piece limit reached";
        case CellPieceEdit::Invalid:
            return "Invalid piece or tile";
    }
    return "";
}

bool inIceBasin(const std::optional<TilePos>& site, int x, int z) {
    return site && x >= site->x && x <= site->x + 6 && z >= site->z &&
           z <= site->z + 5;
}

// Interaction line of sight uses the same voxel ray as placement picking but
// stops just short of the target point, so the target's own full cells cannot
// obstruct it. Item colliders are not part of this check.
class VoxelInteractionEnvironment final
    : public anym::actions::InteractionEnvironment {
   public:
    explicit VoxelInteractionEnvironment(ChunkManager& chunks)
        : chunks_(chunks) {}

    bool lineOfSight(const Vec3d& from, const Vec3d& to) const override {
        const Vec3d delta = to - from;
        const double length = std::sqrt(delta.x * delta.x + delta.y * delta.y +
                                        delta.z * delta.z);
        if (!(length > 1e-6)) return true;
        const double travel = std::max(0.0, length - 0.05);
        if (!(travel > 1e-6)) return true;
        const auto hit =
            castTileRay(chunks_, from.x, from.y, from.z,
                        float(delta.x / length), float(delta.y / length),
                        float(delta.z / length), float(travel), false);
        return !hit;
    }

   private:
    ChunkManager& chunks_;
};

}  // namespace

// Settlement reads the chunk's own solids, never the environmental snow
// projection that is derived from it.
class ChunkSnowTerrain final : public snow::SnowTerrain {
   public:
    ChunkSnowTerrain(ChunkManager& chunks, const World& world,
                     const SkyHeightMap& sky, const TerrainEdits& edits,
                     std::optional<TilePos> fixture)
        : chunks(chunks),
          world(world),
          sky(sky),
          edits(edits),
          polar(world),
          fixture(fixture) {}

    void resetQueries() {
        slabs.clear();
        generation.reset();
        generationKey = UINT64_MAX;
    }
    void setIceQuery(std::function<tile_geometry::CellGeometry(TilePos)> query,
                     std::function<int(int, int)> top) {
        iceQuery = std::move(query);
        iceTop = std::move(top);
    }

    std::optional<tile_geometry::CellGeometry> cell(
        TilePos pos) const override {
        const auto ice =
            iceQuery ? iceQuery(pos) : tile_geometry::CellGeometry{};
        if (pos.y > boundsAt(pos.x, pos.z)) {
            if (ice.empty()) return tile_geometry::CellGeometry{};
            return ice;
        }
        auto raw = chunks.rawCellGeometryAt(pos);
        if (!raw && ice.empty()) return std::nullopt;
        auto result = raw.value_or(tile_geometry::CellGeometry{});
        if (!ice.empty()) result.append(ice);
        return result;
    }
    std::optional<float> iceSupport(TilePos pos) const override {
        if (!iceTop || !iceQuery || iceTop(pos.x, pos.z) != pos.y)
            return std::nullopt;
        return iceQuery(pos).supportHeight({0, 0}, {1, 1});
    }
    int top(int x, int z) const override {
        const int ice = iceTop ? iceTop(x, z) : INT_MIN;
        return std::max(boundsAt(x, z), ice);
    }
    int wrapX(int x) const override { return int(chunks.wrap().wrapTile(x)); }
    int wrapZ(int z) const override { return chunks.canonicalTileZ(z); }
    void canonicalize(int& x, int& z) const override {
        const auto& topology = chunks.topology();
        if (topology.isSphere()) {
            const TileImage image = topology.canonicalTile(x, z);
            x = image.canonical.x;
            z = image.canonical.z;
            return;
        }
        x = wrapX(x);
    }
    void canonicalizeQuery(int& x, int& z) const override {
        const auto& topology = chunks.topology();
        if (topology.isSphere()) {
            const TileImage image = topology.canonicalTile(x, z);
            x = image.canonical.x;
            z = image.canonical.z;
            return;
        }
        x = wrapX(x);
        z = wrapZ(z);
    }
    bool inBounds(int x, int z) const override {
        if (world.width <= 0 || world.height <= 0) return x >= 0 && z >= 0;
        return x >= 0 && x < chunks.wrap().tiles && z >= 0 &&
               (chunks.wrap().wrapsZ() ||
                z < world.height * CHUNKS_PER_REGION * Chunk::SIZE_Z);
    }
    int minY() const override { return 0; }
    int maxY() const override { return WORLD_HEIGHT_Y; }
    void setSeason(int day) { season = day; }
    bool mayHaveInitialPack(int x, int z) const override {
        // Chunk projection tests both edge rows. The fixture is positioned
        // on a chunk's first row in Z.
        return inFixture(x, z) || features::polarWeight(world, x, z) > 0.f ||
               polar.depth(x, z, season) > 0.;
    }
    std::optional<snow::PackRun> initialPack(int x, int z) const override {
        if (fixture)
            if (const auto pack =
                    snow::polar::fixturePack(world, *fixture, x, z))
                return pack;
        if (!snow::polar::supported(world)) return std::nullopt;
        const auto* ground = generationAt(x, z);
        return ground ? polar.at(x, z, *ground, season) : std::nullopt;
    }
    snow::Volume initialPackCapacity(int x, int z) const override {
        if (inFixture(x, z)) return snow::MaximumVolume;
        const auto* ground = generationAt(x, z);
        return ground ? snow::polar::capacity(*ground) : snow::MaximumVolume;
    }
    std::optional<snow::PackRun> snowfallTarget(int x, int z) const override {
        if (fixture)
            if (const auto pack =
                    snow::polar::fixturePack(world, *fixture, x, z))
                return pack;
        if (!snow::polar::supported(world)) return std::nullopt;
        const auto* ground = generationAt(x, z);
        if (!ground || ground->generatedWet) return std::nullopt;
        if (const auto pack = polar.at(x, z, *ground, season)) return pack;
        const auto datum =
            int32_t((ground->surface_y + 1) * snow::UnitsPerCubicMetre);
        return snow::PackRun{datum, datum};
    }

   private:
    std::function<tile_geometry::CellGeometry(TilePos)> iceQuery;
    std::function<int(int, int)> iceTop;

    const ColumnGenerationInput* generationAt(int x, int z) const {
        const unsigned cx = unsigned(x / Chunk::SIZE_X);
        const unsigned cz = unsigned(z / Chunk::SIZE_Z);
        const auto key = editKey(cx, cz);
        if (generationKey != key) {
            generation = chunks.generatedColumns(cx, cz);
            generationKey = key;
        }
        if (!generation) return nullptr;
        return &generation->columns[(z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                                    x % Chunk::SIZE_X];
    }

    bool inFixture(int x, int z) const {
        if (!fixture || z < fixture->z || z >= fixture->z + 6) return false;
        const auto dx = chunks.wrap().deltaTile(x, fixture->x);
        return dx >= -3 && dx < 3;
    }

    struct Slabs {
        std::array<const Chunk*, Y_CHUNKS> ready{};
        // Zero is uncached, and each cached bound is stored as y + 2.
        std::array<uint16_t, sky::Tile::Size> tops{};
        std::shared_ptr<const ColumnEdit> edit;
    };
    int boundsAt(int x, int z) const {
        const unsigned cx = unsigned(x / Chunk::SIZE_X);
        const unsigned cz = unsigned(z / Chunk::SIZE_Z);
        const int lx = x % Chunk::SIZE_X, lz = z % Chunk::SIZE_Z;
        const auto key = editKey(cx, cz);
        auto [slab, newSlab] = slabs.try_emplace(key);
        if (newSlab) {
            slab->second.edit = edits.find(key);
            for (unsigned cy = 0; cy < Y_CHUNKS; ++cy)
                slab->second.ready[cy] = chunks.getChunk({cx, cy, cz});
        }
        auto& [ready, tops, edit] = slab->second;
        auto& cached = tops[sky::Tile::index(lx, lz)];
        if (cached) return int(cached) - 2;
        const auto known = sky.rawTop(x, z);
        if (!known) {
            cached = WORLD_HEIGHT_Y + 1;
            return WORLD_HEIGHT_Y - 1;
        }

        int top = std::max(-1, *known);
        // Inspect Ready slabs above the sky bound for zero-opacity solids
        // and edits that arrived after the latest sky build.
        for (int cy = Y_CHUNKS - 1; cy >= 0; --cy) {
            const int high = (cy + 1) * Chunk::SIZE_Y - 1;
            if (high <= top) break;
            const auto* chunk = ready[cy];
            if (!chunk) {
                if (edit && edit->slab(uint16_t(cy))) {
                    top = high;
                    break;
                }
                continue;
            }
            for (int y = high; y > top && y / Chunk::SIZE_Y == cy; --y) {
                if (!chunk->tiles[lz][y % Chunk::SIZE_Y][lx].isSolid())
                    continue;
                top = y;
                break;
            }
        }
        cached = uint16_t(top + 2);
        return top;
    }

    ChunkManager& chunks;
    const World& world;
    const SkyHeightMap& sky;
    const TerrainEdits& edits;
    snow::polar::Baselines polar;
    int season = 0;
    std::optional<TilePos> fixture;
    mutable std::map<uint64_t, Slabs> slabs;
    mutable uint64_t generationKey = UINT64_MAX;
    mutable std::shared_ptr<const ChunkColumnInputs> generation;
};

// Surface ice reads the projected waterline and raw solids, not the snow
// environment that may sit above it.
class ChunkIceTerrain final : public surface_ice::Terrain {
   public:
    ChunkIceTerrain(ChunkManager& chunks, const World& world,
                    std::optional<TilePos> fixture)
        : chunks(chunks), world(world), fixture(fixture) {}

    std::optional<surface_ice::Column> column(int x, int z) const override {
        const auto sample = chunks.projectedWaterAt(x, z);
        if (!sample) return std::nullopt;
        if (inIceBasin(fixture, x, z)) {
            const int floor = fixture->y - 1;
            return surface_ice::Column{
                floor, sample->second.height() > floor + 1 ? sample->second
                                                           : WaterSurface{}};
        }
        const auto water = sample->second;
        const bool film = water.edited && !water.body && !water.reach &&
                          water.topFill < WaterFilmUnits;
        return surface_ice::Column{sample->first, water, film};
    }
    std::optional<tile_geometry::CellGeometry> cell(
        TilePos pos) const override {
        if (pos.y < 0 || pos.y >= WORLD_HEIGHT_Y) return std::nullopt;
        return chunks.rawCellGeometryAt(pos);
    }
    bool adoptWater(int x, int y, int z) const override {
        return chunks.adoptWetlandWater({x, y, z}, false);
    }
    int wrapX(int x) const override { return int(chunks.wrap().wrapTile(x)); }
    int wrapZ(int z) const override { return chunks.canonicalTileZ(z); }
    void canonicalize(int& x, int& z) const override {
        const auto& topology = chunks.topology();
        if (topology.isSphere()) {
            const TileImage image = topology.canonicalTile(x, z);
            x = image.canonical.x;
            z = image.canonical.z;
            return;
        }
        x = wrapX(x);
        z = wrapZ(z);
    }
    bool inBounds(int x, int z) const override {
        if (world.width <= 0 || world.height <= 0) return x >= 0 && z >= 0;
        return x >= 0 && x < chunks.wrap().tiles && z >= 0 &&
               (chunks.wrap().wrapsZ() ||
                z < world.height * CHUNKS_PER_REGION * Chunk::SIZE_Z);
    }
    int maxY() const override { return WORLD_HEIGHT_Y; }

   private:
    ChunkManager& chunks;
    const World& world;
    std::optional<TilePos> fixture;
};

GameplayState::GameplayState(Game& game, UIContext& context,
                             std::shared_ptr<World> world, SaveSlot saveSlot,
                             std::optional<WorldEntry> entry)
    : slot(std::move(saveSlot)) {
    save_catalog::requireSupported(slot);
    // name, stage, texture_handle
    u_texture_array.initTexture("u_texture_array", 0,
                                context.assets->getMaterialAlbedoArray());
    // Normal maps share the albedo array's layer indices.
    u_normal_array.initTexture("u_normal_array", 1,
                               context.assets->getMaterialNormalArray());
    this->world = std::move(world);
#ifdef ANYM_DEV_BUILD
    if (std::getenv("ANYM_CAVERNS"))
        this->world->caverns = std::make_shared<caves::Fields>(*this->world);
#endif
    if (this->world->hydrology || this->world->isSphere()) {
        this->world->reservoirs = std::make_shared<Reservoirs>(
            this->world->hydrology, uint64_t(slot.meta.worldDays * 86400));
        this->world->reservoirs->setTopology(this->world->topology());
        save_catalog::readReservoirs(slot, *this->world->reservoirs);
        savedWaterRevision = this->world->reservoirs->revision();
    }
    regionStore =
        std::make_unique<RegionStore>(slot.directory, context.threadPool);
    uiContext = &context;
    // "terrainDetail" (0 Low, 1 Medium, 2 High) applies on world load.
    const int detail = std::clamp(
        context.playerSettings
            ? context.playerSettings->getExtraOr<int>("terrainDetail", 0)
            : 0,
        0, TerrainLod::QualityCount - 1);
    const auto& quality = TerrainLod::Qualities[detail];
    camera.viewDistance = quality.viewDistance;
    worldEye.initVec4("u_world_eye", {0, 0, 0, quality.viewDistance});
    itemEye.initVec4("u_world_eye", {0, 0, 0, quality.viewDistance});
    snowSoft.initVec4("u_material_soft", {-1.f, 0.f, 0.f, 0.f});
    try {
        auto file = save_catalog::readTerrainEdits(slot);
        for (const auto& [key, cells] : file.columns.soils) {
            const auto p = grass::position(key, 0);
            if (p.x >= this->world->width * WorldWrap::RegionSize ||
                p.z >= this->world->height * WorldWrap::RegionSize)
                throw SerializationError("invalid SOIL column");
        }
        for (const auto& [key, cells] : file.columns.fields)
            for (const auto& [cell, e] : *cells) {
                const auto p = grass::position(key, cell);
                const auto& species = context.assets->getStorage<Flora>();
                if (p.x >= this->world->width * WorldWrap::RegionSize ||
                    p.z >= this->world->height * WorldWrap::RegionSize ||
                    e.species > species.items.size() ||
                    (e.species && !species.get(e.species).grass) ||
                    e.cover > context.assets->getStorage<GroundCover>()
                                  .items.size() ||
                    e.block > context.assets->getStorage<Block>().items.size())
                    throw SerializationError("invalid GRAS reference");
            }
        file.columns.grassDay = slot.meta.worldDays;
        edits = std::make_unique<TerrainEdits>(std::move(file.columns));
        editsExtra = std::move(file.extra);
    } catch (const std::exception& e) {
        throw SerializationError(
            std::string("Cannot restore terrain, soil and grass: ") + e.what());
    }
    terrainLod = std::make_unique<TerrainLodManager>(
        *this->world, *context.assets, context.threadPool, quality,
        edits.get());
    // The shadowed-light budget follows the terrain detail setting.
    lightRenderer = std::make_unique<LightRenderer>(*context.renderer, detail);
    weatherRenderer = std::make_unique<WeatherRenderer>(*context.renderer);
    {
        std::vector<ShaderProperty*> patchLights, blockLights;
        lightRenderer->appendUniforms(patchLights, LightRenderer::Program::Lod);
        lightRenderer->appendUniforms(blockLights,
                                      LightRenderer::Program::Block);
        patchLights.push_back(&snowSoft);
        blockLights.push_back(&snowSoft);
        terrainLod->setExtraUniforms(std::move(patchLights),
                                     std::move(blockLights));
    }
    lightSources = std::make_unique<LightSourceRegistry>();
    loadLightSources(context.assets->getStorage<Block>());
    thermalSources = std::make_unique<ThermalSourceRegistry>();
    {
        const auto& items = context.assets->getStorage<ThermalItem>();
        for (const auto& item : items.items) {
            if (item.name == "items.heater") heaterItemId = item.id;
            if (item.name == "items.cooler") coolerItemId = item.id;
        }
        loadThermalSources(items);
    }
    {
        const auto& blocks = context.assets->getStorage<Block>();
        const auto id = [&](const char* name, uint8_t fallback) {
            const auto found = blocks.indexByName.find(name);
            return found == blocks.indexByName.end()
                       ? fallback
                       : blocks.items[found->second].id;
        };
        stoneId = id("blocks.slate",
                     blocks.items.empty() ? 0 : blocks.items.front().id);
        timberId = id("blocks.oak_timber", 0);
        snowId = id("blocks.snow", 0);
        iceId = id("blocks.ice", 0);
        if (this->world->featureContext) {
            const auto& catalog = *this->world->featureContext->catalog;
            if (catalog.worldMaterials) {
                snowId = catalog.worldMaterials->snowDepositBlock;
                iceId = catalog.worldMaterials->frozenWaterBlock;
            }
        }
        if (iceId) iceStrength = blocks.get(iceId).iceStrength;
        heaterBlockId = id("blocks.heater", 0);
        coolerBlockId = id("blocks.cooler", 0);
        thermostatBlockId = id("blocks.thermostat", 0);
        if (snowId) {
            const auto layer = context.assets->getMaterialAlbedoLayer(
                blocks.get(snowId).material);
            snowSoft.setVec4({float(layer), .85f, 0.f, 0.f});
        } else {
            std::cerr
                << "blocks.snow is not defined; snow rendering is disabled\n";
        }
        const auto it = blocks.indexByName.find(TestLightBlock);
        if (it != blocks.indexByName.end())
            testLightId = blocks.items[it->second].id;
        else
            std::cerr << TestLightBlock
                      << " is not defined; light placement is disabled\n";
        buildBlockId = stoneId;
    }
    previewColor.initVec4("u_color", {0, 0, 0, 1});

    generator = std::make_unique<LocationGenerator>();
    mesher = std::make_unique<ChunkMesher>(*context.assets);
    chunkManager = std::make_unique<ChunkManager>(
        *generator, context.threadPool, mesher.get(), *this->world.get(),
        context.assets,
        entry ? std::optional(std::move(entry->landmarks)) : std::nullopt);
    chunkManager->setTerrainEdits(*edits);
    setupConstructionFixture();
    setupSnowFixture();
    setupIceFixture();
    setupThermalFixture();
    setupWeatherTravelFixture();
    setupPolarPackFixture();
    if (const char* fixture = std::getenv("ANYM_WEATHER_DEPOSITION_FIXTURE"))
        depositionFixture = std::string_view(fixture) == "1";
    depositionFixture |=
        weatherTravelSites.has_value() || polarPackSite.has_value();

    // World-wide sources must be installed before any chunk is requested.
    try {
        auto file = save_catalog::readStructures(slot);
        chunkManager->setStructureOverrides(std::move(file.voxels));
        chunkManager->setTreeOverrides(
            std::make_shared<const TreeOverrideMap>(std::move(file.trees)));
        structuresExtra = std::move(file.extra);
        savedStructureOverrideRevision =
            chunkManager->structureOverrideRevision();
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("Structure save unreadable: ") +
                                 e.what());
    }
    skyMap = std::make_unique<SkyHeightMap>(*chunkManager, *edits,
                                            context.assets->getStorage<Block>(),
                                            context.threadPool);
    try {
        auto file = save_catalog::readSky(slot);
        skyMap->setOverrides(std::move(file.overrides));
        skyExtra = std::move(file.extra);
    } catch (const std::exception& e) {
        // Only edits the sources do not show (holes dug into tree wood)
        // are lost; loaded chunks are observed again when edited.
        std::cerr << "sky.dat unreadable (" << e.what()
                  << "); starting without overrides\n";
    }
    skyMap->dirty = false;
    snowTerrain = std::make_unique<ChunkSnowTerrain>(
        *chunkManager, *this->world, *skyMap, *edits, polarPackSite);
    snowSettlement = std::make_unique<snow::SnowSettlement>(*snowTerrain);
    snowCover = std::make_unique<snow::SnowCover>();
    iceTerrain = std::make_unique<ChunkIceTerrain>(*chunkManager, *this->world,
                                                   iceFixtureSite);
    iceSimulation = std::make_unique<surface_ice::Simulation>();
    iceCover = std::make_unique<surface_ice::IceCover>();
    iceRegional = entry ? std::move(entry->ice)
                        : std::make_unique<surface_ice::Regional>(*this->world);
    snowTerrain->setIceQuery(
        [this](TilePos pos) {
            const auto cell =
                iceCover ? iceCover->cellAt(pos) : EnvironmentCell{};
            return cell ? *cell : tile_geometry::CellGeometry{};
        },
        [this](int x, int z) {
            return iceCover ? iceCover->iceTop(x, z) : INT_MIN;
        });
    lastIceDay = slot.meta.worldDays;
    save_catalog::readSnow(slot, *snowSettlement);
    // This projection starts empty. Only streaming notifications should
    // schedule columns restored from the ledger.
    const auto restored = snowSettlement->takeProjectionChanges();
    snowSettlement->takeFootprintChanges();
    snowCover->updateLooseExterior(*snowSettlement, restored, snowResident,
                                   snowId);
    snowPackChanges = snowSettlement->takePackChanges();
    // The ledger checkpoint is written before world.json.
    clock.set(std::max(slot.meta.worldDays, snowSettlement->weatherHorizon()));
    lastIceDay = clock.days();
    if (iceRegional) iceRegional->update(clock.days());
    if (iceId && this->world->reservoirs)
        iceCover->rebuild(*this->world->reservoirs, *iceTerrain, iceId);
    publishSnowSurface(true);
    savedSnowRevision = snowSettlement->revision();
    routeSnowMeltwater();
    // The map covers every chunk column with loaded chunks.
    skyReadyConnection =
        chunkManager->becameReady.connect([this](const ChunkCoord& c) {
            skyMap->request(c.x, c.z);
            const snow::ChunkColumn column{c.x, c.z};
            snowResident.insert(column);
            if (snowSettlement->hasSnowInChunkColumn(column)) {
                snowDirtyColumns.insert(column);
                snowFullProjection.insert(column);
                // Make the ground loose tops visible to the distant height
                // field before this chunk can unload again.
                snowPackChanges.insert(column);
            }
            if (!iceId || !this->world->reservoirs) return;
            const auto snapshot = this->world->reservoirs->snapshot();
            const int x0 = int(c.x) * Chunk::SIZE_X;
            const int z0 = int(c.z) * Chunk::SIZE_Z;
            const int low = int(c.y) * Chunk::SIZE_Y;
            const int high = low + Chunk::SIZE_Y;
            for (int x = x0; x < x0 + Chunk::SIZE_X; ++x) {
                const auto end =
                    snapshot->surfaceIce.lower_bound({x, z0 + Chunk::SIZE_Z});
                for (auto it = snapshot->surfaceIce.lower_bound({x, z0});
                     it != end; ++it) {
                    const auto& lid = it->second;
                    if (lid.frozen > 0 && lid.waterline > low &&
                        lid.waterline - lid.thickness < high) {
                        iceDirtyColumns.insert(column);
                        return;
                    }
                }
            }
        });
    snowColumnReleased =
        chunkManager->columnReleased.connect([this](uint64_t key) {
            const snow::ChunkColumn column{unsigned(key >> 32), unsigned(key)};
            if (!snowResident.erase(column)) return;
            if (snowSettlement->hasSnowInChunkColumn(column)) {
                snowDirtyColumns.insert(column);
                snowFullProjection.insert(column);
            }
            if (iceCover->hasLidsIn(column)) iceDirtyColumns.insert(column);
        });
    sunLight = std::make_unique<SunLightPropagator>(
        *chunkManager.get(), context.assets->getStorage<Block>(),
        context.threadPool, skyMap.get());
    blockLight = std::make_unique<BlockLightPropagator>(
        *chunkManager, context.assets->getStorage<Block>(), context.threadPool,
        lightSources.get());
    lightVolumes = std::make_unique<LightVolumeManager>(
        *chunkManager, context.assets->getStorage<Block>(), blockLight.get(),
        sunLight.get());
    floraRenderer = std::make_unique<FloraRenderer>(
        *chunkManager, *context.assets, *this->world, *context.renderer);
    treeRenderer = std::make_unique<TreeRenderer>(
        *chunkManager, *context.assets, *this->world, *context.renderer,
        context.threadPool, quality.chunkRadius);
    // Coloured lamps tint plants and crowns (declared after blockLight).
    floraRenderer->setBlockLight(blockLight.get());
    floraRenderer->setGrassQuality(detail);
    floraRenderer->setSkyLight(*skyMap);
    treeRenderer->setSkyLight(*skyMap);
    treeRenderer->setBlockLight(blockLight.get());
    treeRenderer->setVoxelLandmarks(terrainLod->drawsStructureVoxels());
    // Foliage hands over to the terrain LOD with the chunks render() draws.
    const auto chunkDrawn = [this](const ChunkCoord& c) {
        return terrainLod->drawsChunk(c) && chunkManager->hasUploadedMesh(c);
    };
    floraRenderer->setChunkDrawn(chunkDrawn);
    treeRenderer->setChunkDrawn(chunkDrawn);
    editor = std::make_unique<WorldEditor>(*chunkManager, sunLight.get(),
                                           context.assets->getStorage<Block>());
    editor->setEnvironmentRemoval([this](TilePos pos, auto id) {
        snowTerrain->resetQueries();
        if (!snowSettlement->excavatePack(pos, id) &&
            !snowSettlement->excavateLoose(pos, id)) {
            if (!breakIcePatch(pos)) return false;
            lastBuildAction = "Ice cut";
            return true;
        }
        const snow::ChunkColumn column{unsigned(pos.x / Chunk::SIZE_X),
                                       unsigned(pos.z / Chunk::SIZE_Z)};
        collectSnowChanges();
        snowDirtyColumns.erase(column);
        publishSnow({column});
        return true;
    });
    blockLight->watch(*editor);
    worldItems = std::make_unique<anym::placeables::WorldItems>(
        this->slot, this->world->topology());
    for (const auto& inventory : worldItems->instances.snapshot().inventories)
        if (inventory.owner == 0x4752415353) grassInventory = inventory.id;
    for (const auto& species : context.assets->getStorage<Flora>().items) {
        if (!species.grass) continue;
        const auto& recipe = *species.grass;
        for (const auto& key : {recipe.item, recipe.seed})
            if (!worldItems->definitions.find(key))
                throw std::runtime_error("flora/flora.json " + species.name +
                                         " grass.item or seed missing " + key);
    }
    itemPresentation = std::make_unique<anym::placeables::ItemPresentation>(
        *context.renderer, *chunkManager, *blockLight, *skyMap);
    worldItems->publish(*chunkManager, *lightSources, lightRenderer->shadows());
    actionEnvironment =
        std::make_unique<anym::actions::EditorActionEnvironment>(
            *chunkManager, *editor, context.assets->getStorage<Block>());
    actionService = std::make_unique<anym::actions::ActionService>(
        worldItems->definitions, worldItems->instances, &worldItems->placed,
        actionEnvironment.get());
    try {
        auto actionsFile = save_catalog::readActions(slot);
        actionsExtra = std::move(actionsFile.extra);
        const std::string problem = actionService->restore(actionsFile.actions);
        if (!problem.empty())
            std::cerr << "Restoring actions failed: " << problem << '\n';
    } catch (const std::exception& error) {
        std::cerr << "Loading actions failed: " << error.what() << '\n';
    }
    itemTerrainEdit =
        editor->blockChanged.connect([this](const BlockChange& change) {
            const auto& p = change.pos;
            itemTerrainChanges.push_back({p.x, p.y, p.z});
        });
    thermalTracker = std::make_unique<ThermalSourceTracker>(
        *chunkManager, context.assets->getStorage<Block>(), *thermalSources);
    thermalTracker->watch(*editor);
    thermalQuery = std::make_unique<thermal::Query>(
        *this->world, *thermalSources, thermal::voxelBarrier(*chunkManager));
    roomAir = std::make_unique<room::RoomAir>(
        *this->world, *chunkManager, *thermalSources,
        thermal::voxelBarrier(*chunkManager));
    {
        std::vector<room::Record> records;
        records.reserve(pendingRoomRecords.size());
        for (const auto& record : pendingRoomRecords)
            records.push_back({record.x, record.y, record.z, record.airC,
                               record.wallC, record.lastDay});
        roomAir->loadRecords(records);
    }
    pendingRoomRecords.clear();
    roomAir->watch(*editor);
    thermalQuery->setRoomProvider([this](std::array<double, 3> position,
                                         double worldDays,
                                         thermal::RoomSample& out) {
        return roomAir->sample(position, worldDays, out);
    });
    skyMap->watch(*editor);
    snowEditConnection =
        editor->blockChanged.connect([this](const BlockChange& change) {
            const auto [x, y, z] = change.pos;
            if (iceCover && iceCover->lidAt(x, z))
                iceDirtyColumns.emplace(unsigned(x / Chunk::SIZE_X),
                                        unsigned(z / Chunk::SIZE_Z));
            if (!snowSettlement->columnAt(x, z, snowTerrain->maxY()) &&
                !snowSettlement->surfacePack(x, z))
                return;
            snowTerrain->resetQueries();
            snowSettlement->supportChanged(change.pos);
            const int wx = snowTerrain->wrapX(x);
            const snow::ChunkColumn column{unsigned(wx / Chunk::SIZE_X),
                                           unsigned(z / Chunk::SIZE_Z)};
            snowDirtyColumns.insert(column);
            snowDirtyFootprints[column].emplace(wx, z);
        });
    if (weatherTravelSites || distantWeatherFixture || polarPackSite)
        clock.setSpeed(0);
    snowSettlement->beginWeather(clock.days());
    snowSettlement->setWeatherForce(clock.days(), 0);
    weatherVisualDays = clock.days();
    floraSim = std::make_unique<FloraSimulation>(*chunkManager, *context.assets,
                                                 *this->world, *skyMap);
    floraSim->setGrassEdits(edits.get());
    floraRenderer->setGrassEdits(edits.get());
    floraSim->watch(*editor);
    treeSim = std::make_unique<TreeSimulation>(*chunkManager, *editor);
    lavaInundationConnection = chunkManager->lavaInundated.connect(
        [this](std::span<const TilePos> tiles) {
            treeSim->scorch(tiles);
            if (!probe || !playerHealth || lavaDamageCooldown > 0) return;
            const auto feet = probe->feet();
            const auto wrap = chunkManager->wrap();
            const auto y = int(std::floor(feet.y + .001f));
            const bool hit = std::ranges::any_of(tiles, [&](TilePos p) {
                if (p.y != y) return false;
                const double dx =
                    std::max(0., std::abs(wrap.deltaX(p.x + .5, feet.x)) - .5);
                const double dz =
                    std::max(0., std::abs(wrap.deltaZ(p.z + .5, feet.z)) - .5);
                return dx * dx + dz * dz <=
                       GroundedProbe::Radius * GroundedProbe::Radius;
            });
            if (hit) {
                playerHealth -= std::min(playerHealth, LavaContactDamage);
                lavaDamageCooldown = LavaDamageInterval;
                fallingDirty = true;
            }
        });
    falling = std::make_unique<falling::Simulation>(
        *chunkManager, *editor, context.assets->getStorage<Block>());
    auto checkpoint = falling_codec::read(structuresExtra);
    playerHealth = checkpoint.playerHealth;
    falling->restore(std::move(checkpoint.records));
    structuresExtra.remove("FALL");
    falling->requestSlab = [this](const ChunkCoord& coord) {
        const Vec2u region{coord.x / CHUNKS_PER_REGION,
                           coord.z / CHUNKS_PER_REGION};
        if (region.x >= this->world->width || region.y >= this->world->height)
            return false;
        if (!locationMgr->isLoaded(region) && !locationMgr->isLoading(region))
            locationMgr->loadRegion(region, 0);
        return true;
    };
    treeSim->trunkFalling = [this](uint64_t source) {
        return falling->hasTreeFall(source, 0, true) ||
               std::ranges::any_of(pendingFalls, [&](const auto& queued) {
                   return queued.tree->key == source && queued.trunk;
               });
    };
    treeSim->onFell = [this](const TreeSimulation::FallenTree& fallen) {
        // Keep the payload until the standing wood is gone: the source cells
        // must not collide with or render over the moving copy.
        const auto source = fallen.tree->key;
        if (falling->hasTreeFall(source, fallen.cut, fallen.trunk) ||
            std::ranges::any_of(pendingFalls, [&](const auto& queued) {
                return queued.tree->key == source &&
                       ((fallen.cut && queued.cut == fallen.cut) ||
                        (queued.trunk && fallen.trunk));
            }))
            return;
        pendingFalls.push_back(fallen);
    };
    // Supported saves share the current generator, so saved chunks can be
    // compared directly with generated terrain for distant edits.
    editTracker = std::make_unique<TerrainEditTracker>(*chunkManager, *edits);
    editTracker->watch(*editor);
    locationMgr = std::make_unique<LocationManager>(*chunkManager, *this->world,
                                                    regionStore.get());

    camera.terrainSky = true;
    if (slot.meta.camera) {
        // Saved poses are canonical, so they can start in this frame directly.
        const auto& saved = *slot.meta.camera;
        camera.position = saved.position;
        camera.yaw = saved.yaw;
        camera.pitch = saved.pitch;
        camera.distance = saved.distance;
    } else {
        const Vec2 start = startCameraXZ(slot.meta);
        const float centerX = start.x;
        const float centerZ = start.y;

        const int surface =
            entry && entry->startSurface && !this->world->caverns
                ? *entry->startSurface
                : chunkManager->generatedSurfaceY(unsigned(centerX),
                                                  unsigned(centerZ), true);
        float centerY = surface + 10.f;
        if (snow::polar::supported(*this->world)) {
            const snow::polar::Baselines stock(*this->world);
            const double depth =
                stock.depth(int(centerX), int(centerZ),
                            snow::polar::seasonDay(slot.meta.worldDays));
            centerY += float(std::min(depth + 1., double(snow::MaximumDepth)));
        }

        camera.position = {centerX, centerY, centerZ};
        camera.pitch = -1.5f;
        camera.yaw = 0;
        camera.distance = 10.0f;
    }

    // Voxel geometry changes re-render the shadow faces that can see it.
    auto chunkChanged = [this](const ChunkCoord& c) {
        const std::array<double, 3> min{double(c.x) * Chunk::SIZE_X,
                                        double(c.y) * Chunk::SIZE_Y,
                                        double(c.z) * Chunk::SIZE_Z};
        lightRenderer->shadows().geometryChanged(
            min,
            {min[0] + Chunk::SIZE_X, min[1] + Chunk::SIZE_Y,
             min[2] + Chunk::SIZE_Z},
            this->world->wrap().tiles, this->world->wrap().depth);
    };
    meshConnection = chunkManager->meshUploaded.connect(
        [this, chunkChanged](const ChunkCoord& c) {
            if (measureSnow) ++snowWork.meshUploads;
            chunkChanged(c);
        });
    removedConnection = chunkManager->removed.connect(chunkChanged);

    const Vec2u startRegion{
        unsigned(camera.position.x) / unsigned(WorldWrap::RegionSize),
        unsigned(camera.position.z) / unsigned(WorldWrap::RegionSize)};
    locationMgr->loadRegion(startRegion, 2);
    focusRegion = startRegion;

    requestChunksAroundCamera();
#ifdef ANYM_DEV_BUILD
    if (context.nativeWindow)
        devTools = std::make_unique<DevPanel>(
            *this, static_cast<SDL_Window*>(context.nativeWindow));
#endif
}

IDevPanel* GameplayState::devPanel() {
#ifdef ANYM_DEV_BUILD
    return devTools.get();
#else
    return nullptr;
#endif
}

void GameplayState::onDevPanelOpen() {
    devPanelOpen = true;
    devPanelPinned = false;
    rotating = false;
    walkInput = {};
    walkFast = false;
}

void GameplayState::onDevPanelClose() {
    devPanelOpen = false;
    devPanelPinned = false;
}

void GameplayState::onDevPanelPin(bool pinned) {
    devPanelPinned = pinned;
    clearHeldInput();
}

void GameplayState::clearHeldInput() {
    rotating = false;
    walkInput = {};
    walkFast = false;
}

void GameplayState::setupConstructionFixture() {
    const char* enabled = std::getenv("ANYM_CONSTRUCTION_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId || !timberId)
        return;
    const int x = int(slot.meta.startRegion.x) * 128 + 64;
    const int z = int(slot.meta.startRegion.y) * 128 + 64;
    int y = 0;
    std::array<std::array<int, 7>, 7> terrain{};
    for (int dz = -3; dz <= 3; ++dz)
        for (int dx = -3; dx <= 3; ++dx) {
            const int top = chunkManager->generatedSurfaceY(x + dx, z + dz);
            terrain[dz + 3][dx + 3] = top;
            y = std::max(y, top + 1);
        }
    if (y + 4 >= WORLD_HEIGHT_Y) return;

    using namespace structure_voxels;
    using tile_geometry::LayerThickness;
    using tile_geometry::TilePiece;
    constexpr uint64_t Key = 0xf000000000000005ULL;
    Override layout;
    layout.mode = OverrideMode::Replace;
    layout.anchorX = x;
    layout.anchorZ = z;
    layout.landmark = true;
    // Level deck with footings on the sampled terrain, spanning a chunk seam.
    for (int dz = -3; dz <= 3; ++dz)
        for (int dx = -3; dx <= 3; ++dx) {
            layout.voxels[{x + dx, y, z + dz}] = OverrideVoxel(stoneId);
            if (std::abs(dx) != 3 || std::abs(dz) != 3) continue;
            for (int foot = terrain[dz + 3][dx + 3] + 1; foot < y; ++foot)
                layout.voxels[{x + dx, foot, z + dz}] = OverrideVoxel(stoneId);
        }

    const auto put = [&](int dx, int dy, int dz,
                         std::initializer_list<TilePiece> pieces) {
        const auto& first = *pieces.begin();
        OverrideVoxel voxel(first.blockId,
                            first.legacyShape().value_or(TileShape{}));
        for (const auto& piece : pieces)
            voxel.pieces.push_back({piece, {PieceOrigin::Structure, Key}});
        layout.voxels[{x + dx, y + dy, z + dz}] = std::move(voxel);
    };
    const auto wall = TileShape::make(Profile::Wall25);
    put(-1, 1, -1,
        {TilePiece::layer(1, stoneId, LayerThickness::Cm5),
         TilePiece{2, timberId, wall, {0, .05f, 0}}});
    for (int dy = 1; dy <= 2; ++dy)
        for (int dx : {-2, 1})
            layout.voxels[{x + dx, y + dy, z + 1}] = OverrideVoxel(stoneId);
    for (int dx = -2; dx <= 1; ++dx)
        put(dx, 3, 1,
            {TilePiece{1,
                       timberId,
                       wall,
                       {0, .75f, 0},
                       tile_geometry::PieceFill::BelowProfile,
                       .25f}});
    constructionSite = TilePos{x, y, z};
    chunkManager->setGeneratedStructureKinds(applyOverrides(
        {}, {{"construction_fixture", {{Key, std::move(layout)}}}}));
}

// A reproducible playcheck scene for step 07: a one-square-metre level
// landing with a one-metre 45-degree ramp, a second pair straddling a chunk
// boundary, and a diagonal ramp with two low approaches. Snow is added by the
// debug buttons; the scene itself is generated content, like the construction
// deck.
void GameplayState::setupSnowFixture() {
    const char* enabled = std::getenv("ANYM_SNOW_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId) return;
    const int x = int(slot.meta.startRegion.x) * 128 + 64;
    const int z = int(slot.meta.startRegion.y) * 128 + 64;
    int maxTop = 0;
    for (int dz = -4; dz <= 8; ++dz)
        for (int dx = -4; dx <= 8; ++dx)
            maxTop = std::max(maxTop,
                              chunkManager->generatedSurfaceY(x + dx, z + dz));
    const int groundY = maxTop + 1;
    if (groundY + 6 >= WORLD_HEIGHT_Y) return;

    using namespace structure_voxels;
    constexpr uint64_t Key = 0xf000000000000007ULL;
    Override layout;
    layout.mode = OverrideMode::Replace;
    layout.anchorX = x;
    layout.anchorZ = z;
    layout.landmark = true;
    const auto support = [&](int px, int pz) {
        const int top = chunkManager->generatedSurfaceY(px, pz);
        for (int y = top + 1; y <= groundY; ++y)
            layout.voxels[{px, y, pz}] = OverrideVoxel(stoneId);
    };
    const auto cube = [&](int px, int py, int pz) {
        layout.voxels[{px, py, pz}] = OverrideVoxel(stoneId);
    };

    const auto ramp = [&](int px, int pz, TileShapeProfile profile) {
        support(px, pz);
        cube(px, groundY, pz);
        layout.voxels[{px, groundY + 1, pz}] =
            OverrideVoxel(stoneId, TileShape::make(profile));
    };
    const auto rock = [&](int px, int pz) {
        support(px, pz);
        cube(px, groundY, pz);
        cube(px, groundY + 1, pz);
    };

    // One-square-metre numeric landing: 5 cm is 50,000 cm3 above it and the
    // 45-degree toe adds 1,250 cm3 at the step 06 line. Walls close its other
    // sides so the amount reaches a level instead of draining.
    support(x, z);
    cube(x, groundY, z);
    rock(x - 1, z);
    rock(x + 1, z);
    ramp(x, z + 1, TileShapeProfile::Ramp);
    rock(x, z + 2);
    rock(x, z + 3);

    // The same ramp repeated across the chunk face at x (a chunk boundary).
    for (int dx = -1; dx <= 0; ++dx) {
        support(x + dx, z - 3);
        cube(x + dx, groundY, z - 3);
        ramp(x + dx, z - 2, TileShapeProfile::Ramp);
        rock(x + dx, z - 1);
        rock(x + dx, z - 4);
    }
    rock(x - 2, z - 3);
    rock(x + 1, z - 3);

    // Diagonal ramp with two lower approaches at its low corner.
    support(x + 4, z);
    cube(x + 4, groundY, z);
    support(x + 4, z + 1);
    cube(x + 4, groundY, z + 1);
    support(x + 5, z);
    cube(x + 5, groundY, z);
    ramp(x + 5, z + 1, TileShapeProfile::DiagonalRamp);
    rock(x + 4, z - 1);
    rock(x + 5, z - 1);
    rock(x + 3, z);
    rock(x + 3, z + 1);
    rock(x + 4, z + 2);
    rock(x + 5, z + 2);
    rock(x + 6, z);
    rock(x + 6, z + 1);

    // A ramp whose low toe opens over a floor one metre below. Snow deposited
    // on the face drains to that floor instead of coating the ramp.
    support(x, z + 6);
    cube(x, groundY, z + 6);
    layout.voxels[{x, groundY + 1, z + 6}] = OverrideVoxel(
        stoneId, TileShape::make(TileShapeProfile::Ramp, TileFacing::PosZ));
    const int floorY = groundY - 1;
    const int floorTop = chunkManager->generatedSurfaceY(x, z + 5);
    for (int y = floorTop + 1; y <= floorY; ++y)
        layout.voxels[{x, y, z + 5}] = OverrideVoxel(stoneId);
    cube(x, floorY, z + 5);
    rock(x - 1, z + 5);
    rock(x + 1, z + 5);
    rock(x, z + 4);

    snowFixtureSite = TilePos{x, groundY + 1, z};
    snowDropSite = TilePos{x, groundY + 1, z + 6};
    chunkManager->setGeneratedStructureKinds(
        applyOverrides({}, {{"snow_fixture", {{Key, std::move(layout)}}}}));
}

// A shallow bank beside a deeper pool, both in a stone basin at the northern
// pole region. Surface ice starts at each column's fractional waterline, so
// the bank freezes through first while the pool forms successive lids.
void GameplayState::setupIceFixture() {
    const char* enabled = std::getenv("ANYM_ICE_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId ||
        world->width <= 0 || world->height <= 0)
        return;
    // Region row zero is the northern pole. Keep the fixture away from the
    // wrapped X seam so its two compartments cannot alias.
    const int x = 4;
    const int z = Chunk::SIZE_Z - 3;
    int maxTop = 0;
    for (int dz = -2; dz <= 10; ++dz)
        for (int dx = -2; dx <= 10; ++dx)
            maxTop = std::max(
                maxTop, chunkManager->generatedSurfaceY(x + dx, z + dz, true));
    const int groundY = maxTop + 1;
    if (groundY + 9 >= WORLD_HEIGHT_Y) return;

    using namespace structure_voxels;
    constexpr uint64_t Key = 0xf000000000000009ULL;
    Override layout;
    layout.mode = OverrideMode::Replace;
    layout.anchorX = x;
    layout.anchorZ = z;
    layout.landmark = true;
    const auto solid = [&](int px, int py, int pz) {
        layout.voxels[{px, py, pz}] = OverrideVoxel(stoneId);
    };
    // Interior is 7 x 6: three deep columns, a divider, three shallow ones.
    for (int px = x - 1; px <= x + 7; ++px)
        for (int pz = z - 1; pz <= z + 6; ++pz) solid(px, groundY, pz);
    for (int py = groundY + 1; py <= groundY + 6; ++py) {
        for (int px = x - 1; px <= x + 7; ++px) {
            solid(px, py, z - 1);
            solid(px, py, z + 6);
        }
        for (int pz = z; pz <= z + 5; ++pz) {
            solid(x - 1, py, pz);
            solid(x + 7, py, pz);
            solid(x + 3, py, pz);
        }
    }
    chunkManager->setGeneratedStructureKinds(
        applyOverrides({}, {{"ice_fixture", {{Key, std::move(layout)}}}}));

    iceFixtureSite = TilePos{x, groundY + 1, z};
}

void GameplayState::applyIceFixtureWater() {
    if (!iceFixtureSite || !world->reservoirs || !iceFixtureFillPending) return;
    const auto [x, y, z] = *iceFixtureSite;
    const int groundY = y - 1;
    const snow::ChunkColumns columns{
        {unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z)},
        {unsigned(x / Chunk::SIZE_X), unsigned((z + 5) / Chunk::SIZE_Z)}};
    // The test basin straddles a chunk edge. Wait for the complete footprint
    // and its water slabs before changing either compartment.
    for (int pz : {z, z + 5})
        for (int py = groundY; py <= groundY + 4; ++py)
            if (!chunkManager->tileAt(x, py, pz)) return;
    clearIceFixture();
    // The fluid profile must see the cleared cells when the basin is refilled.
    rebuildIceCover(columns);
    auto& water = *world->reservoirs;
    for (int py = groundY + 1; py <= groundY + 4; ++py)
        for (int px = x; px <= x + 2; ++px)
            for (int pz = z; pz <= z + 5; ++pz)
                water.creditLocal({px, py, pz}, WaterUnitsPerBlock,
                                  ReservoirExchange::Input);
    for (int px = x + 4; px <= x + 6; ++px)
        for (int pz = z; pz <= z + 5; ++pz)
            water.creditLocal({px, y, pz}, 5, ReservoirExchange::Input);
    for (int px = x; px <= x + 2; ++px)
        for (int pz = z; pz <= z + 5; ++pz) {
            SurfaceIceInput lid;
            lid.cellY = int16_t(groundY + 4);
            lid.waterline = float(lid.cellY + 1);
            lid.stage = pz >= z + 4 ? 6 : 2;
            lid.thickness = surface_ice::stageThickness(lid.stage);
            water.freezeSurface({px, pz},
                                surface_ice::waterUnitsForMetres(lid.thickness),
                                lid, clock.days());
        }
    lastBuildAction = "Ice test lids ready";
}

void GameplayState::clearIceFixture() {
    if (!iceFixtureSite || !world->reservoirs) return;
    const auto [x, y, z] = *iceFixtureSite;
    const int groundY = y - 1;
    for (int px = x; px <= x + 6; ++px)
        for (int pz = z; pz <= z + 5; ++pz) {
            if (const auto* ice = world->reservoirs->surfaceIceAt(px, pz);
                ice && ice->frozen > 0)
                world->reservoirs->breakSurface(
                    {px, pz}, ice->cellY, WaterUnitsPerBlock, clock.days());
            world->reservoirs->clearSurfaceIce({px, pz});
            for (int py = groundY + 1; py <= groundY + 5; ++py)
                world->reservoirs->clearLocal({px, py, pz});
        }
    iceFixtureFillPending = false;
    for (int pz : {z, z + 5}) {
        const snow::ChunkColumn column{unsigned(x / Chunk::SIZE_X),
                                       unsigned(pz / Chunk::SIZE_Z)};
        iceDirtyColumns.insert(column);
        snowPackChanges.insert(column);
    }
    lastBuildAction = "Ice cleared";
}

void GameplayState::visitIceSite() {
    if (!iceFixtureSite) return;
    if (probe) toggleWalk();
    const auto [x, y, z] = *iceFixtureSite;
    camera.position = {float(x + 5), float(y + 8), float(z - 5)};
    camera.yaw = 0;
    camera.pitch = -.5f;
    camera.distance = 16.f;
    lastBuildAction = "Ice site";
}

void GameplayState::aimAtIcePatch(int dx, int dz) {
    if (!iceFixtureSite) return;
    if (probe) toggleWalk();
    const auto [x, y, z] = *iceFixtureSite;
    camera.position = {x + dx + .5f, y + 4.25f, z + dz + .5f};
    camera.pitch = -.4f;
    camera.distance = 8.f;
}

// A reproducible step 15/16 scene: a stone pad carrying a small sealed room
// with a doorway, a roof, a fixed heater, an optional thermostat and an
// optional cooler. The movable debug item is spawned from the Heat site
// controls. The room-air model reads the same blocks, so opening the door or
// removing the roof changes its leakage and heat loss.
void GameplayState::setupThermalFixture() {
    const char* enabled = std::getenv("ANYM_THERMAL_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId ||
        !heaterBlockId || !coolerBlockId)
        return;
    const int x = int(slot.meta.startRegion.x) * 128 + 64;
    const int z = int(slot.meta.startRegion.y) * 128 + 64;
    int maxTop = 0;
    for (int dz = -4; dz <= 4; ++dz)
        for (int dx = -4; dx <= 4; ++dx)
            maxTop = std::max(maxTop,
                              chunkManager->generatedSurfaceY(x + dx, z + dz));
    const int groundY = maxTop + 1;
    if (groundY + 7 >= WORLD_HEIGHT_Y) return;

    using namespace structure_voxels;
    constexpr uint64_t Key = 0xf000000000000015ULL;
    Override layout;
    layout.mode = OverrideMode::Replace;
    layout.anchorX = x;
    layout.anchorZ = z;
    layout.landmark = true;
    const auto support = [&](int px, int pz) {
        const int top = chunkManager->generatedSurfaceY(px, pz);
        for (int y = top + 1; y <= groundY; ++y)
            layout.voxels[{px, y, pz}] = OverrideVoxel(stoneId);
    };
    for (int dz = -3; dz <= 3; ++dz)
        for (int dx = -3; dx <= 3; ++dx) {
            support(x + dx, z + dz);
            layout.voxels[{x + dx, groundY, z + dz}] = OverrideVoxel(stoneId);
        }
    // Three-metre-high walls around a 3 x 3 interior. The two lower blocks on
    // the near wall stay open as a doorway.
    for (int dy = 1; dy <= 3; ++dy)
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx) {
                const bool boundary =
                    dx == -2 || dx == 2 || dz == -2 || dz == 2;
                if (!boundary) continue;
                if (dz == -2 && dx == 0 && dy <= 2) continue;
                layout.voxels[{x + dx, groundY + dy, z + dz}] =
                    OverrideVoxel(stoneId);
            }
    // Roof above the interior and the wall tops.
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx)
            layout.voxels[{x + dx, groundY + 4, z + dz}] =
                OverrideVoxel(stoneId);
    // Fixed heater on the west wall; thermostat and cooler sites stay empty
    // until their debug controls place them.
    layout.voxels[{x - 2, groundY + 1, z}] = OverrideVoxel(heaterBlockId);
    thermalHeaterSite = TilePos{x - 2, groundY + 1, z};
    thermalDoorSite = TilePos{x, groundY + 1, z - 2};
    thermalRoofSite = TilePos{x, groundY + 4, z};
    thermalFixtureSite = TilePos{x, groundY + 1, z};
    thermalDoorOpen = false;
    thermalRoofOpen = false;
    thermalHeaterOn = true;
    thermalThermostatOn = false;
    thermalCoolerOn = false;
    chunkManager->setGeneratedStructureKinds(
        applyOverrides({}, {{"thermal_fixture", {{Key, std::move(layout)}}}}));
}

void GameplayState::spawnThermalItem(uint8_t itemId) {
    if (!thermalSources || !itemId) return;
    const auto& items = uiContext->assets->getStorage<ThermalItem>();
    if (itemId == 0 || itemId > items.items.size()) return;
    const auto& item = items.get(itemId);
    if (!item.thermal.emits()) return;
    if (carriedThermalItem) {
        thermalSources->remove(*carriedThermalItem);
        carriedThermalItem.reset();
    }
    ThermalSource source;
    source.owner = ThermalSource::Owner::Item;
    source.item = itemId;
    source.emission = item.thermal;
    const auto position = [this] {
        if (probe) {
            const auto feet = probe->feet();
            return std::array<double, 3>{feet.x, double(feet.y) + 1.0, feet.z};
        }
        return std::array<double, 3>{camera.position.x, camera.position.y,
                                     camera.position.z};
    }();
    source.position = position;
    carriedThermalItem = thermalSources->add(std::move(source));
    thermalItemCarried = true;
    lastBuildAction = fmt::format(fmt::runtime("Carried {}"), item.name);
}

void GameplayState::updateThermalItem() {
    if (!thermalItemCarried || !carriedThermalItem || !thermalSources) return;
    if (!thermalSources->find(*carriedThermalItem)) {
        carriedThermalItem.reset();
        thermalItemCarried = false;
        return;
    }
    const std::array<double, 3> position = [this] {
        if (probe) {
            const auto feet = probe->feet();
            return std::array<double, 3>{double(feet.x), double(feet.y) + 1.0,
                                         double(feet.z)};
        }
        return std::array<double, 3>{double(camera.position.x),
                                     double(camera.position.y),
                                     double(camera.position.z)};
    }();
    thermalSources->place(*carriedThermalItem, position);
}

void GameplayState::dropThermalItem() {
    if (!carriedThermalItem || !thermalSources) return;
    if (const auto* source = thermalSources->find(*carriedThermalItem)) {
        auto position = source->position;
        if (probe)
            position[1] = double(probe->feet().y) + .2;
        else
            position[1] = std::max(0.0, position[1] - 1.5);
        thermalSources->place(*carriedThermalItem, position);
    }
    thermalItemCarried = false;
    lastBuildAction = "Dropped the thermal item";
}

void GameplayState::clearThermalItems() {
    if (!thermalSources) return;
    std::vector<ThermalSourceRegistry::Id> ids;
    thermalSources->forEachItem(
        [&](ThermalSourceRegistry::Id id, const ThermalSource&) {
            ids.push_back(id);
        });
    for (const auto id : ids) thermalSources->remove(id);
    carriedThermalItem.reset();
    thermalItemCarried = false;
    lastBuildAction = "Cleared thermal items";
}

void GameplayState::loadThermalSources(const DataStorage<ThermalItem>& items) {
    try {
        auto file = save_catalog::readThermalSources(slot);
        thermalExtra = std::move(file.extra);
        pendingRoomRecords = std::move(file.rooms);
        for (const auto& record : file.records) {
            const auto found = items.indexByName.find(record.item);
            if (found == items.indexByName.end()) {
                std::cerr << "Dropping thermal item " << record.item
                          << ": definition not found\n";
                continue;
            }
            const auto& item = items.items[found->second];
            if (!item.thermal.emits()) continue;
            ThermalSource source;
            source.owner = ThermalSource::Owner::Item;
            source.item = item.id;
            source.emission = item.thermal;
            source.position = record.position;
            source.key = record.key;
            const auto id = thermalSources->add(std::move(source));
            if (record.carried) {
                carriedThermalItem = id;
                thermalItemCarried = true;
            }
        }
    } catch (const std::exception& e) {
        // Item sources are debug content today; a corrupt file must not make
        // the world unreadable.
        std::cerr << "Thermal sources unreadable (" << e.what()
                  << "); starting empty\n";
    }
    thermalSources->dirty = false;
}

void GameplayState::saveThermalSources(bool wait) {
    using namespace std::chrono_literals;
    if (thermalWrite.valid()) {
        if (!wait && thermalWrite.wait_for(0s) != std::future_status::ready)
            return;
        try {
            thermalWrite.get();
        } catch (const std::exception& e) {
            std::cerr << "Saving thermal sources failed: " << e.what() << '\n';
            thermalSources->dirty = true;
        }
    }
    const bool roomsDirty = roomAir && roomAir->dirty();
    if (!thermalSources->dirty && !roomsDirty) return;
    thermalSources->dirty = false;
    if (roomAir) roomAir->clearDirty();
    const auto& items = uiContext->assets->getStorage<ThermalItem>();
    std::vector<thermal_sources_codec::Record> records;
    thermalSources->forEachItem([&](ThermalSourceRegistry::Id id,
                                    const ThermalSource& source) {
        if (!source.item || source.item > items.items.size()) return;
        records.push_back({source.position, items.get(source.item).name,
                           source.key,
                           carriedThermalItem && *carriedThermalItem == id});
    });
    std::vector<thermal_sources_codec::RoomRecord> rooms;
    if (roomAir) {
        for (const auto& record : roomAir->saveRecords())
            rooms.push_back({record.x, record.y, record.z, record.airC,
                             record.wallC, record.lastDay});
    }
    auto write = [target = slot, records = std::move(records),
                  rooms = std::move(rooms), extra = thermalExtra]() mutable {
        save_catalog::writeThermalSources(target, std::move(records),
                                          std::move(rooms), extra);
    };
    if (!wait) {
        thermalWrite = uiContext->threadPool.submit_task(std::move(write));
        return;
    }
    try {
        write();
    } catch (const std::exception& e) {
        std::cerr << "Saving thermal sources failed: " << e.what() << '\n';
        thermalSources->dirty = true;
    }
}

void GameplayState::applyWeatherOverride(world_weather::Sample& weather) const {
    weather_history::applyOverride(weather, weatherForce, depositionFixture);
}

void GameplayState::setupPolarPackFixture() {
    const char* enabled = std::getenv("ANYM_POLAR_SNOW_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId || !snowId)
        return;
    const auto wrap = world->wrap();
    const int x = int(
        wrap.wrapTile((slot.meta.startRegion.x + 1) * WorldWrap::RegionSize));
    const int z = slot.meta.startRegion.y * WorldWrap::RegionSize +
                  WorldWrap::RegionSize / 2;
    std::array<int, 36> ground{};
    int highest = 0;
    for (int dz = 0; dz < 6; ++dz)
        for (int dx = 0; dx < 6; ++dx) {
            const int px = int(wrap.wrapTile(x + dx - 3));
            auto& height = ground[dz * 6 + dx];
            height = chunkManager->generatedSurfaceY(px, z + dz);
            highest = std::max(highest, height);
        }
    // Start four metres below a slab boundary. The deep pack crosses it.
    const int base =
        ((highest + 5) / Chunk::SIZE_Y) * Chunk::SIZE_Y + Chunk::SIZE_Y - 4;
    if (base + snow::MaximumDepth >= WORLD_HEIGHT_Y) return;

    using namespace structure_voxels;
    Override layout;
    layout.mode = OverrideMode::Replace;
    layout.anchorX = x;
    layout.anchorZ = z;
    layout.landmark = true;
    for (int dz = 0; dz < 6; ++dz)
        for (int dx = 0; dx < 6; ++dx) {
            const int px = int(wrap.wrapTile(x + dx - 3));
            for (int y = ground[dz * 6 + dx] + 1; y < base; ++y)
                layout.voxels[{px, y, z + dz}] = OverrideVoxel(stoneId);
        }
    constexpr uint64_t Key = 0xf000000000000013ULL;
    chunkManager->setGeneratedStructureKinds(applyOverrides(
        {}, {{"polar_pack_fixture", {{Key, std::move(layout)}}}}));
    polarPackSite = TilePos{x, base, z};
}

void GameplayState::setupWeatherTravelFixture() {
    const char* enabled = std::getenv("ANYM_WEATHER_TRAVEL_FIXTURE");
    if (!enabled || std::string_view(enabled) != "1" || !stoneId ||
        world->width < 8)
        return;

    using namespace structure_voxels;
    constexpr uint64_t FixtureKey = 0xf00000000000000bULL;
    const int z = int(slot.meta.startRegion.y) * WorldWrap::RegionSize + 64;
    std::array<TilePos, 2> sites;
    Overrides::mapped_type layouts;
    for (size_t site = 0; site < sites.size(); ++site) {
        const int x =
            int(world->wrap().wrapRegion(slot.meta.startRegion.x + 4 * site)) *
                WorldWrap::RegionSize +
            64;
        int floor = 0;
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -3; dx <= 3; ++dx)
                floor = std::max(
                    floor, chunkManager->generatedSurfaceY(x + dx, z + dz));
        floor += 32;
        if (floor + 4 >= WORLD_HEIGHT_Y) return;

        Override layout;
        layout.mode = OverrideMode::Replace;
        layout.anchorX = x;
        layout.anchorZ = z;
        layout.landmark = true;
        const auto put = [&](int x, int y, int z) {
            layout.voxels[{x, y, z}] = OverrideVoxel(stoneId);
        };
        for (const int px : {x - 2, x + 2}) {
            for (int y = chunkManager->generatedSurfaceY(px, z) + 1; y <= floor;
                 ++y)
                put(px, y, z);
            // High banks isolate the two one-square-metre receiving pads.
            for (const auto& [dx, dz] :
                 {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                put(px + dx, floor, z + dz);
                put(px + dx, floor + 1, z + dz);
            }
        }
        put(x + 2, floor + 3, z);
        sites[site] = {x, floor, z};
        layouts.emplace(FixtureKey + site, std::move(layout));
    }
    weatherTravelSites = sites;
    chunkManager->setGeneratedStructureKinds(
        applyOverrides({}, {{"weather_travel_fixture", std::move(layouts)}}));
}

void GameplayState::visitWeatherTravelSite(size_t site) {
    if (probe) toggleWalk();
    const auto [x, y, z] = (*weatherTravelSites)[site];
    camera.position = {x + .5f, y + 1.5f, z + .5f};
    camera.yaw = 0;
    camera.pitch = -.74f;
    camera.distance = 11.f;
    snowCatchingUp = !weatherTravelHold;
}

world_weather::Sample GameplayState::weatherAt(const Vec3d& position) const {
    auto weather = world_weather::at(
        *world, position.x, position.z, clock.days(), double(position.y),
        snowSettlement->modelForWeatherInterval(
            weather_history::intervalAt(clock.days())));
    if (distantWeatherFixture) {
        using namespace weather_presentation;
        const int x = regionAt(position.x), z = regionAt(position.z);
        const auto wrap = world->wrap();
        if (z >= 0 && z < world->height)
            distantWeatherFixture->apply(weather, wrap, int(wrap.wrapRegion(x)),
                                         z);
        else
            weather_history::applyOverride(weather, 1, false);
        const float edge = regionWeight(position.x, position.z, x, z);
        weather.cloudCover = std::lerp(.08f, weather.cloudCover, edge);
        weather.visualDensity *= edge;
    } else {
        applyWeatherOverride(weather);
    }
    return weather;
}

void GameplayState::visitDistantWeatherSite(bool seam, bool boundary) {
    if (probe) toggleWalk();
    using namespace weather_presentation;
    auto& fixture = *distantWeatherFixture;
    fixture.x = seam ? 0 : std::max(1, int(slot.meta.startRegion.x));
    const int x = fixture.x * RegionSize + (boundary ? 8 : 44);
    const int z = fixture.z * RegionSize + 98;
    const int top = chunkManager->generatedSurfaceY(x, z);
    camera.yaw = boundary ? -bx::kPiHalf : -.76f;
    camera.pitch = boundary ? -.13f : .14f;
    camera.distance = 10.f;
    const Vec3 eye{float(x), float(top) + (boundary ? 8.f : 104.f), float(z)};
    camera.position = eye + camera.direction() * camera.distance;
}

void GameplayState::cycleWeatherSite() {
    advanceSnow();
    static constexpr const char* SiteNames[] = {
        "START", "NORTH POLE", "EQUATOR", "SOUTH POLE", "X SEAM"};
    constexpr size_t SiteCount = std::size(SiteNames);
    weatherSiteIndex = (weatherSiteIndex + 1) % SiteCount;
    const Vec2u start = slot.meta.startRegion;
    Vec2u region = start;
    switch (weatherSiteIndex) {
        case 1:
            region = {start.x, 0};
            break;
        case 2:
            region = {start.x, unsigned(std::max(0, world->height / 2))};
            break;
        case 3:
            region = {start.x, unsigned(std::max(0, world->height - 1))};
            break;
        case 4:
            region = {0, start.y};
            break;
        default:
            break;
    }
    if (probe) toggleWalk();
    double x = (double(region.x) + .5) * WorldWrap::RegionSize;
    if (weatherSiteIndex == 4) x = .5;  // stand on the wrapped X seam
    const double z = (double(region.y) + .5) * WorldWrap::RegionSize;
    const int top = chunkManager->generatedSurfaceY(int(x), int(z));
    camera.position = {float(x), float(top) + 12.f, float(z)};
    camera.yaw = 0;
    camera.pitch = -.12f;
    camera.distance = 12.f;
    lastBuildAction =
        fmt::format(fmt::runtime("Weather site: {} [{}, {}]"),
                    SiteNames[weatherSiteIndex], region.x, region.y);
}

void GameplayState::startWeatherClockMeasurement(double speed) {
    clock.setSpeed(speed);
    measureSnow = true;
    snowWork = {};
}

bool GameplayState::weatherBenchmarkDrawsDetail(Vec3 position) const {
    if (position.y < 0 || position.z < 0) return false;
    const auto x = world->wrap().wrapTile(int(position.x));
    return terrainLod->drawsChunk({unsigned(x / Chunk::SIZE_X),
                                   unsigned(position.y) / Chunk::SIZE_Y,
                                   unsigned(position.z) / Chunk::SIZE_Z});
}

void GameplayState::collectSnowChanges() {
    snowDirtyColumns.merge(snowSettlement->takeProjectionChanges());
    snowPackChanges.merge(snowSettlement->takePackChanges());
    for (const auto& [x, z] : snowSettlement->takeFootprintChanges())
        snowDirtyFootprints[{unsigned(x / Chunk::SIZE_X),
                             unsigned(z / Chunk::SIZE_Z)}]
            .emplace(x, z);
}

void GameplayState::updateSnowSeason() {
    ANYM_PROFILE_ZONE_NAMED("Snow/Update season");
    const int day =
        depositionFixture ? 0 : snow::polar::seasonDay(clock.days());
    const int previous = snowSurface->day;
    if (day == previous) return;
    for (const auto& column : snowResident) {
        const int x = int(column.first) * Chunk::SIZE_X;
        const int z = int(column.second) * Chunk::SIZE_Z;
        if (snowSurface->initialPacks &&
            snow::polar::seasonChanges(*world, x, z, x + Chunk::SIZE_X - 1,
                                       z + Chunk::SIZE_Z - 1, previous, day)) {
            snowDirtyColumns.insert(column);
            snowSeasonProjection.insert(column);
        }
    }
    publishSnowSurface(false, true);
}

void GameplayState::publishSnowSurface(bool all, bool advanceSeason) {
    ANYM_PROFILE_ZONE_NAMED("Snow/Publish surface");
    if (!snowSurface) all = true;
    const int day = depositionFixture ? 0
                    : all || advanceSeason
                        ? snow::polar::seasonDay(clock.days())
                        : snowSurface->day;
    if (!all && snowPackChanges.empty() && day == snowSurface->day) return;
    auto next =
        snowSurface && !all
            ? std::make_shared<snow::polar::SurfaceSnapshot>(*snowSurface)
            : std::make_shared<snow::polar::SurfaceSnapshot>();
    next->block = snowId;
    next->fixture = polarPackSite;
    next->initialPacks = snowSettlement->initialPacksEnabled();
    next->day = day;
    snowTerrain->setSeason(day);
    snow::ChunkColumns changed;
    const auto updateTops = [&](auto& map, const auto& column,
                                snow::PackTops tops) {
        const auto old = map.find(column);
        if (tops.empty() && old == map.end()) return;
        if (old != map.end() && *old->second == tops) return;
        changed.insert(column);
        if (tops.empty())
            map.erase(old);
        else
            map.insert_or_assign(column, std::make_shared<const snow::PackTops>(
                                             std::move(tops)));
    };
    for (const auto& column : snowPackChanges) {
        snow::PackTops pack, loose;
        snowSettlement->updatePackTops(pack, loose, column);
        updateTops(next->edits, column, std::move(pack));
        updateTops(next->loose, column, std::move(loose));
    }
    next->iceBlock = iceId;
    if (all && iceRegional)
        next->iceFeature = std::make_shared<const std::vector<uint8_t>>(
            iceRegional->features());
    if (iceCover && iceId) {
        if (all) {
            next->ice.clear();
            std::map<snow::ChunkColumn, snow::PackTops> grouped;
            for (const auto& [pos, lid] : iceCover->lids())
                grouped[{unsigned(pos.first / Chunk::SIZE_X),
                         unsigned(pos.second / Chunk::SIZE_Z)}][pos] = lid.top;
            for (auto& [column, tops] : grouped)
                next->ice.insert_or_assign(
                    column,
                    std::make_shared<const snow::PackTops>(std::move(tops)));
        } else {
            for (const auto& column : snowPackChanges) {
                snow::PackTops tops;
                iceCover->fillTops(column.first, column.second, tops);
                updateTops(next->ice, column, std::move(tops));
            }
        }
    }
    snowPackChanges.clear();
    if (!all && changed.empty() && day == snowSurface->day) return;
    snowSurface = std::move(next);
    if (polarPackSite && all) {
        for (int dx : {-3, 2}) {
            const int x = snowTerrain->wrapX(polarPackSite->x + dx);
            changed.emplace(x / Chunk::SIZE_X,
                            polarPackSite->z / Chunk::SIZE_Z);
        }
    }
    terrainLod->setSnow(snowSurface, changed, all);
    skyMap->setSnowSurface(snowSurface, changed);
}

bool GameplayState::iceFixtureColumn(int x, int z) const {
    return inIceBasin(iceFixtureSite, x, z);
}

bool GameplayState::breakIcePatch(TilePos pos) {
    if (!world->reservoirs || !iceCover->cellAt(pos) ||
        !iceSimulation->breakPatch(*world->reservoirs, *iceTerrain, pos,
                                   clock.days()))
        return false;
    const snow::ChunkColumn column{unsigned(pos.x / Chunk::SIZE_X),
                                   unsigned(pos.z / Chunk::SIZE_Z)};
    const snow::ChunkColumns dirty{column};
    rebuildIceCover(dirty);
    snowTerrain->resetQueries();
    snowSettlement->supportChanged(pos);
    snowDirtyColumns.insert(column);
    publishSnow(dirty);
    snowPackChanges.insert(column);
    publishSnowSurface(false);
    return true;
}

void GameplayState::rebuildIceCover(const snow::ChunkColumns& columns) {
    ANYM_PROFILE_ZONE_NAMED("Ice/Publish cover");
    std::vector<std::pair<TilePos, int32_t>> supports;
    for (const auto& column : columns) {
        if (!snowResident.contains(column) ||
            !snowSettlement->hasSnowInChunkColumn(column))
            continue;
        const int x0 = int(column.first) * Chunk::SIZE_X;
        const int z0 = int(column.second) * Chunk::SIZE_Z;
        for (int x = x0; x < x0 + Chunk::SIZE_X; ++x)
            for (int z = z0; z < z0 + Chunk::SIZE_Z; ++z)
                if (const auto* lid = iceCover->lidAt(x, z);
                    lid && snowSettlement->columnAt(x, z, WORLD_HEIGHT_Y))
                    supports.emplace_back(TilePos{x, iceCover->iceTop(x, z), z},
                                          lid->top);
    }
    iceCover->rebuild(*world->reservoirs, *iceTerrain, iceId, &columns);
    bool resetQueries = false;
    for (const auto& [pos, oldTop] : supports) {
        const auto* lid = iceCover->lidAt(pos.x, pos.z);
        if (lid && lid->top == oldTop) continue;
        if (!resetQueries) {
            snowTerrain->resetQueries();
            resetQueries = true;
        }
        snowSettlement->supportChanged(pos);
    }
    if (resetQueries) collectSnowChanges();
    refreshEnvironment(iceCover->changedChunks());
}

void GameplayState::projectStreamingIce() {
    ANYM_PROFILE_ZONE_NAMED("Snow/Project streaming ice");
    ANYM_PROFILE_PLOT("Ice/Pending projection columns",
                      int64_t(iceDirtyColumns.size()));
    if (iceDirtyColumns.empty()) return;
    snow::ChunkColumns dirty;
    // Bound the rebuild after a long fast run: the rest of the notified
    // columns stay queued for the following ticks instead of rebuilding the
    // whole visited area in one frame. The camera column goes first so a
    // teleport shows its feature ice immediately.
    const ChunkCoord cameraChunk = canonicalCameraChunk();
    const snow::ChunkColumn cameraColumn{cameraChunk.x, cameraChunk.z};
    if (auto it = iceDirtyColumns.find(cameraColumn);
        it != iceDirtyColumns.end()) {
        dirty.insert(*it);
        iceDirtyColumns.erase(it);
    }
    if (!iceDirtyColumns.empty() && dirty.empty()) {
        auto nearest = iceDirtyColumns.begin();
        int best = INT_MAX;
        for (auto it = iceDirtyColumns.begin(); it != iceDirtyColumns.end();
             ++it) {
            const int dx =
                int(world->wrap().deltaChunk(it->first, cameraColumn.first));
            const int dz =
                int(world->wrap().deltaChunkZ(it->second, cameraColumn.second));
            const int distance = dx * dx + dz * dz;
            if (distance < best) {
                best = distance;
                nearest = it;
            }
        }
        dirty.insert(*nearest);
        iceDirtyColumns.erase(nearest);
    }
    rebuildIceCover(dirty);
    snowPackChanges.insert(dirty.begin(), dirty.end());
}

void GameplayState::updateIce() {
    ANYM_PROFILE_ZONE_NAMED("Snow/Update ice");
    if (!world->reservoirs || !iceId) {
        if (iceUpdateSeconds >= .5) {
            lastIceDay = clock.days();
            iceUpdateSeconds = 0;
        }
        iceSweep.reset();
        return;
    }
    if (!iceSweep) {
        if (iceUpdateSeconds < .5) return;
        iceUpdateSeconds = 0;
        const double now = clock.days();
        const double dt = now - lastIceDay;
        lastIceDay = now;
        if (dt <= 0) return;
        const TilePos cameraTile = canonicalCameraTile();
        iceSweep = IceSweep{cameraTile.x, cameraTile.z, now, dt};
    }
    // Reuse thermal queries within each 4 m patch at the same water height.
    std::unordered_map<uint64_t, float> temperatureCache;
    const auto temperature = [this, &temperatureCache](
                                 int x, int z, double waterline, double day) {
        if (iceFixtureColumn(x, z)) return iceFixtureCold ? -12.f : 0.f;
        if (!thermalQuery) return 0.f;
        const int qx = int(std::floor(double(x) / 4.));
        const int qz = int(std::floor(double(z) / 4.));
        const int qy = int(std::floor(waterline));
        const uint64_t key = (uint64_t(uint32_t(qx)) << 32) |
                             (uint64_t(uint32_t(qz)) << 16) |
                             uint32_t(qy & 0xFFFF);
        if (const auto found = temperatureCache.find(key);
            found != temperatureCache.end())
            return found->second;
        auto value =
            thermalQuery
                ->at({double(x) + .5, waterline + .05, double(z) + .5}, day)
                .temperatureC;
        temperatureCache.emplace(key, value);
        return value;
    };
    // Each slice shares one date and elapsed interval with the rest of the
    // sweep, even when the game clock is accelerated.
    constexpr int Radius = 24;
    constexpr size_t FootprintsPerFrame = 128;
    auto& sweep = *iceSweep;
    surface_ice::UpdateStats stats;
    world->reservoirs->batchSurfaceIce([&] {
        stats = iceSimulation->update(
            *world->reservoirs, *iceTerrain, temperature, sweep.day, sweep.dt,
            sweep.x, sweep.z, Radius, FootprintsPerFrame, sweep.next);
    });
    sweep.next += FootprintsPerFrame;
    if (sweep.next >= (2 * Radius + 1) * (2 * Radius + 1)) iceSweep.reset();
    ANYM_PROFILE_PLOT("Ice/Phase visits", int64_t(stats.visited));
    snow::ChunkColumns dirty;
    for (const auto& key : stats.changedColumns)
        dirty.emplace(unsigned(key.x / Chunk::SIZE_X),
                      unsigned(key.z / Chunk::SIZE_Z));
    if (!dirty.empty()) {
        rebuildIceCover(dirty);
        for (const auto& column : dirty) iceDirtyColumns.erase(column);
        snowPackChanges.insert(dirty.begin(), dirty.end());
        publishSnowSurface(false);
    }
}

void GameplayState::rebuildSnow(size_t maxColumns, bool streamingOnly) {
    ANYM_PROFILE_ZONE_NAMED("Snow/Rebuild columns");
    if (!streamingOnly) {
        snowProjectionSeconds = 0;
        if (!snowId) return;
        collectSnowChanges();
    }
    if (!snowId || snowDirtyColumns.empty()) return;

    snow::ChunkColumns selected;
    const ChunkCoord cameraChunk = canonicalCameraChunk();
    const int cx = int(cameraChunk.x);
    const int cz = int(cameraChunk.z);
    const int radius = terrainLod->settings().chunkRadius - 1;
    std::optional<snow::ChunkColumn> nearest;
    int best = 2 * radius * radius + 1;
    const auto findNearest = [&](const snow::ChunkColumns& columns) {
        for (const auto& column : columns) {
            if (!snowResident.contains(column)) continue;
            const int dx = int(world->wrap().deltaChunk(column.first, cx));
            const int dz = int(world->wrap().deltaChunkZ(column.second, cz));
            if (std::abs(dx) > radius || std::abs(dz) > radius) continue;
            const int distance = dx * dx + dz * dz;
            if (distance < best) {
                best = distance;
                nearest = column;
            }
        }
    };
    findNearest(snowFullProjection);
    if (!nearest) findNearest(snowSeasonProjection);
    if (nearest)
        selected.insert(snowDirtyColumns.extract(*nearest));
    else if (streamingOnly)
        return;

    while (selected.size() < maxColumns && !snowDirtyColumns.empty()) {
        auto next = snowDirtyColumns.upper_bound(lastSnowProjection);
        if (next == snowDirtyColumns.end()) next = snowDirtyColumns.begin();
        lastSnowProjection = *next;
        selected.insert(snowDirtyColumns.extract(next));
    }
    publishSnow(selected);
}

void GameplayState::publishSnow(const snow::ChunkColumns& selected) {
    if (measureSnow) snowWork.projectedColumns += selected.size();
    snowProjectionSeconds = 0;
    snowTerrain->resetQueries();
    // Geometry and ledger are read on the owner thread between chunk
    // publications. setEnvironment versions the immutable result for meshes.
    for (const auto& column : selected) {
        if ((snowFullProjection.erase(column) |
             snowSeasonProjection.erase(column)) != 0) {
            if (snowResident.contains(column))
                snowSettlement->trimWeatherSnow(column);
            snowDirtyFootprints.erase(column);
        }
    }
    snowPackChanges.merge(snowSettlement->takePackChanges());
    snowCover->rebuild(*snowSettlement, *snowTerrain, snowId, &snowResident,
                       &selected, &snowDirtyFootprints);
    snowCover->updateLooseExterior(*snowSettlement, selected, snowResident,
                                   snowId, &snowDirtyFootprints);
    for (const auto& column : selected) snowDirtyFootprints.erase(column);
    refreshSnowEnvironment();
}

void GameplayState::refreshSnowEnvironment() {
    refreshEnvironment(snowCover->changedChunks());
}

void GameplayState::refreshEnvironment(const std::vector<ChunkCoord>& changed) {
    ANYM_PROFILE_ZONE_NAMED("Snow/Refresh environment");
    if (changed.empty()) return;
    const auto& snow = *snowCover->environment();
    const auto& ice = *iceCover->environment();
    std::vector<ChunkCoord> work(changed.begin(), changed.end());
    if (!mergedEnvironment ||
        (mergedEnvironment->empty() && (!snow.empty() || !ice.empty()))) {
        mergedEnvironment = std::make_shared<EnvironmentMap>();
        std::unordered_set<ChunkCoord> seen;
        for (const auto& [coord, chunk] : snow) {
            (void)chunk;
            if (seen.insert(coord).second) work.push_back(coord);
        }
        for (const auto& [coord, chunk] : ice) {
            (void)chunk;
            if (seen.insert(coord).second) work.push_back(coord);
        }
    }
    // Copy the small map of shared chunk pointers, then touch only the
    // chunks named by this update. Merging every resident chunk on each ice
    // stage would otherwise dominate the frame.
    auto merged = std::make_shared<EnvironmentMap>(*mergedEnvironment);
    for (const auto& coord : work) {
        const auto s = snow.find(coord);
        const auto i = ice.find(coord);
        const auto* snowChunk = s == snow.end() ? nullptr : s->second.get();
        const auto* iceChunk = i == ice.end() ? nullptr : i->second.get();
        if (!snowChunk && !iceChunk) {
            merged->erase(coord);
            continue;
        }
        if (!snowChunk) {
            merged->insert_or_assign(coord, i->second);
            continue;
        }
        if (!iceChunk) {
            merged->insert_or_assign(coord, s->second);
            continue;
        }
        auto combined = std::make_shared<ChunkEnvironment>(*snowChunk);
        for (const auto& [index, geometry] : *iceChunk) {
            if (!geometry) continue;
            const auto existing = combined->find(index);
            if (existing == combined->end()) {
                combined->emplace(index, geometry);
                continue;
            }
            auto cell = std::make_shared<tile_geometry::CellGeometry>(
                *existing->second);
            cell->append(*geometry);
            existing->second = std::move(cell);
        }
        merged->insert_or_assign(coord, std::move(combined));
    }
    mergedEnvironment = merged;
    chunkManager->setEnvironment(mergedEnvironment);
    snow::ChunkColumns columns;
    for (const auto& coord : work) {
        columns.emplace(coord.x, coord.z);
        sunLight->markEnvironmentChanged(coord);
        blockLight->markChunkChanged(coord);
        floraRenderer->snowChanged(coord);
    }
    skyMap->setSnowEnvironment(*mergedEnvironment, columns,
                               snowId ? snowId : iceId);
}

void GameplayState::skipWeatherTime(double days) {
    clock.set(clock.days() + days);
    if (!weatherTravelHold) advanceSnow(true);
}

void GameplayState::clearSnow() {
    snowSettlement->clear();
    snowSettlement->resetWeather(clock.days());
    snowEditPending.reset();
    if (depositionFixture)
        snowSettlement->setWeatherForce(clock.days(), weatherForce);
    snowDirtyColumns.clear();
    snowFullProjection.clear();
    snowSeasonProjection.clear();
    snowDirtyFootprints.clear();
    snowPackChanges.clear();
    snowSettlement->takePackChanges();
    snowSettlement->takeFootprintChanges();
    snowSettlement->takeProjectionChanges();
    publishSnowSurface(true);
    snowCover->clear();
    refreshSnowEnvironment();
    lastBuildAction = "Snow cleared";
}

bool GameplayState::reconcileSnowAt(int x, int z, double target) {
    x = snowTerrain->wrapX(x);
    if (!snowTerrain->inBounds(x, z)) return true;
    // Only the receiving pads emit snowfall inputs in the comparison scene.
    // This keeps the playcheck independent of the surrounding terrain.
    if (weatherTravelSites &&
        std::ranges::none_of(*weatherTravelSites, [&](const TilePos& site) {
            return z == site.z && (x == site.x - 2 || x == site.x + 2);
        }))
        return true;
    // Rain that the exposure rays find on a liquid surface is aggregated per
    // cell and weather interval before it crosses the water input boundary.
    std::map<std::tuple<int, int, int, int64_t>, double> rainInputs;
    const double reached = precipitation::reconcile(
        *snowSettlement, *snowTerrain, x, z, target, !world->regions.empty(),
        [&](int64_t interval) {
            if (measureSnow) ++snowWork.weatherSamples;
            return snowHistory
                .at(*world, x, z, interval,
                    snowSettlement->modelForWeatherInterval(interval))
                .weather;
        },
        [&](double height) -> std::optional<bool> {
            const int y = int(std::floor(height + .0001));
            if (y >= WORLD_HEIGHT_Y) return false;
            if (const auto* lid = iceCover->lidAt(x, z);
                lid &&
                height + .001 >= double(lid->top) / snow::UnitsPerCubicMetre &&
                iceCover->cellAt({x, iceCover->iceTop(x, z), z}))
                return false;
            const auto* tile = chunkManager->tileAt(x, y, z);
            return tile ? std::optional(tile->isLiquid()) : std::nullopt;
        },
        [&](double height) {
            // Same measured local °C as the tile panel and the room model:
            // an indoor receiver uses its connected room air, an outdoor one
            // still sees nearby sources. Historical replay uses the current
            // room state (the bounded approximation documented in the
            // handoff).
            if (!thermalQuery) return 0.;
            const auto local = thermalQuery->at(
                {double(x) + .5, height + .5, double(z) + .5}, clock.days());
            return double(local.temperatureC - local.ambientC);
        },
        2 * weather_history::IntervalsPerDay,
        [&](int rx, int rz, double height, double cm3, int64_t interval) {
            const int y = int(std::floor(height + .0001));
            if (y < 0 || y >= WORLD_HEIGHT_Y) return;
            rainInputs[std::tuple{rx, y, rz, interval}] += cm3;
        });
    if (world->reservoirs) {
        for (const auto& [key, cm3] : rainInputs) {
            const auto [rx, ry, rz, interval] = key;
            const TilePos cell{rx, ry, rz};
            Reservoirs::Sink target;
            if (const auto sink = chunkManager->waterSinkAt(cell))
                target = *sink;
            // Swamp/marsh pools have no aquifer and do not refill. Rain on
            // them (or on local water adopted from them) would otherwise
            // create a new local credit on every wet interval.
            if (!target.body && !target.reach && world->hydrology &&
                world->hydrology->needsLocalGround(cell.x, cell.z))
                continue;
            world->reservoirs->addRain(cell, target.body, target.reach,
                                       std::llround(cm3), interval);
        }
    }
    if (measureSnow) ++snowWork.batches;
    return reached >= target;
}

bool GameplayState::prepareSnowEdit(TilePos pos) {
    if (!snowId || !weatherTravelSites) return true;
    snowTerrain->resetQueries();
    if (reconcileSnowAt(pos.x, pos.z, clock.days())) return true;
    snowEditPending = pos;
    snowCatchingUp = true;
    lastBuildAction = "Weather catch-up pending at this tile";
    return false;
}

void GameplayState::trackSnowEdit(TilePos pos) {
    if (!snowId || depositionFixture || !snow::polar::supported(*world)) return;
    snowTerrain->resetQueries();
    const int x = snowTerrain->wrapX(pos.x);
    snowSettlement->trackLocalWeather(x, pos.z, clock.days());
    const snow::ChunkColumn column{unsigned(x / Chunk::SIZE_X),
                                   unsigned(pos.z / Chunk::SIZE_Z)};
    if (!snowResident.contains(column) ||
        !snowSettlement->hasSnowInChunkColumn(column))
        return;
    // An edit that changes a covered surface should show its snow now, not
    // on the next periodic publication.
    collectSnowChanges();
    snowDirtyColumns.erase(column);
    publishSnow({column});
}

void GameplayState::advanceSnow(bool throughNow, double maxDays) {
    ANYM_PROFILE_ZONE_NAMED("Snow/Advance settlement");
    snowUpdateSeconds = 0;
    if (!snowId) return;
    const bool seasonal = !depositionFixture && snow::polar::supported(*world);
    // Untouched terrain follows the dated seasonal stock, so it needs no
    // replay at any speed. Local history stays bounded by the two-day cap and
    // still advances during a fast clock, which keeps a roof or tunnel alive.
    if (seasonal && !snowSettlement->hasLocalWeather() &&
        !snowSettlement->pendingCount() && snowSettlement->columns().empty() &&
        iceCover->environment()->empty()) {
        routeSnowMeltwater();
        return;
    }
    snowTerrain->resetQueries();
    snowSettlement->settle(512);

    // Both resident and returning sites replay the same dated intervals.
    // Edits and debug jumps can also commit a partial current interval.
    const double completedInterval = weather_history::intervalStart(
        weather_history::intervalAt(clock.days()));
    const double target = throughNow || depositionFixture
                              ? clock.days()
                              : std::min(clock.days(), completedInterval);
    const int radius = seasonal ? 16 : 4;
    const int side = 2 * radius + 1, footprints = side * side;
    const TilePos cameraTile = canonicalCameraTile();
    const int centreX = cameraTile.x;
    const int centreZ = cameraTile.z;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    int applied = 0;
    snowCatchingUp = false;
    if (snowEditPending && !weatherTravelHold) {
        const auto [x, y, z] = *snowEditPending;
        const double before = snowSettlement->weatherDay(x, z);
        if (reconcileSnowAt(x, z, clock.days())) snowEditPending.reset();
        applied = snowSettlement->weatherDay(x, z) > before;
        snowCatchingUp = snowEditPending && applied;
        if (std::chrono::steady_clock::now() >= deadline) {
            snowCatchingUp |= applied > 0;
            routeSnowMeltwater();
            return;
        }
    }
    for (int i = 0; i < footprints; ++i) {
        const int index = int(snowNextFootprint++ % footprints);
        const int x = snowTerrain->wrapX(centreX + index % side - radius);
        const int z = centreZ + index / side - radius;
        if (!snowTerrain->inBounds(x, z)) continue;
        if (seasonal && !snowSettlement->tracksLocalWeather(x, z) &&
            !snowSettlement->columnAt(x, z, WORLD_HEIGHT_Y) &&
            !iceCover->cellAt({x, iceCover->iceTop(x, z), z}))
            continue;
        // A settled local surface catches recent weather. Old seasons are
        // represented by the regional stock, without an unbounded edit queue.
        if (seasonal && snowSettlement->weatherDay(x, z) < target - 2.)
            snowSettlement->markWeatherApplied(x, z, target - 2.);
        const double start = snowSettlement->weatherDay(x, z);
        if (target <= start) continue;
        reconcileSnowAt(x, z, std::min(target, start + maxDays));
        const double reached = snowSettlement->weatherDay(x, z);
        applied += reached > start;
        snowCatchingUp |= reached > start && reached < target;
        if (applied == (seasonal ? 2 : 8) ||
            std::chrono::steady_clock::now() >= deadline) {
            snowCatchingUp |= applied > 0;
            break;
        }
    }
    if (applied) rebuildSnow(2);
    routeSnowMeltwater();
}

void GameplayState::routeSnowMeltwater() {
    if (!snowSettlement || !world->reservoirs) return;
    const auto& pending = snowSettlement->meltwater();
    if (pending.empty()) {
        meltwaterCursor.reset();
        return;
    }
    constexpr size_t ScanBudget = 128, RouteBudget = 8;
    std::vector<snow::SnowKey> routed;
    auto entry = meltwaterCursor ? pending.upper_bound(*meltwaterCursor)
                                 : pending.begin();
    for (size_t i = 0;
         i < ScanBudget && i < pending.size() && routed.size() < RouteBudget;
         ++i) {
        if (entry == pending.end()) entry = pending.begin();
        const auto& [key, bulk] = *entry++;
        meltwaterCursor = key;
        if (bulk <= 0) {
            routed.push_back(key);
            continue;
        }
        const auto [x, z, baseY] = key;
        const TilePos cell{x, baseY + 1, z};
        // A streamed chunk decides whether this receiver is air, liquid or a
        // partial solid. Leave the entry pending until it is resident. Melt
        // at the world top has no receiver and is booked as outflow.
        if (cell.y < WORLD_HEIGHT_Y &&
            !chunkManager->tileAt(cell.x, cell.y, cell.z))
            continue;
        Reservoirs::Sink target;
        if (cell.y < WORLD_HEIGHT_Y)
            if (const auto sink = chunkManager->waterSinkAt(cell))
                target = *sink;
        // Wetland pools do not refill; consume the meltwater instead of
        // leaving it pending on a receiver that must never accept it.
        if (!target.body && !target.reach && world->hydrology &&
            world->hydrology->needsLocalGround(cell.x, cell.z)) {
            routed.push_back(key);
            continue;
        }
        // Use the exact applied day as the once-only key. Unlike a weather
        // interval, this distinguishes two partial catch-up batches that end
        // inside the same half-hour, while a reload of the same batch still
        // produces the same key.
        const auto dateKey = std::max<int64_t>(
            0, std::llround(snowSettlement->weatherDay(x, z) * 1'000'000.0));
        world->reservoirs->addMeltwater(cell, target.body, target.reach, bulk,
                                        dateKey);
        routed.push_back(key);
    }
    for (const auto& key : routed) snowSettlement->eraseMeltwater(key);
}

GameplayState::~GameplayState() {
    // The previous camera borrows the weather texture from this state.
    uiContext->renderer->setCamera(Camera{});
    // Chunk systems outlive the light renderer these listeners use.
    chunkManager->lavaInundated.disconnect(lavaInundationConnection);
    chunkManager->meshUploaded.disconnect(meshConnection);
    chunkManager->removed.disconnect(removedConnection);
    chunkManager->becameReady.disconnect(skyReadyConnection);
    chunkManager->columnReleased.disconnect(snowColumnReleased);
    // The editor is destroyed before the heightmap.
    skyMap->unwatch();
    editor->blockChanged.disconnect(snowEditConnection);
    editor->blockChanged.disconnect(itemTerrainEdit);
    // Disconnect probe caches while chunk signals and light samplers live.
    itemPresentation.reset();
    try {
        // Capture pending edits while their chunks are still loaded.
        treeSim->finishClears();
        startPendingFalls();
        editTracker->update();
        chunkManager->commitWaterEdits();
        saveStructures(true);
        locationMgr->saveAll(true);
        regionStore->flush();
        saveReservoirs();
        saveTerrainEdits(true);
        saveLightSources(true);
        worldItems->save(slot);
        saveActions();
        saveThermalSources(true);
        saveSky(true);
        writeMeta();
    } catch (const std::exception& e) {
        std::cerr << "Saving world failed: " << e.what() << '\n';
    }
}

void GameplayState::saveReservoirs() {
    if (!world->reservoirs ||
        (savedWaterRevision == world->reservoirs->revision() &&
         savedLavaRevision == world->reservoirs->lava.revision()))
        return;
    try {
        save_catalog::writeReservoirs(slot, *world->reservoirs);
        savedWaterRevision = world->reservoirs->revision();
        savedLavaRevision = world->reservoirs->lava.revision();
    } catch (const std::exception& e) {
        std::cerr << "Saving reservoirs failed: " << e.what() << '\n';
    }
}

void GameplayState::saveStructures(bool force) {
    if (!treeSim || !pendingFalls.empty()) return;
    const auto revision = chunkManager->structureOverrideRevision();
    if (!treeSim->dirty() && revision == savedStructureOverrideRevision &&
        !fallingDirty && !(force && falling->active()))
        return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && now < nextStructureSave) return;
    try {
        // Commit terrain touched by impacts or settlement before retiring
        // the active record that produced it.
        if (!falling->terrainChanges().empty()) {
            std::unordered_set<Vec2u> regions;
            for (const auto& tile : falling->terrainChanges())
                regions.insert(
                    {unsigned(tile.x) / 128, unsigned(tile.z) / 128});
            for (const auto& region : regions) locationMgr->saveRegion(region);
            regionStore->flush();
            for (const auto& region : regions)
                if (regionStore->hasUnsavedWrite(region))
                    throw std::runtime_error("fall terrain is still unsaved");
        }
        auto sections = structuresExtra;
        falling_codec::write(sections, {falling->checkpoint(), playerHealth});
        save_catalog::writeStructures(slot, *chunkManager->treeOverrides(),
                                      chunkManager->structureOverrides(),
                                      sections);
        falling->clearTerrainChanges();
        fallingDirty = false;
        treeSim->clearDirty();
        savedStructureOverrideRevision = revision;
        nextStructureSave = {};
    } catch (const std::exception& e) {
        nextStructureSave = now + std::chrono::seconds(1);
        std::cerr << "Saving structures.dat failed: " << e.what() << '\n';
    }
}

void GameplayState::writeMeta() {
    slot.meta.lastPlayed = WorldMeta::now();
    Vec3d savedEye = probe ? probe->feetD() : camera.position;
    float savedYaw = camera.yaw;
    if (world && world->isSphere()) {
        // Runtime poses are unwrapped. Save the position and chart-relative
        // yaw through the same block image so a later load starts in the
        // canonical frame without a snap. The block transform, unlike
        // canonicalPoint, keeps the turn at an exact atlas boundary.
        const SurfaceTopology topology = world->topology();
        const SurfaceTransform image = topology.blockTransform(
            int64_t(std::floor(savedEye.x)), int64_t(std::floor(savedEye.z)));
        const UnwrappedSurfacePoint canonical =
            image.inverse().point(savedEye.x, savedEye.z);
        savedEye.x = canonical.x;
        savedEye.z = canonical.z;
        savedYaw = float(topology.yawToCanonical(camera.yaw, image.turn));
    }
    slot.meta.camera =
        WorldMeta::CameraState{savedEye, savedYaw, camera.pitch,
                               probe ? orbitDistance : camera.distance};
    slot.meta.worldDays = clock.days();
    snowSettlement->checkpointWeather(slot.meta.worldDays);
    try {
        if (savedSnowRevision != snowSettlement->revision()) {
            save_catalog::writeSnow(slot, *snowSettlement);
            savedSnowRevision = snowSettlement->revision();
        }
        save_catalog::writeMeta(slot);
    } catch (const std::exception& e) {
        std::cerr << "Saving world.json failed: " << e.what() << '\n';
    }
}

void GameplayState::saveTerrainEdits(bool wait) {
    using namespace std::chrono_literals;
    if (editsWrite.valid()) {
        if (!wait && editsWrite.wait_for(0s) != std::future_status::ready)
            return;  // the previous write is still running
        try {
            editsWrite.get();
        } catch (const std::exception& e) {
            std::cerr << "Saving terrain edits failed: " << e.what() << '\n';
            edits->dirty = true;
        }
    }
    if (!edits->dirty) return;
    edits->dirty = false;
    auto write = [target = slot, columns = edits->snapshot(),
                  extra = editsExtra] {
        save_catalog::writeTerrainEdits(target, *columns, extra);
    };
    if (!wait) {
        editsWrite = uiContext->threadPool.submit_task(std::move(write));
        return;
    }
    try {
        write();
    } catch (const std::exception& e) {
        std::cerr << "Saving terrain edits failed: " << e.what() << '\n';
        edits->dirty = true;
    }
}

void GameplayState::saveSky(bool wait) {
    using namespace std::chrono_literals;
    if (skyWrite.valid()) {
        if (!wait && skyWrite.wait_for(0s) != std::future_status::ready)
            return;  // the previous write is still running
        try {
            skyWrite.get();
        } catch (const std::exception& e) {
            std::cerr << "Saving sky.dat failed: " << e.what() << '\n';
            skyMap->dirty = true;
        }
    }
    if (!skyMap->dirty) return;
    skyMap->dirty = false;
    auto write = [target = slot, overrides = skyMap->overrides(),
                  extra = skyExtra] {
        save_catalog::writeSky(target, overrides, extra);
    };
    if (!wait) {
        skyWrite = uiContext->threadPool.submit_task(std::move(write));
        return;
    }
    try {
        write();
    } catch (const std::exception& e) {
        std::cerr << "Saving sky.dat failed: " << e.what() << '\n';
        skyMap->dirty = true;
    }
}

void GameplayState::loadLightSources(const DataStorage<Block>& blocks) {
    try {
        auto file = save_catalog::readLightSources(slot);
        lightsExtra = std::move(file.extra);
        for (const auto& record : file.lights) {
            // Emission comes from today's definitions; lights whose block
            // no longer emits are dropped.
            if (record.block == 0 || record.block > blocks.items.size())
                continue;
            const auto& block = blocks.get(record.block);
            if (block.light)
                lightSources->setBlockLight(record.tile, record.block,
                                            *block.light, record.openFaces);
        }
    } catch (const std::exception& e) {
        // Derived from chunks: visited areas are rebuilt.
        std::cerr << "Light sources unreadable (" << e.what()
                  << "); starting empty\n";
    }
    lightSources->dirty = false;
}

void GameplayState::saveActions() {
    if (!actionService) return;
    try {
        save_catalog::writeActions(slot, actionService->snapshot(),
                                   actionsExtra);
    } catch (const std::exception& error) {
        std::cerr << "Saving actions failed: " << error.what() << '\n';
    }
}

void GameplayState::saveLightSources(bool wait) {
    using namespace std::chrono_literals;
    if (lightsWrite.valid()) {
        if (!wait && lightsWrite.wait_for(0s) != std::future_status::ready)
            return;
        try {
            lightsWrite.get();
        } catch (const std::exception& e) {
            std::cerr << "Saving light sources failed: " << e.what() << '\n';
            lightSources->dirty = true;
        }
    }
    if (!lightSources->dirty) return;
    lightSources->dirty = false;
    std::vector<light_sources_codec::Record> records;
    lightSources->forEach([&](LightSourceRegistry::Id, const LightSource& s) {
        if (s.owner == LightSource::Owner::Block)
            records.push_back({s.tile, s.block, s.openFaces});
    });
    auto write = [target = slot, records = std::move(records),
                  extra = lightsExtra]() mutable {
        save_catalog::writeLightSources(target, std::move(records), extra);
    };
    if (!wait) {
        lightsWrite = uiContext->threadPool.submit_task(std::move(write));
        return;
    }
    try {
        write();
    } catch (const std::exception& e) {
        std::cerr << "Saving light sources failed: " << e.what() << '\n';
        lightSources->dirty = true;
    }
}

void GameplayState::updateAutosave(float dt) {
    // Rolling checkpoint: one region per frame keeps copies off the frame
    // budget; regions unloaded meanwhile were already saved on unload.
    if (!autosaveQueue.empty()) {
        locationMgr->saveRegion(autosaveQueue.back());
        autosaveQueue.pop_back();
        if (autosaveQueue.empty()) {
            saveReservoirs();
            saveStructures(true);
            saveTerrainEdits(false);
            saveLightSources(false);
            worldItems->save(slot);
            saveActions();
            saveThermalSources(false);
            saveSky(false);
            writeMeta();
        }
        return;
    }
    autosaveTimer += dt;
    if (autosaveTimer < AutosaveInterval) return;
    autosaveTimer = 0;
    autosaveQueue = locationMgr->loaded();
    if (autosaveQueue.empty()) {
        saveReservoirs();
        saveStructures(true);
        saveTerrainEdits(false);
        saveLightSources(false);
        worldItems->save(slot);
        saveActions();
        saveThermalSources(false);
        saveSky(false);
        writeMeta();
    }
}

void GameplayState::handleInput(Game& game, const InputEvent& e,
                                UIContext& context, float dt) {
    if (e.type == InputEvent::MouseMove || e.type == InputEvent::MouseClick)
        cursor = Vec2i{e.x, e.y};
    if (e.type == InputEvent::MouseClick &&
        e.button == InputEvent::RIGHT_BUTTON && !e.pressed)
        rotating = false;
    if (devPanelOpen && !devPanelPinned) return;
    if (e.type == InputEvent::KeyPress && e.pressed) {
        if (e.key == SDL_SCANCODE_ESCAPE && interaction) {
            closeInteraction();
            return;
        }
        if (e.key == SDL_SCANCODE_E) {
            if (interaction)
                closeInteraction();
            else
                openInteraction(context);
            return;
        }
    }
    if (interaction && interactionUi) {
        const bool consumed = interactionUi->handleInput(e, context);
        if (interactionClosePending) {
            closeInteraction();
            return;
        }
        if (consumed) return;
        if (interactionPanel && interactionPanel->contains(e.x, e.y) &&
            (e.type == InputEvent::MouseClick ||
             e.type == InputEvent::MouseMove ||
             e.type == InputEvent::MouseWheel))
            return;
    }

    switch (e.type) {
        case InputEvent::KeyPress:
            // Leaving the state saves the world in the destructor.
            if (e.pressed && e.key == SDL_SCANCODE_ESCAPE)
                game.changeState<MainMenuState>(game, context);
            break;

        case InputEvent::MouseClick:
            if (e.button == InputEvent::LEFT_BUTTON && e.pressed &&
                tool != EditTool::None)
                useTool(e.x, e.y);
            if (e.button == InputEvent::RIGHT_BUTTON) {
                rotating = e.pressed;
                lastMouseX = e.x;
                lastMouseY = e.y;
            }
            break;

        case InputEvent::MouseMove:
            if (rotating) {
                int dx = e.x - lastMouseX;
                int dy = e.y - lastMouseY;

                lastMouseX = e.x;
                lastMouseY = e.y;

                const float sensitivity = 0.005f;

                camera.yaw += dx * sensitivity;
                camera.pitch -= dy * sensitivity;

                // clamp pitch to avoid flipping
                const float limit = bx::kPiHalf - 0.01f;
                camera.pitch = bx::clamp(camera.pitch, -limit, limit);
            }
            break;

        case InputEvent::MouseWheel:
            if (probe) break;
            if (e.direction == InputEvent::Vertical && e.ctrl) {
                camera.position.y += e.delta;
            } else if (e.direction == InputEvent::Vertical) {
                camera.distance -= e.delta;
                camera.distance = bx::clamp(camera.distance, 10, 150);
            }
            break;
        case InputEvent::KeyHold: {
            Vec2 input{};
            if (e.key == SDL_SCANCODE_W) input.y = 1;
            if (e.key == SDL_SCANCODE_S) input.y = -1;
            if (e.key == SDL_SCANCODE_A) input.x = -1;
            if (e.key == SDL_SCANCODE_D) input.x = 1;
            if (probe) {
                walkInput = walkInput + input;
                walkFast = e.shift;
            } else {
                const float speed = (e.shift ? 60.f : 20.f) * dt;
                const float sin = std::sin(camera.yaw);
                const float cos = std::cos(camera.yaw);
                camera.position.x += (input.y * sin + input.x * cos) * speed;
                camera.position.z += (input.y * cos - input.x * sin) * speed;
            }
            break;
        }

        default:
            break;
    }
}

void GameplayState::setTool(EditTool value) {
    tool = value;
    lastBuildAction.clear();
}

TileShape GameplayState::placementShape() const {
    const auto rotation = TileFacing(facing);
    switch (shapeKind) {
        case ShapeKind::Cube:
        case ShapeKind::Layer:
            return {};
        case ShapeKind::Slab:
            return TileShape::make(Profile::Slab);
        case ShapeKind::Ramp:
        case ShapeKind::RampInfill: {
            const auto index = rampRun * (rampRun - 1) / 2 + rampSegment - 1;
            return TileShape::make(RampProfiles[rampForm][index], rotation);
        }
        case ShapeKind::Wall:
            return TileShape::make(
                Profile(unsigned(Profile::Wall10) + thickness), rotation);
    }
    return {};
}

void GameplayState::startPendingFalls() {
    if (pendingFalls.empty() || treeSim->pendingClears() != 0) return;
    for (const auto& fallen : pendingFalls) spawnFallenTree(fallen);
    pendingFalls.clear();
}

void GameplayState::spawnFallenTree(const TreeSimulation::FallenTree& fallen) {
    if (!falling || !fallen.detached) return;
    falling::Payload payload;
    payload.source = fallen.tree->key;
    payload.cut = fallen.cut;
    payload.trunk = fallen.trunk;
    if (const auto* rule =
            chunkManager->treeSpecies().find(fallen.tree->species))
        payload.species = rule->species.name;
    auto crown = std::make_shared<TreeSkeleton>(*fallen.detached);
    const TreeVec offset{.5f, 0, .5f};
    for (auto& branch : crown->segments) {
        branch.a = branch.a + offset;
        branch.b = branch.b + offset;
    }
    for (auto& leaf : crown->foliage) leaf.position = leaf.position + offset;
    payload.crown = std::move(crown);

    const auto& a = fallen.anchor;
    const auto& box = fallen.box;
    const auto occupied = [&](int x, int y, int z) {
        if (x < box.x0 || x >= box.x1 || y < box.y0 || y >= box.y1 ||
            z < box.z0 || z >= box.z1)
            return false;
        return fallen.mask[box.index(x, y, z)] != 0;
    };
    if (fallen.voxelImpact && !fallen.mask.empty())
        for (int y = box.y0; y < box.y1; ++y)
            for (int z = box.z0; z < box.z1; ++z)
                for (int x = box.x0; x < box.x1; ++x) {
                    if (!occupied(x, y, z)) continue;
                    const bool core =
                        fallen.coreBlock && occupied(x - 1, y, z) &&
                        occupied(x + 1, y, z) && occupied(x, y - 1, z) &&
                        occupied(x, y + 1, z) && occupied(x, y, z - 1) &&
                        occupied(x, y, z + 1);
                    payload.cells.push_back(
                        {x - a.x, y - a.y - 1, z - a.z,
                         core ? fallen.coreBlock : fallen.barkBlock});
                }

    payload.depositsWood = !payload.cells.empty();

    falling::Spawn spawn;
    spawn.position = {double(a.x), double(a.y + 1), double(a.z)};
    physics::Vec3 direction{fallen.direction.x, 0, fallen.direction.z};
    double angularSpeed = .5, drift = .85;
    if (direction.length() < .01) {
        const auto wind =
            weatherAt({double(a.x), double(a.y + 1), double(a.z)});
        direction = {wind.windX, 0, wind.windZ};
        const double speed = direction.length();
        angularSpeed = std::clamp(.16 + speed * .035, .16, .65);
        drift = std::clamp(speed * .14, .15, 1.2);
        if (speed < .01) direction = {1, 0, 0};
    }
    direction = direction.normalized();
    if (payload.trunk) spawn.tipDirection = direction;
    spawn.angularVelocity =
        physics::Vec3{0, 1, 0}.cross(direction) *
        (payload.cells.empty() ? angularSpeed : angularSpeed * .55);
    const physics::Vec3 pivot{fallen.pivot.x + .5, fallen.pivot.y,
                              fallen.pivot.z + .5};
    double lever = 0;
    for (const auto& branch : payload.crown->segments)
        lever = std::max(lever, double(branch.b.y) - pivot.y);
    // Kick the crown toward the struck face around the cut point. Limit the
    // initial translation on very tall trunks so gravity drives the descent.
    spawn.linearVelocity =
        direction *
        std::clamp(lever * spawn.angularVelocity.length() * .35, drift, 2.0);
    if (falling->spawn(std::move(payload), spawn)) fallingDirty = true;
}

void GameplayState::toggleWalk() {
    walkInput = {};
    walkFast = false;
    if (probe) {
        camera.position = probe->feetD();
        probe.reset();
        camera.distance = orbitDistance;
        camera.nearPlane = 1.f;
    } else {
        // Look below the orbit target. Allow for the footprint extending
        // uphill beyond the center of a ramp.
        probe = GroundedProbe::spawn(*chunkManager,
                                     camera.position + Vec3{0, .35f, 0});
        if (!probe) {
            return;
        }
        probe->setPlacedItems(&worldItems->placed);
        orbitDistance = camera.distance;
        camera.distance = 0;
        camera.nearPlane = .08f;
        camera.pitch = std::clamp(camera.pitch, -.45f, .45f);
        camera.position = probe->feetD() + Vec3{0, GroundedProbe::EyeHeight, 0};
    }
}

void GameplayState::updateWalk(float dt) {
    const float speed = walkFast ? 7.f : 3.5f;
    const float scale =
        speed / std::max(1.f, std::hypot(walkInput.x, walkInput.y));
    const float sin = std::sin(camera.yaw);
    const float cos = std::cos(camera.yaw);
    probe->update(*chunkManager,
                  {scale * (walkInput.y * sin + walkInput.x * cos),
                   scale * (walkInput.y * cos - walkInput.x * sin)},
                  dt);
    checkIceLoad();
    walkInput = {};
    walkFast = false;
    camera.position = probe->feetD() + Vec3{0, GroundedProbe::EyeHeight, 0};
}

TilePos GameplayState::canonicalCameraTile() const {
    const auto image =
        world->topology().canonicalTile(int64_t(std::floor(camera.position.x)),
                                        int64_t(std::floor(camera.position.z)));
    return image.canonical;
}

ChunkCoord GameplayState::canonicalCameraChunk() const {
    const int cx = int(std::floor(camera.position.x / Chunk::SIZE_X));
    const int cz = int(std::floor(camera.position.z / Chunk::SIZE_Z));
    const auto image = world->topology().canonicalChunk(cx, 0, cz);
    const int cy = int(std::floor(camera.position.y / Chunk::SIZE_Y));
    return {image.canonical.x, unsigned(std::clamp(cy, 0, int(Y_CHUNKS) - 1)),
            image.canonical.z};
}

Vec2u GameplayState::cameraRegion() const {
    const TilePos tile = canonicalCameraTile();
    const int x = std::clamp(tile.x / WorldWrap::RegionSize, 0,
                             std::max(0, world->width - 1));
    const int z = std::clamp(tile.z / WorldWrap::RegionSize, 0,
                             std::max(0, world->height - 1));
    return {unsigned(x), unsigned(z)};
}

bool GameplayState::rebaseCameraToCanonical() {
    if (!world || !world->isSphere()) return false;
    const SurfaceTopology topology = world->topology();
    if (!topology.enabled()) return false;
    if (probe) {
        const Vec3d feet = probe->feetD();
        const SurfaceTransform image = topology.blockTransform(
            int64_t(std::floor(feet.x)), int64_t(std::floor(feet.z)));
        const bool turned = image.turn == SurfaceTurn::Rotate180;
        const bool moved = probe->rebase(*chunkManager, camera.yaw);
        if (moved && falling) falling->rebase(image.inverse());
        camera.position = probe->feetD() + Vec3{0, GroundedProbe::EyeHeight, 0};
        return moved && turned;
    }
    const SurfaceTransform image =
        topology.blockTransform(int64_t(std::floor(camera.position.x)),
                                int64_t(std::floor(camera.position.z)));
    const UnwrappedSurfacePoint canonical =
        image.inverse().point(camera.position.x, camera.position.z);
    if (std::abs(canonical.x - camera.position.x) < 1e-9 &&
        std::abs(canonical.z - camera.position.z) < 1e-9)
        return false;
    if (falling) falling->rebase(image.inverse());
    camera.position.x = canonical.x;
    camera.position.z = canonical.z;
    const bool turned = image.turn == SurfaceTurn::Rotate180;
    if (turned)
        camera.yaw = float(topology.yawToCanonical(camera.yaw, image.turn));
    return turned;
}

void GameplayState::updateSkySun(float dt) {
    if (!world || (world->shape != WorldShape::Torus && !world->isSphere())) {
        skySun.clear();
        return;
    }
    const SurfaceTopology topology = world->topology();
    if (!topology.enabled()) {
        skySun.clear();
        return;
    }
    const SkyState sky =
        skyAtTime(clock.days(), world->genSettings.seed, world->shape);
    sphere_octahedral::SphereDirection target;
    if (world->isSphere()) {
        const auto point =
            topology.canonicalPoint(camera.position.x, camera.position.z);
        target = topology.sunInAtlasFrame({sky.sun[0], sky.sun[1], sky.sun[2]},
                                          point.x, point.z);
    } else {
        target = world_solar::torusLocalDirection(
            {sky.sun[0], sky.sun[1], sky.sun[2]}, camera.position.x,
            topology.tilesX());
    }
    skySun.update(target, dt);
}

void GameplayState::checkIceLoad() {
    if (!iceStrength || iceProbeLoadKg <= 0.f || !probe->grounded()) return;
    const auto feet = probe->feet();
    const int x = int(std::floor(feet.x));
    const int z = int(std::floor(feet.z));
    const TileImage image = world->topology().canonicalTile(x, z);
    const int canonicalX = image.canonical.x;
    const int canonicalZ = image.canonical.z;
    const auto* lid = iceCover->lidAt(canonicalX, canonicalZ);
    if (!lid ||
        !iceStrength->breaks(lid->thickness, lid->bedSupported, iceProbeLoadKg))
        return;
    // Put the whole static load on the patch beneath the centre of the
    // footprint. Check its geometry so standing above it does not break it.
    double localX = feet.x - x, localZ = feet.z - z;
    if (image.turn == SurfaceTurn::Rotate180) {
        localX = 1.0 - localX;
        localZ = 1.0 - localZ;
    }
    const auto contact = iceCover->contactAt(
        canonicalX, canonicalZ, {float(localX), float(localZ)}, feet.y);
    if (contact && breakIcePatch(*contact))
        lastBuildAction = "Ice broke under the probe";
}

std::optional<Vec3d> GameplayState::pointerRay(int mouseX, int mouseY) const {
    // Same view and 60 degree vertical field of view as render().
    const Vec2 viewport = uiContext->getWindowSize();
    if (viewport.x <= 0 || viewport.y <= 0) return std::nullopt;
    const auto view = camera.direction();
    const bx::Vec3 forward{view.x, view.y, view.z};
    const bx::Vec3 right = bx::normalize(bx::cross(bx::Vec3{0, 1, 0}, forward));
    const bx::Vec3 up = bx::cross(forward, right);
    const float tanHalf = std::tan(bx::toRad(60.f) * 0.5f);
    const float ndcX = 2.f * float(mouseX) / viewport.x - 1.f;
    const float ndcY = 1.f - 2.f * float(mouseY) / viewport.y;
    const float aspect = viewport.x / viewport.y;
    const bx::Vec3 dir = bx::normalize(
        bx::add(forward, bx::add(bx::mul(right, ndcX * aspect * tanHalf),
                                 bx::mul(up, ndcY * tanHalf))));
    return Vec3d{dir.x, dir.y, dir.z};
}

std::optional<TileRaycastHit> GameplayState::pickTile(int mouseX, int mouseY,
                                                      bool liquids) {
    const auto dir = pointerRay(mouseX, mouseY);
    if (!dir) return std::nullopt;
    const auto eye = camera.eyeD();
    return castTileRay(*chunkManager, eye.x, eye.y, eye.z, dir->x, dir->y,
                       dir->z, camera.distance + 64.f, liquids);
}

std::optional<GameplayState::PiecePlacement> GameplayState::placementAt(
    const TileRaycastHit& hit) {
    TilePos pos{hit.tx, hit.ty, hit.tz};
    if (!sameTile) {
        if (hit.placementOffset == TilePos{}) return std::nullopt;
        pos.x += hit.placementOffset.x;
        pos.y += hit.placementOffset.y;
        pos.z += hit.placementOffset.z;
    }
    pos.x = int(chunkManager->wrap().wrapTile(pos.x));
    pos.z = int(chunkManager->wrap().wrapTileZ(pos.z));
    const auto cell = chunkManager->solidCellAt(pos);
    const auto id = [&]() -> tile_geometry::PieceId {
        if (!cell) return 0;
        auto candidate = tile_geometry::PieceId(0);
        for (const auto& entry : cell->cell.pieces()) {
            if (entry.geometry.id != candidate) break;
            ++candidate;
        }
        return candidate;
    }();
    const auto material = buildBlockId ? buildBlockId : stoneId;
    const Vec3 offset{0, float(elevation * 5) / 100, 0};
    const bool infill = shapeKind == ShapeKind::RampInfill;
    const auto fill = infill ? tile_geometry::PieceFill::AboveProfile
                             : tile_geometry::PieceFill::BelowProfile;
    const float ceiling = infill ? float(infillHeight * 5) / 100 : 1.f;
    const auto piece =
        shapeKind == ShapeKind::Layer
            ? tile_geometry::TilePiece::layer(
                  id, material, LayerSizes[layerThickness], offset)
            : tile_geometry::TilePiece{id,     material, placementShape(),
                                       offset, fill,     ceiling};
    // Retired generated IDs are tracked with their owner, so a player piece
    // can reuse an otherwise unoccupied numeric ID.
    return PiecePlacement{
        pos, piece, cell ? cell->revision : SolidCellRevision{},
        cell ? editor->checkPiecePlacement(pos, cell->cell, piece)
             : CellPieceEdit::NotLoaded};
}

void GameplayState::renderPlacementPreview(RenderTarget& target,
                                           IRenderer& renderer) {
    if (!placementPreview) return;
    auto piece = placementPreview->piece;
    piece.id = 0;  // The preview buffer depends on geometry alone.
    piece.blockId = 1;
    if (previewShape != piece || !previewMesh.drawable()) {
        tile_geometry::CellGeometry geometry;
        if (geometry.tryAdd(piece) != tile_geometry::PiecePlacement::Added)
            return;
        std::vector<PosVertex> vertices;
        std::vector<uint32_t> indices;
        for (const auto& face : geometry.exteriorFaces()) {
            const auto base = uint32_t(vertices.size());
            for (auto point : face.vertices) {
                // Lift the preview just above coincident surfaces.
                point = point + face.plane.normal * .003f;
                vertices.push_back({point.x, point.y, point.z});
            }
            for (uint32_t i = 1; i + 1 < face.vertices.size(); ++i)
                indices.insert(indices.end(), {base, base + i, base + i + 1});
        }
        if (!previewMesh.drawable())
            previewMesh.initDynamic<PosVertex>(&renderer, 64, 96);
        previewMesh.update(vertices.data(), vertices.size(), indices.data(),
                           indices.size(), true);
        previewShape = piece;
    }

    const auto [x, y, z] = placementPreview->pos;
    const auto eye = camera.eyeD();
    const bool allowed = placementPreview->status == CellPieceEdit::Applied;
    previewColor.setVec4(allowed ? std::array{.06f, .36f, .20f, 1.f}
                                 : std::array{.60f, .08f, .05f, 1.f});
    static const std::string Shader = "color";
    target.drawVertexBuffer(
        previewMesh.get(), &Shader, {&previewColor}, false,
        relativeTransform(eye, world->wrap().imageX(x, eye.x), y,
                          world->wrap().imageZ(z, eye.z)),
        DrawLayer::GAME_GLOW);
}

std::string_view GameplayState::heldItemKey() const {
#ifdef ANYM_DEV_BUILD
    if (!debugHeldItem.empty()) return debugHeldItem;
#endif
    constexpr anym::items::ActorId PlayerActor = 1;
    const auto& items = worldItems->instances;
    auto item = items.cargoItem(PlayerActor);
    if (!item) item = items.equipmentItem(PlayerActor, "hand_right");
    if (const auto* record = items.find(item)) return record->definition;
    return {};
}

anym::actions::InteractionActor GameplayState::interactionActor() const {
    constexpr anym::items::ActorId PlayerActor = 1;
    anym::actions::InteractionActor actor;
    actor.id = PlayerActor;
    actor.eye = camera.eyeD();
    actor.reach_m = 3.0;
    return actor;
}

anym::items::InventoryId GameplayState::interactionStorage() const {
    // The player's weight inventory arrives with protagonist integration;
    // until then a station/storage panel reports an empty native view.
    return 0;
}

void GameplayState::openInteraction(UIContext& context) {
    using namespace anym::placeables;
    if (!cursor) return;
    const auto ray = pointerRay(cursor->x, cursor->y);
    if (!ray) return;
    const auto hit =
        castWorldRay(*chunkManager, &worldItems->placed, camera.eyeD(), *ray,
                     camera.distance + 64.f, false, false, nullptr);
    if (!hit || hit->kind != WorldRayHit::Kind::PlacedItem) {
        lastBuildAction = "Aim at a placed item to interact";
        return;
    }

    if (!interactionEnvironment)
        interactionEnvironment =
            std::make_unique<VoxelInteractionEnvironment>(*chunkManager);
    interaction = std::make_unique<anym::actions::InteractionSession>(
        worldItems->definitions, worldItems->instances, worldItems->placed,
        *interactionEnvironment);

    anym::actions::InteractionOpenRequest request;
    request.actor = interactionActor();
    request.placed = hit->item->id;
    request.revision = hit->item->revision;
    request.storage_inventory = interactionStorage();
    const auto opened = interaction->open(request);
    if (!opened) {
        lastBuildAction = opened.reason;
        interaction.reset();
        return;
    }
    interactionClosePending = false;
    rebuildInteractionUi(context);
}

void GameplayState::closeInteraction() {
    interaction.reset();
    interactionUi.reset();
    interactionPanel = nullptr;
    interactionUiRevision = 0;
    interactionClosePending = false;
}

void GameplayState::handleInteractionControl(std::string id,
                                             uint64_t revision) {
    if (!interaction) return;
    anym::actions::InteractionEvent event;
    event.control = std::move(id);
    event.ui_revision = revision;
    const auto result = interaction->handle(interactionActor(), event);
    if (!result.accepted) {
        lastBuildAction = result.reason;
        if (!interaction->active()) interactionClosePending = true;
        return;
    }
    if (result.request) {
        const auto& request = *result.request;
        if (request.kind == anym::actions::InteractionRequestKind::Recipe)
            lastBuildAction = "Requested recipe " + request.recipe;
        else if (request.kind ==
                 anym::actions::InteractionRequestKind::StorageItem)
            lastBuildAction = "Selected stored item";
        else
            lastBuildAction = "Requested action " + request.action;
    }
}

void GameplayState::rebuildInteractionUi(UIContext& context) {
    if (!interaction || !interaction->active()) {
        interactionUi.reset();
        interactionPanel = nullptr;
        interactionUiRevision = 0;
        return;
    }
    const auto& state = interaction->state();
    interactionUiRevision = state.ui_revision;
    if (!interactionUi) interactionUi = std::make_unique<UIManager>(context);

    auto root = std::make_unique<Panel>();
    const int controlRows = static_cast<int>(state.ui.controls.size());
    const int rows = std::max(6, controlRows + 5);
    const float height =
        std::min(760.f, std::max(220.f, 110.f + 42.f * controlRows));
    root->setFixedSize(560.f, height, Pivot::Center);
    root->setBackgroundColor({18, 20, 26, 236});
    root->setGrid({12, rows});
    Panel* rootPtr = root.get();

    int row = 0;
    auto* title =
        interactionUi->createWidget(std::make_unique<Text>(), rootPtr);
    title->setText(_(state.ui.title));
    title->setFontSizeRole(FontSizeRole::Large);
    title->setFontRole(FontRole::Bold);
    title->setVerticalAlign(VerticalAlign::Middle);
    title->setGridPlacement({0, static_cast<float>(row++), 12, 1});

    if (!state.ui.subtitle.empty()) {
        auto* subtitle =
            interactionUi->createWidget(std::make_unique<Text>(), rootPtr);
        subtitle->setText(_(state.ui.subtitle));
        subtitle->setFontSizeRole(FontSizeRole::Small);
        subtitle->setColor({196, 200, 208, 255});
        subtitle->setVerticalAlign(VerticalAlign::Middle);
        subtitle->setGridPlacement({0, static_cast<float>(row++), 12, 1});
    }

    for (const auto& control : state.ui.controls) {
        switch (control.kind) {
            case anym::items::InteractionControlKind::Separator: {
                auto* line = interactionUi->createWidget(
                    std::make_unique<Panel>(), rootPtr);
                line->setBackgroundColor({62, 68, 82, 255});
                line->setGridPlacement({0, static_cast<float>(row++), 12, 1});
                break;
            }
            case anym::items::InteractionControlKind::Button: {
                auto* button = interactionUi->createWidget(
                    std::make_unique<TextButton>(context, "ui.black.9slice",
                                                 "mouse_click"),
                    rootPtr);
                button->setText(_(control.label));
                button->setTextAlignment(TextAlign::Center,
                                         VerticalAlign::Middle);
                button->setFontRole(FontRole::Bold);
                button->setFontSizeRole(FontSizeRole::Medium);
                button->setEnabled(control.enabled);
                button->setGridPlacement({0, static_cast<float>(row++), 12, 1});
                const std::string id = control.id;
                const uint64_t revision = state.ui_revision;
                button->onClick.connect([this, id, revision]() {
                    handleInteractionControl(id, revision);
                });
                break;
            }
            case anym::items::InteractionControlKind::Progress: {
                auto* label = interactionUi->createWidget(
                    std::make_unique<Text>(), rootPtr);
                label->setText(_(control.label));
                label->setFontSizeRole(FontSizeRole::Small);
                label->setVerticalAlign(VerticalAlign::Middle);
                label->setGridPlacement({0, static_cast<float>(row), 7, 1});
                auto* track = interactionUi->createWidget(
                    std::make_unique<Panel>(), rootPtr);
                track->setBackgroundColor({44, 48, 58, 255});
                track->setGridPlacement({7, static_cast<float>(row++), 5, 1});
                auto* fill = interactionUi->createWidget(
                    std::make_unique<Panel>(), track);
                fill->setAnchor(
                    {0, 0, static_cast<float>(control.progress), 1});
                fill->setBackgroundColor({84, 190, 122, 255});
                break;
            }
            case anym::items::InteractionControlKind::ItemSlot: {
                auto* slot = interactionUi->createWidget(
                    std::make_unique<Text>(), rootPtr);
                const anym::items::ItemDefinition* item =
                    worldItems->definitions.find(control.item);
                std::string name = item ? _(item->name_key) : control.item;
                if (control.count > 0)
                    name += " ×" + std::to_string(control.count);
                slot->setText(std::move(name));
                slot->setBackgroundColor({34, 37, 46, 255});
                slot->setFontSizeRole(FontSizeRole::Small);
                slot->setVerticalAlign(VerticalAlign::Middle);
                slot->setGridPlacement({0, static_cast<float>(row++), 12, 1});
                break;
            }
            case anym::items::InteractionControlKind::Label:
            default: {
                auto* label = interactionUi->createWidget(
                    std::make_unique<Text>(), rootPtr);
                label->setText(_(control.label));
                label->setFontSizeRole(FontSizeRole::Small);
                label->setColor({220, 224, 232, 255});
                label->setVerticalAlign(VerticalAlign::Middle);
                label->setGridPlacement({0, static_cast<float>(row++), 12, 1});
                break;
            }
        }
        if (row >= rows - 1) break;
    }

    auto* close = interactionUi->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        rootPtr);
    close->setText(_("CLOSE"));
    close->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    close->setFontRole(FontRole::Bold);
    close->setFontSizeRole(FontSizeRole::Medium);
    close->setGridPlacement({8, static_cast<float>(rows - 1), 4, 1});
    close->onClick.connect([this]() { interactionClosePending = true; });

    interactionUi->setRoot(std::move(root));
    interactionPanel = rootPtr;
}

#ifdef ANYM_DEV_BUILD
std::optional<anym::placeables::WorldRayHit> GameplayState::pickItemSurface(
    int x, int y) {
    const auto ray = pointerRay(x, y);
    if (!ray) return std::nullopt;
    const bool removing = tool == EditTool::RemoveItem;
    return anym::placeables::castWorldRay(
        *chunkManager, &worldItems->placed, camera.eyeD(), *ray,
        camera.distance + 64.f, false, removing,
        removing ? &worldItems->drops : nullptr);
}

std::optional<anym::placeables::PlacementResult> GameplayState::itemPlacementAt(
    int x, int y) {
    using namespace anym::placeables;
    const auto* item = worldItems->definitions.find(buildItemKey);
    if (!item || !item->valid) return std::nullopt;
    const auto hit = pickItemSurface(x, y);
    if (!hit) return std::nullopt;
    const auto pose =
        alignToSurface(*item, hit->surface, bx::toRad(float(itemTurnDegrees)));
    if (!pose) return std::nullopt;
    PlacementRequest request;
    request.definition = buildItemKey;
    request.pose = *pose;
    if (placeBlueprint && requiresConstruction(*item))
        request.phase = ConstructionPhase::Blueprint;

    if (item->composite && request.phase == ConstructionPhase::Complete) {
        CompositePlacementRequest group;
        group.definition = buildItemKey;
        group.pose = request.pose;
        const CompositePlacementResult composite = previewCompositePlacement(
            worldItems->placed, ChunkPlacementTerrain(*chunkManager), group);
        if (composite.ok && !composite.placements.empty() &&
            composite.placements.front().valid)
            return composite.placements.front();
        PlacementResult rejected;
        rejected.failure = composite.failure;
        rejected.reason = composite.reason;
        rejected.pose = request.pose;
        return rejected;
    }

    return previewNewPlacement(worldItems->placed,
                               ChunkPlacementTerrain(*chunkManager), request);
}

void GameplayState::useItemTool(int x, int y) {
    using namespace anym::placeables;
    ChunkPlacementTerrain terrain(*chunkManager);
    auto& placed = worldItems->placed;
    auto& items = worldItems->instances;
    if (tool == EditTool::RemoveItem) {
        const auto hit = pickItemSurface(x, y);
        if (hit && hit->drop) {
            if (worldItems->support.removeDrop(hit->drop))
                lastBuildAction = "Loose item removed";
            return;
        }
        if (!hit || !hit->item) {
            lastBuildAction = "Aim at a placed or loose item";
            return;
        }
        const auto* record = placed.find(hit->item->id);
        if (!record) return;
        const auto item = record->item;
        const auto removed =
            worldItems->support.removePlaced(record->id, terrain);
        if (removed.retired.empty()) {
            lastBuildAction = "Item could not be removed";
            return;
        }
        if (item) items.removeItem(item);
        lastBuildAction = "Item removed";
    } else {
        const auto preview = itemPlacementAt(x, y);
        if (!preview || !*preview) {
            lastBuildAction =
                preview ? preview->reason : "Aim at a loaded surface";
            return;
        }
        const auto& definition = *worldItems->definitions.find(buildItemKey);
        if (placeBlueprint && requiresConstruction(definition)) {
            const auto result =
                createBlueprint(placed, terrain, {buildItemKey, preview->pose});
            lastBuildAction = result ? "Blueprint placed" : result.reason;
        } else if (definition.composite) {
            CompositePlacementRequest group;
            group.definition = buildItemKey;
            group.pose = preview->pose;
            bool created = true;
            for (const auto& part : definition.composite->parts) {
                group.items.push_back(
                    items.createItem(part.item, 1, {}, 0, &lastBuildAction));
                if (group.items.back() == 0) {
                    created = false;
                    break;
                }
            }
            CompositePlacementResult result;
            if (created)
                result = commitCompositePlacement(placed, terrain, group);
            if (!result) {
                for (const auto item : group.items)
                    if (item != 0) items.removeItem(item);
                lastBuildAction = result.reason.empty()
                                      ? "Composite could not be placed"
                                      : result.reason;
            } else {
                lastBuildAction = "Composite placed";
            }
        } else {
            // The developer palette supplies an already completed instance.
            const auto item =
                items.createItem(buildItemKey, 1, {}, 0, &lastBuildAction);
            if (!item) return;
            const auto result = placeInstance(
                placed, terrain, {buildItemKey, item, preview->pose});
            if (!result) items.removeItem(item);
            lastBuildAction = result ? "Item placed" : result.reason;
        }
    }
    worldItems->publish(*chunkManager, *lightSources, lightRenderer->shadows());
}
#endif

void GameplayState::useTool(int mouseX, int mouseY) {
#ifdef ANYM_DEV_BUILD
    if (tool == EditTool::PlaceItem || tool == EditTool::RemoveItem) {
        useItemTool(mouseX, mouseY);
        return;
    }
#endif
    auto hit = pickTile(mouseX, mouseY);
    if (!hit) {
        lastBuildAction = "No loaded piece in reach";
        return;
    }
    const snow::ChunkColumn column{unsigned(hit->tx / Chunk::SIZE_X),
                                   unsigned(hit->tz / Chunk::SIZE_Z)};
    if (snowSeasonProjection.contains(column) ||
        snowFullProjection.contains(column)) {
        // Project this column before editing. Otherwise the ray can pass
        // through snow that the still-pending projection would have added
        // and remove the substrate the player cannot see.
        collectSnowChanges();
        snowDirtyColumns.erase(column);
        publishSnow({column});
        const auto current = pickTile(mouseX, mouseY);
        if (!current || current->tx != hit->tx || current->ty != hit->ty ||
            current->tz != hit->tz || current->pieceId != hit->pieceId) {
            lastBuildAction = "Snow cover changed. Select the piece again.";
            return;
        }
        hit = current;
    }
    if (tool == EditTool::CutGrass || tool == EditTool::UprootGrass ||
        tool == EditTool::SowGrass) {
        TilePos p{hit->tx, hit->ty, hit->tz};
        lastHarvest =
            "Grass action failed. Check soil, open sky, growth and seeds.";
        auto above = chunkManager->cellAt(p.x, p.y + 1, p.z);
        auto ground = chunkManager->cellAt(p.x, p.y, p.z);
        if (!ground || !above || !above->tile.isAir() ||
            !ground->tile.isSolid() || skyMap->snowOpaqueTop(p.x, p.z) > p.y ||
            !skyMap->directSky(p.x, p.y + 1, p.z).value_or(0))
            return;
        auto& table = chunkManager->floraSpecies();
        auto [soil, top] = table.soilOfBlock(ground->tile.block_id);
        (void)top;  // Base soils can be sown and recolonised after edits.
        if (!soil) return;
        auto cover = chunkManager->coverProfileAt(p.x, p.z, soil);
        auto action = tool == EditTool::CutGrass   ? grass::Action::Cut
                      : tool == EditTool::SowGrass ? grass::Action::Sow
                                                   : grass::Action::Uproot;
        ChunkCoord c{unsigned(p.x / 16), unsigned(p.y / 16),
                     unsigned(p.z / 16)};
        auto& store = worldItems->instances;
        if (!grassInventory) grassInventory = grass::inventory(store);
        std::optional<ForageYield> result;
        if (!chunkManager->isReady(c)) return;
        chunkManager->withChunkLocked(c, [&](Chunk& chunk) {
            auto i = Chunk::cell(p.x % 16, p.y % 16, p.z % 16);
            if (chunk.hasCompoundAt(i)) return;
            auto cell = chunk.cellAt(p.x % 16, p.y % 16, p.z % 16);
            result =
                grass::apply(action, p, cell, cover.cover_id, table, *world,
                             *edits, clock.days(), store, grassInventory,
                             chunkManager->supportQuality(p));
            if (result) chunk.tiles[p.z % 16][p.y % 16][p.x % 16] = cell.tile;
        });
        if (result) {
            if (action == grass::Action::Cut)
                chunkManager->markLightChanged(c);
            else
                chunkManager->markModified(c);
            lastHarvest = result->count ? std::to_string(result->count) + " " +
                                              result->item
                                        : "Cleared";
        }
        return;
    }
    if (tool == EditTool::Harvest) {
        // Plants standing on (or growing into) the tile under the cursor.
        // Items do not exist yet: the yield is shown in the debug panel.
        const auto yields =
            floraSim->harvest({hit->tx, hit->ty, hit->tz}, clock.days());
        lastHarvest.clear();
        for (const auto& y : yields)
            lastHarvest += std::to_string(y.count) + " " + y.item + "\n";
        if (lastHarvest.empty()) lastHarvest = "nothing to harvest\n";
        return;
    }
    if (tool == EditTool::Remove) {
        if (!prepareSnowEdit({hit->tx, hit->ty, hit->tz})) return;
        const auto result =
            editor->removePiece({hit->tx, hit->ty, hit->tz}, hit->revision,
                                hit->pieceId, hit->normal);
        if (result == CellPieceEdit::Applied)
            trackSnowEdit({hit->tx, hit->ty, hit->tz});
        lastBuildAction = result == CellPieceEdit::Applied
                              ? "Piece removed"
                              : pieceEditLabel(result);
        return;
    }
    if (tool == EditTool::PlantTree) {
        const auto& species = chunkManager->treeSpecies().species();
        if (species.empty()) return;
        const auto& rule = species[plantSpecies % species.size()];
        if (!prepareSnowEdit({hit->tx, hit->ty, hit->tz})) return;
        lastTreeAction =
            treeSim->plant({hit->tx, hit->ty, hit->tz}, rule.id, clock.days())
                ? "planted " + rule.species.name
                : "cannot plant here (solid ground, open air above)";
        return;
    }
    if (tool == EditTool::Place) {
        if (const auto placement = placementAt(*hit)) {
            if (placement->status == CellPieceEdit::Applied &&
                !prepareSnowEdit(placement->pos))
                return;
            const auto result =
                placement->status == CellPieceEdit::Applied
                    ? editor->placePiece(placement->pos, placement->revision,
                                         placement->piece)
                    : placement->status;
            if (result == CellPieceEdit::Applied) trackSnowEdit(placement->pos);
            lastBuildAction = result == CellPieceEdit::Applied
                                  ? "Piece placed"
                                  : pieceEditLabel(result);
        }
        return;
    }
    if (testLightId && hit->placementOffset != TilePos{}) {
        const auto [dx, dy, dz] = hit->placementOffset;
        const TilePos pos{hit->tx + dx, hit->ty + dy, hit->tz + dz};
        if (prepareSnowEdit(pos) &&
            editor->placeBlock(pos, *testLightId) == EditStatus::Applied)
            trackSnowEdit(pos);
    }
}

void GameplayState::damageFromLava(float dt) {
    if (!probe || !playerHealth) return;
    const auto feet = probe->feet();
    const bool wet = [&] {
        const float y = feet.y + .001f;
        const int tileY = int(std::floor(y));
        for (const auto [dx, dz] :
             std::array<Vec2, 5>{{{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
            const float x = feet.x + dx * GroundedProbe::Radius;
            const float z = feet.z + dz * GroundedProbe::Radius;
            const int tileX = int(std::floor(x)), tileZ = int(std::floor(z));
            const auto* tile = chunkManager->tileAt(tileX, tileY, tileZ);
            if (!tile || tile->liquid != LiquidType::Lava ||
                y - tileY >= WaterSurface::cellHeight(*tile) + .02f)
                continue;
            if (tile->isSolid()) {
                const auto solid =
                    chunkManager->solidCellAt({tileX, tileY, tileZ});
                if (solid && solid->cell.geometry().contains(
                                 {x - tileX, y - tileY, z - tileZ}))
                    continue;
            }
            return true;
        }
        return false;
    }();
    if (!wet) {
        lavaDamageCooldown = 0;
        return;
    }
    lavaDamageCooldown -= dt;
    if (lavaDamageCooldown > 0) return;
    playerHealth -= std::min(playerHealth, LavaContactDamage);
    lavaDamageCooldown = LavaDamageInterval;
    fallingDirty = true;
}

void GameplayState::update(Game& game, float dt) {
    ANYM_PROFILE_ZONE_NAMED("Gameplay/Update");
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Edits and region streaming");
        // Before any region can unload this frame.
        editTracker->update();
        chunkManager->commitWaterEdits();
        if (probe) updateWalk(dt);
        updateThermalItem();
        if (!world->isSphere()) {
            // Both horizontal axes wrap for new worlds (stored canonically in
            // [0, period)); older saves keep a bounded Z.
            const auto wrap = world->wrap();
            camera.position.x = wrap.wrapX(camera.position.x);
            if (camera.position.x >= double(wrap.tiles))
                camera.position.x = 0;  // rounding of a value just below W
            if (wrap.wrapsZ()) {
                camera.position.z = wrap.wrapZ(camera.position.z);
                if (camera.position.z >= double(wrap.depth))
                    camera.position.z = 0;
            } else if (!probe) {
                camera.position.z = std::clamp(camera.position.z, 0.0,
                                               double(world->height * 128 - 1));
            }
        }
        // A sphere keeps the signed unwrapped camera between deliberate
        // rebases. Leaving the canonical atlas block is the natural rebase
        // point; applying the image turn to yaw keeps the visible direction
        // unchanged. A canonical region change also rebases so the
        // camera-centred windows never straddle a stale turn.
        Vec2u region = cameraRegion();
        bool rebase = false;
        if (world->isSphere()) {
            const SurfaceTransform image = world->topology().blockTransform(
                int64_t(std::floor(camera.position.x)),
                int64_t(std::floor(camera.position.z)));
            rebase = image.translateX != 0 || image.translateZ != 0 ||
                     image.turn != SurfaceTurn::Identity;
        }
        rebase |= !focusRegion || *focusRegion != region;
        if (rebase) {
            if (rebaseCameraToCanonical()) {
                skySun.turn180();
                cloudDrift.turn180();
            }
            region = cameraRegion();
        }
        if (!focusRegion || *focusRegion != region) {
            locationMgr->onPlayerRegionChanged(region);
            focusRegion = region;
        }
        locationMgr->update();
        regionStore->update();
        updateAutosave(dt);
    }
    auto subsystem = std::chrono::steady_clock::now();
    const auto account = [&](double& total) {
        const auto now = std::chrono::steady_clock::now();
        total +=
            std::chrono::duration<double, std::milli>(now - subsystem).count();
        subsystem = now;
    };
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Clock and snow season");
        clock.advanceGameplay(dt);
        updateSkySun(dt);
        ANYM_PROFILE_PLOT("Gameplay/Game speed", clock.speed());
        ANYM_PROFILE_PLOT(
            "Gameplay/Game seconds this update",
            std::min(double(dt) * clock.speed(), WorldClock::MaxGameplaySpeed));
        seasonUpdateSeconds += dt;
        // At the fastest rates a five-day bucket can last less than a
        // second. Give visible replacements time to finish before publishing
        // another.
        if (clock.speed() <= 60. || seasonUpdateSeconds >= 5.) {
            updateSnowSeason();
            seasonUpdateSeconds = 0;
        }
    }
    if (measureSnow) account(snowWork.seasonMs);
    std::vector<structure_voxels::SourcePtr> generatedLandmarks;
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/LOD structures");
        chunkManager->appendStructureLandmarks(generatedLandmarks, camera.eye(),
                                               camera.viewDistance);
        auto landmarks = treeRenderer->landmarkVoxels(clock.days());
        // A distant proxy can still contain the old trunk while its
        // replacement is building. The moving body owns that silhouette
        // during the fall.
        std::erase_if(landmarks, [&](const auto& source) {
            return treeSim->trunkFalling(source->key);
        });
        for (auto& source : landmarks)
            source = edits->maskStructure(source, chunkManager->wrap(), true);
        for (auto& source : generatedLandmarks)
            source = edits->maskStructure(source, chunkManager->wrap());
        landmarks.insert(landmarks.end(), generatedLandmarks.begin(),
                         generatedLandmarks.end());
        snowCover->appendLooseExterior(landmarks, chunkManager->wrap(),
                                       camera.eye(), camera.viewDistance);
        terrainLod->setStructures(std::move(landmarks));
        terrainLod->setCaveLights(*lightSources);
        terrainLod->update(camera, uiContext->getWindowSize(),
                           lightRenderer->shadows().casterDetail());
    }
    if (measureSnow) account(snowWork.lodMs);
    chunkManager->setFocus(camera.position.toVec3());
    sunLight->setFocus(camera.position.toVec3());
    blockLight->setFocus(camera.position.toVec3());
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Chunk streaming");
        requestChunksAroundCamera();
        chunkManager->update(editor.get());
    }
    if (measureSnow) account(snowWork.chunkMs);
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Ice projection");
        projectStreamingIce();
    }
    if (measureSnow) account(snowWork.iceProjectionMs);
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Sky height map");
        skyMap->setFocus(camera.position.toVec3());
        skyMap->update();
        snowTerrain->resetQueries();
        auto skyLandmarks =
            treeRenderer->landmarkVoxels(chunkManager->woodDay(), false);
        for (auto& source : skyLandmarks)
            source = edits->maskStructure(source, chunkManager->wrap(), true);
        skyLandmarks.insert(skyLandmarks.end(), generatedLandmarks.begin(),
                            generatedLandmarks.end());
        snowCover->appendLooseExterior(skyLandmarks, chunkManager->wrap(),
                                       camera.eye(),
                                       SkyOcclusionMap::Extent / 2);
        skyMap->updateOcclusion(camera.eyeD(), std::move(skyLandmarks), *world,
                                *uiContext->assets);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Lighting update");
        sunLight->update();
        blockLight->update();
    }
    // Rooms advance on their own cadence rather than every frame. Thermostat
    // commands and wall stores therefore change at a stable rate while the
    // camera can still move and stream chunks freely.
    roomUpdateSeconds += dt;
    if (roomAir && roomUpdateSeconds >= .25) {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Room air");
        roomAir->update({double(camera.position.x), double(camera.position.y),
                         double(camera.position.z)},
                        clock.days());
        roomUpdateSeconds = 0;
    }
    snowUpdateSeconds += dt;
    iceUpdateSeconds += dt;
    if (iceUpdateSeconds >= .5 && iceFixtureFillPending) applyIceFixtureWater();
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Ice update");
        updateIce();
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Snow advance and projection");
        // Wall time keeps an accelerated clock or a replay backlog from
        // continuously displacing frame work and in-flight mesh completions.
        auto startedSnow = std::chrono::steady_clock::time_point{};
        if (measureSnow) startedSnow = std::chrono::steady_clock::now();
        const double snowPeriod =
            snowCatchingUp ? (clock.speed() > 1 ? .1 : .5) : 1.;
        if (!weatherTravelHold && snowUpdateSeconds >= snowPeriod)
            advanceSnow();
        if (measureSnow) {
            const auto now = std::chrono::steady_clock::now();
            snowWork.replayMs +=
                std::chrono::duration<double, std::milli>(now - startedSnow)
                    .count();
            startedSnow = now;
        }
        snowProjectionSeconds += dt;
        if (snowProjectionSeconds >= .125)
            rebuildSnow();
        else if (snowProjectionSeconds >= .04 &&
                 (!snowFullProjection.empty() || !snowSeasonProjection.empty()))
            rebuildSnow(1, true);
        snowSurfaceSeconds += dt;
        if (snowSurfaceSeconds >= 1.) {
            publishSnowSurface();
            snowSurfaceSeconds = 0;
        }
        if (measureSnow)
            snowWork.projectionMs +=
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - startedSnow)
                    .count();
    }
    const double visualDays = double(dt) * std::min(clock.speed(), 5.0) /
                              WorldClock::DayLengthSeconds;
    weatherVisualDays += visualDays;
    if (visualDays > 0.0) {
        const auto wind = weatherAt(camera.position);
        const double gameSeconds = visualDays * 86400.0;
        const double gameHours = gameSeconds / 3600.0;
        cloudDrift.advance(wind.windX, wind.windZ, gameHours);
        windTravelX += wind.windX * gameSeconds;
        windTravelZ += wind.windZ * gameSeconds;
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Water flow");
        const auto step = uint64_t(clock.days() * 86400);
        chunkManager->advanceWater(step);
        // Keep basalt geometry and its ledger on the same side of the
        // rolling region checkpoint.
        if (autosaveQueue.empty()) chunkManager->advanceLava(step, *editor);
        damageFromLava(dt);
        ANYM_PROFILE_PLOT(
            "Water/Flow cell visits",
            int64_t(chunkManager->lastWaterWorkStats().flowCells));
    }
    if (measureSnow) account(snowWork.waterMs);
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Flora simulation");
        floraSim->update(clock.days());
    }
    if (measureSnow) account(snowWork.floraMs);
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Tree simulation");
        treeSim->update(clock.days());
        startPendingFalls();
        if (falling->active()) {
            constexpr uint64_t PlayerActor = 1;
            std::vector<falling::Actor> actors;
            if (probe) {
                const auto feet = probe->feet();
                actors.push_back({PlayerActor,
                                  {feet.x, feet.y, feet.z},
                                  GroundedProbe::Radius,
                                  GroundedProbe::Height});
            }
            const auto settled = falling->counters().settled;
            const auto deposited = falling->counters().depositPlaced;
            falling->update(dt, actors);
            if (falling->counters().depositPlaced != deposited)
                fallingDirty = true;
            for (const auto& hit : falling->takeActorHits()) {
                if (hit.actor != PlayerActor) continue;
                playerHealth -= std::min(playerHealth, hit.damage);
                fallingDirty = true;
            }
            if (falling->counters().settled != settled) {
                falling->discardSettled();
                fallingDirty = true;
            }
        }
    }
    if (measureSnow) account(snowWork.treeMs);
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Save structures");
        saveStructures();
    }

    if (interactionClosePending) {
        closeInteraction();
    } else if (interaction) {
        const auto stillValid = interaction->update(interactionActor());
        if (!stillValid) {
            lastBuildAction = stillValid.reason;
            closeInteraction();
        }
    }

    // Keep the last world target while an interactive panel owns the pointer,
    // and keep the placement preview independent of any widget lifetime.
    if (!devPanelOpen || devPanelPinned) {
        inspectTarget =
            cursor ? pickTile(cursor->x, cursor->y, tool == EditTool::None)
                   : std::nullopt;
    }
    {
        using namespace anym::placeables;
        ChunkPlacementTerrain terrain(*chunkManager);
        if (!itemTerrainChanges.empty()) {
            worldItems->support.terrainChanged(itemTerrainChanges, terrain);
            itemTerrainChanges.clear();
        }
        if (!worldItems->drops.records().empty())
            SupportLoss::settleDrops(worldItems->drops, worldItems->placed,
                                     terrain);
        worldItems->publish(*chunkManager, *lightSources,
                            lightRenderer->shadows());
        const auto key = heldItemKey();
        if (const auto* definition = worldItems->definitions.find(key)) {
            const auto held = heldItemPose(camera, *definition);
            worldItems->trackHeldLight(*lightSources, key, held.pose,
                                       held.scale);
        } else {
            worldItems->trackHeldLight(*lightSources, {}, {}, {1, 1, 1});
        }
    }
#ifdef ANYM_DEV_BUILD
    itemPreview = tool == EditTool::PlaceItem && cursor
                      ? itemPlacementAt(cursor->x, cursor->y)
                      : std::nullopt;
#endif
    placementPreview = tool == EditTool::Place && inspectTarget
                           ? placementAt(*inspectTarget)
                           : std::nullopt;
}

void GameplayState::render(RenderTarget& target, UIContext& context) {
    ANYM_PROFILE_ZONE_NAMED("Gameplay/Render");
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Uploads");
        // Poll mesh futures and upload any that finished this frame.
        chunkManager->uploadReadyMeshes(*context.renderer);
        // After uploads: deferred light volumes switch with their new meshes.
        lightVolumes->update(camera.position.toVec3());
    }
    const double now = std::chrono::duration<double>(
                           std::chrono::steady_clock::now() - started)
                           .count();
    const auto weather = weatherAt(camera.eyeD());
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Render lighting setup");
        camera.sky =
            skyAtTime(clock.days(), world->genSettings.seed, world->shape);
        // Seed the local sun if this is the first rendered frame of a
        // time-zone world, so it never shows the reference direction.
        if (!skySun.valid()) updateSkySun(0.f);
        camera.sky.localSun = skySun.value();
        camera.sky.weather = {
            weather.cloudCover, weather.visualDensity, weather.snowFraction,
            float(std::fmod(weatherVisualDays * 24.0, 100000.0))};
        camera.sky.cloudDrift = cloudDrift.offset;
#ifdef ANYM_DEV_BUILD
        lightRenderer->setNightVision(nightVision ? 1.f : 0.f);
#endif
        lightRenderer->setSky(camera.sky);
        lightRenderer->update(*lightSources, camera, world->topology(), now);
        lightRenderer->setSkyOcclusion(skyMap->skyOcclusion());
        lightRenderer->setSkyDiffuse(skyMap->skyDiffuse());
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Terrain LOD draw");
        const auto* pending = &snowFullProjection;
        snow::ChunkColumns pendingEnvironment;
        if (!iceDirtyColumns.empty() || !snowSeasonProjection.empty() ||
            !snowDirtyColumns.empty()) {
            pendingEnvironment = snowDirtyColumns;
            pendingEnvironment.insert(snowFullProjection.begin(),
                                      snowFullProjection.end());
            pendingEnvironment.insert(iceDirtyColumns.begin(),
                                      iceDirtyColumns.end());
            pendingEnvironment.insert(snowSeasonProjection.begin(),
                                      snowSeasonProjection.end());
            pending = &pendingEnvironment;
        }
        terrainLod->render(target, *context.renderer, *chunkManager, camera,
                           context.getWindowSize(), lightVolumes.get(),
                           pending);
    }

    camera.underwater = terrainLod->eyeUnderwater();
    camera.waterline = terrainLod->eyeWaterline();
    snowTerrain->resetQueries();
    const auto viewport = context.getWindowSize();
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Weather draw");
        const auto weatherStarted = std::chrono::steady_clock::now();
        const float weatherRange =
            float(2 * terrainLod->settings().chunkRadius *
                  weather_presentation::RegionSize);
        weatherRenderer->render(
            target, camera, *world, weather,
            {clock.days(), weatherVisualDays, windTravelX, windTravelZ,
             std::min(weatherRange, terrainLod->visibleDistance()),
             std::max(1.f, viewport.x) / std::max(1.f, viewport.y),
             weatherForce, distantWeatherFixture, true,
             snowSettlement->firstCurrentWeatherInterval()},
            *snowTerrain, *snowSettlement);
        lightRenderer->setRain(weatherRenderer->surfaceMap(camera));
        if (distantWeatherFixture)
            weatherFrameMs =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - weatherStarted)
                    .count();
    }
    Camera displayedCamera = camera;
    displayedCamera.viewDistance = terrainLod->visibleDistance();
    context.renderer->setCamera(displayedCamera);
    auto& water = terrainLod->waterUniform();
    if (terrainLod->drawnVersion() != shadowLodVersion) {
        shadowLodVersion = terrainLod->drawnVersion();
        lightRenderer->shadows().lodChanged();
    }
    worldItems->refreshAnimatedShadows(lightRenderer->shadows(), now);
    itemPresentation->begin(now, itemEye, water, *lightRenderer);
    renderShadowCasters(target, now);
    const auto eye = camera.eyeD();
    // Items need the signed eye for the per-vertex local sun; chunks below
    // still take the 128-tile material repeat phase.
    itemEye.setVec4({float(eye.x), float(eye.y), float(eye.z),
                     displayedCamera.viewDistance});
    worldEye.setVec4(surfaceEye(eye, displayedCamera.viewDistance));

    float vp[16], view[16], proj[16];
    const auto look = camera.direction();
    bx::mtxLookAt(view, {0, 0, 0}, {look.x, look.y, look.z}, {0, 1, 0});
    bx::mtxProj(proj, 60.f, viewport.x / std::max(1.f, viewport.y),
                camera.nearPlane, displayedCamera.viewDistance + 512.f,
                bgfx::getCaps()->homogeneousDepth);
    bx::mtxMul(vp, view, proj);

    Frustum frustum = Frustum::fromViewProj(vp);

    const WorldWrap wrap = world->wrap();

    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Item draw");
        using namespace anym::placeables;
        const auto draw = [&](std::string_view key, const FreePose& pose,
                              float ghost = 0) {
            const auto* definition = worldItems->definitions.find(key);
            if (auto model = worldItems->definitions.modelRef(key))
                itemPresentation->draw(
                    target, displayedCamera, frustum, viewport.y, model, pose,
                    ghost, {1, 1, 1}, definition->model->light_probes);
        };
        for (const auto* record : worldItems->placed.records())
            draw(record->definition, resolvedPose(record->pose),
                 record->active() ? 0.f : 2.f);
        for (const auto* drop : worldItems->drops.records())
            draw(drop->definition, drop->pose);
        if (const auto* definition =
                worldItems->definitions.find(heldItemKey())) {
            const auto held = heldItemPose(camera, *definition);
            if (auto model = worldItems->definitions.modelRef(definition->key))
                itemPresentation->draw(
                    target, displayedCamera, frustum, viewport.y, model,
                    held.pose, 0, held.scale, definition->model->light_probes);
        }
#ifdef ANYM_DEV_BUILD
        if (itemPreview)
            draw(buildItemKey, resolvedPose(itemPreview->pose),
                 itemPreview->valid ? 1.f : -1.f);
#endif
    }

    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Chunk draw");
        imageFrames.beginFrame();
        surfaceSuns.beginFrame();
        const auto drawChunkImage = [&](const ChunkCoord& coord, double wx,
                                        double wy, double wz, bool rotate) {
            auto* ground = terrainLod->drawsChunk(coord)
                               ? chunkManager->getMesh(coord)
                               : nullptr;
            auto* waterMesh = terrainLod->drawsWater(coord)
                                  ? chunkManager->getWaterMesh(coord)
                                  : nullptr;
            if (!ground && !waterMesh) return;
            const double relX = wx - eye.x, relY = wy - eye.y,
                         relZ = wz - eye.z;
            AABB aabb{float(relX),
                      float(relY),
                      float(relZ),
                      float(relX + Chunk::SIZE_X),
                      float(relY + Chunk::SIZE_Y),
                      float(relZ + Chunk::SIZE_Z)};
            const float waterOffset =
                waterMesh ? terrainLod->lakeMeshOffset(
                                chunkManager->waterMeshSurface(coord))
                          : 0;
            aabb.minY += std::min(0.f, waterOffset);
            aabb.maxY += std::max(0.f, waterOffset);
            if (!frustum.intersects(aabb)) return;

            // Chunk meshes are chunk-local; place them relative to the eye.
            // A sphere image may be rotated 180 degrees about its vertical
            // centre while still sharing the canonical chunk mesh.
            std::vector<ShaderProperty*> uniforms{&u_texture_array,
                                                  &u_normal_array, &worldEye,
                                                  &water, &snowSoft};
            lightRenderer->appendUniforms(uniforms,
                                          LightRenderer::Program::Block);
            // Without a light volume the chunk would render unlit; skip it.
            if (!lightVolumes->bind(coord, uniforms)) return;
            uniforms.push_back(imageFrames.get(double(coord.x) * Chunk::SIZE_X,
                                               double(coord.z) * Chunk::SIZE_Z,
                                               wx, wz, Chunk::SIZE_X,
                                               Chunk::SIZE_Z, rotate));
            if (auto* sun = surfaceSuns.get(
                    world->topology(), displayedCamera.sky.sun,
                    double(coord.x) * Chunk::SIZE_X + Chunk::SIZE_X / 2.0,
                    double(coord.z) * Chunk::SIZE_Z + Chunk::SIZE_Z / 2.0))
                uniforms.push_back(sun);
            const auto transform = imageRelativeTransform(
                eye, wx, wy, wz, rotate, Chunk::SIZE_X, Chunk::SIZE_Z);
            if (ground)
                target.drawVertexBuffer(ground->get(), &blockShader,
                                        std::vector(uniforms), false,
                                        std::array(transform), DrawLayer::GAME);
            if (waterMesh)
                target.drawVertexBuffer(
                    waterMesh->get(), &blockShader, std::move(uniforms), false,
                    imageRelativeTransform(eye, wx, wy + waterOffset, wz,
                                           rotate, Chunk::SIZE_X,
                                           Chunk::SIZE_Z),
                    DrawLayer::GAME_LIQUID);
        };
        if (world->isSphere()) {
            // Enumerate signed chunk images around the eye. A side midpoint
            // legitimately lists one canonical chunk twice (two required
            // images), so deduplicate by the signed image, never by canonical
            // identity. Mesh jobs remain canonical and shared.
            const SurfaceTopology topology = world->topology();
            const int radius = terrainLod->settings().chunkRadius + 1;
            const int64_t centreX = int64_t(std::floor(eye.x / Chunk::SIZE_X));
            const int64_t centreZ = int64_t(std::floor(eye.z / Chunk::SIZE_Z));
            const auto images = topology.chunkImages(
                centreX - radius, centreZ - radius, centreX + radius + 1,
                centreZ + radius + 1);
            const auto key = [](unsigned x, unsigned z) {
                return uint64_t(x) << 32 | uint64_t(z);
            };
            std::unordered_map<uint64_t, std::vector<ChunkImage>> byCanonical;
            byCanonical.reserve(images.size());
            for (const auto& image : images)
                byCanonical[key(image.canonical.x, image.canonical.z)]
                    .push_back(image);
            chunkManager->forEachMeshed([&](const ChunkCoord& coord) {
                const auto found = byCanonical.find(key(coord.x, coord.z));
                if (found == byCanonical.end()) return;
                const double wy = double(coord.y) * Chunk::SIZE_Y;
                for (const auto& image : found->second)
                    drawChunkImage(
                        coord, double(image.unwrapped.x) * Chunk::SIZE_X, wy,
                        double(image.unwrapped.z) * Chunk::SIZE_Z,
                        image.turn == SurfaceTurn::Rotate180);
            });
        } else {
            chunkManager->forEachMeshed([&](const ChunkCoord& coord) {
                // Chunks are drawn at their copy nearest the camera, so the X
                // seam is invisible.
                const double wx =
                    wrap.imageX(double(coord.x) * Chunk::SIZE_X + 8, eye.x) - 8;
                const double wy = double(coord.y) * Chunk::SIZE_Y;
                const double wz =
                    wrap.imageZ(double(coord.z) * Chunk::SIZE_Z + 8, eye.z) - 8;
                drawChunkImage(coord, wx, wy, wz, false);
            });
        }
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Flora draw");
        floraRenderer->render(target, displayedCamera, frustum, *lightRenderer,
                              now, clock.days(), water,
                              probe ? &*probe : nullptr);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Tree draw");
        treeRenderer->render(target, displayedCamera, frustum, *lightRenderer,
                             now, clock.days(), water);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Falling tree draw");
        std::vector<ShaderProperty*> uniforms{&u_texture_array, &u_normal_array,
                                              &worldEye, &water, &snowSoft};
        lightRenderer->appendUniforms(uniforms, LightRenderer::Program::Block);
        terrainLod->appendUnpagedBlockUniforms(uniforms);
        treeRenderer->renderFalling(target, displayedCamera, *lightRenderer,
                                    water, *falling, uniforms);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Gameplay/Glare and preview");
        lightRenderer->drawGlare(target, displayedCamera, viewport);
        renderPlacementPreview(target, *context.renderer);
    }
    if (interaction && !interactionClosePending && interaction->active()) {
        if (!interactionUi ||
            interactionUiRevision != interaction->state().ui_revision)
            rebuildInteractionUi(context);
        if (interactionUi) interactionUi->render(target, context);
    } else if (interactionUi) {
        interactionUi.reset();
        interactionUiRevision = 0;
    }
}

void GameplayState::renderShadowCasters(RenderTarget& target, double now) {
    ANYM_PROFILE_ZONE_NAMED("Gameplay/Shadow casters");
    const WorldWrap wrap = world->wrap();
    const bool sphere = world->isSphere();
    const SurfaceTopology topology = world->topology();
    lightRenderer->renderShadows(
        target,
        [&](RenderTarget& t, const LightShadows::Face& face) {
            const auto& l = face.light;
            // Detailed chunks near the light, at every required signed image
            // (a side midpoint needs two oriented copies of one canonical
            // chunk; the mesh stays shared).
            std::unordered_map<uint64_t, std::vector<ChunkImage>> images;
            if (sphere) {
                // Sun maps share the camera's signed chunk window. Outside
                // it the terrain and structure LODs supply the casters.
                const int radius =
                    face.sunTexel > 0
                        ? terrainLod->settings().chunkRadius + 1
                        : int(std::ceil(face.radius / double(Chunk::SIZE_X))) +
                              1;
                const int64_t centreX =
                    int64_t(std::floor(l[0] / Chunk::SIZE_X));
                const int64_t centreZ =
                    int64_t(std::floor(l[2] / Chunk::SIZE_Z));
                for (const auto& image : topology.chunkImages(
                         centreX - radius, centreZ - radius,
                         centreX + radius + 1, centreZ + radius + 1)) {
                    const uint64_t key =
                        uint64_t(image.canonical.x) << 32 | image.canonical.z;
                    images[key].push_back(image);
                }
            }
            const auto drawCaster = [&](const ChunkCoord& coord, double wx,
                                        double wz, bool rotate) {
                const double lx = wx - l[0];
                const double ly = double(coord.y) * Chunk::SIZE_Y - l[1];
                const double lz = wz - l[2];
                if (!LightShadowMath::reaches(lx, ly, lz, lx + Chunk::SIZE_X,
                                              ly + Chunk::SIZE_Y,
                                              lz + Chunk::SIZE_Z, face.radius))
                    return;
                if (!face.frustum.intersects(AABB{
                        float(lx), float(ly), float(lz),
                        float(lx + Chunk::SIZE_X), float(ly + Chunk::SIZE_Y),
                        float(lz + Chunk::SIZE_Z)}))
                    return;
                MeshHandle* mesh = chunkManager->getMesh(coord);
                if (!mesh) return;
                const auto transform =
                    sphere ? imageRelativeTransform(
                                 {l[0], l[1], l[2]}, wx,
                                 double(coord.y) * Chunk::SIZE_Y, wz, rotate,
                                 Chunk::SIZE_X, Chunk::SIZE_Z)
                           : LightShadowMath::translation(lx, ly, lz);
                t.drawShadowCaster(mesh->get(), face.shader,
                                   std::vector(face.chunkUniforms), false,
                                   std::array(transform), face.view);
            };
            chunkManager->forEachMeshed([&](const ChunkCoord& coord) {
                if (!terrainLod->drawsChunk(coord)) return;
                if (!sphere) {
                    const double ox = double(coord.x) * Chunk::SIZE_X;
                    const double wx = l[0] + wrap.deltaX(ox + 8, l[0]) - 8;
                    const double oz = double(coord.z) * Chunk::SIZE_Z;
                    const double wz = l[2] + wrap.deltaZ(oz + 8, l[2]) - 8;
                    drawCaster(coord, wx, wz, false);
                    return;
                }
                const uint64_t key = uint64_t(coord.x) << 32 | coord.z;
                if (const auto found = images.find(key); found != images.end())
                    for (const auto& image : found->second)
                        drawCaster(coord,
                                   double(image.unwrapped.x) * Chunk::SIZE_X,
                                   double(image.unwrapped.z) * Chunk::SIZE_Z,
                                   image.turn == SurfaceTurn::Rotate180);
            });
            terrainLod->submitShadowCasters(t, face, *chunkManager);
            using namespace anym::placeables;
            if (face.sunTexel > 0) {
                for (const auto* drop : worldItems->drops.records())
                    if (auto model =
                            worldItems->definitions.modelRef(drop->definition))
                        itemPresentation->shadow(t, face, model, drop->pose);
            }
            if (worldItems->placed.records().empty()) return;
            const Vec3d centre{l[0], l[1], l[2]};
            const double range = face.radius + 16.0;
            const Vec3d radius{range, range, range};
            for (auto id :
                 worldItems->placed.query({centre - radius, centre + radius})) {
                const auto* record = worldItems->placed.find(id);
                if (!record->active() ||
                    (!face.sunTexel && worldItems->emitter(id) == face.source))
                    continue;
                if (auto model =
                        worldItems->definitions.modelRef(record->definition))
                    itemPresentation->shadow(t, face, model,
                                             resolvedPose(record->pose));
            }
        },
        now);
}

void GameplayState::requestChunksAroundCamera() {
    ANYM_PROFILE_ZONE_NAMED("Gameplay/Request chunks around camera");
    // Convert camera world-tile position to chunk coordinates.
    int camCX = int(std::floor(camera.position.x / Chunk::SIZE_X));
    int camCY =
        std::clamp(int(camera.position.y) / Chunk::SIZE_Y, 0, Y_CHUNKS - 1);
    int camCZ = int(std::floor(camera.position.z / Chunk::SIZE_Z));

    const int radius = terrainLod->settings().chunkRadius;
    const auto wrap = world->wrap();
    const auto topology = world->topology();
    const bool sphere = topology.isSphere();

    // Chunks still queued from earlier camera positions leave the queue:
    // fast travel would otherwise pile up requests nobody needs.
    ChunkCoord centre;
    if (sphere) {
        const ChunkImage image = topology.canonicalChunk(camCX, 0, camCZ);
        centre = {image.canonical.x, unsigned(camCY), image.canonical.z};
    } else {
        centre = {unsigned(wrap.wrapChunk(camCX)), unsigned(camCY),
                  unsigned(std::max(0, camCZ))};
    }
    const auto registered = locationMgr->registrationVersion();
    if (requestCentre == centre && requestedRegistrationVersion == registered)
        return;
    requestedRegistrationVersion = registered;
    if (requestCentre != centre) {
        requestCentre = centre;
        chunkManager->withdrawOutside(centre, radius);
    }

    // Iterate by distance from camera
    for (int d = 0; d <= radius; ++d) {
        for (int dz = -d; dz <= d; ++dz) {
            for (int dx = -d; dx <= d; ++dx) {
                for (int dy = -d; dy <= d; ++dy) {
                    // Skip if not on the outer shell of current distance
                    if (std::abs(dx) != d && std::abs(dy) != d &&
                        std::abs(dz) != d)
                        continue;

                    // A sphere uses the joint parity; Torus keeps its
                    // independent X/Z modulo and legacy bounded Z.
                    int cx = 0, cz = 0;
                    const int cy = camCY + dy;
                    if (sphere) {
                        const ChunkImage image =
                            topology.canonicalChunk(camCX + dx, cy, camCZ + dz);
                        cx = image.canonical.x;
                        cz = image.canonical.z;
                    } else {
                        cx = int(wrap.wrapChunk(camCX + dx));
                        cz = wrap.wrapsZ() ? int(wrap.wrapChunkZ(camCZ + dz))
                                           : camCZ + dz;
                    }

                    if (cx < 0 || cy < 0 || cy >= Y_CHUNKS || cz < 0) continue;

                    chunkManager->request(
                        {(unsigned)cx, (unsigned)cy, (unsigned)cz});
                }
            }
        }
    }
}
