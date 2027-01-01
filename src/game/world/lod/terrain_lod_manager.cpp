#include "world/lod/terrain_lod_manager.hpp"

#include <bx/math.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <ranges>
#include <string_view>

#include "core/profiling.hpp"
#include "items/flora.hpp"
#include "items/foliage_material.hpp"
#include "world/lighting/light_volume_manager.hpp"

namespace {
std::array<int, 3> errorKey(const TerrainLod::Patch& p) {
    return {p.x, p.z, p.spacing};
}
// Offset (0 or a multiple of periodX) that moves a canonical patch to its
// copy nearest refX.
double patchShift(const TerrainLod::Patch& p, double refX, int periodX) {
    if (periodX <= 0) return 0;
    const double center = p.x + p.size() * .5;
    const double shift =
        WorldWrap::deltaf(center, refX, periodX) + refX - center;
    return std::round(shift / periodX) * periodX;
}
double patchShiftZ(const TerrainLod::Patch& p, double refZ, int periodZ) {
    if (periodZ <= 0) return 0;
    const double center = p.z + p.zExtent() * .5;
    const double shift =
        WorldWrap::deltaf(center, refZ, periodZ) + refZ - center;
    return std::round(shift / periodZ) * periodZ;
}
// A sphere atlas is finite: keep the distant view small enough that its root
// ring plus the requested range fits inside the atlas, so no atlas copy beyond
// the 3x3 neighbourhood is needed. This is the view/far-plane clamp from
// step 6 of docs/handoff/sphere-world.md.
float sphereRangeCeiling(const World& world,
                         const TerrainLod::Quality& quality) {
    if (!world.isSphere()) return quality.viewDistance;
    return TerrainLod::sphereViewLimit(world.wrap().tiles,
                                       quality.viewDistance);
}
bool sphereWrapsLod(const World& world, float viewDistance) {
    return world.isSphere() && world.wrap().depth == world.wrap().tiles &&
           TerrainLod::wrapsExactly(world.wrap().tiles, viewDistance);
}
}  // namespace

