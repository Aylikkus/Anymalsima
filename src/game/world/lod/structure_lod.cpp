#include "world/lod/structure_lod.hpp"

#include <bx/math.h>

#include <cfloat>
#include <iostream>
#include <unordered_set>

#include "core/profiling.hpp"
#include "items/flora.hpp"
#include "world/lod/cave_mesh.hpp"
#include "world/save/chunk_codec.hpp"

StructureLod::StructureLod(const World& world, IAssets& assets,
                           ThreadPool& pool,
                           std::shared_ptr<SurfaceInputCache> inputs,
                           size_t budget, float viewDistance)
    : world(world),
      assets(assets),
      pool(pool),
      inputs(std::move(inputs)),
      mesher(assets),
      budget(budget),
      voxelBudget(budget * 4),
      viewDistance(viewDistance) {
    if (world.caverns)
        farCaves = std::make_unique<caves::FarLod>(world, assets, pool, inputs,
                                                   budget * 3, viewDistance);
}

StructureLod::~StructureLod() {
    for (auto& [_, job] : scans) job.wait();
    for (auto& job : previews)
        if (job.future.valid()) job.future.wait();
    for (auto& job : jobs) {
        try {
            job.future.get();
        } catch (const std::exception& e) {
            std::cerr << "Structure LOD shutdown: " << e.what() << '\n';
        }
    }
    for (auto& [key, structure] : structures) {
        if (structure.job)
            for (auto& future : structure.job->futures)
                if (future.valid()) future.wait();
        if (structure.occupancyJob) structure.occupancyJob->wait();
    }
}

void StructureLod::setStructures(
    std::vector<structure_voxels::SourcePtr> list) {
    std::unordered_set<uint64_t> seen;
    for (auto& source : list) {
        if (!source) continue;
        seen.insert(source->key);
        auto& entry = structures[source->key];
        // The same voxels: keep the old source (plans compare revisions).
        if (entry.wanted && entry.wanted->revision == source->revision)
            continue;
        entry.wanted = std::move(source);
        replan = true;
    }
    for (auto& [key, structure] : structures)
        if (!seen.contains(key) && structure.wanted) {
            structure.wanted = nullptr;
            replan = true;
        }
}

void StructureLod::planStructures(Vec3d eye, const TileBox& fullDetail) {
    using namespace std::chrono_literals;
    const std::array<int, 3> cell{int(eye.x) / 32, int(eye.y) / 32,
                                  int(eye.z) / 32};
    // Occupancy of new sources arrives from the pool.
    for (auto& [key, structure] : structures)
        if (structure.occupancyJob &&
            structure.occupancyJob->wait_for(0s) == std::future_status::ready) {
            try {
                structure.occupancy = structure.occupancyJob->get();
            } catch (const std::exception& e) {
                std::cerr << "Structure occupancy failed: " << e.what() << '\n';
                structure.occupancy = nullptr;
            }
            structure.occupancyJob.reset();
            replan = true;
        }
    if (!replan && cell == plannedCell && fullDetail == plannedDetail) return;
    replan = false;
    plannedCell = cell;
    plannedDetail = fullDetail;
    for (auto& [key, structure] : structures) {
        if (!structure.wanted || structure.job) continue;
        // Its occupancy first (once per source object, on the pool); the
        // built slabs stay drawn meanwhile.
        if (structure.occupancyFor != structure.wanted) {
            if (structure.occupancyJob) continue;  // for an older source
            structure.occupancyFor = structure.wanted;
            structure.occupancy = nullptr;
            structure.occupancyJob = pool.submit_task(
                [source = structure.wanted] { return source->occupancy(); },
                BS::pr::low);
            continue;
        }
        if (structure.occupancyJob) continue;
        // Same eye cell, source and built slabs as the last plan: the same
        // plan (its pending slabs, if any, are still listed).
        if (structure.plannedCell == cell &&
            structure.plannedDetail == fullDetail &&
            structure.plannedWanted == structure.wanted &&
            structure.plannedBuilt == structure.built)
            continue;
        structure.plannedCell = cell;
        structure.plannedDetail = fullDetail;
        structure.plannedWanted = structure.wanted;
        structure.plannedBuilt = structure.built;
        structure.pending.clear();
        structure.pendingPlan.clear();
        const auto& source = *structure.wanted;
        auto planned = structure_voxels::plan(
            source.bounds, eye.x, eye.y, eye.z, world.wrap(), structure.covered,
            structure.occupancy.get(), fullDetail, shadowDetail);
        structure.distance = planned.empty() ? 0 : planned.front().distance;
        const bool same =
            structure.built && structure.built->revision == source.revision;
        // A new revision of the same structure: only slabs touching the
        // changed box are rebuilt when the source can tell where it is.
        std::optional<TileBox> changed;
        if (structure.built && !same)
            changed = source.changedSince(*structure.built);
        const bool keep = same || changed.has_value();
        std::unordered_set<ChunkCoord> plan;
        std::vector<structure_voxels::Planned> missing;
        for (const auto& p : planned) {
            plan.insert(p.key);
            if (!keep || !structure.covered.contains(p.key) ||
                (changed &&
                 !changed->intersect(structure_voxels::boxOf(p)).empty()))
                missing.push_back(p);
        }
        if (missing.empty() && keep && plan == structure.covered) {
            // Nothing planned changed: adopt the new revision as built.
            if (!same) structure.built = structure.wanted;
            continue;
        }
        structure.pending = std::move(missing);
        structure.pendingPlan = std::move(plan);
        structure.pendingKeep = keep;
    }
}

