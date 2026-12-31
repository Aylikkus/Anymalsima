#include "world/trees/tree_renderer.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <tuple>
#include <unordered_set>

#include "core/profiling.hpp"
#include "items/ground_cover.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/flora/foliage_light.hpp"
#include "world/generation/ground_cover_climate.hpp"
#include "world/lighting/sun_shadows.hpp"
#include "world/trees/tree_wood_lod.hpp"

namespace {
const std::string CrownShadow = "crown_shadow";

// Crown mesh jobs started per frame, and running at once (a forest needs
// only a few dozen shared meshes; a massive crown takes tens of ms).
constexpr int MeshBuildsPerFrame = 8;
constexpr size_t MaxMeshJobs = 8;
// Tree list refresh, frames (also when the eye changes chunk column).
constexpr uint64_t GatherInterval = 120;
// Meshes unused this many frames are released.
constexpr uint64_t MeshLifetime = 600;
constexpr Color3 BareGround{0.40f, 0.32f, 0.22f};
constexpr float QuarterTurn = 1.57079632679f;

struct RegionCandidate {
    double distance = 0;  // tile distance from the eye to the region centre
    Vec2u region{};
};

// Canonical regions whose trees can reach `range`, nearest first. A sphere
// canonicalizes the signed ring through the joint seam rule, so the region
// on the other side of an atlas seam is the rotated partner rather than the
// independently X/Z-wrapped coordinate. The latter made crowns and
// billboards disappear beside a seam while their wood blocks stayed drawn.
std::vector<RegionCandidate> visibleRegions(const SurfaceTopology& topology,
                                            const WorldWrap& wrap, double eyeX,
                                            double eyeZ, double range,
                                            int widthRegions, int heightRegions,
                                            int tiles) {
    std::vector<RegionCandidate> all;
    const int64_t reach = int64_t(std::ceil(range / tiles)) + 1;
    const double slack = tiles * 0.71;
    if (topology.isSphere()) {
        const int64_t ex = int64_t(std::floor(eyeX / tiles));
        const int64_t ez = int64_t(std::floor(eyeZ / tiles));
        for (int64_t dz = -reach; dz <= reach; ++dz)
            for (int64_t dx = -reach; dx <= reach; ++dx) {
                const int64_t sx = ex + dx, sz = ez + dz;
                const RegionImage image = topology.canonicalRegion(sx, sz);
                const Vec2u q{unsigned(image.canonicalX),
                              unsigned(image.canonicalZ)};
                const double cx = (double(sx) + 0.5) * tiles - eyeX;
                const double cz = (double(sz) + 0.5) * tiles - eyeZ;
                all.push_back({std::sqrt(cx * cx + cz * cz), q});
            }
    } else {
        const int64_t ex = int64_t(
            std::floor((wrap.enabled() ? wrap.wrapX(eyeX) : eyeX) / tiles));
        const int64_t ez = int64_t(std::floor(eyeZ / tiles));
        for (int64_t dz = -reach; dz <= reach; ++dz)
            for (int64_t dx = -reach; dx <= reach; ++dx) {
                int64_t rz = ez + dz;
                int64_t rx = ex + dx;
                if (wrap.wrapsZ())
                    rz = wrap.wrapRegionZ(rz);
                else if (rz < 0 || rz >= heightRegions)
                    continue;
                if (wrap.enabled())
                    rx = wrap.wrapRegion(rx);
                else if (rx < 0 || rx >= widthRegions)
                    continue;
                const double cx = wrap.deltaX((rx + 0.5) * tiles, eyeX);
                const double cz = wrap.wrapsZ()
                                      ? wrap.deltaZ((rz + 0.5) * tiles, eyeZ)
                                      : (rz + 0.5) * tiles - eyeZ;
                all.push_back({std::sqrt(cx * cx + cz * cz),
                               Vec2u{unsigned(rx), unsigned(rz)}});
            }
    }
    // One entry per canonical region, at its nearest signed image. Sorting
    // first matters on a sphere: the orbifold covering can name the same
    // canonical region at more than one nearby signed position.
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
        return std::tie(a.distance, a.region.x, a.region.y) <
               std::tie(b.distance, b.region.x, b.region.y);
    });
    std::vector<RegionCandidate> out;
    std::unordered_set<Vec2u> seen;
    for (const auto& candidate : all) {
        if (candidate.distance - slack > range) continue;
        if (!seen.insert(candidate.region).second) continue;
        out.push_back(candidate);
    }
    return out;
}
}  // namespace

TreeRenderer::TreeRenderer(ChunkManager& chunks, const IAssets& assets,
                           const World& world, IRenderer& renderer,
                           ThreadPool& pool, int chunkRadius)
    : chunks(chunks),
      assets(assets),
      world(world),
      renderer(renderer),
      pool(pool),
      chunkRadius(chunkRadius) {
    albedo.initTexture("u_texture_array", 0, assets.getFoliageAlbedoArray());
    normals.initTexture("u_normal_array", 1, assets.getFoliageNormalArray());
    eyeUniform.initVec4("u_world_eye", {0, 0, 0, 4096});
    params.initVec4("u_foliage", {0, 1, 1, 0});
}