TerrainLodManager::Entry::~Entry() {
    if (bgfx::isValid(materialMap)) bgfx::destroy(materialMap);
    if (bgfx::isValid(coverMap)) bgfx::destroy(coverMap);
    if (bgfx::isValid(waterMap)) bgfx::destroy(waterMap);
}
TerrainLodManager::TerrainLodManager(const World& world, IAssets& assets,
                                     ThreadPool& pool,
                                     const TerrainLod::Quality& quality,
                                     TerrainEdits* edits)
    : world(world),
      periodX(world.isSphere()
                  ? (sphereWrapsLod(world, sphereRangeCeiling(world, quality))
                         ? world.wrap().tiles
                         : 0)
                  : (TerrainLod::wrapsExactly(world.wrap().tiles,
                                              quality.viewDistance)
                         ? world.wrap().tiles
                         : 0)),
      periodZ(world.isSphere()
                  ? (sphereWrapsLod(world, sphereRangeCeiling(world, quality))
                         ? world.wrap().depth
                         : 0)
                  : (world.wrap().wrapsZ() ? world.wrap().depth : 0)),
      assets(assets),
      pool(pool),
      quality(quality),
      edits(edits),
      inputs(std::make_shared<SurfaceInputCache>()),
      detailSampler(world, assets, inputs, edits ? edits->snapshot() : nullptr),
      waterSnapshot(world.reservoirs ? world.reservoirs->snapshot() : nullptr),
      detailCoverage(quality.chunkRadius),
      waterCoverage(quality.chunkRadius),
      rangeLimit(sphereRangeCeiling(world, quality)),
      selectionRange(sphereRangeCeiling(world, quality)),
      rangeCeiling(sphereRangeCeiling(world, quality)) {
    if (world.reservoirs)
        waterConnection = world.reservoirs->changed.connect(
            [this](const ReservoirChange& change) {
                reservoirsChanged(change);
            });
    if (edits) {
        // Structures get their own cap next to the patch budget.
        structures = std::make_unique<StructureLod>(world, assets, pool, inputs,
                                                    quality.gpuBudget / 8,
                                                    quality.viewDistance);
        editConnection = edits->changed.connect(
            [this](uint64_t column) { editChanged(column); });
    }
    maxJobs = std::clamp<size_t>(pool.get_thread_count() / 2, 2, 6);
    textureArray.initTexture("u_texture_array", 0,
                             assets.getMaterialAlbedoArray());
    detailMap = bgfx::createTexture2D(
        DetailSize, DetailSize, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_U_CLAMP |
            BGFX_SAMPLER_V_CLAMP);
    if (!bgfx::isValid(detailMap))
        throw std::runtime_error(
            "Cannot create terrain detail coverage texture");
    canopyMap = bgfx::createTexture2D(
        DetailSize, DetailSize, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
    if (!bgfx::isValid(canopyMap))
        throw std::runtime_error("Cannot create terrain canopy fade texture");
    detailUniform.initTexture("u_detail_map", 2, detailMap);
    canopyUniform.initTexture("u_canopy_map", 10, canopyMap);
    canopyFade.initVec4("u_canopy_range", {quality.grassLodDistance * 0.75f,
                                           quality.grassLodDistance, 0, 0});
    // Average grass palette for the far canopy shading on LOD terrain.
    Color3 grassBase{.30f, .48f, .22f}, grassTip{.80f, .91f, .45f};
    float grassStrength = 0;
    if (assets.hasStorage<Flora>() && assets.hasStorage<FoliageMaterial>()) {
        const auto& flora = assets.getStorage<Flora>();
        const auto& materials = assets.getStorage<FoliageMaterial>();
        for (const auto& f : flora.items) {
            if (!f.grass) continue;
            if (const auto it = materials.indexByName.find(f.grass->material);
                it != materials.indexByName.end()) {
                grassBase = materials.items[it->second].palette.base;
                grassTip = f.grass->tip;
                grassStrength = 1;
            }
            break;
        }
    }
    grassCanopyColor.initVec4("u_grass_canopy", {grassBase.r, grassBase.g,
                                                 grassBase.b, grassStrength});
    grassCanopyTip.initVec4("u_grass_tip",
                            {grassTip.r, grassTip.g, grassTip.b, 0});
    shadowDetail.initTexture("u_detail_map", 0, detailMap);
    detailOrigin.initVec4("u_detail_origin",
                          {0, 0, DetailSize * 16, CanopyFadeTiles});
    for (auto& origin : shadowOrigins)
        origin.initVec4("u_detail_origin", {0, 0, DetailSize * 16, 0});
    fogUniform.initVec4("u_world_eye", {0, 0, 0, rangeCeiling});
    const char* debug = std::getenv("ANYMALSIMA_LOD_DEBUG_EDGES");
    debugEdges = debug && std::string_view(debug) == "1";
    water.initVec4("u_world_water", {0, 0, 0, 0});
    patchNormals.initTexture("u_normal_array", 3,
                             assets.getMaterialNormalArray());
    joinNormals.initTexture("u_normal_array", 1,
                            assets.getMaterialNormalArray());
    const uint8_t fullSky[4] = {255, 0, 0, 255};
    joinLightTexture = bgfx::createTexture3D(
        1, 1, 1, false, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_W_CLAMP,
        bgfx::copy(fullSky, sizeof(fullSky)));
    if (!bgfx::isValid(joinLightTexture))
        throw std::runtime_error("Cannot create LOD join light volume");
    joinLightVolume.initTexture("u_light_volume", 2, joinLightTexture);
    const uint8_t noCover = 0;
    joinCoverTexture = bgfx::createTexture3D(
        1, 1, 1, false, bgfx::TextureFormat::R8,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_W_CLAMP,
        bgfx::copy(&noCover, 1));
    if (!bgfx::isValid(joinCoverTexture))
        throw std::runtime_error("Cannot create LOD join cover volume");
    joinCoverVolume.initTexture("u_cover_volume", 5, joinCoverTexture);
    joinLightChunk.initVec4("u_light_chunk", {0, 0, 0, 0});
    joinLightSlot.initVec4("u_light_slot", {0, 0, 0, 0});
}
TerrainLodManager::~TerrainLodManager() {
    if (world.reservoirs) world.reservoirs->changed.disconnect(waterConnection);
    if (edits) edits->changed.disconnect(editConnection);
    for (auto& job : jobs) job.cancel->store(true, std::memory_order_relaxed);
    for (auto& job : jobs) {
        try {
            job.future.get();
        } catch (const std::exception& e) {
            std::cerr << "LOD shutdown: " << e.what() << '\n';
        }
    }
    for (auto& job : bandJobs) {
        try {
            job.future.get();
        } catch (const std::exception& e) {
            std::cerr << "LOD band shutdown: " << e.what() << '\n';
        }
    }
    if (bgfx::isValid(detailMap)) bgfx::destroy(detailMap);
    if (bgfx::isValid(canopyMap)) bgfx::destroy(canopyMap);
    if (bgfx::isValid(joinLightTexture)) bgfx::destroy(joinLightTexture);
    if (bgfx::isValid(joinCoverTexture)) bgfx::destroy(joinCoverTexture);
}

bool TerrainLodManager::wanted(const TerrainLod::Patch& p) const {
    return requested.contains(p);
}
bool TerrainLodManager::isDrawable(const TerrainLod::Patch& p) const {
    const auto it = entries.find(p);
    return it != entries.end() && it->second->drawable;
}
bool TerrainLodManager::inView(const TerrainLod::Patch& p) const {
    // Same visibility rule as TerrainLod::select, at the selection eye, so
    // patches select() dropped never block their parent's replacement.
    if (!world.isSphere() &&
        (p.x >= world.width * 128 || p.z >= world.height * 128))
        return false;
    return patchDistance(p, selectionEye) < selectionRange;
}

float TerrainLodManager::patchDistance(const TerrainLod::Patch& p,
                                       Vec3d focus) const {
    if (!world.isSphere())
        return TerrainLod::horizontalDistance(p, focus, periodX, periodZ);
    // A canonical patch draws at the signed image nearest the focus, with a
    // possible 180-degree turn. Measure the rectangle in that chart frame.
    const auto image = world.topology().nearestPatchImage(
        p.x, p.z, p.size(), int64_t(std::floor(focus.x)),
        int64_t(std::floor(focus.z)));
    const double minX = double(image.unwrappedX);
    const double minZ = double(image.unwrappedZ);
    const double dx =
        std::max({minX - focus.x, 0.0, focus.x - (minX + p.size())});
    const double dz =
        std::max({minZ - focus.z, 0.0, focus.z - (minZ + p.zExtent())});
    return float(std::hypot(dx, dz));
}

bool TerrainLodManager::fallbackSatisfied(const TerrainLod::Patch& p) const {
    if (!splitSet.contains(p) || !drawableBelow.contains(p)) return false;
    const TerrainLod::Cover cover(
        splitSet, [&](const auto& q) { return inView(q); },
        [&](const auto& q) { return isDrawable(q); },
        [&](const auto& q) { return drawableBelow.contains(q); });
    return cover.coveredByDescendants(p);
}

void TerrainLodManager::choose(const Camera& camera, Vec2 viewport) {
    const Vec3d eye = camera.eyeD();
    const std::array<int, 6> focus{int(eye.x) / 32,
                                   int(eye.z) / 32,
                                   int(eye.y) / 32,
                                   int(viewport.y),
                                   int(camera.position.x) / 32,
                                   int(camera.position.z) / 32};
    const bool moved = focus != lastFocus;
    // Texture and structure backlogs do not hold up terrain's next
    // refinement. Cached meshes outside the drawn layout are reclaimable.
    const bool roomToRefine =
        (errorScale > 1 || rangeLimit < rangeCeiling) && [&] {
            size_t visible = 0;
            for (const auto& p : drawn) visible += entries.at(p)->bytes;
            return visible < budget() * 3 / 4;
        }();
    const bool terrainIdle =
        std::none_of(jobs.begin(), jobs.end(),
                     [](const Job& job) { return !job.refiningWater; });
    const bool settled = terrainIdle &&
                         (errorsChanged || (moved && roomToRefine)) &&
                         terrainBacklog() == 0;
    const bool refine = errorsChanged && settled;
    const bool sameSelection =
        errorScale == selectedScale && rangeLimit == selectedRangeLimit;
    if (!moved && !refine && sameSelection) return;
    if (settled && roomToRefine && sameSelection) {
        if (rangeLimit < rangeCeiling)
            rangeLimit = std::min(rangeCeiling, rangeLimit / .8f);
        else
            errorScale = std::max(1.f, errorScale / 1.5f);
    }
    lastFocus = focus;
    errorsChanged = false;
    selectionRange = rangeLimit;
    selectionEye = eye;
    const auto estimate = [&](const TerrainLod::Patch& p) {
        auto it = estimates.find(errorKey(p));
        // Until measured, assume relief at the sampling scale. The mesh stores
        // its midpoint error for subsequent decisions.
        return it == estimates.end() ? p.spacing * .4f
                                     : std::max(.5f, it->second.error);
    };
    float threshold = quality.pixelError * errorScale;
    const auto* previousSplits =
        errorScale <= selectedScale ? &splitSet : nullptr;
    // Each terrain mesh owns material, cover and water maps. Leave handles
    // for other renderers and for the overlap during mesh replacement.
    constexpr size_t mapsPerPatch = 3;
    const size_t patchLimit =
        (size_t(bgfx::getCaps()->limits.maxTextures) * 7 / 8) / mapsPerPatch;
    std::vector<TerrainLod::Patch> layout;
    for (;;) {
        layout = TerrainLod::select(
            world.width * 128, world.height * 128, eye, viewport.y, estimate,
            false, threshold, quality.exactRadius, camera.position,
            selectionRange, periodX, periodZ, previousSplits, world.isSphere());
        const auto bytes = [&](const TerrainLod::Patch& p) -> size_t {
            if (const auto it = entries.find(p); it != entries.end()) {
                if (it->second->drawable) return it->second->bytes;
                if (it->second->cpu) return it->second->cpu->bytes();
            }
            const auto hint = estimates.find(errorKey(p));
            if (hint != estimates.end()) return hint->second.bytes;
            return p.spacing == 1 ? 320 * 1024 : 180 * 1024;
        };
        size_t expected = 0;
        size_t expectedPatches = layout.size();
        std::set<TerrainLod::Patch> fallbackRoots;
        for (const auto& p : layout) {
            expected += bytes(p);
            if (p.spacing == TerrainLod::RootSpacing) continue;
            auto root =
                TerrainLod::parent(p, world.height * WorldWrap::RegionSize);
            while (root.spacing < TerrainLod::RootSpacing)
                root = TerrainLod::parent(root,
                                          world.height * WorldWrap::RegionSize);
            fallbackRoots.insert(root);
        }
        // Roots must coexist with their replacements until coverage is
        // complete.
        for (const auto& root : fallbackRoots)
            if (!fallbackSatisfied(root)) {
                expected += bytes(root);
                ++expectedPatches;
            }
        if (expected <= budget() * 7 / 8 && expectedPatches <= patchLimit)
            break;
        previousSplits = nullptr;
        if (threshold < 512) {
            threshold *= 2;
        } else {
            if (selectionRange <=
                TerrainLod::RootSpacing * TerrainLod::Cells / 2)
                break;
            selectionRange =
                std::max(float(TerrainLod::RootSpacing * TerrainLod::Cells / 2),
                         selectionRange * .8f);
        }
    }
    // Keep the threshold that fit. Repeating the full-quality attempt on
    // travel can switch the whole view between two layouts at the budget.
    selectedScale = errorScale = threshold / quality.pixelError;
    rangeLimit = selectionRange;
    selectedRangeLimit = rangeLimit;
    selectionDirty = true;
    splitSet.clear();
    roots.clear();
    for (const auto& p : layout) {
        if (p.spacing >= TerrainLod::RootSpacing) {
            roots.insert(p);
            continue;
        }
        for (auto a =
                 TerrainLod::parent(p, world.height * WorldWrap::RegionSize);
             splitSet.insert(a).second;
             a = TerrainLod::parent(a, world.height * WorldWrap::RegionSize))
            if (a.spacing >= TerrainLod::RootSpacing) {
                roots.insert(a);
                break;
            }
    }
    queue.assign(roots.begin(), roots.end());
    for (const auto& p : layout)
        if (!roots.contains(p)) queue.push_back(p);
    for (const auto& p : splitSet) {
        if (roots.contains(p) || !inView(p)) continue;
        if (buildPriority(p, camera.position).tier == 0) queue.push_back(p);
    }
    // The root can cover the far field while its final leaves build. Only
    // the foreground needs intermediate levels for a fast visible handoff.
    std::ranges::sort(queue, {}, [&](const auto& p) {
        return std::pair{buildPriority(p, camera.position), p};
    });
    requested = {queue.begin(), queue.end()};
    for (auto& job : jobs)
        if (!inView(job.patch) ||
            (!wanted(job.patch) &&
             std::ranges::find(drawn, job.patch) == drawn.end()))
            job.cancel->store(true, std::memory_order_relaxed);
    // Unuploaded results of an older layout only cost memory. Drawable ones
    // stay cached until the GPU budget needs their room.
    for (auto it = entries.begin(); it != entries.end();)
        if (!it->second->drawable && !wanted(it->first))
            it = entries.erase(it);
        else
            ++it;
    // Error history is advisory and must not grow forever during travel.
    if (estimates.size() > 8192) estimates.clear();
}

TerrainLod::BuildPriority TerrainLodManager::buildPriority(
    const TerrainLod::Patch& p, Vec3d focus) const {
    if (!world.isSphere())
        return TerrainLod::buildPriority(p, focus, quality.exactRadius,
                                         world.height * WorldWrap::RegionSize,
                                         periodX, periodZ);
    const float distance = patchDistance(p, focus);
    const bool root = p.spacing == TerrainLod::RootSpacing;
    const float groupDistance =
        root ? distance
             : patchDistance(
                   TerrainLod::parent(p, world.height * WorldWrap::RegionSize),
                   focus);
    if (groupDistance < quality.exactRadius)
        return {0, groupDistance, -p.spacing, distance};
    return {root ? 1 : 2, distance, 0, distance};
}

void TerrainLodManager::markDrawable(const TerrainLod::Patch& p, int delta) {
    for (auto a = p; a.spacing < TerrainLod::RootSpacing;) {
        a = TerrainLod::parent(a, world.height * WorldWrap::RegionSize);
        auto& count = drawableBelow[a];
        count += delta;
        if (count <= 0) drawableBelow.erase(a);
    }
}
void TerrainLodManager::erase(Entries::iterator it) {
    if (it->second->drawable) {
        if (it->second->lastDrawn == frame) selectionDirty = true;
        resident -= it->second->bytes;
        markDrawable(it->first, -1);
    }
    entries.erase(it);
}

void TerrainLodManager::releaseOutOfView() {
    for (auto it = entries.begin(); it != entries.end();) {
        if (inView(it->first)) {
            ++it;
            continue;
        }
        erase(it++);
    }
}

bool TerrainLodManager::releaseHiddenFallbacks() {
    // A renderer handle pool can run out while the byte budget still fits.
    // Leave the current coverage in place and retry after deferred deletion.
    int remaining = 16;
    for (auto it = entries.begin(); it != entries.end() && remaining > 0;) {
        if (it->second->drawable && it->second->lastDrawn != frame &&
            (!wanted(it->first) || fallbackSatisfied(it->first))) {
            erase(it++);
            --remaining;
        } else {
            ++it;
        }
    }
    return remaining < 16;
}

std::optional<std::vector<TerrainLodManager::Entries::iterator>>
TerrainLodManager::roomFor(size_t bytes, const TerrainLod::Patch* incoming) {
    using TerrainLod::Patch;
    // An elder can need more than the structure allowance, particularly
    // while a retired parent is still drawn. Borrow from hidden terrain
    // patches before giving up any visible geometry.
    if (structures) {
        const size_t trees = structures->residentBytes();
        const size_t allowance = quality.gpuBudget / 8;
        if (trees > allowance) bytes += trees - allowance;
    }
    if (resident + bytes <= budget()) return std::vector<Entries::iterator>{};
    const auto inside = [](const Patch& inner, const Patch& outer) {
        return inner.spacing < outer.spacing && inner.x >= outer.x &&
               inner.z >= outer.z && inner.x < outer.x + outer.size() &&
               inner.z < outer.z + outer.size();
    };
    const auto replacedByCoarser = [&](const Patch& p) {
        return incoming && !splitSet.contains(*incoming) &&
               inside(p, *incoming);
    };
    const auto wasDrawn = [&](Entries::iterator it) {
        return it->second->lastDrawn != 0 && it->second->lastDrawn + 1 >= frame;
    };
    std::set<Patch> omitted;
    const TerrainLod::Cover cover(
        splitSet, [&](const Patch& p) { return inView(p); },
        [&](const Patch& p) {
            return (incoming && p == *incoming) ||
                   (!omitted.contains(p) && isDrawable(p));
        },
        [&](const Patch& p) {
            return drawableBelow.contains(p) ||
                   (incoming && inside(*incoming, p));
        });

    std::vector<Entries::iterator> candidates;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (!it->second->drawable) continue;
        const auto& p = it->first;
        if (replacedByCoarser(p) ||
            (splitSet.contains(p) && (incoming || !wasDrawn(it)) &&
             cover.coveredByDescendants(p)) ||
            (!wanted(p) && !wasDrawn(it)))
            candidates.push_back(it);
    }
    std::sort(candidates.begin(), candidates.end(),
              [&](const auto& a, const auto& b) {
                  return std::pair{wasDrawn(a), a->second->lastDrawn} <
                         std::pair{wasDrawn(b), b->second->lastDrawn};
              });

    size_t remaining = resident;
    std::vector<Entries::iterator> victims;
    for (auto it : candidates) {
        omitted.insert(it->first);
        // An omitted child may have been keeping a coarse parent dispensable.
        // Validate the entire prospective transaction before evicting it.
        const auto covered = [&](Entries::iterator victim) {
            return !wasDrawn(victim) || !inView(victim->first) ||
                   replacedByCoarser(victim->first) ||
                   cover.coveredByDescendants(victim->first);
        };
        if (!covered(it) ||
            !std::all_of(victims.begin(), victims.end(), covered)) {
            omitted.erase(it->first);
            continue;
        }
        victims.push_back(it);
        remaining -= it->second->bytes;
        if (remaining + bytes <= budget()) return victims;
    }
    return std::nullopt;
}

bool TerrainLodManager::makeRoom(size_t bytes) {
    auto victims = roomFor(bytes);
    if (!victims) return false;
    for (auto it : *victims) erase(it);
    return true;
}
void TerrainLodManager::pressure() {
    if (errorScale != selectedScale || rangeLimit != selectedRangeLimit) return;
    if (errorScale < 32)
        errorScale = std::min(32.f, errorScale * 1.5f);
    else
        rangeLimit =
            std::max(float(TerrainLod::RootSpacing * TerrainLod::Cells / 2),
                     rangeLimit * .8f);
}