void StructureLod::requestStructures() {
    size_t running =
        std::count_if(structures.begin(), structures.end(),
                      [](const auto& s) { return s.second.job.has_value(); });
    // Nearest structures first.
    std::vector<Structure*> order;
    for (auto& [key, structure] : structures)
        if (!structure.job && structure.wanted &&
            !structure.pendingPlan.empty())
            order.push_back(&structure);
    std::sort(order.begin(), order.end(), [](const auto* a, const auto* b) {
        return a->distance < b->distance;
    });
    for (auto* next : order) {
        if (running >= MaxVoxelJobs) break;
        auto& structure = *next;
        auto plan = std::make_shared<const std::unordered_set<ChunkCoord>>(
            std::move(structure.pendingPlan));
        // Split the rasterization into slices. A massive landmark can list
        // thousands of slabs; one task used to pin a worker for tens of
        // seconds while every other queue waited. The merge and enclosure
        // pass stays on the collector (it needs the whole map anyway).
        const size_t shardCount = std::clamp<size_t>(
            (structure.pending.size() + SlabsPerVoxelJob - 1) /
                SlabsPerVoxelJob,
            1, MaxVoxelShards);
        const size_t perShard =
            (structure.pending.size() + shardCount - 1) / shardCount;
        Structure::Build build{structure.wanted,
                               std::move(plan),
                               {},
                               structure.pendingKeep,
                               structure.slabs};
        for (size_t shard = 0; shard < shardCount; ++shard) {
            const size_t begin =
                std::min(shard * perShard, structure.pending.size());
            const size_t end =
                std::min(begin + perShard, structure.pending.size());
            std::vector<structure_voxels::Planned> slice(
                structure.pending.begin() + begin,
                structure.pending.begin() + end);
            build.futures.push_back(pool.submit_task(
                [source = structure.wanted, slabs = std::move(slice)] {
                    ANYM_PROFILE_ZONE_NAMED("Worker/Structure LOD slabs");
                    Built out;
                    auto next = std::make_shared<VoxelSlabs>();
                    for (const auto& p : slabs) {
                        out.rebuilt.push_back(p.key);
                        if (auto slab = source->rasterize(levelOf(p.key), p.sx,
                                                          p.sy, p.sz)) {
                            out.changed.push_back(p.key);
                            (*next)[p.key] = std::move(*slab);
                        }
                    }
                    out.slabs = std::move(next);
                    return out;
                },
                BS::pr::low));
        }
        structure.job = std::move(build);
        structure.pending.clear();
        structure.pendingPlan.clear();
        ++running;
    }
}

void StructureLod::collectStructures() {
    using namespace std::chrono_literals;
    if (staged) {
        size_t running = 0;
        for (auto& job : previews) {
            if (!job.future.valid()) {
                if (running >= MaxJobs) return;
                job.future = buildMesh(job.slab, staged);
                job.revision = revision;
            }
            if (job.future.wait_for(0s) != std::future_status::ready) ++running;
        }
        if (running) return;
        voxels = std::move(staged);
        markStale(stagedChanges);
        stagedChanges.clear();
        for (auto& job : previews) {
            if (job.revision + 1 != revision) continue;
            auto& slot = proxies[job.slab];
            if (!slot) slot = std::make_unique<Proxy>();
            slot->voxels = true;
            job.revision = revision;
            jobs.push_back(std::move(job));
        }
        previews.clear();
        return;
    }
    std::vector<ChunkCoord> changed;
    std::unordered_set<ChunkCoord> uncovered;
    const auto touched = [&](const std::shared_ptr<const VoxelSlabs>& slabs) {
        if (slabs)
            for (const auto& [coord, slab] : *slabs) changed.push_back(coord);
    };
    const auto wrap = world.wrap();
    for (auto it = structures.begin(); it != structures.end();) {
        auto& structure = it->second;
        if (structure.job) {
            const bool ready = std::all_of(
                structure.job->futures.begin(), structure.job->futures.end(),
                [](const auto& future) {
                    return future.wait_for(0s) == std::future_status::ready;
                });
            if (ready) {
                auto job = std::move(*structure.job);
                structure.job.reset();
                replan = true;
                auto next = std::make_shared<VoxelSlabs>();
                std::unordered_set<ChunkCoord> rebuilt;
                bool ok = true;
                for (auto& future : job.futures) {
                    try {
                        auto part = future.get();
                        if (!part.slabs) continue;
                        for (const auto& coord : part.rebuilt)
                            rebuilt.insert(coord);
                        changed.insert(changed.end(), part.changed.begin(),
                                       part.changed.end());
                        for (auto& [coord, slab] : *part.slabs)
                            (*next)[coord] = std::move(slab);
                    } catch (const std::exception& e) {
                        std::cerr << "Structure voxels failed: " << e.what()
                                  << '\n';
                        ok = false;
                    }
                }
                if (ok && job.plan) {
                    if (job.keep && job.old) {
                        // Slabs still in the plan stay; rebuilt ones go.
                        for (const auto& [coord, slab] : *job.old)
                            if (job.plan->contains(coord) &&
                                !rebuilt.contains(coord))
                                next->emplace(coord, slab);
                            else
                                changed.push_back(coord);
                    } else if (job.old) {
                        for (const auto& [coord, slab] : *job.old)
                            changed.push_back(coord);
                    }
                    // Enclosure depends on the neighbours: slabs whose flag
                    // flips change too.
                    std::unordered_map<ChunkCoord, bool> before;
                    for (const auto& [coord, slab] : *next)
                        before.emplace(coord, slab.enclosed);
                    structure_voxels::markEnclosed(*next, wrap);
                    for (const auto& [coord, slab] : *next)
                        if (before.at(coord) != slab.enclosed)
                            changed.push_back(coord);
                    if (structure.built == job.source && structure.wanted &&
                        job.old) {
                        for (const auto& [c, slab] : *next) {
                            if (slab.enclosed || levelOf(c) == MaxLevel ||
                                structure.covered.contains(c))
                                continue;
                            // Even an occupied parent may be enclosed or
                            // still waiting for its own mesh during travel.
                            bool refining = false, fallback = false;
                            forEachOverlap(c, [&](ChunkCoord parent) {
                                if (levelOf(parent) <= levelOf(c)) return;
                                refining |= structure.covered.contains(parent);
                                const auto proxy = proxies.find(parent);
                                fallback |= retired.contains(parent) ||
                                            (proxy != proxies.end() &&
                                             proxy->second->drawable &&
                                             proxy->second->hasMesh);
                            });
                            if (refining && !fallback) uncovered.insert(c);
                        }
                    }
                    structure.slabs = std::move(next);
                    structure.built = std::move(job.source);
                    structure.covered = *job.plan;
                }
            }
        }
        // Out of view: its slabs go once no job uses the entry.
        if (!structure.wanted && !structure.job) {
            touched(structure.slabs);
            it = structures.erase(it);
            continue;
        }
        ++it;
    }
    if (changed.empty()) return;
    auto previous = voxels;
    mergeVoxels();
    if (previous && voxels) {
        for (auto c : uncovered) {
            if (proxies.contains(c) || retired.contains(c) ||
                !voxels->contains(c) || voxels->at(c).enclosed)
                continue;
            previews.push_back({c, revision, {}});
        }
    }
    if (previews.empty()) {
        markStale(changed);
    } else {
        staged = std::exchange(voxels, std::move(previous));
        stagedChanges = std::move(changed);
    }
}