TreeRenderer::TreeDraw TreeRenderer::describe(const TreeInstancePtr& tree) {
    TreeDraw draw{tree, 1, 0, 0, 0, BareGround};
    const auto& k = *tree->skeleton;
    const auto& a = tree->anchor;
    // Sky light from the crown and above it. Sample lamp light separately
    // near the ground and through the crown.
    const int height = std::max(2, int(std::ceil(k.boundsMax.y)));
    const int crownLow = a.y + 1 + std::max(2, int(k.height * 0.4f));
    const int crownHigh = a.y + 1 + height;
    const int ring = int(k.crownRadius * 0.6f + k.trunkRadius) + 1;
    const int near = int(k.trunkRadius) + 1;
    float sun = 0, diffuse = 0, blockBase = 0, blockCrown = 0;
    bool sampledSky = false;
    // Colour of the brightest block light sampled (one per tree).
    int brightest = 0;
    std::array<int, 3> brightestAt{};
    const auto sample = [&](int y, int r, float& block, bool sky) {
        for (const auto [dx, dz] :
             {std::pair{r, 0}, std::pair{-r, 0}, std::pair{0, r},
              std::pair{0, -r}, std::pair{r, r}, std::pair{-r, r},
              std::pair{r, -r}, std::pair{-r, -r}}) {
            const Tile* t = chunks.tileAt(a.x + dx, y, a.z + dz);
            if (t && !t->isAir()) continue;
            if (sky) {
                const auto sample = foliage_light::sampleSky(
                    chunks, skyMap, a.x + dx, y, a.z + dz);
                sun = std::max(sun, sample.direct);
                diffuse = std::max(diffuse, sample.diffuse);
                sampledSky = true;
            }
            if (!t) continue;
            const int level = t->lightLevel.artificial_light;
            block = std::max(block, level / 15.f);
            if (level > brightest) {
                brightest = level;
                brightestAt = {a.x + dx, y, a.z + dz};
            }
        }
    };
    for (int y = a.y + 1; y <= a.y + 3; ++y) sample(y, near, blockBase, false);
    for (const int y : {crownLow, (crownLow + crownHigh) / 2, crownHigh})
        sample(y, ring, blockCrown, true);
    sample(crownHigh + 1, ring, blockCrown, true);
    if (sampledSky) {
        draw.sun = sun;
        draw.diffuse = diffuse;
    }
    draw.blockBase = blockBase;
    draw.blockCrown = blockCrown;
    if (brightest > 0)
        draw.blockChroma = foliage_light::at(chunks, blockLight, brightestAt[0],
                                             brightestAt[1], brightestAt[2]);
    // Ground colour under the tree: its cover's climate tint.
    if (const Tile* ground = chunks.tileAt(a.x, a.y, a.z);
        ground && ground->cover && assets.hasStorage<GroundCover>()) {
        const auto& covers = assets.getStorage<GroundCover>();
        if (ground->cover <= covers.items.size()) {
            const auto [h, t] =
                ground_cover_climate::at(world, a.x + 0.5, a.z + 0.5);
            const auto tint = covers.get(ground->cover).tint_gradient.at(h, t);
            const float d = ground->coverDensity() / 15.f;
            draw.ground = {BareGround.r + (tint.r - BareGround.r) * d,
                           BareGround.g + (tint.g - BareGround.g) * d,
                           BareGround.b + (tint.b - BareGround.b) * d};
        }
    }
    return draw;
}

void TreeRenderer::gather(double eyeX, double eyeZ, double viewDistance) {
    const auto wrap = chunks.wrap();
    const auto topology = chunks.topology();
    const bool sphere = world.isSphere();
    std::unordered_map<uint64_t, TreeDraw> next;
    const auto add = [&](const TreeInstancePtr& tree, double range) {
        double dx = 0, dz = 0;
        if (sphere) {
            // Nearest signed image of the tree: across an atlas seam this
            // is the rotated partner, not the independently X/Z-wrapped
            // canonical point.
            const PointImage image = topology.nearestPointImage(
                tree->anchor.x + 0.5, tree->anchor.z + 0.5, eyeX, eyeZ);
            dx = image.x - eyeX;
            dz = image.z - eyeZ;
        } else {
            dx = wrap.deltaX(tree->anchor.x + 0.5, eyeX);
            dz = wrap.wrapsZ() ? wrap.deltaZ(tree->anchor.z + 0.5, eyeZ)
                               : tree->anchor.z + 0.5 - eyeZ;
        }
        const auto* rule = chunks.treeSpecies().find(tree->species);
        const double reach = range + (rule ? rule->species.extent() : 0);
        if (dx * dx + dz * dz > reach * reach) return;
        auto draw = TreeDraw{tree, 1, 0, 0, 0, BareGround};
        // Near trees also sample local lamps and ground colour.
        if (dx * dx + dz * dz < double(FadeEnd + 48) * (FadeEnd + 48)) {
            draw = describe(tree);
        } else {
            const auto sample = foliage_light::sampleSky(
                chunks, skyMap,
                tree->anchor.x + int(tree->skeleton->trunkRadius) + 1,
                tree->anchor.y + 1 + int(tree->skeleton->height * 0.75f),
                tree->anchor.z);
            draw.sun = sample.direct;
            draw.diffuse = sample.diffuse;
        }
        next.insert_or_assign(tree->key, draw);
    };
    chunks.forEachTree([&](const TreeInstancePtr& t) { add(t, DistantEnd); });
    // Every region whose trees can reach DistantEnd needs its set, built
    // or not by chunk loading.
    const int tiles = TerrainTuning::RegionX;
    const double range = DistantEnd + chunks.treeSpecies().maxExtent();
    const auto wanted =
        visibleRegions(topology, wrap, eyeX, eyeZ, range, wrap.regions(),
                       chunks.worldHeightRegions(), tiles);
    std::vector<Vec2u> regions;
    regions.reserve(wanted.size());
    for (const auto& candidate : wanted) regions.push_back(candidate.region);
    chunks.wantTreeSets(regions);
    for (const auto& t : chunks.landmarkTrees(eyeX, eyeZ, viewDistance))
        add(t, viewDistance);
    trees = std::move(next);
}