void TerrainLodManager::collect() {
    ANYM_PROFILE_ZONE_NAMED("LOD/Collect finished patches");
    using namespace std::chrono_literals;
    for (size_t i = 0; i < jobs.size();) {
        if (jobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(jobs[i]);
        jobs.erase(jobs.begin() + i);
        try {
            auto mesh = job.future.get();
            if (job.cancel->load()) continue;
            if (job.waterChanged) {
                mesh.provisionalWater = true;
                mesh.bands.clear();
            }
            if (job.refiningWater) {
                const auto it = entries.find(job.patch);
                if (!mesh.waterLevels.empty() && it != entries.end() &&
                    it->second->drawable && it->second->provisionalWater &&
                    !it->second->stale) {
                    auto& entry = *it->second;
                    if (job.waterOnly) {
                        entry.waterReplacement = std::move(mesh);
                    } else {
                        entry.replacement = std::move(mesh);
                        entry.replacementRevision = job.editRevision;
                        entry.stale = true;
                        entry.staleRevision = job.editRevision;
                    }
                }
                continue;
            }
            if (mesh.vertices.empty()) continue;
            const auto [hint, inserted] = estimates.try_emplace(
                errorKey(job.patch), Estimate{mesh.error, mesh.bytes()});
            if (inserted || hint->second.error != mesh.error)
                errorsChanged = true;
            hint->second = {mesh.error, mesh.bytes()};
            if (const auto it = entries.find(job.patch); it != entries.end()) {
                // Rebuilt after an edit: replaces the drawn mesh on upload.
                auto& entry = *it->second;
                if (entry.drawable && entry.stale &&
                    (!entry.replacement ||
                     entry.replacementRevision < job.editRevision ||
                     (!mesh.provisionalWater &&
                      entry.replacement->provisionalWater))) {
                    entry.stale = true;
                    entry.replacement = std::move(mesh);
                    entry.replacementRevision = job.editRevision;
                }
                continue;
            }
            if (!wanted(job.patch)) continue;
            auto entry = std::make_unique<Entry>();
            entry->cpu = std::move(mesh);
            entries.emplace(job.patch, std::move(entry));
        } catch (const std::exception& e) {
            // No pending flag is retained: a failed patch can be retried.
            std::cerr << "LOD generation failed: " << e.what() << '\n';
        }
    }
}
void TerrainLodManager::request() {
    ANYM_PROFILE_ZONE_NAMED("LOD/Request patches");
    const auto submit = [&](const TerrainLod::Patch& p, bool provisional,
                            bool refiningWater, bool waterOnly = false) {
        auto cancel = std::make_shared<std::atomic_bool>(false);
        auto future = pool.submit_task(
            [source = &world, definitions = &assets, shared = inputs, cancel, p,
             map = quality.materialMap, wrapX = periodX > 0, provisional,
             waterOnly, lava = lavaSnapshot, wrapZ = periodZ > 0,
             changes = edits ? edits->snapshot() : nullptr, snow = snowSurface,
             reservoirs =
                 world.reservoirs ? world.reservoirs->snapshot() : nullptr] {
                ANYM_PROFILE_ZONE_NAMED("Worker/Terrain LOD patch");
                ANYM_PROFILE_ZONE_TEXT_FMT("patch %d,%d spacing %d", p.x, p.z,
                                           p.spacing);
                const auto water = provisional
                                       ? SurfaceSampler::WaterDetail::Preview
                                       : SurfaceSampler::WaterDetail::Exact;
                SurfaceSampler sampler(*source, *definitions, shared, changes,
                                       water, reservoirs);
                sampler.setLava(lava);
                sampler.setSnow(snow);
                return TerrainLod::build(p, sampler, *cancel, map, wrapX,
                                         waterOnly, wrapZ, true);
            },
            refiningWater                             ? BS::pr::low
            : buildPriority(p, detailFocus).tier == 0 ? BS::pr::high
                                                      : BS::pr::normal);
        jobs.push_back({p, surfaceRevision, refiningWater, waterOnly,
                        std::move(cancel), std::move(future)});
    };
    auto terrainJobs =
        size_t(std::count_if(jobs.begin(), jobs.end(), [](const Job& job) {
            return !job.refiningWater;
        }));
    const auto staged = size_t(
        std::count_if(entries.begin(), entries.end(),
                      [](const auto& item) { return bool(item.second->cpu); }));
    if (terrainJobs + staged < maxJobs) {
        auto order = queue;
        for (const auto& p : drawn)
            if (entries.at(p)->needsBuild() && !wanted(p) && inView(p))
                order.push_back(p);
        if (order.size() != queue.size())
            std::ranges::sort(order, {}, [&](const auto& p) {
                return std::pair{buildPriority(p, detailFocus), p};
            });
        for (const auto& p : order) {
            if (terrainJobs + staged >= maxJobs) break;
            const auto existing = entries.find(p);
            const bool rebuild =
                existing != entries.end() && existing->second->needsBuild();
            // One build per patch at a time. A newer edit no longer
            // discards the in-flight result; the next request picks it up
            // once this one is collected (and still behind the revision).
            if ((existing != entries.end() && !rebuild) ||
                std::any_of(jobs.begin(), jobs.end(), [&](const auto& j) {
                    return !j.refiningWater && j.patch == p &&
                           !j.cancel->load(std::memory_order_relaxed);
                }))
                continue;
            if (!rebuild && fallbackSatisfied(p)) continue;
            const bool provisional = p.spacing > 1 && !rebuild;
            submit(p, provisional, false);
            ++terrainJobs;
        }
    }

    // One low-priority slot can refine visible water even while the terrain
    // queue is full. Prefer the camera's half of the view.
    if (std::any_of(jobs.begin(), jobs.end(),
                    [](const Job& job) { return job.refiningWater; }))
        return;
    const TerrainLod::Patch* next = nullptr;
    float best = std::numeric_limits<float>::infinity();
    for (const auto& p : drawn) {
        const auto& entry = *entries.at(p);
        if (entry.stale || !entry.provisionalWater || entry.waterReplacement ||
            !inView(p))
            continue;
        double imageX = p.x + patchShift(p, selectionEye.x, periodX);
        double imageZ = p.z + patchShiftZ(p, selectionEye.z, periodZ);
        if (world.isSphere()) {
            const auto image = world.topology().nearestPatchImage(
                p.x, p.z, p.size(), int64_t(std::floor(selectionEye.x)),
                int64_t(std::floor(selectionEye.z)));
            imageX = double(image.unwrappedX);
            imageZ = double(image.unwrappedZ);
        }
        const double dx = imageX + p.size() * .5 - selectionEye.x;
        const double dz = imageZ + p.zExtent() * .5 - selectionEye.z;
        const float score =
            patchDistance(p, selectionEye) +
            (dx * viewForward.x + dz * viewForward.z < 0 ? selectionRange : 0);
        if (score < best) {
            best = score;
            next = &p;
        }
    }
    if (next)
        submit(*next, false, true, !entries.at(*next)->weatherAffectsWater);
}

void TerrainLodManager::update(const Camera& camera, Vec2 viewport,
                               std::span<const TileBox> casterDetail) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Update");
    collect();
    if (world.reservoirs) {
        const auto& lava = world.reservoirs->lava;
        if (lava.revision() != (lavaSnapshot ? lavaSnapshot->revision : 0)) {
            auto next =
                std::make_shared<const LavaFlow::Surface>(lava.surface());
            snow::ChunkColumns dirty;
            // Include vanished deposits so cooling removes the old surface.
            const auto changed = [&](const LavaFlow::Surface& a,
                                     const LavaFlow::Surface* b) {
                for (const auto& [pos, top] : a.tops) {
                    if (b && b->tops.contains(pos) && b->tops.at(pos) == top)
                        continue;
                    dirty.emplace(pos.first / Chunk::SIZE_X,
                                  pos.second / Chunk::SIZE_Z);
                }
                for (const auto& [id, body] : a.craters) {
                    if (b && b->craters.contains(id)) {
                        const auto& other = b->craters.at(id);
                        if (other.head() == body.head() &&
                            other.excluded == body.excluded)
                            continue;
                    }
                    const unsigned x =
                        (id >> 32) * TerrainTuning::RegionX / Chunk::SIZE_X + 4;
                    const unsigned z =
                        unsigned(id) * TerrainTuning::RegionZ / Chunk::SIZE_Z +
                        4;
                    for (auto cx : {x - 1, x})
                        for (auto cz : {z - 1, z}) dirty.emplace(cx, cz);
                }
            };
            changed(*next, lavaSnapshot.get());
            if (lavaSnapshot) changed(*lavaSnapshot, next.get());
            lavaSnapshot = std::move(next);
            detailSampler.setLava(lavaSnapshot);
            surfaceChanged(dirty);
        }
    }
    detailFocus = camera.position;
    const auto direction = camera.direction();
    viewForward = {direction.x, 0, direction.z};
    choose(camera, viewport);
    request();
    if (structures) {
        // Keep full voxels through the real chunk draw box and for two
        // slabs beyond it, so an approaching camera has time to refine.
        const int radius = quality.chunkRadius + 2;
        const int x = int(camera.position.x) / Chunk::SIZE_X;
        const int y = int(camera.position.y) / Chunk::SIZE_Y;
        const int z = int(camera.position.z) / Chunk::SIZE_Z;
        const TileBox detail{
            (x - radius) * Chunk::SIZE_X,     (y - radius) * Chunk::SIZE_Y,
            (z - radius) * Chunk::SIZE_Z,     (x + radius + 1) * Chunk::SIZE_X,
            (y + radius + 1) * Chunk::SIZE_Y, (z + radius + 1) * Chunk::SIZE_Z};
        structures->setCaveRange(quality.chunkRadius, viewport.y);
        structures->update(camera.eyeD(), detail, edits->snapshot(),
                           casterDetail);
    }
    ANYM_PROFILE_PLOT("LOD/Queue", int64_t(queue.size()));
    ANYM_PROFILE_PLOT("LOD/Jobs", int64_t(jobs.size()));
    ANYM_PROFILE_PLOT("LOD/Drawn patches", int64_t(drawn.size()));
}
void TerrainLodManager::upload(IRenderer& renderer) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Upload patches");
    for (const auto& p : queue) {
        if (uploaded >= quality.uploadBudget) break;
        auto it = entries.find(p);
        if (it == entries.end() || it->second->drawable || !it->second->cpu)
            continue;
        auto& entry = *it->second;
        const auto& cpu = *entry.cpu;
        if (fallbackSatisfied(p)) {
            entries.erase(it);
            continue;
        }
        const auto bytes = cpu.bytes();
        // One oversized mesh may use a whole frame rather than never fit.
        if (uploaded && uploaded + bytes > quality.uploadBudget) continue;
        auto victims = roomFor(bytes, &p);
        if (!victims) {
            // A split can need one more child before its fallback parent is
            // covered and evictable. Spend the join reserve rather than
            // deadlocking visible coverage at the soft budget.
            if (resident + bytes <= quality.gpuBudget)
                victims = std::vector<Entries::iterator>{};
            else {
                pressure();
                continue;
            }
        }
        auto fresh = std::make_unique<Entry>();
        if (!createGpu(*fresh, p, cpu, renderer)) {
            if (!releaseHiddenFallbacks()) pressure();
            break;
        }
        for (auto victim : *victims) erase(victim);
        fresh->bounds = cpu.bounds;
        fresh->waterBounds = cpu.water.bounds;
        fresh->bands = cpu.bands;
        fresh->bytes = bytes;
        fresh->drawable = true;
        fresh->provisionalWater = cpu.provisionalWater;
        fresh->weatherAffectsWater = cpu.weatherAffectsWater;
        it->second = std::move(fresh);
        markDrawable(p, 1);
        uploaded += bytes;
        resident += bytes;
    }
}

