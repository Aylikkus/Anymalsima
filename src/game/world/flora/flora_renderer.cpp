#include "world/flora/flora_renderer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "core/profiling.hpp"
#include "items/ground_cover.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/flora/foliage_light.hpp"
#include "world/flora/grass_mesh.hpp"
#include "world/generation/ground_cover_climate.hpp"
#include "world/grounded_probe.hpp"
#include "world/lod/region_visibility.hpp"
#include "world/lod/terrain_lod_manager.hpp"

namespace {
// Plant meshes built per frame, and chunk instance caches rebuilt per frame.
constexpr int MeshBuildsPerFrame = 48;
constexpr int ChunkRebuildsPerFrame = 24;
// Bare soil under plants without ground cover.
constexpr Color3 BareGround{0.40f, 0.32f, 0.22f};
}  // namespace

FloraRenderer::FloraRenderer(ChunkManager& chunks, const IAssets& assets,
                             const World& world, IRenderer& renderer)
    : chunks(chunks),
      assets(assets),
      world(world),
      renderer(renderer),
      builder(assets) {
    albedo.initTexture("u_texture_array", 0, assets.getFoliageAlbedoArray());
    normals.initTexture("u_normal_array", 1, assets.getFoliageNormalArray());
    eyeUniform.initVec4("u_world_eye", {0, 0, 0, 4096});
    contact.initVec4("u_grass_contact", {0, 0, 0, 0});
    body.initVec4("u_grass_body",
                  {GroundedProbe::Radius, GroundedProbe::Height, 0, 0});
    params.initVec4("u_foliage", {0, 1, 0, 0});
    if (assets.hasStorage<Flora>())
        for (const auto& f : assets.getStorage<Flora>().items)
            speciesFade.push_back(fadeDistance(floraHeightEstimate(f)));
    const auto changed = [this](const ChunkCoord& c) { invalidate(c); };
    readyConnection = chunks.becameReady.connect(changed);
    floraConnection = chunks.floraChanged.connect(changed);
    // Light at the base tile, and tiles (cover under a plant) both arrive
    // through lightChanged: markModified emits it too.
    lightConnection = chunks.lightChanged.connect([this](const ChunkCoord& c) {
        invalidate(c);
        if (c.y > 0) invalidate({c.x, c.y - 1, c.z});
    });
    removedConnection = chunks.removed.connect(
        [this](const ChunkCoord& c) { caches.erase(c); });
}

void FloraRenderer::setSkyLight(SkyHeightMap& map) {
    if (skyMap) skyMap->changed.disconnect(skyConnection);
    skyMap = &map;
    skyConnection = map.changed.connect([this](uint64_t key) {
        for (unsigned y = 0; y < Y_CHUNKS; ++y)
            if (const auto it =
                    caches.find({unsigned(key >> 32), y, unsigned(key)});
                it != caches.end())
                it->second.valid = false;
    });
}

FloraRenderer::~FloraRenderer() {
    if (skyMap) skyMap->changed.disconnect(skyConnection);
    chunks.becameReady.disconnect(readyConnection);
    chunks.floraChanged.disconnect(floraConnection);
    chunks.lightChanged.disconnect(lightConnection);
    chunks.removed.disconnect(removedConnection);
}

void FloraRenderer::snowChanged(const ChunkCoord& coord) {
    const int reach = 1 + chunks.floraSpecies().maxHeight() / Chunk::SIZE_Y;
    const int minY = std::max(0, int(coord.y) - reach);
    for (int y = minY; y <= int(coord.y); ++y)
        if (const auto found = caches.find({coord.x, unsigned(y), coord.z});
            found != caches.end())
            found->second.valid = false;
}

void FloraRenderer::invalidate(const ChunkCoord& coord) {
    const auto layer = chunks.flora(coord);
    if ((!layer || layer->empty()) &&
        (chunks.floraSpecies().grass().empty() || !chunks.isReady(coord))) {
        caches.erase(coord);
        return;
    }
    caches[coord].valid = false;
}