bool TreeRenderer::woodPending(const TreeInstance& tree) const {
    if (tree.wood.empty() || !tree.skeleton || !tree.skeleton->formsWood())
        return false;
    const auto wrap = chunks.wrap();
    const auto& b = tree.wood;
    for (int cy = std::max(0, b.y0 / Chunk::SIZE_Y);
         cy <= (b.y1 - 1) / Chunk::SIZE_Y && cy < Y_CHUNKS; ++cy)
        for (int cz = std::max(0, b.z0 / Chunk::SIZE_Z);
             cz <= (b.z1 - 1) / Chunk::SIZE_Z; ++cz)
            for (int cx = int(std::floor(double(b.x0) / Chunk::SIZE_X));
                 cx <= int(std::floor(double(b.x1 - 1) / Chunk::SIZE_X));
                 ++cx) {
                const int64_t x = wrap.enabled() ? wrap.wrapChunk(cx) : cx;
                if (x < 0) continue;
                const ChunkCoord c{unsigned(x), unsigned(cy), unsigned(cz)};
                if (chunkDrawn ? !chunkDrawn(c) : !chunks.hasUploadedMesh(c))
                    return true;
            }
    return false;
}

std::vector<structure_voxels::SourcePtr> TreeRenderer::landmarkVoxels(
    double today, bool quantizeAge) const {
    std::vector<structure_voxels::SourcePtr> out;
    const auto& table = chunks.treeSpecies();
    for (const auto& [key, draw] : trees) {
        const auto& tree = *draw.tree;
        const auto* rule = table.find(tree.species);
        if (!rule || !rule->landmark || !rule->woodBlock || !tree.skeleton)
            continue;
        const float age = tree.woodAgeForDay(today);
        if (age <= 0) continue;
        // Growth steps of the crown meshes: the proxies are rebuilt a few
        // dozen times over the tree's maturity, not every day, and never
        // for a day before the latest cut's regrowth or settling.
        const auto& k = *tree.skeleton;
        const float woodAge =
            quantizeAge ? tree_foliage::bucketAge(
                              tree_foliage::bucket(age, k.matureAge(),
                                                   k.growthPhaseStart()),
                              k.matureAge(), k.growthPhaseStart())
                        : age;
        if (woodAge > 0)
            out.push_back(tree_wood_lod::voxels(
                {draw.tree, woodAge, rule->woodBlock, rule->innerWoodBlock,
                 rule->woodShell()}));
    }
    return out;
}

void TreeRenderer::gatherBillboards(double eyeX, double eyeZ, double range) {
    const auto wrap = chunks.wrap();
    const int tiles = TerrainTuning::RegionX;
    const auto order =
        visibleRegions(chunks.topology(), wrap, eyeX, eyeZ, range,
                       wrap.regions(), chunks.worldHeightRegions(), tiles);
    billboardRegions.clear();
    std::vector<Vec2u> wishes;
    for (const auto& candidate : order) {
        const Vec2u region = candidate.region;
        const double d = candidate.distance;
        // Inside 0.8 DistantEnd only meshes show (once the region's tree set
        // is built); beyond the range none.
        if (d + tiles * 0.71 < DistantEnd * 0.8 && chunks.hasTreeSet(region))
            continue;
        const auto set = chunks.billboards(region);
        if (!set) wishes.push_back(region);
        if (!set || set->empty()) continue;
        BillboardRegion r{region, set, INFINITY, -INFINITY,
                          !chunks.hasTreeSet(region)};
        for (const auto& b : *set) {
            r.low = std::min(r.low, b.y);
            r.high = std::max(r.high, b.y + b.height * 2);
        }
        billboardRegions.push_back(std::move(r));
    }
    chunks.wantBillboards(std::move(wishes));
    chunks.releaseBillboards(eyeX, eyeZ, range + 2 * tiles);
}

TreeRenderer::~TreeRenderer() {
    for (auto& [key, entry] : meshes)
        if (entry.job) entry.job->wait();
    for (auto& [id, entry] : fallMeshes)
        if (entry.job) entry.job->wait();
}

const TreeRenderer::BillboardEntry* TreeRenderer::billboardMesh(
    uint8_t species) {
    if (const auto it = billboardMeshes.find(species);
        it != billboardMeshes.end())
        return it->second.cpu.empty() ? nullptr : &it->second;
    auto& entry = billboardMeshes[species];
    const auto& table = chunks.treeSpecies();
    const auto* rule = table.find(species);
    const auto shape = table.variant(species, 0, 0);
    if (!rule || !shape || !assets.hasStorage<FoliageMaterial>())
        return nullptr;
    entry.cpu = tree_foliage::buildBillboard(
        *shape, rule->species, assets.getStorage<FoliageMaterial>());
    if (entry.cpu.empty()) return nullptr;
    entry.gpu.initStatic(&renderer, entry.cpu.vertices.data(),
                         entry.cpu.vertices.size(), entry.cpu.indices.data(),
                         entry.cpu.indices.size());
    return &entry;
}