bool TerrainLodManager::createGpu(Entry& entry, const TerrainLod::Patch& p,
                                  const TerrainLod::Mesh& cpu,
                                  IRenderer& renderer) {
    const auto& ground = cpu.vertices;
    entry.mesh.initDynamic<BlockVertex>(&renderer, ground.size(),
                                        cpu.indices.size());
    const auto& gpu = std::get<DynamicMesh>(entry.mesh.get());
    if (!bgfx::isValid(gpu.vbh) || !bgfx::isValid(gpu.ibh)) {
        entry.mesh.release();
        return false;
    }
    entry.mesh.update(ground.data(), ground.size(), cpu.indices.data(),
                      cpu.indices.size(), true);
    entry.materialMap = bgfx::createTexture2D(
        cpu.mapSize, cpu.mapSize, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_U_CLAMP |
            BGFX_SAMPLER_V_CLAMP,
        bgfx::copy(cpu.materials.data(), cpu.materials.size()));
    if (!bgfx::isValid(entry.materialMap)) {
        entry.mesh.release();
        return false;
    }
    entry.coverMap = bgfx::createTexture2D(
        uint16_t(cpu.coverSize), uint16_t(cpu.coverSize), false, 1,
        bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_U_CLAMP |
            BGFX_SAMPLER_V_CLAMP,
        bgfx::copy(cpu.covers.data(), uint32_t(cpu.covers.size())));
    if (!bgfx::isValid(entry.coverMap)) {
        entry.mesh.release();
        bgfx::destroy(entry.materialMap);
        entry.materialMap = BGFX_INVALID_HANDLE;
        return false;
    }
    if (!createWater(entry, cpu, renderer)) return false;
    entry.mapUniform.initTexture("u_surface_map", 1, entry.materialMap);
    entry.coverUniform.initTexture("u_cover_map", CoverStage, entry.coverMap);
    entry.coverInfo.initVec4("u_lod_cover", {float(cpu.coverSize), 0, 0, 0});
    entry.patchUniform.initVec4(
        "u_lod_patch",
        {float(p.size()), float(p.zExtent()), 0, float(p.spacing)});
    const bool sphere = world.isSphere();
    const int sunTiles = world.topology().tilesX();
    entry.sunFrame.initVec4("u_lod_sun_frame",
                            {float(p.x), float(p.z), float(sunTiles),
                             sphere ? 1.f : (sunTiles > 0 ? 2.f : 0.f)});
    return true;
}

bool TerrainLodManager::createWater(Entry& entry, const TerrainLod::Mesh& cpu,
                                    IRenderer& renderer) {
    MeshHandle mesh;
    if (!cpu.water.vertices.empty()) {
        const auto& water = cpu.water.vertices;
        mesh.initDynamic<BlockVertex>(&renderer, water.size(),
                                      cpu.water.indices.size());
        if (!mesh.drawable()) return false;
        mesh.update(water.data(), water.size(), cpu.water.indices.data(),
                    cpu.water.indices.size(), true);
    }
    const auto texture = bgfx::createTexture2D(
        cpu.waterMapSize, cpu.waterMapSize, false, 1, bgfx::TextureFormat::RG8,
        BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_U_CLAMP |
            BGFX_SAMPLER_V_CLAMP,
        bgfx::copy(cpu.waterLevels.data(), cpu.waterLevels.size()));
    if (!bgfx::isValid(texture)) return false;
    if (bgfx::isValid(entry.waterMap)) bgfx::destroy(entry.waterMap);
    entry.waterMap = texture;
    entry.waterMapUniform.initTexture("u_patch_water", 8, texture);
    entry.waterMesh = std::move(mesh);
    entry.waterBounds = cpu.water.bounds;
    entry.lakeSurface = cpu.lakeSurface;
    entry.waterBytes = cpu.water.bytes() + cpu.waterLevels.size();
    return true;
}

void TerrainLodManager::uploadWater(IRenderer& renderer) {
    for (const auto& p : drawn) {
        auto& entry = *entries.at(p);
        if (entry.stale || !entry.waterReplacement) continue;
        const auto& cpu = *entry.waterReplacement;
        const size_t bytes = cpu.water.bytes() + cpu.waterLevels.size();
        if (uploaded && uploaded + bytes > quality.uploadBudget) continue;
        const size_t previous = entry.waterBytes;
        if (bytes > previous && !makeRoom(bytes - previous)) continue;
        if (!createWater(entry, cpu, renderer)) continue;
        entry.bytes = entry.bytes - previous + bytes;
        resident = resident - previous + bytes;
        uploaded += bytes;
        entry.provisionalWater = cpu.provisionalWater;
        entry.waterReplacement.reset();
        break;
    }
}

void TerrainLodManager::uploadReplacements(IRenderer& renderer) {
    using TerrainLod::Patch;
    std::set<Patch> visible;
    for (const auto& p : drawn)
        if (entries.at(p)->stale) visible.insert(p);
    const auto publish = [&](const std::vector<Patch>& group) {
        size_t bytes = 0, previousBytes = 0;
        for (const auto& p : group) {
            const auto& entry = *entries.at(p);
            if (!entry.replacement) return;
            bytes += entry.replacement->bytes();
            previousBytes += entry.bytes;
        }
        // A visible edge switches in one frame. Like a single oversized
        // patch, a group may use the whole frame if it exceeds the budget.
        if (uploaded && uploaded + bytes > quality.uploadBudget) return;
        if (bytes > previousBytes && !makeRoom(bytes - previousBytes)) {
            pressure();
            return;
        }
        std::vector<std::unique_ptr<Entry>> ready;
        for (const auto& p : group) {
            const auto it = entries.find(p);
            if (it == entries.end()) return;
            const auto& old = *it->second;
            const auto& cpu = *old.replacement;
            auto fresh = std::make_unique<Entry>();
            if (!createGpu(*fresh, p, cpu, renderer)) return;
            fresh->bounds = cpu.bounds;
            fresh->waterBounds = cpu.water.bounds;
            fresh->bands = cpu.bands;
            fresh->bytes = cpu.bytes();
            fresh->drawable = true;
            fresh->provisionalWater = cpu.provisionalWater;
            fresh->weatherAffectsWater = cpu.weatherAffectsWater;
            fresh->lastDrawn = old.lastDrawn;
            // Carry an edit that arrived while this replacement was being
            // built (or uploaded): it must stay marked for another pass.
            const bool behind = old.replacementRevision < old.staleRevision;
            fresh->stale = old.stale && behind;
            fresh->replaceWithNeighbors = old.replaceWithNeighbors;
            fresh->staleRevision = behind ? old.staleRevision : 0;
            fresh->replacementRevision = behind ? old.replacementRevision : 0;
            ready.push_back(std::move(fresh));
        }
        // Every buffer in the group now exists. Both sides of each visible
        // edge (including an X seam) can adopt the new snapshot together.
        for (size_t i = 0; i < group.size(); ++i)
            entries.at(group[i]) = std::move(ready[i]);
        uploaded += bytes;
        resident = resident - previousBytes + bytes;
        joinedCoverageVersion = UINT64_MAX;
    };
    while (!visible.empty() && uploaded < quality.uploadBudget) {
        std::vector<Patch> group{*visible.begin()};
        visible.erase(visible.begin());
        for (size_t i = 0; i < group.size(); ++i)
            for (auto it = visible.begin(); it != visible.end();) {
                const auto& a = *entries.at(group[i]);
                const auto& b = *entries.at(*it);
                if (a.replaceWithNeighbors && b.replaceWithNeighbors &&
                    a.staleRevision == b.staleRevision &&
                    TerrainLod::shareEdge(group[i], *it, periodX, periodZ)) {
                    group.push_back(*it);
                    it = visible.erase(it);
                } else {
                    ++it;
                }
            }
        publish(group);
    }
    // Cached, invisible meshes cannot block an edge in the presentation.
    for (const auto& p : queue) {
        if (uploaded >= quality.uploadBudget) break;
        const auto it = entries.find(p);
        if (it != entries.end() && it->second->drawable && it->second->stale &&
            it->second->lastDrawn != frame)
            publish({p});
    }
}

void TerrainLodManager::editChanged(uint64_t column) {
    detailSampler.setEdits(edits->snapshot());
    if (structures) structures->edited(column);
    surfaceChanged({{unsigned(column >> 32), unsigned(column)}});
}

void TerrainLodManager::setSnow(
    std::shared_ptr<const snow::polar::SurfaceSnapshot> value,
    const snow::ChunkColumns& changed, bool forceAll) {
    const bool all = forceAll || (snowSurface && snowSurface->initialPacks !=
                                                     value->initialPacks);
    const int before = snowSurface ? snowSurface->day : value->day;
    const int after = value->day;
    const bool seasonal = value->initialPacks && before != after;
    snowSurface = std::move(value);
    detailSampler.setSnow(snowSurface);
    if (all || seasonal) {
        const auto affects = [&](int x, int z, int width, int depth, int halo) {
            return all || snow::polar::seasonChanges(
                              world, x - halo, z - halo, x + width + halo,
                              z + depth + halo, before, after);
        };
        invalidatePatches(
            [&](const TerrainLod::Patch& p) {
                return affects(p.x, p.z, p.size(), p.zExtent(), p.spacing);
            },
            false);
        const auto affectsColumn = [&](int cx, int cz) {
            return affects(cx * Chunk::SIZE_X, cz * Chunk::SIZE_Z,
                           Chunk::SIZE_X, Chunk::SIZE_Z, 1);
        };
        for (auto& job : bandJobs)
            job.stale |= affectsColumn(job.chunk.x, job.chunk.z);
        for (auto& [key, band] : surfaceBands)
            band.stale |= affectsColumn(key.first, key.second);
        joinedCoverageVersion = UINT64_MAX;
    }
    if (!all) surfaceChanged(changed);
}

void TerrainLodManager::surfaceChanged(const snow::ChunkColumns& columns) {
    if (columns.empty()) return;
    invalidatePatches([&](const TerrainLod::Patch& patch) {
        return std::ranges::any_of(columns, [&](const auto& column) {
            const int x = int(column.first) * Chunk::SIZE_X;
            const int z = int(column.second) * Chunk::SIZE_Z;
            const auto intersects = [](int start, int end, int tile,
                                       int period) {
                const auto touches = [&](int shift) {
                    return start < tile + Chunk::SIZE_X + 1 + shift &&
                           end > tile - 1 + shift;
                };
                return touches(0) ||
                       (period > 0 && (touches(period) || touches(-period)));
            };
            return intersects(patch.x - patch.spacing,
                              patch.x + patch.size() + patch.spacing, x,
                              periodX) &&
                   intersects(patch.z - patch.spacing,
                              patch.z + patch.zExtent() + patch.spacing, z,
                              periodZ);
        });
    });
    for (const auto& column : columns) {
        const TerrainLod::DetailCoverage::Key key{int(column.first),
                                                  int(column.second)};
        const WorldWrap wrap{periodX, periodZ};
        const SurfaceTopology topology =
            world.isSphere() ? world.topology() : SurfaceTopology{};
        const auto signedDelta = [&](int x, int z, int refX, int refZ) {
            if (world.isSphere()) {
                const auto image = topology.nearestChunkImage(
                    {unsigned(x), 0, unsigned(z)}, refX, refZ);
                return std::pair{image.unwrapped.x - refX,
                                 image.unwrapped.z - refZ};
            }
            return std::pair{int(wrap.deltaChunk(x, refX)),
                             int(wrap.deltaChunkZ(z, refZ))};
        };
        for (auto& job : bandJobs) {
            const auto [dx, dz] = signedDelta(
                int(job.chunk.x), int(job.chunk.z), key.first, key.second);
            if (std::abs(dx) <= 1 && std::abs(dz) <= 1) job.stale = true;
        }
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                TerrainLod::DetailCoverage::Key nearby;
                if (world.isSphere()) {
                    const auto image = topology.canonicalChunk(
                        key.first + dx, 0, key.second + dz);
                    nearby = {int(image.canonical.x), int(image.canonical.z)};
                } else {
                    nearby = {int(wrap.wrapChunk(key.first + dx)),
                              int(wrap.wrapChunkZ(key.second + dz))};
                }
                if (nearby.first < 0 || nearby.second < 0) continue;
                // Above-ground chunks still use the previous ground band for
                // drawing until its replacement arrives.
                if (auto band = surfaceBands.find(nearby);
                    band != surfaceBands.end())
                    band->second.stale = true;
            }
    }
    joinedCoverageVersion = UINT64_MAX;
}