void StructureLod::mergeVoxels() {
    // One structure in view (the usual case): share its slabs as they are.
    std::vector<const Structure*> holding;
    for (const auto& [key, structure] : structures)
        if (structure.slabs && structure.wanted && !structure.slabs->empty())
            holding.push_back(&structure);
    if (holding.size() == 1) {
        voxels = holding.front()->slabs;
    } else {
        // Match the material precedence of the detailed chunk.
        std::sort(holding.begin(), holding.end(),
                  [](const auto* a, const auto* b) {
                      return a->wanted->key < b->wanted->key;
                  });
        auto merged = std::make_shared<VoxelSlabs>();
        bool hasShapes = false;
        for (const auto* structure : holding)
            for (const auto& [coord, slab] : *structure->slabs) {
                hasShapes |= !slab.shapes.empty() || !slab.pieces.empty();
                auto [it, inserted] = merged->try_emplace(coord, slab);
                if (!inserted) it->second.merge(slab);
            }
        if (hasShapes) structure_voxels::markEnclosed(*merged, world.wrap());
        voxels = merged->empty() ? nullptr : std::move(merged);
    }
}

void StructureLod::markStale(const std::vector<ChunkCoord>& changed) {
    // Border faces look into the neighbours: they change too.
    std::unordered_set<ChunkCoord> stale;
    for (const auto& c : changed)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (std::abs(dx) + std::abs(dy) + std::abs(dz) > 1)
                        continue;
                    const int level = levelOf(c);
                    const auto base = baseOf(c);
                    if (const auto key = structure_voxels::keyOf(
                            level, int(base.x) + dx, int(base.y) + dy,
                            int(base.z) + dz, world.wrap()))
                        stale.insert(*key);
                }
    ++revision;
    for (auto& [coord, proxy] : proxies)
        if (stale.contains(coord)) proxy->staleRevision = revision;
}

size_t StructureLod::voxelSlabCount(int level) const {
    if (!voxels) return 0;
    if (level < 0) return voxels->size();
    return size_t(std::count_if(
        voxels->begin(), voxels->end(),
        [&](const auto& v) { return levelOf(v.first) == level; }));
}

void StructureLod::scanCaves(Vec3d eye) {
    using namespace std::chrono_literals;
    if (!world.caverns) return;
    const auto topology = world.topology();
    const auto centre = topology
                            .canonicalChunk(int(std::floor(eye.x / 16)), 0,
                                            int(std::floor(eye.z / 16)))
                            .canonical;
    if (centre != scanCentre) {
        scanCentre = centre;
        pendingColumns.clear();
        std::unordered_set<ChunkCoord> keep;
        for (int r = caveRadius; r >= 0; --r)
            for (int z = -r; z <= r; z++)
                for (int x = -r; x <= r; x++) {
                    if (std::max(std::abs(x), std::abs(z)) != r ||
                        x * x + z * z > caveRadius * caveRadius)
                        continue;
                    auto c = topology
                                 .canonicalChunk(int(centre.x) + x, 0,
                                                 int(centre.z) + z)
                                 .canonical;
                    if (keep.insert(c).second && !caveColumns.contains(c) &&
                        !scans.contains(c))
                        pendingColumns.push_back(c);
                }
        std::erase_if(caveColumns,
                      [&](const auto& e) { return !keep.contains(e.first); });
        chosenFor.reset();
    }
    for (auto it = scans.begin(); it != scans.end();) {
        if (it->second.wait_for(0s) != std::future_status::ready) {
            ++it;
            continue;
        }
        caveColumns[it->first] = it->second.get();
        it = scans.erase(it);
        chosenFor.reset();
    }
    while (!pendingColumns.empty() && scans.size() < 4) {
        const auto c = pendingColumns.back();
        pendingColumns.pop_back();
        scans.emplace(
            c, pool.submit_task(
                   [source = &world, definitions = &assets, cache = inputs, c] {
                       SurfaceSampler surface(*source, *definitions, cache);
                       return caves::visibleCells(*source->caverns, c.x, c.z,
                                                  surface);
                   },
                   BS::pr::low));
    }
}