const FloraRenderer::MeshEntry* FloraRenderer::mesh(uint32_t key, int& budget) {
    if (auto it = meshes.find(key); it != meshes.end())
        return it->second.cpu.empty() ? nullptr : &it->second;
    if (budget <= 0) return nullptr;
    --budget;
    auto& entry = meshes[key];
    if (key & grass::MeshFlag)
        entry.cpu = grass::mesh(assets, key);
    else
        entry.cpu = builder.build(uint8_t(key >> 16), int((key >> 8) & 255),
                                  FloraStage(key & 255));
    if (entry.cpu.empty()) return nullptr;
    entry.gpu.initStatic(&renderer, entry.cpu.vertices.data(),
                         entry.cpu.vertices.size(), entry.cpu.indices.data(),
                         entry.cpu.indices.size());
    return &entry;
}

void FloraRenderer::rebuild(const ChunkCoord& coord, ChunkPlants& cache,
                            double today) {
    cache.plants.clear();
    cache.valid = true;
    rebuildGrass(coord, cache);
    const auto layer = chunks.flora(coord);
    if (!layer || !assets.hasStorage<Flora>()) return;
    const auto& species = assets.getStorage<Flora>();
    const auto* covers = assets.hasStorage<GroundCover>()
                             ? &assets.getStorage<GroundCover>()
                             : nullptr;
    cache.plants.reserve(layer->instances.size());
    for (const auto& p : layer->instances) {
        if (!p.species || p.species > species.items.size()) continue;
        const auto& flora = species.get(p.species);
        const double rate =
            world.growthRateAt(int64_t(coord.x) * Chunk::SIZE_X + p.tileX(),
                               int64_t(coord.z) * Chunk::SIZE_Z + p.tileZ());
        const auto state =
            flora_growth::at(flora, p.seed,
                             flora_growth::effectiveAge(
                                 flora, p.seed, today - p.birthDay, rate));
        if (!state.alive) continue;
        // Harvested flowers and fruit are gone until the plant regrows.
        auto stage = state.stage;
        if ((p.flags & FloraInstance::Harvested) &&
            (stage == FloraStage::Flowering || stage == FloraStage::Fruiting))
            stage = FloraStage::Mature;
        Plant plant;
        plant.mesh =
            meshKey(p.species, p.seed % FloraMeshBuilder::Variants, stage);
        plant.x = double(coord.x) * Chunk::SIZE_X + p.localX();
        plant.z = double(coord.z) * Chunk::SIZE_Z + p.localZ();
        const int anchorY = int(coord.y) * Chunk::SIZE_Y + p.y;
        const auto* rule = chunks.floraSpecies().find(p.species);
        if (!rule) continue;
        const auto height = chunks.floraAnchorHeight(coord, p, *rule);
        if (!height) continue;
        plant.y = anchorY + *height;
        const int tx = int(std::floor(plant.x)), tz = int(std::floor(plant.z));
        const float plantTop = plant.y + floraHeightEstimate(flora) * p.scale();
        if (skyMap &&
            skyMap->snowOpaqueTop(tx, tz) >= int(std::floor(plantTop))) {
            const auto buried = [&](float height) {
                const int y = int(std::floor(height));
                const auto slab = chunks.environmentFor(
                    {unsigned(tx / Chunk::SIZE_X), unsigned(y / Chunk::SIZE_Y),
                     unsigned(tz / Chunk::SIZE_Z)});
                if (!slab) return false;
                const auto cell = slab->find(Chunk::cell(
                    tx % Chunk::SIZE_X, y % Chunk::SIZE_Y, tz % Chunk::SIZE_Z));
                return cell != slab->end() &&
                       cell->second->contains({float(plant.x - tx), height - y,
                                               float(plant.z - tz)});
            };
            if (buried(plant.y + .002f) && buried(plantTop)) continue;
        }
        // Light of the air tile the plant stands in.
        const auto sky =
            foliage_light::sampleSky(chunks, skyMap, tx, anchorY + 1, tz);
        float block = foliage_light::pack(0, 0, foliage_light::White);
        if (const Tile* above = chunks.tileAt(tx, anchorY + 1, tz)) {
            const int level = above->lightLevel.artificial_light;
            block = foliage_light::pack(
                level, level,
                level
                    ? foliage_light::at(chunks, blockLight, tx, anchorY + 1, tz)
                    : foliage_light::White);
        }
        // Ground colour: the cover's climate tint, faded to bare soil by
        // its density.
        Color3 ground = BareGround;
        if (const Tile* anchor = chunks.tileAt(tx, anchorY, tz);
            anchor && anchor->cover && covers &&
            anchor->cover <= covers->items.size()) {
            const auto [h, t] =
                ground_cover_climate::at(world, plant.x, plant.z);
            const auto tint = covers->get(anchor->cover).tint_gradient.at(h, t);
            const float d = anchor->coverDensity() / 15.f;
            ground = {BareGround.r + (tint.r - BareGround.r) * d,
                      BareGround.g + (tint.g - BareGround.g) * d,
                      BareGround.b + (tint.b - BareGround.b) * d};
        }
        const float scale = p.scale();
        const float stretch = 0.92f + 0.16f * float(p.seed & 0xF) / 15.f;
        const float seed = float(p.seed) / 65536.f;
        const float wither =
            state.stage == FloraStage::Withering ? state.progress : 0.f;
        float fade = speciesFade[p.species - 1];
        // Large plants hand over to their billboards before the detailed
        // chunks end; small plants keep their own short fade distance.
        if (rule->large) fade = std::min(fade, grassReach);
        const float data[12] = {p.yaw(), scale,      scale * stretch, scale,
                                seed,    ground.r,   ground.g,        ground.b,
                                wither,  sky.direct, block,           fade};
        std::copy(std::begin(data), std::end(data), plant.data);
        plant.diffuse = sky.diffuse;
        plant.fade = data[11];
        cache.plants.push_back(plant);
    }
}