void TerrainLodManager::invalidatePatches(
    const std::function<bool(const TerrainLod::Patch&)>& touches,
    bool replaceWithNeighbors) {
    const auto revision = ++surfaceRevision;
    // Do not cancel in-flight builds here. Their captured edit/water snapshot
    // is immutable and safe to finish, and a lava front or a flowing river
    // invalidates the same patch every update; cancelling restarted the work
    // forever and discarded every result. `request` allows one job per patch,
    // `collect` accepts the finished (possibly older) revision as a visible
    // replacement, and the patch rebuilds again while it stays behind.
    for (auto it = entries.begin(); it != entries.end();) {
        if (!touches(it->first)) {
            ++it;
            continue;
        }
        if (!it->second->drawable) {
            // A result waiting for upload is outdated: build it again.
            it = entries.erase(it);
            continue;
        }
        it->second->stale = true;
        it->second->replaceWithNeighbors = replaceWithNeighbors;
        it->second->waterReplacement.reset();
        it->second->replacement.reset();
        it->second->staleRevision = revision;
        ++it;
    }
}

void TerrainLodManager::reservoirsChanged(const ReservoirChange& change) {
    auto next = world.reservoirs->snapshot();
    ReservoirChange projected;
    projected.bodies = change.bodies;
    projected.reaches = change.reaches;
    projected.pools = change.pools;
    const auto record = [&](TilePos p) {
        const int top = next->localTop(p.x, p.z);
        if (top != waterSnapshot->localTop(p.x, p.z) ||
            (p.y + 1 == top &&
             next->cells.fill(p) != waterSnapshot->cells.fill(p)) ||
            next->streams.contains(ReservoirSnapshot::columnKey(p.x, p.z)) ||
            waterSnapshot->streams.contains(
                ReservoirSnapshot::columnKey(p.x, p.z)))
            projected.locals.push_back({p.x, 0, p.z});
    };
    if (change.local) record(*change.local);
    for (const auto p : change.locals) record(p);
    waterSnapshot = std::move(next);
    detailSampler.setReservoirs(waterSnapshot);
    if (projected.bodies.empty() && projected.reaches.empty() &&
        projected.locals.empty())
        return;
    std::sort(projected.locals.begin(), projected.locals.end(), TilePosLess{});
    projected.locals.erase(
        std::unique(projected.locals.begin(), projected.locals.end()),
        projected.locals.end());
    // Water may change every frame while a lake drains. Let terrain jobs
    // finish, and refresh their water with a later snapshot after upload.
    const auto touches = [&](const TerrainLod::Patch& p) {
        return projected.affects(world.hydrology.get(), p.x - p.spacing,
                                 p.z - p.spacing, p.x + p.size() + p.spacing,
                                 p.z + p.size() + p.spacing, periodX);
    };
    for (auto& job : jobs)
        if (!job.waterChanged && touches(job.patch)) job.waterChanged = true;
    for (auto& [p, entry] : entries) {
        if (!touches(p)) continue;
        entry->provisionalWater = true;
        entry->bands.clear();
        for (auto* staged :
             {&entry->cpu, &entry->replacement, &entry->waterReplacement})
            if (*staged) {
                (*staged)->provisionalWater = true;
                (*staged)->bands.clear();
            }
    }
    for (auto& job : bandJobs) {
        const int x = int(job.chunk.x) * Chunk::SIZE_X;
        const int z = int(job.chunk.z) * Chunk::SIZE_Z;
        if (projected.affects(world.hydrology.get(), x - 1, z - 1,
                              x + Chunk::SIZE_X + 1, z + Chunk::SIZE_Z + 1,
                              periodX))
            job.stale = true;
    }
    for (auto& [key, cached] : surfaceBands) {
        const int x = key.first * Chunk::SIZE_X, z = key.second * Chunk::SIZE_Z;
        if (projected.affects(world.hydrology.get(), x - 1, z - 1,
                              x + Chunk::SIZE_X + 1, z + Chunk::SIZE_Z + 1,
                              periodX))
            cached.stale = true;
    }
}

void TerrainLodManager::selectDrawn() {
    const auto previous = drawn;
    drawn.clear();
    const TerrainLod::Cover cover(
        splitSet, [&](const auto& p) { return inView(p); },
        [&](const auto& p) { return isDrawable(p); },
        [&](const auto& p) { return drawableBelow.contains(p); });
    for (const auto& root : roots) cover.select(root, drawn);
    for (const auto& p : drawn) entries.at(p)->lastDrawn = frame;
    if (drawn != previous) ++drawnRevision;
}

bool TerrainLodManager::drawsColumn(unsigned x, unsigned z) const {
    return detailCoverage.contains(int(x), int(z));
}
bool TerrainLodManager::drawsChunk(const ChunkCoord& c) const {
    if (world.isSphere()) {
        const auto image = world.topology().nearestChunkImage(
            c, int64_t(detailCentre.x), int64_t(detailCentre.z));
        if (std::abs(image.unwrapped.x - int(detailCentre.x)) >
                quality.chunkRadius ||
            std::abs(image.unwrapped.z - int(detailCentre.z)) >
                quality.chunkRadius ||
            std::abs(int(c.y) - int(detailCentre.y)) > quality.chunkRadius)
            return false;
    } else if (std::abs(world.wrap().deltaChunk(c.x, detailCentre.x)) >
                   quality.chunkRadius ||
               std::abs(int(c.y) - int(detailCentre.y)) > quality.chunkRadius ||
               std::abs(world.wrap().deltaChunkZ(c.z, detailCentre.z)) >
                   quality.chunkRadius) {
        return false;
    }
    const auto& visible = detailCoverage.columns();
    const auto drawnBand = visible.find({int(c.x), int(c.z)});
    if (drawnBand != visible.end() &&
        (!drawnBand->second.partial ||
         drawnBand->second.containsSlab(int(c.y))))
        return true;
    // The handoff only owns the exterior surface band. Underground edits
    // and structures above the band are visible independently of it.
    const auto band = surfaceBands.find({int(c.x), int(c.z)});
    return band != surfaceBands.end() &&
           !band->second.bands.ground.containsSlab(int(c.y));
}