void StructureLod::setCaveLights(const LightSourceRegistry& registry) {
    if (!world.caverns || (caveLights && lightsVersion == registry.version()))
        return;
    lightsVersion = registry.version();
    auto next = std::make_shared<std::vector<LightSource>>();
    registry.forEach(
        [&](auto, const LightSource& light) { next->push_back(light); });
    const auto topology = world.topology();
    ++revision;
    for (auto c : caveSlabs) {
        auto found = proxies.find(c);
        if (found == proxies.end()) continue;
        auto near = [&](const LightSource& s) {
            const auto p = topology.nearestPointImage(
                s.position[0], s.position[2], c.x * 16 + 8, c.z * 16 + 8);
            return std::abs(p.x - (c.x * 16 + 8)) <= 24 &&
                   std::abs(p.z - (c.z * 16 + 8)) <= 24 &&
                   std::abs(s.position[1] - (c.y * 16 + 8)) <= 24;
        };
        if (std::ranges::any_of(*next, near) ||
            (caveLights && std::ranges::any_of(*caveLights, near)))
            found->second->staleRevision = revision;
    }
    caveLights = std::move(next);
}

void StructureLod::edited(uint64_t column) {
    ++revision;
    const int cx = int(column >> 32), cz = int(uint32_t(column));
    for (auto& [coord, proxy] : proxies) {
        if (levelOf(coord) != 0) continue;
        const auto p =
            world.topology().nearestChunkImage(coord, cx, cz).unwrapped;
        if (std::max(std::abs(p.x - cx), std::abs(p.z - cz)) <=
            (world.caverns ? 2 : 1))
            proxy->staleRevision = revision;
    }
    // Force a new selection: the slab set of this column may have changed.
    chosenFor = nullptr;
}

void StructureLod::update(Vec3d eye, const TileBox& fullDetail,
                          std::shared_ptr<const EditMap> edits,
                          std::span<const TileBox> casterDetail) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Structures update");
    if (!std::ranges::equal(shadowDetail, casterDetail)) {
        shadowDetail.assign(casterDetail.begin(), casterDetail.end());
        for (auto& [key, structure] : structures)
            structure.plannedWanted.reset();
        replan = true;
    }
    snapshot = std::move(edits);
    collectStructures();
    planStructures(eye, fullDetail);
    requestStructures();
    collect();
    scanCaves(eye);
    if (!farCaves && world.caverns)
        farCaves = std::make_unique<caves::FarLod>(world, assets, pool, inputs,
                                                   budget * 3, viewDistance);
    if (farCaves) farCaves->update(eye, caveViewportHeight);
    choose(eye);
    request();
}