void TreeRenderer::drawBillboards(RenderTarget& target, const Camera& camera,
                                  const Frustum& frustum,
                                  const std::vector<ShaderProperty*>& base,
                                  double ex, double ey, double ez,
                                  double today) {
    billboardsDrawn = 0;
    billboardCandidatesCount = 0;
    billboardBytes = 0;
    const auto packStart = std::chrono::steady_clock::now();
    const auto wrap = chunks.wrap();
    const bool sphere = world.isSphere();
    const SurfaceTopology topology = chunks.topology();
    const double end = std::min<double>(BillboardEnd, camera.viewDistance);
    const double tiles = TerrainTuning::RegionX;
    std::unordered_map<uint8_t, std::vector<float>> groups;
    const auto coarseSky = skyMap ? skyMap->skyOcclusion() : nullptr;
    const auto coarseDiffuseMap = skyMap ? skyMap->skyDiffuse() : nullptr;
    for (const auto& r : billboardRegions) {
        double x0 = ex + wrap.deltaX(r.region.x * tiles, ex);
        double z0 =
            wrap.wrapsZ()
                ? ez + wrap.deltaZ(r.region.y * tiles + tiles * 0.5, ez) -
                      tiles * 0.5
                : r.region.y * tiles;
        bool turn = false;
        if (sphere) {
            const RegionImage image =
                topology.nearestRegionImage({int(r.region.x), int(r.region.y)},
                                            int64_t(std::floor(ex / tiles)),
                                            int64_t(std::floor(ez / tiles)));
            x0 = double(image.unwrappedX) * tiles;
            z0 = double(image.unwrappedZ) * tiles;
            turn = image.turn == SurfaceTurn::Rotate180;
        }
        const double cx = x0 + tiles * 0.5 - ex, cz = z0 + tiles * 0.5 - ez;
        const double d = std::sqrt(cx * cx + cz * cz);
        if (d - tiles * 0.71 > end) continue;
        if (!frustum.intersects(
                AABB{float(x0 - ex - 32), float(r.low - ey),
                     float(z0 - ez - 32), float(x0 - ex + tiles + 32),
                     float(r.high - ey), float(z0 - ez + tiles + 32)}))
            continue;
        // Farther regions keep an even share of their trees (the set is
        // sorted by hash), scaled up so the forest keeps its cover.
        const double share = std::clamp(
            std::pow(DistantEnd / std::max(d, double(DistantEnd)), 2), 0.1,
            1.0);
        const size_t count = size_t(std::ceil(share * double(r.set->size())));
        const float boost = float(std::min(1.8, 1 / std::sqrt(share)));
        const double sign = turn ? -1.0 : 1.0;
        const double shift =
            turn ? x0 + tiles + r.region.x * tiles : x0 - r.region.x * tiles;
        const double shiftZ =
            turn ? z0 + tiles + r.region.y * tiles : z0 - r.region.y * tiles;
        for (size_t i = 0; i < count; ++i) {
            const auto& b = (*r.set)[i];
            const double age =
                (today - b.birthDay) * soil_quality::growthRate(b.soilQuality);
            if (age <= 0 || age >= b.lifespan) continue;
            const double x = std::clamp(age / b.maturity, 0.0, 1.0);
            const float g = float(1 - std::pow(1 - x, double(b.curve)));
            if (g < 0.2f) continue;
            auto& out = groups[b.species];
            const float crown = b.crown * g * boost;
            const float h = b.height * g * std::sqrt(boost);
            const float sun =
                coarseSky
                    ? (sphere
                           ? foliage_light::coarseSky(*coarseSky, topology, b.x,
                                                      b.y + h * .75f, b.z)
                           : foliage_light::coarseSky(*coarseSky, wrap, b.x,
                                                      b.y + h * .75f, b.z))
                    : 1.f;
            const float diffuse =
                coarseDiffuseMap ? (sphere ? foliage_light::coarseDiffuse(
                                                 *coarseDiffuseMap, topology,
                                                 b.x, b.y + h * .75f, b.z)
                                           : foliage_light::coarseDiffuse(
                                                 *coarseDiffuseMap, wrap, b.x,
                                                 b.y + h * .75f, b.z))
                                 : 0.f;
            const float data[20] = {
                float(sign * b.x + shift - ex),
                float(b.y - ey),
                float(sign * b.z + shiftZ - ez),
                float(b.hash & 0xFFFF) / 65536.f * 6.2831853f +
                    (turn ? 3.14159265358979323846f : 0.f),
                crown,
                h,
                crown,
                float(b.hash >> 16) / 65536.f,
                BareGround.r,
                BareGround.g,
                BareGround.b,
                0,
                sun,
                foliage_light::pack(0, 0, foliage_light::White),
                float(end),
                r.fallback ? 0.f : DistantEnd,
                diffuse,
                0,
                0,
                0};
            out.insert(out.end(), std::begin(data), std::end(data));
        }
    }
    for (const auto& [species, data] : groups)
        billboardCandidatesCount += data.size() / 20;
    billboardPackMs = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - packStart)
                          .count();
    for (const auto& [species, data] : groups) {
        const auto* entry = billboardMesh(species);
        if (!entry) continue;
        const uint32_t wanted = uint32_t(data.size() / 20);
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
        billboardBytes += size_t(count) * InstanceStride;
        ++calls;
    }
}

