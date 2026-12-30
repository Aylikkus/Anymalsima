#include "world/hydrology/surface_ice.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_map>

#include "world/climate/world_calendar.hpp"
#include "world/climate/world_climate.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/fluid_cell.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/world.hpp"

namespace surface_ice {
namespace {

constexpr tile_geometry::PieceId PieceBase = 0x60000000u;

bool frozenFilm(const SurfaceIceState& state) {
    return state.fractured && !state.body && !state.reach && state.through &&
           state.frozen > 0 && state.frozen < WaterFilmUnits &&
           state.thickness < WaterFilmUnits / float(WaterUnitsPerBlock);
}

std::optional<int> thawCapacity(const Reservoirs& water, const Terrain& terrain,
                                TilePos cell) {
    const auto geometry = terrain.cell(cell);
    if (!geometry) return std::nullopt;
    if (geometry->empty()) return WaterUnitsPerBlock;
    return water.partialCellWater()
               ? fluid::Profile::make(*geometry).unitsAt(1.f)
               : 0;
}

}  // namespace

float stageThickness(uint8_t stage) {
    return StageThickness[std::min<size_t>(stage, StageThickness.size() - 1)];
}

WaterVolume waterUnitsForMetres(double metres) {
    return WaterVolume(std::llround(std::max(0.0, metres) * IceSpecificGravity *
                                    WaterUnitsPerBlock));
}

float regionalThickness(WaterSurface water, float target) {
    if (!water.wet() || (water.edited && !water.body && !water.reach)) return 0;
    if (water.body == GeneratedHydrology::Sea && !water.reach)
        target -= .04f;  // Approximately 2 °C below freshwater.
    return target + 1e-6f >= .01f ? target : 0.f;
}

static float seasonalTarget(float temperature) {
    return temperature < -.1f ? std::min(1.f, -temperature * .02f) : 0.f;
}

bool Regional::update(double worldDays) {
    if (world.width <= 0 || world.height <= 0 || world.regions.empty())
        return false;
    const int64_t step = int64_t(std::floor(worldDays / 5.0));
    if (step == lastStep) return false;
    lastStep = step;
    lastDays = double(step) * 5.;
    width = int(world.width);
    height = int(world.height);
    std::vector<float> next(size_t(width) * height);
    const bool first = feature.empty();
    if (first) {
        feature.resize(next.size());
        if (world.isSphere()) {
            // Permanent feature ice follows the same region flags and coastal
            // shelf rule as a torus. Resolve the signed neighbour images
            // through the atlas topology so sheets and shelves continue
            // across octant seams instead of wrapping X/Z independently.
            const auto topology = world.topology();
            const auto regionAt = [&](int rx, int rz) -> const Region& {
                const auto image = topology.canonicalRegion(rx, rz);
                return world.regions[size_t(image.canonicalZ) * width +
                                     image.canonicalX];
            };
            for (int rz = 0; rz < height; ++rz)
                for (int rx = 0; rx < width; ++rx)
                    feature[size_t(rz) * width + rx] =
                        uint8_t(iceFeatureDepth(rx, rz, regionAt));
        }
    }
    const bool sphere = world.isSphere();
    for (int rz = 0; rz < height; ++rz) {
        for (int rx = 0; rx < width; ++rx) {
            const auto i = size_t(rz) * width + rx;
            const auto& region = world.regions[i];
            // Sphere seasonal ice follows the shared spherical latitude.
            const float seasonal =
                sphere ? world_climate::seasonalOffsetSphere(
                             world.topology()
                                 .directionAt((rx + .5) * WorldWrap::RegionSize,
                                              (rz + .5) * WorldWrap::RegionSize)
                                 .y,
                             lastDays)
                       : world_climate::seasonalOffsetC(rz, height, lastDays);
            if (first && !sphere) {
                const auto depth = permanentIceDepth(region);
                if (depth) feature[i] = uint8_t(depth);
                if (depth == 16 ||
                    (depth && region.land_height_m < SEA_LEVEL_Y)) {
                    const uint8_t shelf = depth == 16 ? 1 : SeaIceShelf;
                    for (int z = std::max(0, rz - 1);
                         z <= std::min(height - 1, rz + 1); ++z)
                        for (int dx : {-1, 0, 1}) {
                            const int x = (rx + dx + width) % width;
                            const auto k = size_t(z) * width + x;
                            if ((!feature[k] ||
                                 (feature[k] == SeaIceShelf && shelf == 1)) &&
                                world.regions[k].land_height_m >= SEA_LEVEL_Y)
                                feature[k] = shelf;
                        }
                }
            }
            const float temperature = region.temperature_c + seasonal;
            next[i] = seasonalTarget(temperature);
        }
    }
    if (values == next) return false;
    values = std::move(next);
    ++revision_;
    return true;
}

int Regional::featureDepthAt(int tileX, int tileZ, bool sea) const {
    return regionalFeatureDepth(world, feature, tileX, tileZ, sea);
}

int regionalFeatureDepth(const World& world, std::span<const uint8_t> features,
                         int tileX, int tileZ, bool sea) {
    if (features.empty() || world.width <= 0 || world.height <= 0 ||
        features.size() != size_t(world.width) * world.height)
        return 0;
    const auto wrap = world.wrap();
    if (world.isSphere()) {
        const auto topology = world.topology();
        const auto image = topology.canonicalTile(tileX, tileZ);
        if (sphereColdWaterIce(SurfaceField::fromWorld(world),
                               world.generatorVersion, image.canonical.x,
                               image.canonical.z, world.featureContext.get()))
            return features::iceProfile(world.featureContext.get())
                .sheet.depth_m;
        const int periodX = int(world.width) * WorldWrap::RegionSize;
        const int periodZ = int(world.height) * WorldWrap::RegionSize;
        return featureIceDepthAt(
            image.canonical.x, image.canonical.z, periodX, periodZ,
            world.genSettings.feature_seed,
            [&](int rx, int rz) {
                const auto region = topology.canonicalRegion(rx, rz);
                return iceFeatureForWater(
                    features[size_t(region.canonicalZ) * world.width +
                             region.canonicalX],
                    sea);
            },
            world.featureContext.get());
    }
    int z = tileZ;
    if (wrap.wrapsZ())
        z = int(WorldWrap::mod(z, world.height * WorldWrap::RegionSize));
    else
        z = std::clamp(z, 0, int(world.height) * WorldWrap::RegionSize - 1);
    return featureIceDepthAt(
        wrap.wrapTile(tileX), z, wrap.tiles, wrap.depth,
        world.genSettings.feature_seed,
        [&](int rx, int rz) {
            const int row = wrap.wrapsZ()
                                ? int(WorldWrap::mod(rz, world.height))
                                : std::clamp(rz, 0, int(world.height) - 1);
            return iceFeatureForWater(
                features[size_t(row) * world.width + wrap.wrapRegion(rx)], sea);
        },
        world.featureContext.get());
}

bool Regional::featureAt(int tileX, int tileZ) const {
    return featureDepthAt(tileX, tileZ) > 0;
}

float Regional::targetAt(int tileX, int tileZ) const {
    if (const auto depth = featureDepthAt(tileX, tileZ)) return float(depth);
    if (world.isSphere()) {
        const auto sample =
            world_climate::at(world, double(tileX) + .5, double(tileZ) + .5,
                              lastDays, std::nullopt, false);
        return seasonalTarget(sample.temperatureC);
    }
    return seasonalTargetAt(world, values, tileX, tileZ);
}

template <typename Target>
static float interpolateTarget(const World& world, int tileX, int tileZ,
                               Target target) {
    const int height = world.height;
    constexpr double size = WorldWrap::RegionSize;
    const auto wrap = world.wrap();
    const double fx = (wrap.wrapTile(tileX) + .5) / size - .5;
    const double fz =
        ((wrap.wrapsZ()
              ? wrap.wrapTileZ(tileZ)
              : std::clamp(tileZ, 0, int(world.height) * int(size) - 1)) +
         .5) /
            size -
        .5;
    const int gx = int(std::floor(fx)), gz = int(std::floor(fz));
    const double tx = fx - gx, tz = fz - gz;
    float result = 0;
    for (int dz = 0; dz < 2; ++dz) {
        const int rz = wrap.wrapsZ() ? int(wrap.wrapRegionZ(gz + dz))
                                     : std::clamp(gz + dz, 0, height - 1);
        for (int dx = 0; dx < 2; ++dx) {
            const int rx = int(world.wrap().wrapRegion(gx + dx));
            const float weight =
                float((dx ? tx : 1. - tx) * (dz ? tz : 1. - tz));
            result += target(rx, rz) * weight;
        }
    }
    return result;
}

float seasonalTargetAt(const World& world, std::span<const float> targets,
                       int tileX, int tileZ) {
    if (targets.size() != size_t(world.width) * world.height || targets.empty())
        return 0;
    return interpolateTarget(world, tileX, tileZ, [&](int rx, int rz) {
        return targets[size_t(rz) * world.width + rx];
    });
}

float seasonalTargetAt(const World& world, double worldDays, int tileX,
                       int tileZ) {
    const double day = std::floor(worldDays / 5.) * 5.;
    if (world.isSphere()) {
        const auto sample =
            world_climate::at(world, double(tileX) + .5, double(tileZ) + .5,
                              day, std::nullopt, false);
        return seasonalTarget(sample.temperatureC);
    }
    return interpolateTarget(world, tileX, tileZ, [&](int rx, int rz) {
        const auto& region = world.regions[size_t(rz) * world.width + rx];
        return seasonalTarget(
            region.temperature_c +
            world_climate::seasonalOffsetC(rz, world.height, day));
    });
}

UpdateStats Simulation::update(Reservoirs& water, const Terrain& terrain,
                               const TemperatureFn& temperature, double day,
                               double dtDays, int centreX, int centreZ,
                               int radius, size_t budget, size_t start) {
    UpdateStats stats;
    if (dtDays <= 0 || radius < 0 || budget == 0) return stats;
    const size_t side = size_t(radius) * 2 + 1;
    const size_t count = side * side;
    if (start >= count) return stats;
    const size_t end = start + std::min(budget, count - start);
    std::vector<std::pair<SurfaceKey, SurfaceIceInput>> progressUpdates;
    for (size_t row = start / side; row * side < end; ++row) {
        const size_t rowStart = row * side;
        const size_t rowEnd = std::min(rowStart + side, end);
        const int dz = int(row) - radius;
        for (size_t i = std::max(start, rowStart); i < rowEnd; ++i) {
            const int dx = int(i - rowStart) - radius;
            int x = centreX + dx;
            int z = centreZ + dz;
            terrain.canonicalize(x, z);
            if (x < 0 || z < 0 || !terrain.inBounds(x, z)) continue;
            const auto sample = terrain.column(x, z);
            if (!sample) continue;
            const auto current = water.snapshot();
            const auto* prior = current->surfaceIceAt(x, z);
            const SurfaceKey key{x, z};
            const bool wet = sample->water.wet();
            // Old fracture records could turn a one-unit runoff film into a
            // floating lid. Release its credit using the raw cell capacity.
            if (prior && frozenFilm(*prior)) {
                const auto frozen = prior->frozen;
                if (breakPatch(water, terrain, {x, prior->cellY, z}, day)) {
                    stats.thawed += frozen;
                    stats.changedColumns.push_back(key);
                    ++stats.changed;
                }
                continue;
            }
            if ((!wet || sample->transientFilm) &&
                (!prior || prior->frozen <= 0)) {
                if (prior && prior->progress != 0)
                    progressUpdates.emplace_back(
                        key, SurfaceIceInput{.cellY = prior->cellY});
                continue;
            }
            ++stats.visited;
            const double surface =
                wet ? sample->water.height() : double(prior->waterline);
            const int bed = wet && sample->water.edited &&
                                    !sample->water.body && !sample->water.reach
                                ? sample->water.topTile()
                                : sample->ground + 1;
            double depth = std::max(0.0, surface - bed);
            if (!wet) depth = std::max(depth, double(prior->thickness));
            if (depth <= 1e-6) continue;
            const bool frozen = prior && prior->frozen > 0;
            SurfaceIceInput phase;
            phase.body = frozen
                             ? prior->body
                             : (sample->water.reach ? 0 : sample->water.body);
            phase.reach = frozen ? prior->reach : sample->water.reach;
            phase.cellY =
                frozen ? prior->cellY : int(std::floor(surface - 1e-4));
            if (phase.cellY < 0 || phase.cellY >= terrain.maxY()) continue;
            phase.thickness = frozen ? prior->thickness : 0.f;
            phase.stage = frozen ? prior->stage : 0;
            phase.through = frozen && prior->through;
            phase.waterline = frozen ? prior->waterline : float(surface);
            // Leave a lid in place when the underlying water retreats. A
            // newly arriving surface can support it again at its underside.
            phase.stranded =
                frozen && !phase.through &&
                (!wet || surface + .005 < phase.waterline - phase.thickness);
            const bool sameSource =
                wet && phase.reach == sample->water.reach &&
                phase.body == (sample->water.reach ? 0 : sample->water.body) &&
                (phase.body || phase.reach ||
                 phase.cellY == sample->water.topTile());
            if (sameSource && (phase.body || phase.reach))
                phase.waterline = std::max(phase.waterline, float(surface));

            const float freezingPoint =
                phase.body == GeneratedHydrology::Sea ? -2.f : 0.f;
            const float temp =
                temperature(x, z, phase.waterline, day) - freezingPoint;
            const double hours =
                24. * (prior && prior->fractured
                           ? std::clamp(day - prior->appliedDay, 0., dtDays)
                           : dtDays);
            const double rate = temp < 0
                                    ? FreezeMetresPerHourPerC * -temp * hours *
                                          (phase.reach ? FlowFreezeFactor : 1.)
                                    : -ThawMetresPerHourPerC * temp * hours;
            phase.progress = (prior ? prior->progress : 0) +
                             int64_t(std::llround(std::clamp(rate, -2., 2.) *
                                                  ProgressPerMetre));

            const double maxThickness =
                std::min<double>(depth, StageThickness.back());
            WaterVolume remaining = frozen ? prior->frozen : 0;
            for (size_t step = 0; step < StageThickness.size(); ++step) {
                const bool growing = phase.progress > 0 && temp < 0 &&
                                     sameSource && !phase.stranded;
                const bool melting =
                    phase.progress < 0 && temp > 0 && remaining;
                if (!growing && !melting) break;
                auto next = phase;
                double target = 0.;
                if (growing) {
                    next.stage = std::min<uint8_t>(phase.stage + 1, 6);
                    target =
                        std::min<double>(StageThickness[next.stage], depth);
                    next.through = target >= depth - 1e-4;
                    if (next.through) next.stage = ThroughStage;
                    if (target <= phase.thickness + 1e-5) break;
                } else {
                    next.stage =
                        phase.through || phase.stage <= 1 ? 0 : phase.stage - 1;
                    target = stageThickness(next.stage);
                    next.through = false;
                    if (target >= phase.thickness) break;
                }
                const auto needed = int64_t(std::llround(
                    (target - phase.thickness) * ProgressPerMetre));
                if (std::abs(phase.progress) < std::abs(needed)) break;
                next.thickness = float(target);
                next.progress -= needed;
                const auto amount =
                    melting && target == 0.
                        ? remaining
                        : std::abs(waterUnitsForMetres(target) -
                                   waterUnitsForMetres(phase.thickness));
                if (amount <= 0) break;

                WaterVolume moved = 0;
                if (growing) {
                    if (!phase.body && !phase.reach && !sample->water.edited)
                        terrain.adoptWater(x, phase.cellY, z);
                    moved = water.freezeSurface(key, amount, next, day);
                    stats.frozen += moved;
                    remaining += moved;
                } else {
                    std::optional<int> capacity;
                    if (!phase.body && !phase.reach) {
                        capacity =
                            thawCapacity(water, terrain, {x, phase.cellY, z});
                        if (!capacity) break;
                    }
                    moved = water.thawSurface(key, amount, next, day, capacity);
                    stats.thawed += moved;
                    remaining -= moved;
                }
                if (moved <= 0) break;
                if (moved < amount) {
                    const double fraction = double(moved) / double(amount);
                    phase.thickness = float(
                        std::lerp(double(phase.thickness), target, fraction));
                    phase.progress -= int64_t(std::llround(needed * fraction));
                    break;
                }
                phase = next;
            }
            if ((phase.progress > 0 &&
                 (!sameSource || phase.stranded ||
                  phase.thickness >= maxThickness - 1e-5)) ||
                (phase.progress < 0 && !remaining))
                phase.progress = 0;
            phase.progress =
                std::clamp(phase.progress, -ProgressPerMetre, ProgressPerMetre);
            const auto latest = water.snapshot();
            const auto* applied = latest->surfaceIceAt(x, z);
            if ((!applied && phase.progress != 0) ||
                (applied && (applied->progress != phase.progress ||
                             applied->thickness != phase.thickness ||
                             applied->waterline != phase.waterline ||
                             applied->stranded != phase.stranded)))
                progressUpdates.emplace_back(key, phase);

            if (remaining != (frozen ? prior->frozen : 0) ||
                (remaining && (phase.waterline != prior->waterline ||
                               phase.stranded != prior->stranded))) {
                stats.changedColumns.push_back(key);
                ++stats.changed;
            }
        }
    }
    water.setSurfaceIce(progressUpdates, day);
    return stats;
}

bool Simulation::breakPatch(Reservoirs& water, const Terrain& terrain,
                            TilePos contact, double day) {
    int keyX = contact.x, keyZ = contact.z;
    terrain.canonicalize(keyX, keyZ);
    const SurfaceKey key{keyX, keyZ};
    if (!terrain.inBounds(key.x, key.z)) return false;
    const auto current = water.snapshot();
    const auto* state = current->surfaceIceAt(key.x, key.z);
    if (!state || state->frozen <= 0 ||
        contact.y <
            int(std::floor(state->waterline - state->thickness + 1e-5)) ||
        contact.y > int(std::floor(state->waterline - 1e-5)))
        return false;
    const auto capacity =
        state->body || state->reach
            ? std::optional<int>{0}
            : thawCapacity(water, terrain, {key.x, state->cellY, key.z});
    return capacity && water.breakSurface(key, contact.y, *capacity, day);
}

void IceCover::rebuild(Reservoirs& water, const Terrain& terrain,
                       uint8_t iceBlock,
                       const std::set<std::pair<unsigned, unsigned>>* changed) {
    const auto current = water.snapshot();
    std::unordered_map<ChunkCoord, ChunkEnvironment> cells;
    const auto project =
        [&](const SurfaceKey& key, const SurfaceIceState& state,
            std::unordered_map<ChunkCoord, ChunkEnvironment>& out) {
            if (state.frozen <= 0 || state.thickness <= 0 || frozenFilm(state))
                return;
            const double top = state.waterline;
            const double bottom = std::max(0., top - state.thickness);
            lids_[{key.x, key.z}] = {int32_t(std::llround(top * 1'000'000.0)),
                                     state.thickness,
                                     state.through && !state.stranded};
            if (!iceBlock) return;
            // Only loaded columns need near geometry. The distant top above is
            // kept so an unloaded frozen shore still reaches the height field.
            const int first = std::max(0, int(std::floor(bottom + 1e-5)));
            const int last =
                std::min(terrain.maxY() - 1, int(std::floor(top - 1e-5)));
            for (int y = first; y <= last; ++y) {
                auto substrate = terrain.cell({key.x, y, key.z});
                if (!substrate || substrate->isFull()) continue;
                const float low = float(std::max(bottom - y, 0.));
                const float high = float(std::min(top - y, 1.));
                if (!(high > low + 1e-6f)) continue;
                auto fill = substrate->freeSpaceBetween(
                    low, high, iceBlock,
                    PieceBase + (uint32_t(key.z) << 12) +
                        uint32_t(key.x & 0xFFF));
                if (fill.empty()) continue;
                const ChunkCoord coord{unsigned(key.x / Chunk::SIZE_X),
                                       unsigned(y / Chunk::SIZE_Y),
                                       unsigned(key.z / Chunk::SIZE_Z)};
                const uint16_t index =
                    Chunk::cell(key.x % Chunk::SIZE_X, y % Chunk::SIZE_Y,
                                key.z % Chunk::SIZE_Z);
                auto& chunk = out[coord];
                const auto existing = chunk.find(index);
                if (existing != chunk.end()) fill.append(*existing->second);
                chunk.insert_or_assign(
                    index, std::make_shared<const tile_geometry::CellGeometry>(
                               std::move(fill)));
            }
        };
    const auto same = [](const ChunkEnvironment& a, const ChunkEnvironment& b) {
        return std::ranges::equal(a, b, [](const auto& x, const auto& y) {
            return x.first == y.first &&
                   (x.second == y.second || *x.second == *y.second);
        });
    };

    if (!changed) {
        lids_.clear();
        for (const auto& [key, state] : current->surfaceIce)
            project(key, state, cells);
        std::erase_if(cells,
                      [](const auto& item) { return item.second.empty(); });
        auto next = std::make_shared<EnvironmentMap>();
        changed_.clear();
        for (const auto& [coord, chunk] : *environment_) {
            (void)chunk;
            if (!cells.contains(coord)) changed_.push_back(coord);
        }
        for (auto& [coord, chunk] : cells) {
            if (const auto before = environment_->find(coord);
                before != environment_->end() && same(chunk, *before->second)) {
                next->insert_or_assign(coord, before->second);
                continue;
            }
            next->insert_or_assign(
                coord,
                std::make_shared<const ChunkEnvironment>(std::move(chunk)));
            changed_.push_back(coord);
        }
        environment_ = std::move(next);
    } else {
        for (const auto& column : *changed) {
            const int x0 = int(column.first) * Chunk::SIZE_X;
            const int z0 = int(column.second) * Chunk::SIZE_Z;
            const int z1 = z0 + Chunk::SIZE_Z;
            for (int x = x0; x < x0 + Chunk::SIZE_X; ++x) {
                lids_.erase(lids_.lower_bound({x, z0}),
                            lids_.lower_bound({x, z1}));
                const auto end = current->surfaceIce.lower_bound({x, z1});
                for (auto it = current->surfaceIce.lower_bound({x, z0});
                     it != end; ++it)
                    project(it->first, it->second, cells);
            }
        }
        std::erase_if(cells,
                      [](const auto& item) { return item.second.empty(); });
        changed_.clear();
        std::vector<ChunkCoord> removed;
        for (const auto& [cx, cz] : *changed)
            for (int y = 0; y < terrain.maxY(); y += Chunk::SIZE_Y) {
                const ChunkCoord coord{cx, unsigned(y / Chunk::SIZE_Y), cz};
                if (environment_->contains(coord) && !cells.contains(coord))
                    removed.push_back(coord);
            }
        for (const auto& [coord, chunk] : cells) {
            const auto before = environment_->find(coord);
            if (before == environment_->end() || !same(chunk, *before->second))
                changed_.push_back(coord);
        }
        if (!removed.empty() || !changed_.empty()) {
            auto next = std::make_shared<EnvironmentMap>(*environment_);
            for (const auto& coord : changed_)
                next->insert_or_assign(coord,
                                       std::make_shared<const ChunkEnvironment>(
                                           std::move(cells.at(coord))));
            for (const auto& coord : removed) next->erase(coord);
            changed_.insert(changed_.end(), removed.begin(), removed.end());
            environment_ = std::move(next);
        }
    }
    std::sort(changed_.begin(), changed_.end(),
              [](const ChunkCoord& a, const ChunkCoord& b) {
                  return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
              });
    changed_.erase(std::unique(changed_.begin(), changed_.end()),
                   changed_.end());
    ++revision_;
}

EnvironmentCell IceCover::cellAt(TilePos pos) const {
    if (pos.x < 0 || pos.y < 0 || pos.z < 0) return {};
    const ChunkCoord coord{unsigned(pos.x / Chunk::SIZE_X),
                           unsigned(pos.y / Chunk::SIZE_Y),
                           unsigned(pos.z / Chunk::SIZE_Z)};
    const auto found = environment_->find(coord);
    if (found == environment_->end() || !found->second) return {};
    const uint16_t index = Chunk::cell(
        pos.x % Chunk::SIZE_X, pos.y % Chunk::SIZE_Y, pos.z % Chunk::SIZE_Z);
    const auto cell = found->second->find(index);
    return cell == found->second->end() ? EnvironmentCell{} : cell->second;
}

const IceCover::Lid* IceCover::lidAt(int x, int z) const {
    const auto found = lids_.find({x, z});
    return found == lids_.end() ? nullptr : &found->second;
}

int IceCover::iceTop(int x, int z) const {
    const auto* lid = lidAt(x, z);
    return lid ? int((lid->top - 1) / 1'000'000) : INT_MIN;
}

std::optional<TilePos> IceCover::contactAt(int x, int z, Vec2 local,
                                           float feet) const {
    const TilePos contact{x, iceTop(x, z), z};
    const auto geometry = cellAt(contact);
    if (!geometry) return std::nullopt;
    constexpr float tolerance = .0002f;
    constexpr float radius = .01f;
    const auto top =
        geometry->supportHeight({local.x - radius, local.y - radius},
                                {local.x + radius, local.y + radius});
    if (top && std::abs(contact.y + *top - feet) <= tolerance) return contact;
    return std::nullopt;
}

void IceCover::clear() {
    changed_.clear();
    for (const auto& [coord, chunk] : *environment_) {
        (void)chunk;
        changed_.push_back(coord);
    }
    environment_ = std::make_shared<const EnvironmentMap>();
    lids_.clear();
    ++revision_;
}

void IceCover::fillTops(unsigned chunkX, unsigned chunkZ,
                        std::map<std::pair<int, int>, int32_t>& out) const {
    const int x0 = int(chunkX) * Chunk::SIZE_X;
    const int z0 = int(chunkZ) * Chunk::SIZE_Z;
    for (int x = x0; x < x0 + Chunk::SIZE_X; ++x)
        for (int z = z0; z < z0 + Chunk::SIZE_Z; ++z) {
            if (const auto* lid = lidAt(x, z))
                out.insert_or_assign(std::pair{x, z}, lid->top);
        }
}

bool IceCover::hasLidsIn(std::pair<unsigned, unsigned> column) const {
    const int x0 = int(column.first) * Chunk::SIZE_X;
    const int z0 = int(column.second) * Chunk::SIZE_Z;
    for (int x = x0; x < x0 + Chunk::SIZE_X; ++x) {
        const auto it = lids_.lower_bound({x, z0});
        if (it != lids_.end() && it->first.first == x &&
            it->first.second < z0 + Chunk::SIZE_Z)
            return true;
    }
    return false;
}

size_t IceCover::cellCount() const {
    size_t total = 0;
    for (const auto& [coord, chunk] : *environment_) {
        (void)coord;
        if (chunk) total += chunk->size();
    }
    return total;
}

}  // namespace surface_ice