void StructureLod::choose(Vec3d eye) {
    const std::array<int, 3> cell{int(eye.x) / 32, int(eye.y) / 32,
                                  int(eye.z) / 32};
    if (world.caverns) {
        // A new coarse cell can see a different tunnel around a corner.
        const std::array<int, 3> focus{int(std::floor(eye.x / 4)),
                                       int(std::floor(eye.y / 4)),
                                       int(std::floor(eye.z / 4))};
        if (focus != caveFocus) {
            caveFocus = focus;
            chosenFor.reset();
        }
    }
    if (snapshot == chosenFor && voxels == voxelsChosenFor &&
        cell == chosenCell)
        return;
    chosenFor = snapshot;
    voxelsChosenFor = voxels;
    chosenCell = cell;
    struct Candidate {
        ChunkCoord coord;
        float distance;
    };
    std::vector<Candidate> candidates;
    std::unordered_set<ChunkCoord> listed;
    const auto consider = [&](ChunkCoord coord) {
        const auto base = baseOf(coord);
        const double span = spanOf(levelOf(coord)), half = span / 2;
        // The column copy nearest the eye (X wraps).
        const double x0 = drawTileX(base.x * span, span, eye.x),
                     z0 = drawTileZ(base.z * span, span, eye.z);
        const double dx = std::max({x0 - eye.x, 0.0, eye.x - x0 - span});
        const double dz = std::max({z0 - eye.z, 0.0, eye.z - z0 - span});
        if (std::hypot(dx, dz) >= viewDistance) return;
        if (!listed.insert(coord).second) return;
        const double cy = base.y * span + half;
        candidates.push_back(
            {coord, float(std::hypot(x0 + half - eye.x, cy - eye.y,
                                     z0 + half - eye.z))});
    };
    if (world.caverns) {
        const auto topology = world.topology();
        const auto considerCave = [&](ChunkCoord c) {
            const auto p =
                topology
                    .nearestChunkImage(c, int(std::floor(eye.x / 16)),
                                       int(std::floor(eye.z / 16)))
                    .unwrapped;
            const auto d =
                std::hypot(p.x * 16 + 8 - eye.x, c.y * 16 + 8 - eye.y,
                           p.z * 16 + 8 - eye.z);
            if (d > caveRadius * 16 + 16) return;
            if (listed.insert(c).second) candidates.push_back({c, float(d)});
        };
        for (auto c : caves::visibleWalls(topology, eye, caveRadius,
                                          caveColumns, snapshot.get()))
            considerCave(c);
        for (auto& [c, p] : proxies)
            if (listed.contains(c) != caveSlabs.contains(c))
                p->staleRevision = ++revision;
        caveSlabs = listed;
    }
    if (voxels)
        for (const auto& [coord, slab] : *voxels)
            if (!slab.enclosed) consider(coord);
    if (snapshot)
        for (const auto& [key, edit] : *snapshot) {
            // The column copy nearest the eye (X wraps).
            const double x0 = drawX(unsigned(key >> 32), eye.x),
                         z0 = drawZ(unsigned(uint32_t(key)), eye.z);
            const double dx =
                std::max({x0 - eye.x, 0.0, eye.x - x0 - Chunk::SIZE_X});
            const double dz =
                std::max({z0 - eye.z, 0.0, eye.z - z0 - Chunk::SIZE_Z});
            if (std::hypot(dx, dz) >= viewDistance) continue;
            for (const auto& [slabY, blob] : edit->structure)
                consider(ChunkCoord{unsigned(key >> 32), slabY,
                                    unsigned(uint32_t(key))});
        }
    std::sort(
        candidates.begin(), candidates.end(),
        [](const auto& a, const auto& b) { return a.distance < b.distance; });
    wanted.clear();
    deferred.clear();
    std::unordered_set<ChunkCoord> keep;
    for (const auto& c : candidates) {
        wanted.push_back(c.coord);
        keep.insert(c.coord);
        // Wanted again before its replacements were ready: back in use.
        if (const auto it = retired.find(c.coord);
            it != retired.end() && !proxies.contains(c.coord)) {
            retiredBytes -= it->second->bytes;
            residentOf(*it->second) += it->second->bytes;
            proxies.emplace(c.coord, std::move(it->second));
            retired.erase(it);
        }
    }
    // Removed structures and slabs out of view release their meshes. A
    // drawn structure slab replaced by another level (the eye moved) is
    // retired instead: drawn until its replacements are (see draw).
    for (auto it = proxies.begin(); it != proxies.end();)
        if (!keep.contains(it->first)) {
            auto& proxy = *it->second;
            residentOf(proxy) -= proxy.bytes;
            bool replaced = false;
            if (proxy.voxels && proxy.drawable && proxy.hasMesh && voxels)
                forEachOverlap(it->first, [&](const ChunkCoord& c) {
                    replaced = replaced || keep.contains(c);
                });
            if (replaced) {
                retiredBytes += proxy.bytes;
                retired[it->first] = std::move(it->second);
            }
            it = proxies.erase(it);
        } else
            ++it;
    // Retired proxies whose area left the view entirely go too.
    for (auto it = retired.begin(); it != retired.end();) {
        bool replaced = false;
        forEachOverlap(it->first, [&](const ChunkCoord& c) {
            replaced = replaced || keep.contains(c);
        });
        if (replaced) {
            ++it;
            continue;
        }
        retiredBytes -= it->second->bytes;
        it = retired.erase(it);
    }
    // Submit uncovered surfaces before refreshes and replacements
    // which can still draw a retired parent.
    if (!world.caverns)
        std::stable_partition(wanted.begin(), wanted.end(), [&](ChunkCoord c) {
            const auto it = proxies.find(c);
            return (it == proxies.end() || !it->second->drawable) &&
                   !shadowedByRetired(c);
        });
}

bool StructureLod::coveredByChunks(const ChunkCoord& c) const {
    if (!chunkDrawn || levelOf(c) != 0) return false;
    const int inner = drawnRadius - DrawnMargin;
    const int64_t dx = world.wrap().enabled()
                           ? world.wrap().deltaChunk(c.x, drawnCentre.x)
                           : int64_t(c.x) - int64_t(drawnCentre.x);
    if (std::abs(dx) > inner ||
        std::abs(int(c.y) - int(drawnCentre.y)) > inner ||
        std::abs(int(c.z) - int(drawnCentre.z)) > inner || !chunkDrawn(c))
        return false;
    // Have an exact proxy ready before the loaded chunk stops casting.
    const TileBox box =
        structure_voxels::boxOf({c, int(c.x), int(c.y), int(c.z), 0});
    return std::none_of(shadowDetail.begin(), shadowDetail.end(),
                        [&](const TileBox& detail) {
                            return structure_voxels::intersectsWrapped(
                                box, detail, world.wrap());
                        });
}

void StructureLod::collect() {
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
            auto it = proxies.find(job.slab);
            if (it == proxies.end()) continue;
            auto& proxy = *it->second;
            if (job.revision < proxy.staleRevision ||
                job.revision < proxy.builtRevision)
                continue;
            if (proxy.cpu && proxy.cpuRevision >= job.revision) continue;
            proxy.cpu = std::move(mesh);
            proxy.cpuRevision = job.revision;
        } catch (const std::exception& e) {
            std::cerr << "Structure LOD build failed: " << e.what() << '\n';
        }
    }
}

void StructureLod::request() {
    for (const auto& coord : wanted) {
        if (jobs.size() >= MaxJobs) break;
        if (deferred.contains(coord)) continue;
        auto& slot = proxies[coord];
        if (!slot) {
            slot = std::make_unique<Proxy>();
            slot->voxels = voxels && voxels->contains(coord);
        }
        auto& proxy = *slot;
        const bool current = proxy.drawable && !proxy.stale();
        const bool building =
            (proxy.cpu && proxy.cpuRevision >= proxy.staleRevision) ||
            std::any_of(jobs.begin(), jobs.end(), [&](const auto& j) {
                return j.slab == coord && j.revision >= proxy.staleRevision;
            });
        if (proxy.cpu && proxy.cpuRevision < proxy.staleRevision)
            proxy.cpu.reset();
        if (current || building) continue;
        // Its real chunk is drawn, well inside the detail box: no proxy
        // needed until the player walks away (DrawnMargin chunks).
        if (!proxy.drawable && coveredByChunks(coord)) continue;
        // New proxies only while the budget has room; rebuilds always.
        if (!world.caverns && !proxy.drawable &&
            residentOf(proxy) >= budgetOf(proxy))
            continue;
        jobs.push_back({coord, revision, buildMesh(coord, voxels)});
    }
}