const TreeRenderer::MeshEntry* TreeRenderer::mesh(uint64_t key,
                                                  const TreeInstance& tree,
                                                  int bucket,
                                                  tree_foliage::Detail detail,
                                                  bool bare, int& starts) {
    if (auto it = meshes.find(key); it != meshes.end()) {
        auto& entry = it->second;
        entry.lastUsed = frame;
        return entry.ready() ? &entry : nullptr;
    }
    if (starts <= 0 || building.size() >= MaxMeshJobs) return nullptr;
    const auto& table = chunks.treeSpecies();
    const auto* rule = table.find(tree.species);
    auto& entry = meshes[key];
    entry.lastUsed = frame;
    entry.detail = detail;
    if (!rule || !assets.hasStorage<FoliageMaterial>()) return nullptr;
    // Shared shapes are meshed unturned; the instance yaw turns them.
    const auto skeleton = tree.variant >= 0
                              ? table.variant(tree.species, tree.variant, 0)
                              : tree.skeleton;
    if (!skeleton) return nullptr;
    --starts;
    building.push_back(key);
    // The species table and materials outlive the renderer, which waits
    // for its jobs.
    entry.job = pool.submit_task(
        [skeleton, species = &rule->species,
         materials = &assets.getStorage<FoliageMaterial>(), bucket, detail,
         bare] {
            ANYM_PROFILE_ZONE_NAMED("Worker/Tree crown mesh");
            return tree_foliage::buildParts(
                *skeleton, *species, *materials,
                tree_foliage::bucketAge(bucket, skeleton->matureAge(),
                                        skeleton->growthPhaseStart()),
                detail, bare);
        },
        BS::pr::high);
    return nullptr;
}

void TreeRenderer::collectMeshes() {
    using namespace std::chrono_literals;
    std::erase_if(building, [&](uint64_t key) {
        const auto it = meshes.find(key);
        if (it == meshes.end() || !it->second.job) return true;
        auto& entry = it->second;
        if (entry.job->wait_for(0s) != std::future_status::ready) return false;
        try {
            entry.cpu = entry.job->get();
        } catch (const std::exception&) {
            entry.cpu.clear();
        }
        entry.job.reset();
        entry.built = true;
        for (const auto& part : entry.cpu) {
            if (part.empty()) continue;
            entry.gpu.emplace_back().initStatic(
                &renderer, part.vertices.data(), part.vertices.size(),
                part.indices.data(), part.indices.size());
        }
        return true;
    });
}