void FloraRenderer::rebuildGrass(const ChunkCoord& coord, ChunkPlants& cache) {
    const auto& table = chunks.floraSpecies();
    if (table.grass().empty() || world.regions.empty()) return;
    auto* chunk = chunks.getChunk(coord);
    if (!chunk) return;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const auto& tile = chunk->tiles[z][y][x];
                if (!tile.coverDensity() || !tile.isSolid() ||
                    chunk->hasCompoundAt(Chunk::cell(x, y, z)))
                    continue;
                int tx = coord.x * Chunk::SIZE_X + x,
                    ty = coord.y * Chunk::SIZE_Y + y,
                    tz = coord.z * Chunk::SIZE_Z + z;
                auto* air = chunks.tileAt(tx, ty + 1, tz);
                if ((air && !air->isAir()) ||
                    (skyMap &&
                     (skyMap->snowOpaqueTop(tx, tz) > ty ||
                      skyMap->directSky(tx, ty + 1, tz).value_or(15) == 0)))
                    continue;
                auto patch = grass::at(
                    table, world, tx, ty, tz, tile,
                    grassEdits ? grassEdits->snapshot()->grassAt({tx, ty, tz})
                               : nullptr,
                    grassDay);
                if (!patch.rule) continue;
                const auto sky =
                    foliage_light::sampleSky(chunks, skyMap, tx, ty + 1, tz);
                int level = air ? air->lightLevel.artificial_light : 0;
                float block = foliage_light::pack(
                    level, level,
                    level
                        ? foliage_light::at(chunks, blockLight, tx, ty + 1, tz)
                        : foliage_light::White);
                auto [humidity, temp] = ground_cover_climate::at(world, tx, tz);
                auto tint = assets.getStorage<GroundCover>()
                                .get(tile.cover)
                                .tint_gradient.at(humidity, temp);
                auto shape = chunk->shapeAt(Chunk::cell(x, y, z));
                Plant plant{};
                plant.mesh = grass::MeshFlag |
                             (uint32_t(patch.rule->site.id) << 16) |
                             ((patch.seed % 8) << 8) | shape.code();
                plant.x = tx + .5;
                plant.y = ty;
                plant.z = tz + .5;
                plant.fade = 120;
                float data[] = {1,
                                patch.height,
                                patch.coverage,
                                float(patch.seed & 65535) / 65536,
                                sky.diffuse,
                                tint.r,
                                tint.g,
                                tint.b,
                                0,
                                sky.direct,
                                block,
                                plant.fade};
                std::copy_n(data, 12, plant.data);
                cache.plants.push_back(plant);
            }
}

const FloraRenderer::BillboardEntry* FloraRenderer::billboardMesh(
    uint8_t species) {
    if (const auto it = billboardMeshes.find(species);
        it != billboardMeshes.end())
        return it->second.cpu.empty() ? nullptr : &it->second;
    auto& entry = billboardMeshes[species];
    auto built = builder.buildBillboard(species);
    if (built.mesh.empty()) return nullptr;
    entry.cpu = std::move(built.mesh);
    entry.height = built.height;
    entry.radius = built.radius;
    entry.gpu.initStatic(&renderer, entry.cpu.vertices.data(),
                         entry.cpu.vertices.size(), entry.cpu.indices.data(),
                         entry.cpu.indices.size());
    return &entry;
}