std::future<ChunkMesh> StructureLod::buildMesh(
    ChunkCoord coord, std::shared_ptr<const VoxelSlabs> merged) {
    const bool walls = caveSlabs.contains(coord);
    const auto image = walls ? world.topology().nearestChunkImage(
                                   coord, scanCentre.x, scanCentre.z)
                             : ChunkImage{};
    const int spacing =
        walls && std::hypot(double(image.unwrapped.x) - scanCentre.x,
                            double(image.unwrapped.z) - scanCentre.z) < 5
            ? 2
            : 4;
    return pool.submit_task(
        [coord, walls, spacing, lights = caveLights, level = levelOf(coord),
         edits = snapshot, merged = std::move(merged), mesher = mesher,
         source = &world, definitions = &assets, shared = inputs] {
            ANYM_PROFILE_ZONE_NAMED("Worker/Structure LOD chunk");
            SurfaceSampler ground(*source, *definitions, shared, edits);
            std::unordered_map<ChunkCoord, std::unique_ptr<Chunk>> decoded;
            std::unordered_map<ChunkCoord, ChunkEnvironment> snow;
            const int s = 1 << level;
            const auto structureChunk = [&](ChunkCoord c) -> const Chunk* {
                auto [it, inserted] = decoded.try_emplace(c);
                if (inserted) {
                    const ChunkBlob* blob = nullptr;
                    if (edits && level == 0)
                        if (const auto edit = edits->find(editKey(c.x, c.z));
                            edit != edits->end())
                            blob = edit->second->slab(uint16_t(c.y));
                    if (blob) {
                        it->second = std::make_unique<Chunk>();
                        chunk_codec::decode(**blob, *it->second);
                    }
                    // Structure voxels fill the air of the slab.
                    const VoxelSlab* w = nullptr;
                    if (merged)
                        if (const auto found = merged->find(c);
                            found != merged->end())
                            w = &found->second;
                    if (w) {
                        if (!it->second) it->second = std::make_unique<Chunk>();
                        structure_voxels::stamp(*it->second, *w);
                        for (const auto& [cell, layer] : w->snow) {
                            const int x =
                                int(c.x) * Chunk::SIZE_X + cell % Chunk::SIZE_X;
                            const int y = int(baseOf(c).y) * Chunk::SIZE_Y +
                                          cell / Chunk::SIZE_X % Chunk::SIZE_Y;
                            const int z =
                                int(c.z) * Chunk::SIZE_Z +
                                cell / (Chunk::SIZE_X * Chunk::SIZE_Y);
                            auto solid =
                                it->second->solidCellAt(cell).geometry();
                            if (solid.empty() &&
                                y * s + s / 2 <= ground.height(x * s + s / 2,
                                                               z * s + s / 2)) {
                                if (level != 0 || y < ground.height(x, z))
                                    continue;
                                const auto shape = ground.groundShape(x, z);
                                if (!shape.code()) continue;
                                solid.tryAdd({1, 1, shape});
                            }
                            auto fill = solid.freeSpaceBetween(
                                layer.low, layer.high, layer.block,
                                uint32_t{0x40000000});
                            if (!fill.empty())
                                snow[c].emplace(
                                    cell,
                                    std::make_shared<
                                        const tile_geometry::CellGeometry>(
                                        std::move(fill)));
                        }
                    }
                }
                return it->second.get();
            };
            static const Tile air{};
            static const Tile solid = [] {
                Tile tile;
                tile.block_id = 1;
                return tile;
            }();
            // Coarse levels: everything below is in cells of s tiles.
            const int width = ground.width() / s,
                      depth = (ground.depth() + s - 1) / s,
                      height = (WORLD_HEIGHT_Y + s - 1) / s;
            const auto* self = structureChunk(coord);
            ChunkMesh mesh;
            if (self)
                mesh = mesher.build(
                    *self, baseOf(coord),
                    [&](int x, int y, int z) -> ChunkMesher::Neighbour {
                        if (level == 0 && source->caverns) {
                            const auto p = source->topology()
                                               .canonicalTile(x, z)
                                               .canonical;
                            x = p.x;
                            z = p.z;
                        } else if (width > 0)
                            x = int(WorldWrap::mod(x, width));
                        if (x < 0 || z < 0 || y < 0 || z >= depth ||
                            y >= height)
                            return &air;
                        const ChunkCoord c =
                            withLevel({unsigned(x / Chunk::SIZE_X),
                                       unsigned(y / Chunk::SIZE_Y),
                                       unsigned(z / Chunk::SIZE_Z)},
                                      level);
                        if (const auto* chunk = structureChunk(c)) {
                            const int lx = x % Chunk::SIZE_X,
                                      ly = y % Chunk::SIZE_Y,
                                      lz = z % Chunk::SIZE_Z;
                            const auto& tile = chunk->tiles[lz][ly][lx];
                            if (const auto layer = snow.find(c);
                                layer != snow.end()) {
                                const auto fill =
                                    layer->second.find(Chunk::cell(lx, ly, lz));
                                if (fill != layer->second.end())
                                    return {*chunk, lx, ly, lz, fill->second};
                            }
                            if (tile.isSolid()) return {*chunk, lx, ly, lz};
                        }
                        // Faces resting on the (possibly edited) ground hide
                        // (a cell by the ground at its centre). Carry the
                        // ground profile too: a thin wall over a partially
                        // occupied substrate cell exposes only the remainder.
                        const int groundX = x * s + s / 2;
                        const int groundZ = z * s + s / 2;
                        const int tileY = y * s + s / 2;
                        if (tileY <= ground.height(groundX, groundZ)) {
                            if (level == 0 &&
                                ground.hollow(groundX, tileY, groundZ))
                                return &air;
                            if (ground.hasCliffRoof(groundX, groundZ)) {
                                const auto col =
                                    ground.column(groundX, groundZ);
                                if (tileY > col.floorY &&
                                    tileY < col.roofUnderY)
                                    return &air;
                            }
                            return {&solid,
                                    ground.groundShape(groundX, groundZ)};
                        }
                        return &air;
                    },
                    {}, {}, {},
                    snow.contains(coord) ? &snow.at(coord) : nullptr);
            const auto base = baseOf(coord);
            for (auto& v : mesh.vertices) {
                // Probe just outside the face, in the rendered X image.
                const int x = int(std::floor(
                    (base.x * Chunk::SIZE_X + v.x + .01f * v.nx) * s));
                const int z = int(std::floor(
                    (base.z * Chunk::SIZE_Z + v.z + .01f * v.nz) * s));
                const auto water = ground.waterAt(x, z);
                v.u = -2.f - water.surfaceY;
            }
            if (walls)
                caves::appendWalls(
                    mesh, coord, *source, ground, edits.get(), spacing,
                    lights ? std::span<const LightSource>(*lights)
                           : std::span<const LightSource>{},
                    definitions->hasStorage<Flora>()
                        ? std::span<const Flora>(
                              definitions->getStorage<Flora>().items)
                        : std::span<const Flora>{});
            return mesh;
        },
        BS::pr::low);
}