void TreeRenderer::render(RenderTarget& target, const Camera& camera,
                          const Frustum& frustum, LightRenderer& lights,
                          double now, double today, ShaderProperty& water) {
    ANYM_PROFILE_ZONE_NAMED("Trees/Render");
    const auto started = std::chrono::steady_clock::now();
    ++frame;
    drawn = calls = 0;
    instances.clear();
    collectMeshes();
    if (chunks.treeSpecies().empty() ||
        !bgfx::isValid(assets.getFoliageAlbedoArray())) {
        cpuMs = 0;
        return;
    }
    const auto [ex, ey, ez] = camera.eyeD();
    const WorldWrap wrap = chunks.wrap();
    const SurfaceTopology& renderTopology = chunks.topology();
    const ChunkImage eyeChunk = renderTopology.canonicalChunk(
        int64_t(std::floor(ex / Chunk::SIZE_X)), 0,
        int64_t(std::floor(ez / Chunk::SIZE_Z)));
    const int ecx = int(eyeChunk.canonical.x), ecz = int(eyeChunk.canonical.z);
    const uint64_t skyVersion = skyMap ? skyMap->occlusionVersion() : 0;
    if (ecx != gatheredX || ecz != gatheredZ ||
        frame - gatheredFrame >= GatherInterval ||
        chunks.treeRevision() != gatheredRevision ||
        skyVersion != gatheredSkyVersion ||
        (chunks.treeSetsRevision() != gatheredSets &&
         frame - gatheredFrame >= 10)) {
        gatheredRevision = chunks.treeRevision();
        gatheredSets = chunks.treeSetsRevision();
        gatheredSkyVersion = skyVersion;
        gather(ex, ez, camera.viewDistance);
        billboardsGathered = 0;  // with the trees, below
        gatheredX = ecx;
        gatheredZ = ecz;
        gatheredFrame = frame;
    }
    // Billboard sets arrive in the background: pick them up (at most every
    // 10 frames).
    if (billboardsGathered == 0 ||
        (chunks.billboardRevision() != billboardsRevision &&
         frame - billboardsGathered >= 10)) {
        billboardsRevision = chunks.billboardRevision();
        billboardsGathered = frame;
        gatherBillboards(ex, ez,
                         std::min<double>(BillboardEnd, camera.viewDistance));
    }
    // Wood blocks are drawn for chunks around the camera target (the
    // detailed chunks); trees anchored outside them are drawn whole as
    // distant meshes.
    const bool sphere = world.isSphere();
    const SurfaceTopology topology = chunks.topology();
    const int tcx = int(std::floor(camera.position.x / Chunk::SIZE_X)),
              tcz = int(std::floor(camera.position.z / Chunk::SIZE_Z));
    const auto detailed = [&](const TreeAnchor& a) {
        int64_t dx = 0, dz = 0;
        if (sphere) {
            const ChunkImage image =
                topology.nearestChunkImage({unsigned(a.x / Chunk::SIZE_X), 0,
                                            unsigned(a.z / Chunk::SIZE_Z)},
                                           tcx, tcz);
            dx = image.unwrapped.x - tcx;
            dz = image.unwrapped.z - tcz;
        } else {
            dx = wrap.enabled() ? wrap.deltaChunk(a.x / Chunk::SIZE_X, tcx)
                                : int64_t(a.x / Chunk::SIZE_X) - tcx;
            dz = wrap.wrapsZ() ? wrap.deltaChunkZ(a.z / Chunk::SIZE_Z, tcz)
                               : int64_t(a.z / Chunk::SIZE_Z) - tcz;
        }
        return std::abs(dx) <= chunkRadius && std::abs(dz) <= chunkRadius;
    };

    struct Instance {
        const TreeDraw* draw;
        double x, y, z;  // anchor point, nearest copy
        float yaw, wither, fade;
        bool turn = false;  // Rotate180 image: adds pi to the instance yaw
    };
    // Instances by the mesh they draw: their own when built, else the one
    // last drawn for the tree (a cut, a growth step or a detail change
    // never blinks a crown out while its next mesh builds).
    std::unordered_map<uint64_t, std::vector<Instance>> groups;
    std::unordered_map<uint64_t, const MeshEntry*> resolved;
    // Keep off-camera trees when they project into a sun map. Reuse each
    // instance buffer across all views that intersect its mesh group.
    struct Views {
        bool camera = false;
        unsigned shadows = 0;
    };
    std::unordered_map<uint64_t, Views> views;
    const auto& faces = lights.sunlight().faces;
    int starts = MeshBuildsPerFrame;
    for (const auto& [key, draw] : trees) {
        const auto& tree = *draw.tree;
        const auto& k = *tree.skeleton;
        const float age = tree.growthAge(today);
        if (age <= 0) continue;
        const double x = ex + wrap.deltaX(tree.anchor.x + 0.5, ex);
        const double shift = x - (tree.anchor.x + 0.5);
        const double z = wrap.wrapsZ()
                             ? ez + wrap.deltaZ(tree.anchor.z + 0.5, ez)
                             : tree.anchor.z + 0.5;
        const double shiftZ = z - (tree.anchor.z + 0.5);
        bool turn = false;
        double drawX = x, drawZ = z;
        if (sphere) {
            const PointImage image = topology.nearestPointImage(
                tree.anchor.x + 0.5, tree.anchor.z + 0.5, ex, ez);
            drawX = image.x;
            drawZ = image.z;
            turn = image.turn == SurfaceTurn::Rotate180;
        }
        const double drawShift = drawX - (tree.anchor.x + 0.5);
        const double drawShiftZ = drawZ - (tree.anchor.z + 0.5);
        const auto& b = tree.bounds;
        // A Rotate180 image mirrors the crown about the block centre; the
        // instance is turned about its anchor instead, so widen the cull box
        // by the larger horizontal extent.
        const double pad = turn ? std::max(b.x1 - b.x0, b.z1 - b.z0) : 0.0;
        const double nx =
            std::clamp(ex, b.x0 + drawShift - pad, b.x1 + drawShift + pad);
        const double ny = std::clamp(ey, double(b.y0), double(b.y1));
        const double nz =
            std::clamp(ez, b.z0 + drawShiftZ - pad, b.z1 + drawShiftZ + pad);
        const double near2 = (nx - ex) * (nx - ex) + (ny - ey) * (ny - ey) +
                             (nz - ez) * (nz - ez);
        const bool near = detailed(tree.anchor);
        const auto* rule = chunks.treeSpecies().find(tree.species);
        // Detailed trees keep their crowns as long as their wood blocks
        // show (the camera target may be far from the eye).
        const float fade =
            rule && rule->landmark ? camera.viewDistance : DistantEnd;
        if (near2 > double(fade) * fade) continue;
        const AABB bounds{float(b.x0 + drawShift - pad - ex),
                          float(b.y0 - ey),
                          float(b.z0 + drawShiftZ - pad - ez),
                          float(b.x1 + drawShift + pad - ex),
                          float(b.y1 - ey),
                          float(b.z1 + drawShiftZ + pad - ez)};
        const bool visible = frustum.intersects(bounds);
        unsigned mask = 0;
        for (size_t i = 0; i < faces.size(); ++i)
            if (faces[i].frustum.intersects(bounds)) mask |= 1u << i;
        if (!visible && !mask) continue;
        const double ax = drawX - ex, az = drawZ - ez;
        // Landmarks with distant voxel wood never miss wood: their structure
        // slabs hide only where the chunk is drawn, so they need not wait.
        const bool voxelWood = voxelLandmarks && rule && rule->landmark;
        // A crown that was already drawn together with its wood keeps its
        // detail while that chunk remeshes (a cut, a lighting remesh or a
        // seam rebase). A distant mesh (bark prisms, no near wood yet) must
        // not count: it stays until the real wood is drawn, then the near
        // crown builds on the pool while the distant mesh is still shown.
        bool nearCrownDrawn = false;
        if (const auto last = drawnMesh.find(tree.key);
            last != drawnMesh.end()) {
            const auto drawn = meshes.find(last->second);
            nearCrownDrawn =
                drawn != meshes.end() &&
                (drawn->second.detail == tree_foliage::Detail::Near ||
                 drawn->second.detail == tree_foliage::Detail::Far);
        }
        const auto detail = tree_foliage::standingDetail(
            near, voxelWood, !voxelWood && woodPending(tree), nearCrownDrawn,
            std::sqrt(ax * ax + az * az) < NearDistance + k.crownRadius * 0.5);
        const bool bare = !k.alive(age);
        const float wither = k.withering(age);
        const int bucket = tree_foliage::bucket(
            tree.growthAge(today), k.matureAge(), k.growthPhaseStart());
        const uint64_t tail =
            uint64_t(bucket) << 8 | uint64_t(detail) << 1 | uint64_t(bare);
        const uint64_t meshKey =
            tree.variant >= 0
                ? (1ULL << 63) | uint64_t(tree.species) << 40 |
                      uint64_t(tree.variant) << 32 | tail
                // Include the cut revision: allocators can reuse a previous
                // skeleton's address while its crown mesh is still cached.
                : ((tree.key * 0x9e3779b97f4a7c15ULL) ^
                   (uint64_t(tree.cuts.size()) * 0x94d049bb133111ebULL) ^
                   (uint64_t(reinterpret_cast<uintptr_t>(k.segments.data())) *
                    0xbf58476d1ce4e5b9ULL) ^
                   tail) &
                      ~(1ULL << 63);
        auto [found, first] = resolved.try_emplace(meshKey, nullptr);
        if (first)
            found->second = mesh(meshKey, tree, bucket, detail, bare, starts);
        uint64_t drawKey = meshKey;
        if (found->second) {
            drawnMesh[key] = meshKey;
        } else {
            const auto last = drawnMesh.find(key);
            if (!tree.cuts.empty()) continue;
            const auto old = last == drawnMesh.end()
                                 ? meshes.end()
                                 : meshes.find(last->second);
            if (old == meshes.end() || !old->second.ready()) continue;
            old->second.lastUsed = frame;
            drawKey = last->second;
        }
        auto& selected = views[drawKey];
        selected.camera |= visible;
        selected.shadows |= mask;
        groups[drawKey].push_back(
            {&draw, drawX, double(tree.anchor.y + 1), drawZ,
             (tree.variant >= 0 ? float(tree.rotation) * QuarterTurn : 0.f) +
                 (turn ? 3.14159265358979323846f : 0.f),
             wither, fade, turn});
    }

    std::vector<ShaderProperty*> base{&albedo, &normals, &eyeUniform, &params,
                                      &water};
    lights.appendUniforms(base, LightRenderer::Program::Block);
    // Foliage reconstructs each instance's signed world position from this
    // (wind phase and the per-vertex local sun). It must be the true eye, not
    // surfaceEye's repeat phase: on a sphere that phase put the sun at the
    // atlas corner, lighting crowns with another latitude's daylight.
    eyeUniform.setVec4({float(ex), float(ey), float(ez), camera.viewDistance});
    // z = 1: tree mode (wind by vertex weight, no root darkening).
    params.setVec4({float(std::fmod(now, 3600.0)), 1, 1, 0});
    for (const auto& [key, list] : groups) {
        const auto& entry = meshes.at(key);
        if (entry.gpu.empty()) continue;  // nothing left of the crown
        const auto count = bgfx::getAvailInstanceDataBuffer(
            uint32_t(list.size()), InstanceStride);
        if (!count) break;
        auto& buffer = instances.emplace_back();
        bgfx::allocInstanceDataBuffer(&buffer, count, InstanceStride);
        for (uint32_t i = 0; i < count; ++i) {
            const auto& in = list[i];
            auto* v = reinterpret_cast<float*>(buffer.data +
                                               size_t(i) * InstanceStride);
            const float seed = float(in.draw->tree->seed & 0xFFFF) / 65536.f;
            const float data[20] = {
                float(in.x - ex), float(in.y - ey), float(in.z - ez), in.yaw, 1,
                1, 1, seed, in.draw->ground.r, in.draw->ground.g,
                in.draw->ground.b, in.wither, in.draw->sun,
                // Base and crown block light and its colour
                // (foliage.vert, tree mode).
                foliage_light::pack(int(in.draw->blockBase * 15 + .5f),
                                    int(in.draw->blockCrown * 15 + .5f),
                                    in.draw->blockChroma),
                in.fade, 0, in.draw->diffuse, 0, 0, 0};
            std::copy(std::begin(data), std::end(data), v);
        }
        // Every part of the crown shares the instances.
        for (const auto& part : entry.gpu) {
            const auto selected = views.at(key);
            for (size_t i = 0; i < faces.size(); ++i)
                if (selected.shadows & (1u << i))
                    target.drawShadowCaster(
                        part.get(), &CrownShadow,
                        {&albedo, &eyeUniform, &params, lights.sunTopology()},
                        true, relativeTransform(camera, ex, ey, ez),
                        faces[i].view, &buffer);
            if (!selected.camera) continue;
            target.drawInstanced(part.get(), &shader, std::vector(base), true,
                                 relativeTransform(camera, ex, ey, ez),
                                 DrawLayer::GAME, &buffer);
            ++calls;
        }
        drawn += count;
    }
    drawBillboards(target, camera, frustum, base, ex, ey, ez, today);
    if (frame % 300 == 0) {
        std::erase_if(meshes, [&](const auto& e) {
            return !e.second.job && frame - e.second.lastUsed > MeshLifetime;
        });
        std::erase_if(drawnMesh, [&](const auto& e) {
            return !trees.contains(e.first) || !meshes.contains(e.second);
        });
    }
    cpuMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started)
                .count();
    ANYM_PROFILE_PLOT("Trees/Drawn", int64_t(drawn));
    ANYM_PROFILE_PLOT("Trees/Draw calls", int64_t(calls));
    ANYM_PROFILE_PLOT("Trees/CPU ms", cpuMs);
}