void FloraRenderer::drawBillboards(RenderTarget& target, const Camera& camera,
                                   const Frustum& frustum,
                                   const std::vector<ShaderProperty*>& base,
                                   double ex, double ey, double ez,
                                   double today) {
    billboardsDrawn = 0;
    if (!assets.hasStorage<Flora>() || !chunks.floraSpecies().anyLarge())
        return;
    const double end = std::min<double>(BushBillboardEnd, camera.viewDistance);
    if (end <= 0) return;
    const auto wrap = chunks.wrap();
    const bool sphere = world.isSphere();
    const SurfaceTopology topology = chunks.topology();
    const int tiles = TerrainTuning::RegionX;
    const auto order =
        visibleRegions(topology, wrap, ex, ez, end, wrap.regions(),
                       chunks.worldHeightRegions(), tiles);
    const auto& speciesTable = assets.getStorage<Flora>();
    std::unordered_map<uint8_t, std::vector<float>> groups;
    for (const auto& candidate : order) {
        const Vec2u region = candidate.region;
        const auto set = chunks.billboards(region);
        if (!set || set->flora.empty()) continue;
        double x0 = ex + wrap.deltaX(region.x * tiles, ex);
        double z0 = wrap.wrapsZ()
                        ? ez + wrap.deltaZ(region.y * tiles + tiles * 0.5, ez) -
                              tiles * 0.5
                        : region.y * tiles;
        bool turn = false;
        if (sphere) {
            const RegionImage image = topology.nearestRegionImage(
                {int(region.x), int(region.y)}, int64_t(std::floor(ex / tiles)),
                int64_t(std::floor(ez / tiles)));
            x0 = double(image.unwrappedX) * tiles;
            z0 = double(image.unwrappedZ) * tiles;
            turn = image.turn == SurfaceTurn::Rotate180;
        }
        const double cx = x0 + tiles * 0.5 - ex, cz = z0 + tiles * 0.5 - ez;
        if (std::sqrt(cx * cx + cz * cz) - tiles * 0.71 > end) continue;
        if (!frustum.intersects(
                AABB{float(x0 - ex - 2), float(set->floraLow - ey),
                     float(z0 - ez - 2), float(x0 - ex + tiles + 2),
                     float(set->floraHigh - ey), float(z0 - ez + tiles + 2)}))
            continue;
        const double sign = turn ? -1.0 : 1.0;
        const double shift =
            turn ? x0 + tiles + region.x * tiles : x0 - region.x * tiles;
        const double shiftZ =
            turn ? z0 + tiles + region.y * tiles : z0 - region.y * tiles;
        for (const auto& b : set->flora) {
            if (!b.species || b.species > speciesTable.items.size()) continue;
            const auto* rule = chunks.floraSpecies().find(b.species);
            if (!rule || !rule->large) continue;
            const auto& flora = speciesTable.get(b.species);
            const double x = sign * b.x + shift - ex;
            const double y = b.y - ey;
            const double z = sign * b.z + shiftZ - ez;
            const double distance2 = x * x + y * y + z * z;
            if (distance2 > end * end) continue;
            const float fadeIn =
                std::min(speciesFade[b.species - 1], grassReach);
            if (distance2 <= double(fadeIn * 0.8f) * double(fadeIn * 0.8f))
                continue;
            const auto* entry = billboardMesh(b.species);
            if (!entry) continue;
            const uint16_t seed = uint16_t(b.hash >> 16);
            const double rate = world.growthRateAt(int64_t(std::floor(b.x)),
                                                   int64_t(std::floor(b.z)));
            const auto state =
                flora_growth::at(flora, seed,
                                 flora_growth::effectiveAge(
                                     flora, seed, today - b.birthDay, rate));
            if (!state.alive) continue;
            float grow = 1.f;
            if (state.stage == FloraStage::Seedling)
                grow = 0.25f;
            else if (state.stage == FloraStage::Young)
                grow = 0.65f;
            else if (state.stage == FloraStage::Withering)
                grow = 0.9f;
            const float scale = 0.85f + 0.3f * float(seed >> 8) / 255.f;
            const float stretch = 0.92f + 0.16f * float(seed & 0xF) / 15.f;
            const float wither =
                state.stage == FloraStage::Withering ? state.progress : 0.f;
            const float height = entry->height * scale * stretch * grow;
            const float radius = entry->radius * scale * grow;
            const auto sky = foliage_light::coarseSample(
                chunks, skyMap, b.x, b.y + entry->height * scale * 0.5f, b.z);
            const float yaw =
                float((b.hash >> 8) & 0xFF) * (6.2831853f / 256.f) +
                (turn ? 3.14159265358979323846f : 0.f);
            const float data[20] = {
                float(x),
                float(y),
                float(z),
                yaw,
                radius,
                height,
                radius,
                float(seed) / 65536.f,
                BareGround.r,
                BareGround.g,
                BareGround.b,
                wither,
                sky.direct,
                foliage_light::pack(0, 0, foliage_light::White),
                float(end),
                fadeIn,
                sky.diffuse,
                0,
                0,
                0};
            auto& out = groups[b.species];
            out.insert(out.end(), std::begin(data), std::end(data));
        }
    }
    for (const auto& [species, data] : groups) {
        const auto* entry = billboardMesh(species);
        if (!entry) continue;
        const uint32_t wanted = uint32_t(data.size() / 20);
        if (!wanted) continue;
        const auto count =
            bgfx::getAvailInstanceDataBuffer(wanted, InstanceStride);
        if (!count) break;
        auto& buffer = instances.emplace_back();
        bgfx::allocInstanceDataBuffer(&buffer, count, InstanceStride);
        std::copy(data.begin(), data.begin() + size_t(count) * 20,
                  reinterpret_cast<float*>(buffer.data));
        target.drawInstanced(entry->gpu.get(), &shader, std::vector(base), true,
                             relativeTransform(camera, ex, ey, ez),
                             DrawLayer::GAME, &buffer);
        billboardsDrawn += count;
        ++calls;
    }
}