size_t StructureLod::upload(IRenderer& renderer, size_t limit,
                            const Hidden& hidden) {
    size_t uploaded = 0;
    for (const auto& coord : wanted) {
        auto it = proxies.find(coord);
        if (it == proxies.end() || !it->second->cpu) continue;
        auto& proxy = *it->second;
        const auto& cpu = *proxy.cpu;
        const size_t bytes = cpu.vertices.size() * sizeof(BlockVertex) +
                             cpu.indices.size() * sizeof(uint32_t);
        const bool coarse = levelOf(coord) > 0;
        // Coarse meshes reach the GPU merged (rebuildGroups), within the
        // same per-frame limit.
        if (!coarse && uploaded && uploaded + bytes > limit) break;
        if (world.caverns && !proxy.voxels) {
            // Keep the nearest walls resident. Reconsider discarded slabs
            // on the next selection change, without blocking convergence.
            for (auto i = wanted.rbegin();
                 resident - proxy.bytes + bytes > budget &&
                 i != wanted.rend() && *i != coord;
                 ++i) {
                auto victim = proxies.find(*i);
                if (!caveSlabs.contains(*i) || victim == proxies.end() ||
                    victim->second->voxels || !victim->second->bytes)
                    continue;
                resident -= victim->second->bytes;
                deferred.insert(*i);
                proxies.erase(victim);
            }
            if (resident - proxy.bytes + bytes > budget) {
                deferred.insert(coord);
                proxy.cpu.reset();
                continue;
            }
        } else if (!proxy.drawable &&
                   residentOf(proxy) + bytes > budgetOf(proxy))
            continue;
        if (coarse) {
            proxy.merged = std::move(proxy.cpu);
            proxy.mesh = MeshHandle{};
        } else {
            MeshHandle mesh;
            if (!cpu.vertices.empty()) {
                mesh.initDynamic<BlockVertex>(&renderer, cpu.vertices.size(),
                                              cpu.indices.size());
                const auto& gpu = std::get<DynamicMesh>(mesh.get());
                if (!bgfx::isValid(gpu.vbh) || !bgfx::isValid(gpu.ibh))
                    continue;
                mesh.update(cpu.vertices.data(), cpu.vertices.size(),
                            cpu.indices.data(), cpu.indices.size(), true);
            }
            // The previous mesh is released here, after its last draw.
            proxy.mesh = std::move(mesh);
            proxy.hasMesh = !cpu.vertices.empty();
            uploaded += bytes;
        }
        if (coarse) proxy.hasMesh = !proxy.merged->vertices.empty();
        residentOf(proxy) = residentOf(proxy) - proxy.bytes + bytes;
        proxy.bytes = bytes;
        const auto base = baseOf(coord);
        const float span = float(spanOf(levelOf(coord)));
        proxy.bounds = {float(base.x) * span,     float(base.y) * span,
                        float(base.z) * span,     float(base.x + 1) * span,
                        float(base.y + 1) * span, float(base.z + 1) * span};
        proxy.builtRevision = proxy.cpuRevision;
        proxy.drawable = true;
        proxy.cpu.reset();
        if (!coarse && uploaded >= limit) break;
    }
    // Replacements ready: retired proxies go, and the groups holding either
    // are rebuilt in this same frame (no hole, no overlap).
    const bool released = releaseRetired(hidden);
    uploaded += rebuildGroups(renderer, limit > uploaded ? limit - uploaded : 0,
                              released);
    if (farCaves)
        uploaded +=
            farCaves->upload(renderer, limit > uploaded ? limit - uploaded : 0);
    return uploaded;
}