bool TerrainLodManager::drawsWater(const ChunkCoord& c) const {
    const auto it = waterCoverage.columns().find({int(c.x), int(c.z)});
    if (it != waterCoverage.columns().end() &&
        it->second.containsSlab(int(c.y)))
        return true;
    const auto band = surfaceBands.find({int(c.x), int(c.z)});
    return band != surfaceBands.end() &&
           int(c.y) < band->second.bands.ground.minY &&
           (!band->second.bands.water ||
            int(c.y) < band->second.bands.water->minY) &&
           drawsChunk(c);
}
void TerrainLodManager::updateCoverage(ChunkManager& chunks,
                                       const Camera& camera,
                                       LightVolumeManager* lightVolumes,
                                       const snow::ChunkColumns* pendingSnow) {
    using namespace std::chrono_literals;
    for (size_t i = 0; i < bandJobs.size();) {
        if (bandJobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(bandJobs[i]);
        bandJobs.erase(bandJobs.begin() + i);
        try {
            auto bands = job.future.get();
            if (!job.stale && chunks.isMeshUploaded(job.chunk))
                surfaceBands[{int(job.chunk.x), int(job.chunk.z)}] =
                    CachedBands{std::move(bands)};
        } catch (const std::exception& e) {
            std::cerr << "LOD band generation failed: " << e.what() << '\n';
        }
    }
    const int cx = int(std::floor(camera.position.x)) / 16,
              cy = int(std::floor(camera.position.y)) / 16,
              cz = int(std::floor(camera.position.z)) / 16;
    detailCentre = {unsigned(cx), unsigned(cy), unsigned(cz)};
    const int keep = detailCoverage.keepRadius();
    const WorldWrap wrap{periodX, periodZ};
    const SurfaceTopology topology =
        world.isSphere() ? world.topology() : SurfaceTopology{};
    // Chunk-column signed distance across a seam. A sphere uses the nearest
    // oriented image (the pair may be reflected), a torus each axis' wrap.
    const auto deltaOf = [&](int x, int z, int& dx, int& dz) {
        if (world.isSphere()) {
            const auto image = topology.nearestChunkImage(
                {unsigned(x), 0, unsigned(z)}, cx, cz);
            dx = image.unwrapped.x - cx;
            dz = image.unwrapped.z - cz;
        } else {
            dx = int(wrap.deltaChunk(x, cx));
            dz = int(wrap.deltaChunkZ(z, cz));
        }
    };
    const auto distX = [&](int x, int z) {
        int dx = 0, dz = 0;
        deltaOf(x, z, dx, dz);
        return std::abs(dx);
    };
    const auto distZ = [&](int x, int z) {
        int dx = 0, dz = 0;
        deltaOf(x, z, dx, dz);
        return std::abs(dz);
    };
    for (auto it = surfaceBands.begin(); it != surfaceBands.end();)
        if (distX(it->first.first, it->first.second) > keep + 1 ||
            distZ(it->first.first, it->first.second) > keep + 1)
            it = surfaceBands.erase(it);
        else
            ++it;
    // Exact LOD results provide cheap initial summaries, but do not own the
    // summaries or the visibility of chunks after handover.
    for (const auto& p : drawn) {
        const auto it = entries.find(p);
        if (p.spacing != 1 || it == entries.end() || it->second->stale)
            continue;
        for (const auto& bands : it->second->bands) {
            const auto& band = bands.ground;
            if (distX(band.x, band.z) > keep + 1 ||
                distZ(band.x, band.z) > keep + 1)
                continue;
            auto [cached, inserted] =
                surfaceBands.try_emplace({band.x, band.z}, CachedBands{bands});
            if (!inserted && cached->second.stale)
                cached->second = CachedBands{bands};
        }
    }
    std::map<TerrainLod::DetailCoverage::Key, ChunkCoord> pendingBands;
    if (bandJobs.size() < 4)
        chunks.forEachMeshed([&](const ChunkCoord& coord) {
            const int x = int(coord.x), z = int(coord.z);
            const auto cached = surfaceBands.find({x, z});
            const int radius = cached == surfaceBands.end()
                                   ? detailCoverage.enterRadius()
                                   : keep + 1;
            if (distX(x, z) > radius || distZ(x, z) > radius ||
                (cached != surfaceBands.end() && !cached->second.stale) ||
                !chunks.isMeshUploaded(coord))
                return;
            if (std::ranges::any_of(bandJobs, [&](const BandJob& job) {
                    return job.chunk.x == coord.x && job.chunk.z == coord.z;
                }))
                return;
            pendingBands.try_emplace(std::pair{x, z}, coord);
        });
    const auto distance = [&](const auto& column) {
        const auto [x, z] = column.first;
        const int dx = distX(x, z), dz = distZ(x, z);
        return dx * dx + dz * dz;
    };
    while (bandJobs.size() < 4 && !pendingBands.empty()) {
        const auto next = std::ranges::min_element(pendingBands, {}, distance);
        const auto [x, z] = next->first;
        const auto coord = next->second;
        pendingBands.erase(next);
        auto changes = edits ? edits->snapshot() : nullptr;
        auto water = world.reservoirs ? world.reservoirs->snapshot() : nullptr;
        auto future = pool.submit_task(
            [source = &world, definitions = &assets, shared = inputs, changes,
             water, x, z, lava = lavaSnapshot, snow = snowSurface] {
                SurfaceSampler sampler(*source, *definitions, shared, changes,
                                       SurfaceSampler::WaterDetail::Exact,
                                       water);
                sampler.setLava(lava);
                sampler.setSnow(snow);
                return TerrainLod::sampleBands(x, z, sampler);
            },
            BS::pr::normal);
        bandJobs.push_back({coord, false, std::move(future)});
    }
    std::vector<TerrainLod::SurfaceBand> candidates, waterCandidates;
    TerrainLod::DetailCoverage::Columns waterBands;
    for (const auto& [key, cached] : surfaceBands) {
        if (cached.stale) continue;
        auto ground = cached.bands.ground;
        // At one tile per cell the two surfaces meet exactly at a slab
        // plane. Keep the high roof while handing off the floor (and vice
        // versa). A smooth proxy cannot be cut at an arbitrary height.
        if ((ground.minY < cy - keep || ground.maxY > cy + keep) &&
            ground.minY <= cy + keep && ground.maxY >= cy - keep &&
            drawnSpacingAt(ground.x * 16, ground.z * 16) == 1)
            ground = ground.clipToSlabs(cy - keep, cy + keep);
        candidates.push_back(ground);
        if (cached.bands.water) waterBands.emplace(key, *cached.bands.water);
    }
    // A canal can contain water below the proxy's surface band, or where the
    // proxy has no water at all. Cover both ranges before hiding the proxy.
    // Do not wait for the column's surface-band job: the chunk water mesh is
    // already drawable, while an unmarked column keeps both that mesh and the
    // LOD proxy water on screen (their coincident surfaces z-fight).
    chunks.forEachMeshed([&](ChunkCoord c) {
        if (std::abs(int(c.y) - cy) > keep || distX(c.x, c.z) > keep + 1 ||
            distZ(c.x, c.z) > keep + 1 || !chunks.getWaterMesh(c))
            return;
        TerrainLod::DetailCoverage::includeSlab(waterBands, c);
    });
    for (const auto& [key, band] : waterBands) waterCandidates.push_back(band);
    const auto lit = [&](ChunkCoord coord) {
        return !lightVolumes ||
               (!chunks.getMesh(coord) && !chunks.getWaterMesh(coord)) ||
               lightVolumes->prepare(coord);
    };
    const auto current = [&](ChunkCoord coord) {
        if (!chunks.isMeshUploaded(coord)) return false;
        const int dx[6] = {-1, 1, 0, 0, 0, 0}, dy[6] = {0, 0, -1, 1, 0, 0},
                  dz[6] = {0, 0, 0, 0, -1, 1};
        for (int i = 0; i < 6; ++i) {
            int x, z;
            const int y = int(coord.y) + dy[i];
            if (world.isSphere()) {
                const auto image = topology.canonicalChunk(
                    int(coord.x) + dx[i], y, int(coord.z) + dz[i]);
                x = int(image.canonical.x);
                z = int(image.canonical.z);
            } else {
                x = int(wrap.wrapChunk(int(coord.x) + dx[i]));
                z = int(wrap.wrapsZ() ? wrap.wrapChunkZ(int(coord.z) + dz[i])
                                      : int(coord.z) + dz[i]);
            }
            if (x < 0 || z < 0 || y < 0 || x >= world.width * 8 ||
                (!world.isSphere() && !wrap.wrapsZ() &&
                 z >= world.height * 8) ||
                y >= Y_CHUNKS)
                continue;
            if (!chunks.isReady({unsigned(x), unsigned(y), unsigned(z)}))
                return false;
        }
        return lit(coord);
    };
    detailCoverage.update(
        detailCentre, candidates, current,
        [&](ChunkCoord coord) {
            return chunks.hasUploadedMesh(coord) && lit(coord);
        },
        wrap.chunks(), true, pendingSnow, wrap.chunksZ(),
        world.isSphere() ? &topology : nullptr);

    // Fade refined diffuse light only where a neighbouring column still
    // draws the proxy. The mask follows the actual handoff, including
    // delayed uploads and signed images at sphere folds.
    if (lightVolumes) {
        const auto& visible = detailCoverage.columns();
        const auto surface = chunks.topology();
        for (const auto& [key, band] : visible) {
            uint8_t mask = 0;
            constexpr int dx[] = {-1, 1, 0, 0}, dz[] = {0, 0, -1, 1};
            for (int side = 0; side < 4; ++side) {
                const auto n =
                    surface
                        .canonicalChunk(band.x + dx[side], 0, band.z + dz[side])
                        .canonical;
                if (!visible.contains({int(n.x), int(n.z)})) mask |= 1 << side;
            }
            if (mask)
                for (int y = band.minY; y <= band.maxY; ++y)
                    lightVolumes->setLodEdges(
                        {unsigned(band.x), unsigned(y), unsigned(band.z)},
                        mask);
        }
    }
    // Above the ground band, an elder hands off slab by slab, including
    // vertically. Only mark faces where the next slab still uses a proxy.
    if (lightVolumes && structures && structures->voxelSlabCount()) {
        const auto surface = chunks.topology();
        chunks.forEachMeshed([&](ChunkCoord c) {
            if (int(c.y) * Chunk::SIZE_Y > chunks.getStructureTopY(c.x, c.z) ||
                !chunks.getMesh(c) || !drawsChunk(c))
                return;
            const auto& visible = detailCoverage.columns();
            if (const auto it = visible.find({int(c.x), int(c.z)});
                it != visible.end() && it->second.containsSlab(int(c.y)))
                return;
            uint8_t mask = 0;
            constexpr int dx[] = {-1, 1, 0, 0, 0, 0},
                          dz[] = {0, 0, -1, 1, 0, 0},
                          dy[] = {0, 0, 0, 0, -1, 1};
            for (int side = 0; side < 6; ++side) {
                const int y = int(c.y) + dy[side];
                if (y < 0 || y >= Y_CHUNKS) continue;
                const auto n = surface
                                   .canonicalChunk(int(c.x) + dx[side], y,
                                                   int(c.z) + dz[side])
                                   .canonical;
                if (!chunks.hasUploadedMesh(n) || !drawsChunk(n))
                    mask |= 1 << side;
            }
            if (mask) lightVolumes->setLodEdges(c, mask | 64);
        });
    }
    const auto waterDrawable = [&](ChunkCoord coord) {
        return chunks.hasUploadedMesh(coord) && lit(coord);
    };
    const auto waterCurrent = [&](ChunkCoord coord) {
        // The loaded mesh is authoritative, including fractional surfaces
        // and known dry or covered voxels. The proxy is only a fallback.
        return chunks.isMeshUploaded(coord) && waterDrawable(coord);
    };
    waterCoverage.update(detailCentre, waterCandidates, waterCurrent,
                         waterDrawable, wrap.chunks(), true, pendingSnow,
                         wrap.chunksZ(),
                         world.isSphere() ? &topology : nullptr);
    detailX = cx - DetailSize / 2;
    detailZ = cz - DetailSize / 2;
}
void TerrainLodManager::uploadCoverage() {
    if (groundCoverageUploaded == detailCoverage.version() &&
        waterCoverageUploaded == waterCoverage.version() &&
        uploadedDetailX == detailX && uploadedDetailZ == detailZ)
        return;
    groundCoverageUploaded = detailCoverage.version();
    waterCoverageUploaded = waterCoverage.version();
    uploadedDetailX = detailX;
    uploadedDetailZ = detailZ;
    coverage.fill(0);
    // R ground, G water, BA optional half-open range of detailed slabs.
    const auto markGround = [&](int key, const TerrainLod::SurfaceBand& band) {
        coverage[key] = 255;
        if (band.partial) {
            coverage[key + 2] = uint8_t(band.minY);
            coverage[key + 3] = uint8_t(band.maxY + 1);
        }
    };
    const int cx = detailX + DetailSize / 2, cz = detailZ + DetailSize / 2;
    if (world.isSphere()) {
        // A detailed column can require two signed images at a side midpoint.
        // Enumerate the window and mark every image, matching the block draw.
        const SurfaceTopology topology = world.topology();
        for (const auto& image :
             topology.chunkImages(detailX, detailZ, detailX + DetailSize,
                                  detailZ + DetailSize)) {
            const int ix = image.unwrapped.x - detailX,
                      iz = image.unwrapped.z - detailZ;
            if (ix < 0 || iz < 0 || ix >= DetailSize || iz >= DetailSize)
                continue;
            const int key = (iz * DetailSize + ix) * 4;
            const auto& visible = detailCoverage.columns();
            if (const auto it = visible.find(
                    {int(image.canonical.x), int(image.canonical.z)});
                it != visible.end())
                markGround(key, it->second);
            if (waterCoverage.contains(int(image.canonical.x),
                                       int(image.canonical.z)))
                coverage[key + 1] = 255;
        }
    } else {
        // The window is in the camera's frame; columns are canonical.
        const WorldWrap wrap{periodX, periodZ};
        for (const auto& [key, band] : detailCoverage.columns()) {
            const int ix = cx + int(wrap.deltaChunk(band.x, cx)) - detailX,
                      iz = cz + int(wrap.deltaChunkZ(band.z, cz)) - detailZ;
            if (ix >= 0 && iz >= 0 && ix < DetailSize && iz < DetailSize)
                markGround((iz * DetailSize + ix) * 4, band);
        }
        for (const auto& [key, band] : waterCoverage.columns()) {
            const int ix = cx + int(wrap.deltaChunk(band.x, cx)) - detailX,
                      iz = cz + int(wrap.deltaChunkZ(band.z, cz)) - detailZ;
            if (ix >= 0 && iz >= 0 && ix < DetailSize && iz < DetailSize)
                coverage[(iz * DetailSize + ix) * 4 + 1] = 255;
        }
    }
    bgfx::updateTexture2D(detailMap, 0, 0, 0, 0, DetailSize, DetailSize,
                          bgfx::copy(coverage.data(), coverage.size()));
    // Signed distance from each chunk cell centre to the detailed columns,
    // in tiles, encoded around 0.5 over +/- CanopyFadeTiles. Linear sampling
    // then gives a continuous ramp across the hand-over boundary.
    std::array<uint8_t, DetailSize * DetailSize * 4> canopy{};
    constexpr float cell = float(Chunk::SIZE_X);
    const auto groundAt = [&](int x, int z) {
        return coverage[(size_t(z) * DetailSize + x) * 4] > 127;
    };
    for (int z = 0; z < DetailSize; ++z)
        for (int x = 0; x < DetailSize; ++x) {
            const bool ground = groundAt(x, z);
            const float px = (x + .5f) * cell, pz = (z + .5f) * cell;
            float nearest = CanopyFadeTiles;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!dx && !dz) continue;
                    const int qx = x + dx, qz = z + dz;
                    if (qx < 0 || qz < 0 || qx >= DetailSize ||
                        qz >= DetailSize || groundAt(qx, qz) == ground)
                        continue;
                    const float ox = std::clamp(px - qx * cell, 0.f, cell);
                    const float oz = std::clamp(pz - qz * cell, 0.f, cell);
                    const float dist = std::hypot(px - (qx * cell + ox),
                                                  pz - (qz * cell + oz));
                    nearest = std::min(nearest, dist);
                }
            const float signedDistance = ground ? -nearest : nearest;
            const float encoded = std::clamp(
                .5f + signedDistance / (2.f * CanopyFadeTiles), 0.f, 1.f);
            canopy[(size_t(z) * DetailSize + x) * 4] =
                uint8_t(std::lround(encoded * 255.f));
        }
    bgfx::updateTexture2D(canopyMap, 0, 0, 0, 0, DetailSize, DetailSize,
                          bgfx::copy(canopy.data(), uint32_t(canopy.size())));
}
void TerrainLodManager::uploadJoins(IRenderer& renderer) {
    // With at most a 15x15 column window, even a checkerboard of visible
    // columns has fewer than 2 MiB of indexed one-tile boundary quads.
    constexpr size_t side = TerrainLod::MaxChunkRadius * 2 - 1;
    constexpr size_t quads = 2 * side * (side + 1) * Chunk::SIZE_X;
    static_assert(quads * (4 * sizeof(BlockVertex) + 6 * sizeof(uint32_t)) <=
                  JoinBudget);
    if (!joinsInitialised) {
        detailJoins.initDynamic<BlockVertex>(&renderer, quads * 4, quads * 6);
        const auto& gpu = std::get<DynamicMesh>(detailJoins.get());
        if (!bgfx::isValid(gpu.vbh) || !bgfx::isValid(gpu.ibh))
            throw std::runtime_error("Cannot create terrain detail joins");
        joinsInitialised = true;
    }
    // Only patches inside the detail window can touch a detailed column, so
    // distant uploads do not rebuild the joins.
    const int x0 = detailX * 16, z0 = detailZ * 16, x1 = x0 + DetailSize * 16,
              z1 = z0 + DetailSize * 16;
    const WorldWrap wrap{periodX, periodZ};
    const int cx = detailX + DetailSize / 2, cz = detailZ + DetailSize / 2;
    const bool sphere = world.isSphere();
    const SurfaceTopology topology =
        sphere ? world.topology() : SurfaceTopology{};
    std::vector<TerrainLod::Patch> layout;
    std::vector<TerrainLod::SurfaceBand> columns;
    if (sphere) {
        // Signed patch images in the join window. One canonical patch can
        // contribute two distinct images at a side midpoint.
        for (const auto& p : drawn)
            for (const auto& image :
                 topology.patchImages(p.x, p.z, p.size(), x0, z0, x1, z1))
                layout.push_back({int(image.unwrappedX), int(image.unwrappedZ),
                                  p.spacing, 0});
        std::map<TerrainLod::DetailCoverage::Key, TerrainLod::SurfaceBand>
            bands;
        for (const auto& band : detailCoverage.columns() | std::views::values)
            bands[{band.x, band.z}] = band;
        for (const auto& image :
             topology.chunkImages(detailX, detailZ, detailX + DetailSize,
                                  detailZ + DetailSize)) {
            const auto found =
                bands.find({int(image.canonical.x), int(image.canonical.z)});
            if (found == bands.end()) continue;
            columns.push_back({image.unwrapped.x, image.unwrapped.z,
                               found->second.minY, found->second.maxY});
        }
    } else {
        for (const auto& p : drawn) {
            const double px = p.x + patchShift(p, cx * 16.0 + 8, periodX);
            const double pz = p.z + patchShiftZ(p, cz * 16.0 + 8, periodZ);
            if (px < x1 && px + p.size() > x0 && pz < z1 &&
                pz + p.zExtent() > z0)
                layout.push_back(p);
        }
        if (joinedCoverageVersion == detailCoverage.version() &&
            layout == joinedLayout &&
            std::abs(x0 - joinOriginX) < DetailSize * 16 &&
            std::abs(z0 - joinOriginZ) < DetailSize * 16)
            return;
        // Joins are built in the camera's frame, so columns across the seam
        // sit next to the camera.
        for (auto band : detailCoverage.columns() | std::views::values) {
            band.x = cx + int(wrap.deltaChunk(band.x, cx));
            band.z = cz + int(wrap.deltaChunkZ(band.z, cz));
            columns.push_back(band);
        }
    }
    if (sphere && joinedCoverageVersion == detailCoverage.version() &&
        layout == joinedLayout &&
        std::abs(x0 - joinOriginX) < DetailSize * 16 &&
        std::abs(z0 - joinOriginZ) < DetailSize * 16)
        return;
    const auto mesh = TerrainLod::joinDetails(
        layout, columns, detailSampler,
        [&](int x, int z) {
            if (sphere) {
                const auto image = topology.canonicalChunk(x, 0, z);
                return detailCoverage.contains(int(image.canonical.x),
                                               int(image.canonical.z));
            }
            return detailCoverage.contains(int(wrap.wrapChunk(x)),
                                           int(wrap.wrapChunkZ(z)));
        },
        periodX, periodZ, {x0, z0}, sphere ? &topology : nullptr);
    if (mesh.bytes() > JoinBudget)
        throw std::runtime_error("Terrain detail joins exceed bounded window");
    // Store joins relative to the detail window. Absolute vertices near
    // x = 250000 would lose 1.5 cm in the camera-relative transform.
    joinOriginX = x0;
    joinOriginZ = z0;
    const auto& vertices = mesh.vertices;
    // Joins always follow this frame's patches; their bounded size is not
    // deferred by the per-frame patch budget.
    joinsDrawable = !vertices.empty();
    if (joinsDrawable)
        detailJoins.update(vertices.data(), vertices.size(),
                           mesh.indices.data(), mesh.indices.size(), true);
    uploaded += mesh.bytes();
    ++drawnRevision;
    joinedLayout = std::move(layout);
    joinedCoverageVersion = detailCoverage.version();
}
float TerrainLodManager::lakeMeshOffset(const LakeMeshSurface& surface) {
    if (!surface.body || surface.mixed) return 0;
    return surface.offset(
        detailSampler.waterAt(surface.tile.x, surface.tile.y));
}