void FloraRenderer::render(RenderTarget& target, const Camera& camera,
                           const Frustum& frustum, LightRenderer& lights,
                           double now, double today, ShaderProperty& water,
                           const GroundedProbe* probe) {
    ANYM_PROFILE_ZONE_NAMED("Flora/Render");
    const auto started = std::chrono::steady_clock::now();
    uploaded = triangles = 0;
    drawn = billboardsDrawn = calls = 0;
    instances.clear();
    // Stages are evaluated per whole day; a new day refreshes every chunk.
    if (grassEdits && std::floor(today * 8) != std::floor(grassDay * 8)) {
        for (auto& [coord, cache] : caches)
            if (grassEdits->snapshot()->fields.contains(
                    editKey(coord.x, coord.z)))
                cache.valid = false;
    }
    grassDay = today;
    today = std::floor(today);
    const uint64_t skyVersion = skyMap ? skyMap->occlusionVersion() : 0;
    if (today != lastToday || skyVersion != skyOcclusionVersion) {
        lastToday = today;
        skyOcclusionVersion = skyVersion;
        for (auto& [coord, cache] : caches) cache.valid = false;
    }
    if (!bgfx::isValid(assets.getFoliageAlbedoArray())) {
        cpuMs = 0;
        return;
    }
    // Eye in double, as relativeTransform computes it.
    const auto [ex, ey, ez] = camera.eyeD();
    if (probe) {
        const auto feet = probe->feetD();
        contact.setVec4(
            {float(feet.x - ex), float(feet.y - ey), float(feet.z - ez), 1});
    } else
        contact.setVec4({0, 0, 0, 0});
    const WorldWrap wrap = chunks.wrap();
    const int tallest = std::max(1, chunks.floraSpecies().maxHeight());
    const double reach = 120 + Chunk::SIZE_X;

    using PlantDraw = struct {
        const Plant* plant;
        double signX, shiftX, signZ, shiftZ;
        bool rotate;
    };
    std::unordered_map<uint32_t, std::vector<PlantDraw>> groups;
    const bool sphere = world.isSphere();
    const SurfaceTopology topology = chunks.topology();
    // Every required signed image of a canonical chunk that can reach the
    // eye (a side midpoint legitimately lists one chunk twice).
    std::unordered_map<uint64_t, std::vector<ChunkImage>> images;
    if (sphere) {
        const int radius = int(std::ceil(reach / double(Chunk::SIZE_X))) + 1;
        const int64_t centreX = int64_t(std::floor(ex / Chunk::SIZE_X));
        const int64_t centreZ = int64_t(std::floor(ez / Chunk::SIZE_Z));
        for (const auto& image :
             topology.chunkImages(centreX - radius, centreZ - radius,
                                  centreX + radius + 1, centreZ + radius + 1)) {
            const uint64_t key =
                uint64_t(image.canonical.x) << 32 | image.canonical.z;
            images[key].push_back(image);
        }
    }
    const float ends[] = {std::min(18 * grassScale, grassReach),
                          std::min(50 * grassScale, grassReach),
                          std::min(120 * grassScale, grassReach),
                          grassLodDistance};
    struct DrawImage {
        double ox, oz, signX, signZ;
        bool rotate;
    };
    struct VisibleChunk {
        ChunkCoord coord;
        ChunkPlants* cache;
        std::array<DrawImage, 4> origins;
        int count;
        double distance2;
    };
    std::vector<VisibleChunk> visibleChunks;
    std::vector<size_t> pending;
    for (auto& [coord, cache] : caches) {
        if (chunkDrawn && !chunkDrawn(coord)) continue;
        const double canonicalX = double(coord.x) * Chunk::SIZE_X;
        const double canonicalZ = double(coord.z) * Chunk::SIZE_Z;
        const double oy = double(coord.y) * Chunk::SIZE_Y;
        const auto visible = [&](double ox, double oz) {
            const double dx = std::max({ox - ex, 0.0, ex - ox - Chunk::SIZE_X});
            const double dz = std::max({oz - ez, 0.0, ez - oz - Chunk::SIZE_Z});
            const double dy =
                std::max({oy - ey, 0.0, ey - oy - Chunk::SIZE_Y - tallest});
            if (dx * dx + dy * dy + dz * dz > reach * reach) return false;
            return frustum.intersects(
                AABB{float(ox - ex), float(oy - ey), float(oz - ez),
                     float(ox - ex + Chunk::SIZE_X),
                     float(oy - ey + Chunk::SIZE_Y + tallest),
                     float(oz - ez + Chunk::SIZE_Z)});
        };
        std::array<DrawImage, 4> origins{};
        int originCount = 0;
        if (!sphere) {
            const double ox = ex + wrap.deltaX(canonicalX + 8, ex) - 8;
            const double oz = wrap.wrapsZ()
                                  ? ez + wrap.deltaZ(canonicalZ + 8, ez) - 8
                                  : canonicalZ;
            origins[originCount++] = {ox, oz, 1, 1, false};
        } else {
            const uint64_t key = uint64_t(coord.x) << 32 | coord.z;
            if (const auto found = images.find(key); found != images.end())
                for (const auto& image : found->second) {
                    if (originCount >= int(origins.size())) break;
                    const bool rotate = image.turn == SurfaceTurn::Rotate180;
                    origins[originCount++] = {
                        double(image.unwrapped.x) * Chunk::SIZE_X,
                        double(image.unwrapped.z) * Chunk::SIZE_Z,
                        rotate ? -1.0 : 1.0, rotate ? -1.0 : 1.0, rotate};
                }
        }
        int count = 0;
        double nearest = std::numeric_limits<double>::max();
        for (int i = 0; i < originCount; ++i) {
            const auto& image = origins[size_t(i)];
            if (!visible(image.ox, image.oz)) continue;
            const double dx = image.ox + Chunk::SIZE_X * .5 - ex;
            const double dz = image.oz + Chunk::SIZE_Z * .5 - ez;
            nearest = std::min(nearest, dx * dx + dz * dz);
            origins[size_t(count++)] = image;
        }
        if (!count) continue;
        if (!cache.valid) pending.push_back(visibleChunks.size());
        visibleChunks.push_back({coord, &cache, origins, count, nearest});
    }

    // Streaming can dirty the entire view every frame. Refresh new chunks
    // first, then the oldest snapshots, continuing to draw deferred ones.
    // Finish all mutations before taking pointers into the plant vectors.
    const size_t limit =
        std::min<size_t>(pending.size(), ChunkRebuildsPerFrame);
    std::partial_sort(pending.begin(), pending.begin() + limit, pending.end(),
                      [&](size_t a, size_t b) {
                          const auto& lhs = visibleChunks[a];
                          const auto& rhs = visibleChunks[b];
                          if (lhs.cache->lastRefresh != rhs.cache->lastRefresh)
                              return lhs.cache->lastRefresh <
                                     rhs.cache->lastRefresh;
                          return lhs.distance2 < rhs.distance2;
                      });
    for (size_t i = 0; i < limit; ++i) {
        auto& entry = visibleChunks[pending[i]];
        rebuild(entry.coord, *entry.cache, today);
        entry.cache->lastRefresh = ++refreshSerial;
    }
    for (const auto& entry : visibleChunks) {
        const auto& cache = *entry.cache;
        const double canonicalX = double(entry.coord.x) * Chunk::SIZE_X;
        const double canonicalZ = double(entry.coord.z) * Chunk::SIZE_Z;
        for (int i = 0; i < entry.count; ++i) {
            const auto& image = entry.origins[size_t(i)];
            // Identity images add the signed origin offset; Rotate180
            // reflects the local offset about the square's centre.
            const double shiftX = image.rotate
                                      ? image.ox + Chunk::SIZE_X + canonicalX
                                      : image.ox - canonicalX;
            const double shiftZ = image.rotate
                                      ? image.oz + Chunk::SIZE_Z + canonicalZ
                                      : image.oz - canonicalZ;
            for (const auto& plant : cache.plants) {
                const double px = image.signX * plant.x + shiftX - ex,
                             py = plant.y - ey,
                             pz = image.signZ * plant.z + shiftZ - ez;
                if (px * px + py * py + pz * pz > plant.fade * plant.fade)
                    continue;
                if (plant.mesh & grass::MeshFlag) {
                    const float d =
                        float(std::sqrt(px * px + py * py + pz * pz));
                    for (unsigned band = 0; band < 3; ++band) {
                        if (d > ends[band] + 1 ||
                            (band && d < .8f * ends[band - 1] - 1))
                            continue;
                        groups[plant.mesh | (band << 24)].push_back(
                            {&plant, image.signX, shiftX, image.signZ, shiftZ,
                             image.rotate});
                    }
                    continue;
                }
                groups[plant.mesh].push_back({&plant, image.signX, shiftX,
                                              image.signZ, shiftZ,
                                              image.rotate});
            }
        }
    }
    // Far-field standing grass: clumps sampled on the terrain LOD patches.
    // They use the grass program's band-3 mesh, scaled to the clump cell,
    // fading in over the detailed blades' fade-out and out at the preset's
    // grassLodDistance.
    std::vector<Plant> farPlants;
    if (terrainLod && !chunks.floraSpecies().grass().empty()) {
        const float fadeIn = ends[2];
        const float fadeOut = grassLodDistance;
        const float fadeInCut = .8f * fadeIn;
        terrainLod->forEachDrawnGrass(
            [&](const TerrainLod::Patch& patch,
                const std::vector<TerrainLod::GrassClump>& clumps,
                double imageX, double imageZ, bool rotate) {
                const float scale =
                    float(std::min(patch.size(), patch.zExtent())) /
                    float(TerrainLod::GrassCells);
                if (scale <= 0) return;
                const int farVariant = scale <= 4.f     ? 0
                                       : scale <= 8.f   ? 1
                                       : scale <= 16.f  ? 2
                                       : scale <= 32.f  ? 3
                                       : scale <= 64.f  ? 4
                                       : scale <= 128.f ? 5
                                                        : 6;
                const double sizeX = patch.size(), sizeZ = patch.zExtent();
                for (const auto& c : clumps) {
                    const double lx = rotate ? sizeX - c.x : c.x;
                    const double lz = rotate ? sizeZ - c.z : c.z;
                    const double wx = imageX + lx, wz = imageZ + lz;
                    const double dx = wx - ex, dy = c.y - ey, dz = wz - ez;
                    const double d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 > double(fadeOut) * fadeOut ||
                        d2 < double(fadeInCut) * fadeInCut)
                        continue;
                    const float half = scale * .5f;
                    if (!frustum.intersects(
                            AABB{float(dx - half), float(dy), float(dz - half),
                                 float(dx + half), float(dy + 1.f + c.height),
                                 float(dz + half)}))
                        continue;
                    const auto sky = foliage_light::coarseSample(
                        chunks, skyMap, wx, c.y + 1.f + c.height * .5f, wz);
                    Plant plant{};
                    plant.mesh = grass::MeshFlag | (uint32_t(c.species) << 16) |
                                 (uint32_t(c.variant) << 8) | (3u << 24) |
                                 (uint32_t(farVariant) << 27);
                    plant.x = wx;
                    plant.y = c.y;
                    plant.z = wz;
                    plant.fade = fadeOut;
                    const float block =
                        foliage_light::pack(0, 0, foliage_light::White);
                    const float data[12] = {
                        scale,       c.height,
                        c.coverage,  float(c.seed) / 65536.f,
                        sky.diffuse, c.r,
                        c.g,         c.b,
                        0,           sky.direct,
                        block,       fadeOut};
                    std::copy(std::begin(data), std::end(data), plant.data);
                    plant.diffuse = sky.diffuse;
                    farPlants.push_back(plant);
                }
            });
        for (const auto& plant : farPlants)
            groups[plant.mesh].push_back({&plant, 1, 0, 1, 0, false});
    }
    std::vector<ShaderProperty*> base{&albedo, &normals, &eyeUniform, &params,
                                      &water};
    lights.appendUniforms(base, LightRenderer::Program::Block);
    // foliage.vert reconstructs the signed world position from this for the
    // wind phase and the per-vertex local sun. surfaceEye's repeat phase is
    // wrong here: on a sphere it evaluated the sun at the atlas corner, so
    // plants stayed in daylight through a local night.
    eyeUniform.setVec4({float(ex), float(ey), float(ez), camera.viewDistance});
    params.setVec4({float(std::fmod(now, 3600.0)), 1, 0, 0});
    int builds = MeshBuildsPerFrame;
    for (const auto& [key, plants] : groups) {
        const auto* entry = mesh(key, builds);
        if (!entry) continue;
        const bool grassDraw = key & grass::MeshFlag;
        const int stride = grassDraw ? 64 : InstanceStride;
        const auto count =
            bgfx::getAvailInstanceDataBuffer(uint32_t(plants.size()), stride);
        if (!count) break;
        auto& buffer = instances.emplace_back();
        bgfx::allocInstanceDataBuffer(&buffer, count, stride);
        for (uint32_t i = 0; i < count; ++i) {
            const auto& in = plants[i];
            auto* v =
                reinterpret_cast<float*>(buffer.data + size_t(i) * stride);
            v[0] = float(in.signX * in.plant->x + in.shiftX - ex);
            v[1] = float(in.plant->y - ey);
            v[2] = float(in.signZ * in.plant->z + in.shiftZ - ez);
            std::copy(in.plant->data, in.plant->data + 12, v + 3);
            // A rotated image turns instanced yaw (data[0] lands at v[3]).
            if (grassDraw) {
                if (in.rotate) v[3] = -1;
                const int band = int((key >> 24) & 7);
                v[14] = ends[band];
                v[15] = band ? ends[band - 1] : 0;
                uploaded += stride;
                triangles += entry->cpu.indices.size() / 3;
                continue;
            }
            if (in.rotate) v[3] += 3.14159265358979323846f;
            v[15] = 0;
            v[16] = in.plant->diffuse;
            v[17] = v[18] = v[19] = 0;
        }
        auto uniforms = base;
        if (grassDraw) {
            uniforms.push_back(&contact);
            uniforms.push_back(&body);
        }
        target.drawInstanced(
            entry->gpu.get(), grassDraw ? &grassShader : &shader,
            std::move(uniforms), true, relativeTransform(camera, ex, ey, ez),
            DrawLayer::GAME, &buffer);
        drawn += count;
        ++calls;
    }
    drawBillboards(target, camera, frustum, base, ex, ey, ez, today);
    cpuMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started)
                .count();
    ANYM_PROFILE_PLOT("Flora/Drawn plants", int64_t(drawn));
    ANYM_PROFILE_PLOT("Flora/Drawn billboards", int64_t(billboardsDrawn));
    ANYM_PROFILE_PLOT("Flora/Draw calls", int64_t(calls));
    ANYM_PROFILE_PLOT("Flora/CPU ms", cpuMs);
}