void TreeRenderer::renderFalling(
    RenderTarget& target, const Camera& camera, LightRenderer& lights,
    ShaderProperty& water, const falling::Simulation& simulation,
    const std::vector<ShaderProperty*>& blockUniforms) {
    ANYM_PROFILE_ZONE_NAMED("Trees/Render falling");
    using namespace std::chrono_literals;
    std::erase_if(fallMeshes, [&](const auto& entry) {
        return !simulation.meshPose(entry.first) &&
               (!entry.second.job ||
                entry.second.job->wait_for(0s) == std::future_status::ready);
    });
    auto running = std::ranges::count_if(fallMeshes, [](const auto& entry) {
        return entry.second.job.has_value();
    });
    const auto eye = camera.eyeD();
    // Signed eye, like the standing crowns: foliage.vert needs it to place
    // the local sun (falling crowns use the model transform position).
    eyeUniform.setVec4(
        {float(eye.x), float(eye.y), float(eye.z), camera.viewDistance});
    const auto wrap = chunks.wrap();
    const auto& species = chunks.treeSpecies().species();
    std::vector<ShaderProperty*> foliageUniforms{&albedo, &normals, &eyeUniform,
                                                 &params, &water};
    lights.appendUniforms(foliageUniforms, LightRenderer::Program::Block);
    static const std::string blockShader = "block";
    simulation.forEachActive([&](uint64_t id, const falling::Payload& payload,
                                 physics::Pose pose) {
        auto& origin = pose.position;
        origin.x = wrap.imageX(origin.x, eye.x);
        origin.z = wrap.imageZ(origin.z, eye.z);
        if (std::hypot(origin.x - eye.x, origin.z - eye.z) >
            camera.viewDistance + TreeMaxLandmarkReach)
            return;
        auto it = fallMeshes.find(id);
        if (it == fallMeshes.end()) {
            if (running >= 2) return;
            const auto rule = std::ranges::find_if(species, [&](const auto& r) {
                return r.species.name == payload.species;
            });
            const auto* tree = rule == species.end() ? nullptr : &rule->species;
            it = fallMeshes.try_emplace(id).first;
            it->second.job = pool.submit_task(
                [assets = &assets, payload, tree] {
                    ANYM_PROFILE_ZONE_NAMED("Worker/Falling tree mesh");
                    FallGeometry geometry;
                    if (!payload.cells.empty())
                        geometry.wood =
                            ChunkMesher(*assets).buildLoose(payload.cells);
                    if (payload.crown && tree &&
                        assets->hasStorage<FoliageMaterial>()) {
                        // Block wood uses the block program, and the foliage
                        // program draws the smaller branches and leaf cards.
                        auto crown = *payload.crown;
                        crown.trunkRadius =
                            payload.cells.empty() ? 0 : TreeVoxelRadius;
                        geometry.crown = tree_foliage::buildParts(
                            crown, *tree, assets->getStorage<FoliageMaterial>(),
                            1,
                            payload.cells.empty()
                                ? tree_foliage::Detail::Falling
                                : tree_foliage::Detail::Near,
                            false);
                    }
                    return geometry;
                },
                BS::pr::high);
            ++running;
        }
        auto& mesh = it->second;
        if (mesh.job) {
            if (mesh.job->wait_for(0s) != std::future_status::ready) return;
            auto job = std::move(*mesh.job);
            mesh.job.reset();
            --running;
            FallGeometry geometry;
            try {
                geometry = job.get();
            } catch (const std::exception&) {
                return;
            }
            const auto& wood = geometry.wood;
            if (!wood.vertices.empty()) {
                mesh.wood.initDynamic<BlockVertex>(
                    &renderer, wood.vertices.size(), wood.indices.size());
                mesh.wood.update(wood.vertices.data(), wood.vertices.size(),
                                 wood.indices.data(), wood.indices.size(),
                                 true);
            }
            for (const auto& part : geometry.crown)
                if (!part.empty())
                    mesh.crown.emplace_back().initStatic(
                        &renderer, part.vertices.data(), part.vertices.size(),
                        part.indices.data(), part.indices.size(), true);
        }
        auto transform = relativeTransform(eye, origin.x, origin.y, origin.z);
        for (int axis = 0; axis < 3; ++axis) {
            const auto v = pose.rotation.rotate(
                {double(axis == 0), double(axis == 1), double(axis == 2)});
            transform[4 * axis] = float(v.x);
            transform[4 * axis + 1] = float(v.y);
            transform[4 * axis + 2] = float(v.z);
        }
        if (mesh.wood.drawable())
            for (const auto& face : lights.sunlight().faces)
                target.drawShadowCaster(mesh.wood.get(), face.shader,
                                        std::vector(face.chunkUniforms), false,
                                        std::array(transform), face.view);
        if (mesh.wood.drawable())
            target.drawVertexBuffer(mesh.wood.get(), &blockShader,
                                    std::vector(blockUniforms), false,
                                    std::array(transform), DrawLayer::GAME);
        if (mesh.crown.empty() ||
            !bgfx::getAvailInstanceDataBuffer(1, InstanceStride))
            return;
        auto& buffer = instances.emplace_back();
        bgfx::allocInstanceDataBuffer(&buffer, 1, InstanceStride);
        // Negative seed selects the model transform and disables crown sway.
        const float instance[20] = {0,
                                    0,
                                    0,
                                    0,
                                    1,
                                    1,
                                    1,
                                    -1,
                                    BareGround.r,
                                    BareGround.g,
                                    BareGround.b,
                                    0,
                                    1,
                                    foliage_light::pack(0, 0, {128, 128}),
                                    camera.viewDistance,
                                    0,
                                    0,
                                    0,
                                    0,
                                    0};
        std::memcpy(buffer.data, instance, sizeof(instance));
        for (const auto& part : mesh.crown)
            if (part.drawable()) {
                for (const auto& face : lights.sunlight().faces)
                    target.drawShadowCaster(
                        part.get(), &CrownShadow,
                        {&albedo, &eyeUniform, &params, lights.sunTopology()},
                        true, std::array(transform), face.view, &buffer);
                target.drawInstanced(
                    part.get(), &shader, std::vector(foliageUniforms), true,
                    std::array(transform), DrawLayer::GAME, &buffer);
            }
    });
}