uint8_t TerrainLodManager::surfaceFill(TilePos pos, const Tile& tile) {
    if (tile.liquid != LiquidType::Water ||
        tile.waterOrigin != WaterOrigin::Reservoir)
        return tile.liquidLevel;
    const auto surface = detailSampler.waterAt(pos.x, pos.z);
    if (!surface.reach || pos.y != surface.topTile()) return tile.liquidLevel;
    auto cell = surface;
    cell.topFill = tile.liquidLevel;
    return cell.surfaceFill(pos.x + .5f, pos.z + .5f, flowSeconds);
}

void TerrainLodManager::render(RenderTarget& target, IRenderer& renderer,
                               ChunkManager& chunks, const Camera& camera,
                               Vec2 viewport, LightVolumeManager* lightVolumes,
                               const snow::ChunkColumns* pendingSnow) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Render");
    uploaded = 0;
    imageFrames.beginFrame();
    surfaceSuns.beginFrame();
    if (selectionDirty) {
        selectDrawn();
        releaseOutOfView();
        selectionDirty = false;
    } else {
        for (const auto& p : drawn) entries.at(p)->lastDrawn = frame;
    }
    uploadReplacements(renderer);
    const size_t replaced = uploaded;
    upload(renderer);
    if (uploaded != replaced) {
        selectDrawn();
        selectionDirty = false;
    }
    // Water-only updates leave the ground shadow casters unchanged.
    if (uploaded) ++drawnRevision;
    uploadWater(renderer);
    updateCoverage(chunks, camera, lightVolumes, pendingSnow);
    if (structures) {
        // The same hand-over to real chunks as the draw below.
        const size_t bytes = structures->upload(
            renderer,
            quality.uploadBudget > uploaded ? quality.uploadBudget - uploaded
                                            : 0,
            [&](const ChunkCoord& c) {
                return drawsChunk(c) && chunks.hasUploadedMesh(c);
            });
        uploaded += bytes;
        if (bytes) {
            ++drawnRevision;
            // The tree can grow its mesh cache after terrain has settled.
            if (!makeRoom(0)) pressure();
        }
    }
    uploadJoins(renderer);
    uploadCoverage();
    const auto eye = camera.eyeD();
    fogUniform.setVec4(surfaceEye(eye, selectionRange));
    const WorldWrap wrap{periodX, periodZ};
    constexpr int extent = DetailSize * 16;
    const auto [detailRelX, detailRelZ] =
        wrap.relativeWindow(detailX * 16, detailZ * 16, extent, eye.x, eye.z);
    // The coverage texture is indexed by the signed drawn position: every
    // required sphere image is written at image.unwrapped - detailX, and a
    // torus draws in one signed frame. Keep the window in that same
    // eye-relative frame; the material point (u_world_eye) is wrapped at 128
    // tiles and cannot locate it.
    detailOrigin.setVec4(
        {float(detailRelX), float(detailRelZ), extent, CanopyFadeTiles});
    const int x = int(std::floor(eye.x)), y = int(std::floor(eye.y)),
              z = int(std::floor(eye.z));
    static const auto flowStart = std::chrono::steady_clock::now();
    flowSeconds = std::chrono::duration<double>(
                      std::chrono::steady_clock::now() - flowStart)
                      .count();
    // Find the free surface even when the eye is just above a full cell
    // or just below a slab boundary. The shader tests individual near rays.
    const float near = camera.nearPlane;
    waterline = 0;
    const auto setLevel = [&](double level) {
        waterline = std::max(0.f, 2.f + float(level - eye.y) / near);
    };
    const auto riverLevel = [&](const WaterSurface& stage) {
        std::array<Vec2, 4> currents;
        auto h = stage.riverCorners(
            x, z, [&](int px, int pz) { return detailSampler.waterAt(px, pz); },
            &currents);
        for (int i = 0; i < 4; ++i) {
            const auto v = currents[i];
            h[i] += std::min(1.f, std::hypot(v.x, v.y)) *
                    stage.surfaceRise(x % 16 + (i & 1), z % 16 + (i >> 1),
                                      flowSeconds);
        }
        // Same diagonal as the detailed and proxy top triangles.
        const float u = eye.x - x, v = eye.z - z;
        return h[0] * (1 - std::max(u, v)) + h[3] * std::min(u, v) +
               h[u > v ? 1 : 2] * std::abs(u - v);
    };
    if (const Tile* tile = chunks.tileAt(x, y, z)) {
        const auto blocked = [&] {
            if (!tile->isSolid()) return false;
            const auto cell = chunks.solidCellAt({x, y, z});
            return !cell || !cell->cell.usesGeometry() ||
                   cell->cell.geometry().contains(
                       {float(eye.x - x), float(eye.y - y), float(eye.z - z)});
        };
        if (!blocked()) {
            int top = y;
            if (tile->liquid != LiquidType::Water && tile->isAir() &&
                eye.y - y <= 2 * near + .6f)
                tile = chunks.tileAt(x, --top, z);
            if (tile && tile->liquid == LiquidType::Water) {
                // Beyond the extinction distance the upward view is
                // already fully fogged. Stop at a real air gap or lid.
                while (top + 1 < eye.y + 48 &&
                       WaterSurface::cellHeight(*tile) == 1.f) {
                    const auto* above = chunks.tileAt(x, top + 1, z);
                    if (!above || above->liquid != LiquidType::Water) {
                        if (!above && tile->waterOrigin != WaterOrigin::Local) {
                            const auto stage = detailSampler.waterAt(x, z);
                            if (stage.topTile() > top) setLevel(stage.height());
                        }
                        break;
                    }
                    ++top;
                    tile = above;
                }
                double level = top + WaterSurface::cellHeight(*tile);
                if (tile->waterOrigin != WaterOrigin::Local &&
                    std::abs(level - eye.y) < 2 * near + .6) {
                    const auto stage = detailSampler.waterAt(x, z);
                    if (stage.reach && stage.topTile() == top)
                        level = riverLevel(stage);
                }
                if (waterline == 0) setLevel(level);
            }
        }
    } else if (y >= 0 &&
               (periodZ > 0 || (z >= 0 && z < detailSampler.depth())) &&
               (periodX > 0 || (x >= 0 && x < detailSampler.width()))) {
        const auto stage = detailSampler.waterAt(x, z);
        if (stage.wet() && eye.y < stage.height() + 2 * near + .6 &&
            eye.y >= detailSampler.groundBed(x, z) + 1)
            setLevel(stage.reach ? riverLevel(stage) : stage.height());
    }
    underwater = waterline > 2.f;
    water.setVec4({flowSeconds, waterline, debugEdges ? 1.f : 0.f,
                   world.isSphere() ? 1.f : 0.f});
    float view[16], proj[16], vp[16];
    const auto look = camera.direction();
    bx::mtxLookAt(view, {0, 0, 0}, {look.x, look.y, look.z}, {0, 1, 0});
    bx::mtxProj(proj, 60.f, viewport.x / std::max(1.f, viewport.y),
                camera.nearPlane, selectionRange + 512,
                bgfx::getCaps()->homogeneousDepth);
    bx::mtxMul(vp, view, proj);
    const auto frustum = Frustum::fromViewProj(vp);
    const SurfaceTopology topology =
        world.isSphere() ? world.topology() : SurfaceTopology{};
    const auto drawPatchImage = [&](const TerrainLod::Patch& p, double patchX,
                                    double patchZ, bool rotate) {
        auto& entry = *entries.at(p);
        const auto relativeBounds = [&](const AABB& b, double y) {
            const double dx = patchX - eye.x, dz = patchZ - eye.z;
            return AABB{float(b.minX + dx), float(b.minY + y),
                        float(b.minZ + dz), float(b.maxX + dx),
                        float(b.maxY + y),  float(b.maxZ + dz)};
        };
        const AABB bounds = relativeBounds(entry.bounds, -eye.y);
        const float waterOffset = lakeMeshOffset(entry.lakeSurface);
        const AABB waterBounds =
            relativeBounds(entry.waterBounds, waterOffset - eye.y);
        const bool groundVisible = frustum.intersects(bounds);
        const bool waterVisible =
            entry.waterMesh.drawable() && frustum.intersects(waterBounds);
        if (!groundVisible && !waterVisible) return;
        // Patch vertices are patch-local (see createGpu); place the patch at
        // its signed image origin relative to the eye.
        auto transform =
            world.isSphere()
                ? imageRelativeTransform(eye, patchX, 0, patchZ, rotate,
                                         p.size(), p.zExtent())
                : relativeTransform(eye, patchX, 0, patchZ);
        std::vector<ShaderProperty*> uniforms{&textureArray,
                                              &entry.mapUniform,
                                              &entry.patchUniform,
                                              &entry.sunFrame,
                                              &detailUniform,
                                              &canopyUniform,
                                              &canopyFade,
                                              &grassCanopyColor,
                                              &grassCanopyTip,
                                              &detailOrigin,
                                              &fogUniform,
                                              &patchNormals,
                                              &entry.coverUniform,
                                              &entry.coverInfo,
                                              &entry.waterMapUniform,
                                              &water};
        // Keep material sampling in the canonical atlas for a rotated image.
        auto* imageFrame =
            imageFrames.get(double(p.x), double(p.z), patchX, patchZ,
                            double(p.size()), double(p.zExtent()), rotate);
        uniforms.push_back(imageFrame);
        uniforms.insert(uniforms.end(), extraUniforms.begin(),
                        extraUniforms.end());
        if (groundVisible)
            target.drawVertexBuffer(entry.mesh.get(), &shader,
                                    std::vector(uniforms), false,
                                    std::array(transform), DrawLayer::GAME);
        if (waterVisible)
            target.drawVertexBuffer(
                entry.waterMesh.get(), &shader, std::move(uniforms), false,
                world.isSphere()
                    ? imageRelativeTransform(eye, patchX, waterOffset, patchZ,
                                             rotate, p.size(), p.zExtent())
                    : relativeTransform(eye, patchX, waterOffset, patchZ),
                DrawLayer::GAME_LIQUID);
    };
    for (const auto& p : drawn) {
        if (!world.isSphere()) {
            drawPatchImage(p, p.x + patchShift(p, eye.x, periodX),
                           p.z + patchShiftZ(p, eye.z, periodZ), false);
            continue;
        }
        // Every required signed image of the canonical patch. At a side
        // midpoint the same canonical patch legitimately contributes two
        // distinct images; both share the canonical mesh and cache entry.
        const auto images = topology.patchImages(
            p.x, p.z, p.size(), eye.x - selectionRange - p.size(),
            eye.z - selectionRange - p.size(),
            eye.x + selectionRange + p.size(),
            eye.z + selectionRange + p.size());
        for (const auto& image : images)
            drawPatchImage(p, double(image.unwrappedX),
                           double(image.unwrappedZ),
                           image.turn == SurfaceTurn::Rotate180);
    }
    if (joinsDrawable) {
        // Join vertices are stored relative to joinOriginX/Z.
        const auto [x, z] =
            wrap.relativeWindow(joinOriginX, joinOriginZ, extent, eye.x, eye.z);
        auto transform = relativeTransform(eye, eye.x + x, 0, eye.z + z);
        std::vector<ShaderProperty*> uniforms{
            &textureArray,  &joinNormals,     &fogUniform,      &joinLightChunk,
            &joinLightSlot, &joinLightVolume, &joinCoverVolume, &water};
        // The block program keeps geometric normals canonical, so hand the
        // join band the same spherical sunlight as the chunks it meets. A
        // sphere join window spans the detail radius; its centre is accurate
        // to a fraction of a chunk, far finer than a 2048-tile LOD patch.
        const auto joinCentre = topology.canonicalPoint(
            eye.x + x + extent * 0.5, eye.z + z + extent * 0.5);
        if (auto* sun = surfaceSuns.get(world.topology(), camera.sky.sun,
                                        joinCentre.x, joinCentre.z))
            uniforms.push_back(sun);
        uniforms.insert(uniforms.end(), extraBlockUniforms.begin(),
                        extraBlockUniforms.end());
        target.drawVertexBuffer(detailJoins.get(), &joinShader,
                                std::move(uniforms), false,
                                std::move(transform), DrawLayer::GAME);
    }
    if (structures) {
        // A structure slab hands over to its real chunk exactly when
        // GameplayState draws that chunk: drawsChunk, uploaded mesh,
        // inside the detail chunk box.
        std::vector<ShaderProperty*> uniforms{
            &textureArray,  &joinNormals,     &fogUniform,      &joinLightChunk,
            &joinLightSlot, &joinLightVolume, &joinCoverVolume, &water};
        uniforms.insert(uniforms.end(), extraBlockUniforms.begin(),
                        extraBlockUniforms.end());
        // Level 0 slabs the chunks show get no proxy mesh (next update).
        structures->setChunkDrawn(
            [this, &chunks](const ChunkCoord& c) {
                return drawsChunk(c) && chunks.hasUploadedMesh(c);
            },
            detailCentre, quality.chunkRadius);
        structures->draw(target, frustum, camera, &joinShader,
                         std::move(uniforms), [&](const ChunkCoord& c) {
                             return drawsChunk(c) && chunks.hasUploadedMesh(c);
                         });
    }
    ANYM_PROFILE_PLOT("LOD/Uploaded this frame", int64_t(uploaded));
    ANYM_PROFILE_PLOT("LOD/Resident bytes", int64_t(resident));
    ++frame;
}
void TerrainLodManager::submitShadowCasters(RenderTarget& target,
                                            const LightShadows::Face& face,
                                            ChunkManager& chunks) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Shadow casters");
    const auto& l = face.light;
    std::vector<ShaderProperty*> lodUniforms = face.lodUniforms;
    lodUniforms.push_back(&shadowDetail);
    const WorldWrap wrap{periodX, periodZ};
    constexpr int extent = DetailSize * 16;
    const auto [detailRelX, detailRelZ] =
        wrap.relativeWindow(detailX * 16, detailZ * 16, extent, l[0], l[2]);
    auto& origin = shadowOrigins.at(face.view - RenderViews::ShadowBase);
    origin.setVec4({float(detailRelX), float(detailRelZ), extent, float(l[1])});
    lodUniforms.push_back(&origin);
    const auto drawCaster = [&](const TerrainLod::Patch& p, double patchX,
                                double patchZ, bool rotate) {
        auto& entry = *entries.at(p);
        const auto& b = entry.bounds;
        const double dx = patchX - l[0], dz = patchZ - l[2];
        const double lx = b.minX + dx, ly = b.minY - l[1], lz = b.minZ + dz;
        const double hx = b.maxX + dx, hy = b.maxY - l[1], hz = b.maxZ + dz;
        if (!LightShadowMath::reaches(lx, ly, lz, hx, hy, hz, face.radius) ||
            !face.frustum.intersects(AABB{float(lx), float(ly), float(lz),
                                          float(hx), float(hy), float(hz)}))
            return;
        auto uniforms = lodUniforms;
        uniforms.push_back(&entry.patchUniform);  // w = spacing
        target.drawShadowCaster(
            entry.mesh.get(), face.shader, std::move(uniforms), false,
            world.isSphere()
                ? imageRelativeTransform(
                      {double(l[0]), double(l[1]), double(l[2])}, patchX, 0,
                      patchZ, rotate, p.size(), p.zExtent())
                : LightShadowMath::translation(dx, -l[1], dz),
            face.view);
    };
    const SurfaceTopology topology =
        world.isSphere() ? world.topology() : SurfaceTopology{};
    for (const auto& p : drawn) {
        if (!world.isSphere()) {
            drawCaster(p, p.x + patchShift(p, l[0], periodX),
                       p.z + patchShiftZ(p, l[2], periodZ), false);
            continue;
        }
        const auto images = topology.patchImages(
            p.x, p.z, p.size(), double(l[0]) - face.radius - p.size(),
            double(l[2]) - face.radius - p.size(),
            double(l[0]) + face.radius + p.size(),
            double(l[2]) + face.radius + p.size());
        for (const auto& image : images)
            drawCaster(p, double(image.unwrappedX), double(image.unwrappedZ),
                       image.turn == SurfaceTurn::Rotate180);
    }
    if (joinsDrawable) {
        const auto [x, z] =
            wrap.relativeWindow(joinOriginX, joinOriginZ, extent, l[0], l[2]);
        target.drawShadowCaster(
            detailJoins.get(), face.shader, std::vector(face.chunkUniforms),
            false, LightShadowMath::translation(x, -l[1], z), face.view);
    }
    if (structures) {
        // The same hand-over to real chunks as render().
        structures->drawShadow(
            target, face.frustum, l, face.radius, face.shader,
            face.chunkUniforms, face.view, [&](const ChunkCoord& c) {
                return drawsChunk(c) && chunks.hasUploadedMesh(c);
            });
    }
}

size_t TerrainLodManager::structureGaps(const ChunkManager& chunks,
                                        const Camera& camera,
                                        float radius) const {
    if (!structures) return 0;
    return structures->gaps(camera.eyeD(), radius, [&](const ChunkCoord& c) {
        return drawsChunk(c) && chunks.hasUploadedMesh(c);
    });
}

int TerrainLodManager::drawnSpacingAt(int x, int z) const {
    x = int(WorldWrap::mod(x, periodX));
    z = int(WorldWrap::mod(z, periodZ));
    for (const auto& p : drawn)
        if (x >= p.x && x < p.x + p.size() && z >= p.z && z < p.z + p.zExtent())
            return p.spacing;
    return 0;
}

size_t TerrainLodManager::backlog() const {
    return terrainBacklog() + structureBacklog();
}

size_t TerrainLodManager::structureBacklog() const {
    return structures ? structures->backlog() : 0;
}

size_t TerrainLodManager::terrainBacklog() const {
    return std::count_if(queue.begin(), queue.end(), [&](const auto& p) {
        const auto it = entries.find(p);
        if (it != entries.end() && it->second->drawable)
            return it->second->stale;
        return !fallbackSatisfied(p);
    });
}