size_t StructureLod::rebuildGroups(IRenderer& renderer, size_t limit,
                                   bool force) {
    struct Wanted {
        std::vector<std::pair<ChunkCoord, const Proxy*>> members;
    };
    std::unordered_map<ChunkCoord, Wanted> next;
    std::vector<ChunkCoord> order;  // nearest group first
    const auto add = [&](const ChunkCoord& coord, const Proxy& proxy) {
        const auto key = groupOf(coord);
        auto [it, inserted] = next.try_emplace(key);
        if (inserted) order.push_back(key);
        it->second.members.emplace_back(coord, &proxy);
    };
    for (const auto& coord : wanted) {
        if (levelOf(coord) == 0) continue;
        const auto it = proxies.find(coord);
        if (it == proxies.end()) continue;
        const auto& proxy = *it->second;
        if (proxy.drawable && proxy.hasMesh && proxy.merged &&
            !shadowedByRetired(coord))
            add(coord, proxy);
    }
    for (const auto& [coord, proxy] : retired)
        if (levelOf(coord) > 0 && proxy->hasMesh && proxy->merged)
            add(coord, *proxy);
    // Groups left with no member.
    for (auto it = groups.begin(); it != groups.end();)
        if (!next.contains(it->first))
            it = groups.erase(it);
        else
            ++it;
    size_t uploaded = 0;
    for (const auto& key : order) {
        auto& members = next.at(key).members;
        std::sort(members.begin(), members.end(),
                  [](const auto& a, const auto& b) {
                      return lessCoord(a.first, b.first);
                  });
        std::vector<ChunkCoord> coords;
        std::vector<uint64_t> revisions;
        size_t vertices = 0, indices = 0;
        for (const auto& [coord, proxy] : members) {
            coords.push_back(coord);
            revisions.push_back(proxy->builtRevision);
            vertices += proxy->merged->vertices.size();
            indices += proxy->merged->indices.size();
        }
        auto& group = groups[key];
        if (group.members == coords && group.revisions == revisions) continue;
        const size_t bytes =
            vertices * sizeof(BlockVertex) + indices * sizeof(uint32_t);
        if (!force && uploaded && uploaded + bytes > limit) continue;
        // Members in group-local cells: offset each slab's mesh.
        const auto groupBase = baseOf(key);
        ChunkMesh mesh;
        mesh.vertices.reserve(vertices);
        mesh.indices.reserve(indices);
        const int level = levelOf(key);
        const float span = float(spanOf(level));
        AABB bounds{FLT_MAX, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (const auto& [coord, proxy] : members) {
            const auto base = baseOf(coord);
            const float ox = float((base.x - groupBase.x * GroupSide) *
                                   Chunk::SIZE_X),
                        oy = float((base.y - groupBase.y * GroupSide) *
                                   Chunk::SIZE_Y),
                        oz = float((base.z - groupBase.z * GroupSide) *
                                   Chunk::SIZE_Z);
            const auto first = uint32_t(mesh.vertices.size());
            for (auto v : proxy->merged->vertices) {
                v.x += ox;
                v.y += oy;
                v.z += oz;
                mesh.vertices.push_back(v);
            }
            for (const auto i : proxy->merged->indices)
                mesh.indices.push_back(first + i);
            bounds.minX = std::min(bounds.minX, float(base.x) * span);
            bounds.minY = std::min(bounds.minY, float(base.y) * span);
            bounds.minZ = std::min(bounds.minZ, float(base.z) * span);
            bounds.maxX = std::max(bounds.maxX, float(base.x + 1) * span);
            bounds.maxY = std::max(bounds.maxY, float(base.y + 1) * span);
            bounds.maxZ = std::max(bounds.maxZ, float(base.z + 1) * span);
        }
        MeshHandle gpu;
        if (!mesh.vertices.empty()) {
            gpu.initDynamic<BlockVertex>(&renderer, mesh.vertices.size(),
                                         mesh.indices.size());
            const auto& handles = std::get<DynamicMesh>(gpu.get());
            // Out of handles: keep the old mesh, retry next frame.
            if (!bgfx::isValid(handles.vbh) || !bgfx::isValid(handles.ibh))
                continue;
            gpu.update(mesh.vertices.data(), mesh.vertices.size(),
                       mesh.indices.data(), mesh.indices.size(), true);
        }
        // The previous mesh is released here, after its last draw.
        group.mesh = std::move(gpu);
        group.hasMesh = !mesh.vertices.empty();
        group.members = std::move(coords);
        group.revisions = std::move(revisions);
        group.bounds = bounds;
        uploaded += bytes;
    }
    return uploaded;
}

size_t StructureLod::backlog() const {
    // Structures whose planned slabs are not rasterized yet count too.
    const size_t pendingStructures = std::count_if(
        structures.begin(), structures.end(), [](const auto& entry) {
            const auto& s = entry.second;
            return s.wanted && (s.job || !s.pendingPlan.empty() || !s.built ||
                                s.built->revision != s.wanted->revision);
        });
    return scans.size() + pendingColumns.size() + previews.size() +
           pendingStructures + (farCaves ? farCaves->backlog() : 0) +
           std::count_if(wanted.begin(), wanted.end(), [&](const auto& c) {
               if (deferred.contains(c)) return false;
               const auto it = proxies.find(c);
               if (it == proxies.end() || !it->second->drawable)
                   return !coveredByChunks(c);
               if (it->second->stale()) return true;
               // Coarse: drawn once in its group's mesh.
               return levelOf(c) > 0 && it->second->hasMesh && !inGroupMesh(c);
           });
}
