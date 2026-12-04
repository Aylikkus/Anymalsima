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
    width = int(world.width);
    height = int(world.height);
    std::vector<float> next(size_t(width) * height);
    const bool first = feature.empty();
    if (first) feature.resize(next.size());
    for (int rz = 0; rz < height; ++rz) {
        const float seasonal =
            world_climate::seasonalOffsetC(rz, height, double(step) * 5.);
        for (int rx = 0; rx < width; ++rx) {
            const auto i = size_t(rz) * width + rx;
            const auto& region = world.regions[i];
            if (first) {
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
    if (feature.empty()) return 0;
    const auto wrap = world.wrap();
    int z = tileZ;
    if (wrap.wrapsZ())
        z = int(WorldWrap::mod(z, height * WorldWrap::RegionSize));
    else
        z = std::clamp(z, 0, height * WorldWrap::RegionSize - 1);
    return featureIceDepthAt(
        wrap.wrapTile(tileX), z, wrap.tiles, wrap.depth,
        world.genSettings.feature_seed, [&](int rx, int rz) {
            const int row = wrap.wrapsZ() ? int(WorldWrap::mod(rz, height))
                                          : std::clamp(rz, 0, height - 1);
            return iceFeatureForWater(
                feature[size_t(row) * width + wrap.wrapRegion(rx)], sea);
        });
}

bool Regional::featureAt(int tileX, int tileZ) const {
    return featureDepthAt(tileX, tileZ) > 0;
}

float Regional::targetAt(int tileX, int tileZ) const {
    if (const auto depth = featureDepthAt(tileX, tileZ)) return float(depth);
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
                               int radius, size_t budget,
                               const ManagedFn& featureManaged, size_t start) {
    UpdateStats stats;
    if (dtDays <= 0 || radius < 0 || budget == 0) return stats;
    const size_t side = size_t(radius) * 2 + 1;
    const size_t count = side * side;
    if (start >= count) return stats;
    const size_t end = start + std::min(budget, count - start);
    for (size_t row = start / side; row * side < end; ++row) {
        const size_t rowStart = row * side;
        const size_t rowEnd = std::min(rowStart + side, end);
        const int dz = int(row) - radius;
        for (size_t i = std::max(start, rowStart); i < rowEnd; ++i) {
            const int dx = int(i - rowStart) - radius;
            const int x = terrain.wrapX(centreX + dx);
            const int z = terrain.wrapZ(centreZ + dz);
            if (x < 0 || z < 0 || !terrain.inBounds(x, z)) continue;
            ++stats.visited;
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
                pendingProgress.erase(key);
                if (prior && prior->progress != 0)
                    water.setSurfaceIce(key, {.cellY = prior->cellY}, day);
                continue;
            }
            if (featureManaged && !prior && featureManaged(x, z, sample->water))
                continue;
            const double surface =
                wet ? sample->water.height() : double(prior->waterline);
            const int bed = wet && sample->water.edited &&
                                    !sample->water.body && !sample->water.reach
                                ? sample->water.topTile()
                                : sample->ground + 1;
            double depth = std::max(0.0, surface - bed);
            if (!wet) depth = std::max(depth, double(prior->thickness));
            if (depth <= 1e-6) continue;
            const int cellY =
                wet ? int(std::floor(surface - 1e-4)) : prior->cellY;
            if (cellY < 0 || cellY >= terrain.maxY()) continue;

            const bool flowing =
                wet ? sample->water.reach != 0 : prior->reach != 0;
            const float temp = temperature(x, z, surface, day);
            const double hours =
                24. * (prior && prior->fractured
                           ? std::clamp(day - prior->appliedDay, 0., dtDays)
                           : dtDays);
            const double rate = temp < 0
                                    ? FreezeMetresPerHourPerC * -temp * hours *
                                          (flowing ? FlowFreezeFactor : 1.)
                                    : -ThawMetresPerHourPerC * temp * hours;
            int64_t progress = prior ? prior->progress : 0;
            if (const auto pending = pendingProgress.find(key);
                pending != pendingProgress.end())
                progress = pending->second;
            progress += int64_t(std::llround(rate * double(ProgressPerMetre)));

            bool stageChanged = false;
            uint8_t stage = prior ? prior->stage : 0;
            bool through = prior ? prior->through : false;
            double thickness = prior ? prior->thickness : 0.;
            double waterline = prior ? prior->waterline : surface;
            bool stranded = prior ? prior->stranded : false;
            if (!prior) waterline = surface;
            // Floating ice follows a rising mean stage; a falling stage can
            // leave it stranded on the shore once the liquid leaves its
            // underside.
            waterline = std::max(waterline, surface);
            if (surface + .005 < waterline - thickness) stranded = true;
            if (surface >= waterline - .005) stranded = false;
            // A shallower basin freezes through before a deeper one reaches
            // its first 5 cm lid.
            if (through) thickness = std::min(thickness, depth);
            thickness = std::max(0., thickness);
            // Once the column is at its depth or the 1 m stage, further cold
            // cannot add another layer. Keeping an unbounded positive budget
            // would make a later thaw take as long as the whole cold spell.
            const double maxThickness =
                std::min<double>(depth, StageThickness.back());
            if (thickness >= maxThickness - 1e-5 && progress > 0) progress = 0;
            // Generator-38 swamp/marsh water is plain tile water. Give a
            // freezing column a local credit before subtracting ice from it;
            // a warm sweep must not convert whole puddles just to visit them.
            if (progress > 0 && temp < 0 && wet && !sample->water.body &&
                !sample->water.reach && !sample->water.edited)
                terrain.adoptWater(x, cellY, z);
            if (progress > 0 && temp < 0) {
                for (int step = 0; step < 8; ++step) {
                    double target = 0.;
                    unsigned next = 6;
                    if (!through || thickness < depth - 1e-4) {
                        next = stage < 6 ? stage + 1 : 6;
                        target = std::min<double>(StageThickness[next], depth);
                    }
                    if (target <= thickness + 1e-5) break;
                    const auto needed = int64_t(std::llround(
                        (target - thickness) * double(ProgressPerMetre)));
                    if (progress < needed) break;
                    const auto amount = waterUnitsForMetres(target - thickness);
                    if (amount <= 0) break;
                    SurfaceIceInput input;
                    input.body =
                        wet ? (sample->water.reach ? 0 : sample->water.body)
                            : prior->body;
                    input.reach = wet ? sample->water.reach : prior->reach;
                    input.cellY = int16_t(cellY);
                    input.waterline = float(waterline);
                    input.thickness = float(target);
                    input.stage = target >= depth - 1e-4
                                      ? ThroughStage
                                      : uint8_t(std::min<unsigned>(next, 6));
                    input.progress = progress - needed;
                    input.through = target >= depth - 1e-4;
                    input.stranded = stranded;
                    const auto accepted =
                        water.freezeSurface({x, z}, amount, input, day);
                    if (accepted <= 0) break;
                    const double gained =
                        double(accepted) /
                        (IceSpecificGravity * WaterUnitsPerBlock);
                    thickness = std::min(target, thickness + gained);
                    stage = input.stage;
                    through = input.through;
                    progress = input.progress;
                    stats.frozen =
                        std::max<WaterVolume>(0, stats.frozen + accepted);
                    stageChanged = true;
                    stats.changedColumns.push_back(key);
                    ++stats.changed;
                    if (accepted < amount) break;
                }
            } else if (progress < 0 && temp > 0) {
                for (int step = 0; step < 8; ++step) {
                    double target = 0.;
                    if (through) {
                        target = 0.;
                    } else if (stage > 0) {
                        target = stage > 1 ? StageThickness[stage - 1] : 0.;
                    }
                    if (thickness <= target + 1e-5) break;
                    const auto needed = int64_t(std::llround(
                        (thickness - target) * double(ProgressPerMetre)));
                    if (-progress < needed) break;
                    const auto amount = waterUnitsForMetres(thickness - target);
                    if (amount <= 0) break;
                    SurfaceIceInput input;
                    input.body =
                        wet ? (sample->water.reach ? 0 : sample->water.body)
                            : prior->body;
                    input.reach = wet ? sample->water.reach : prior->reach;
                    input.cellY = int16_t(cellY);
                    input.waterline = float(waterline);
                    input.thickness = float(target);
                    input.stage = target <= 1e-5
                                      ? 0
                                      : uint8_t(std::max<int>(stage - 1, 1));
                    input.progress = progress + needed;
                    input.through = false;
                    input.stranded = stranded;
                    const auto thawed =
                        water.thawSurface({x, z}, amount, input, day);
                    if (thawed <= 0) break;
                    const double lost = double(thawed) / (IceSpecificGravity *
                                                          WaterUnitsPerBlock);
                    thickness = std::max(target, thickness - lost);
                    stage = input.stage;
                    through = false;
                    progress = input.progress;
                    stats.thawed =
                        std::max<WaterVolume>(0, stats.thawed + thawed);
                    stageChanged = true;
                    stats.changedColumns.push_back(key);
                    ++stats.changed;
                    if (thawed < amount) break;
                }
            }
            if (!prior && progress < 0) progress = 0;
            if (thickness <= 1e-5 && progress < 0) progress = 0;
            if (progress == 0 && thickness <= 1e-5 && !prior) {
                pendingProgress.erase(key);
                continue;
            }
            pendingProgress[key] = progress;
            bool needWrite = !prior || stageChanged;
            if (!needWrite && prior) {
                needWrite = stage != prior->stage ||
                            through != prior->through ||
                            stranded != prior->stranded ||
                            std::abs(thickness - prior->thickness) > 1e-5 ||
                            std::abs(waterline - prior->waterline) > 1e-4 ||
                            (thickness <= 1e-5 && progress == 0 &&
                             (!prior->fractured || prior->progress != 0)) ||
                            std::abs(progress - prior->progress) >=
                                int64_t(ProgressPerMetre * .01);
            }
            if (!needWrite) continue;
            SurfaceIceInput input;
            input.body = wet ? (sample->water.reach ? 0 : sample->water.body)
                             : prior->body;
            input.reach = wet ? sample->water.reach : prior->reach;
            input.cellY = int16_t(cellY);
            input.waterline = float(waterline);
            input.thickness = float(thickness);
            input.stage = stage;
            input.progress = progress;
            input.through = through;
            input.stranded = stranded;
            if (water.setSurfaceIce(key, input, day)) ++stats.changed;
        }
    }
    return stats;
}

bool Simulation::breakPatch(Reservoirs& water, const Terrain& terrain,
                            TilePos contact, double day) {
    const SurfaceKey key{terrain.wrapX(contact.x), terrain.wrapZ(contact.z)};
    if (!terrain.inBounds(key.x, key.z)) return false;
    const auto current = water.snapshot();
    const auto* state = current->surfaceIceAt(key.x, key.z);
    int capacity = 0;
    if (state && state->frozen > 0 && !state->body && !state->reach) {
        // Use the capacity after removing the lid. The live fluid profile
        // still contains the ice until the transaction has committed.
        const auto geometry = terrain.cell({key.x, state->cellY, key.z});
        if (!geometry) return false;
        if (geometry->empty())
            capacity = WaterUnitsPerBlock;
        else if (water.partialCellWater())
            capacity = fluid::Profile::make(*geometry).unitsAt(1.f);
    }
    if (!water.breakSurface(key, contact.y, capacity, day)) return false;
    resetProgress(key);
    return true;
}

void IceCover::rebuild(Reservoirs& water, const Terrain& terrain,
                       uint8_t iceBlock,
                       const std::set<std::pair<unsigned, unsigned>>* changed,
                       const std::function<float(int, int)>* regionalTarget) {
    const auto current = water.snapshot();
    std::unordered_map<ChunkCoord, ChunkEnvironment> cells;
    const auto project =
        [&](const SurfaceKey& key, const SurfaceIceState& state,
            std::unordered_map<ChunkCoord, ChunkEnvironment>& out,
            bool regional = false) {
            if (cutColumns_.contains({key.x, key.z})) return;
            if (state.frozen <= 0 || state.thickness <= 0 || frozenFilm(state))
                return;
            const double top = state.waterline;
            const double bottom = std::max(0., top - state.thickness);
            lids_[{key.x, key.z}] = {int32_t(std::llround(top * 1'000'000.0)),
                                     state.thickness, state.through, regional};
            if (!iceBlock) return;
            // Only loaded columns need near geometry. The distant top above is
            // kept so an unloaded frozen shore still reaches the height field.
            if (!regional && !terrain.column(key.x, key.z)) return;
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
        // Seasonal ice is derived from the target without ledger entries.
        if (regionalTarget)
            for (const auto& column : *changed) {
                const int x0 = int(column.first) * Chunk::SIZE_X;
                const int z0 = int(column.second) * Chunk::SIZE_Z;
                const int x1 = x0 + Chunk::SIZE_X - 1;
                const int z1 = z0 + Chunk::SIZE_Z - 1;
                if (std::max({(*regionalTarget)(x0, z0),
                              (*regionalTarget)(x1, z0),
                              (*regionalTarget)(x0, z1),
                              (*regionalTarget)(x1, z1)}) < .01f)
                    continue;
                for (int z = z0; z < z0 + Chunk::SIZE_Z; ++z)
                    for (int x = x0; x < x0 + Chunk::SIZE_X; ++x) {
                        if (const auto* state = current->surfaceIceAt(x, z);
                            state && (state->frozen > 0 || state->fractured))
                            continue;
                        const auto sample = terrain.column(x, z);
                        if (!sample) continue;
                        const float target = regionalThickness(
                            sample->water, (*regionalTarget)(x, z));
                        if (target <= 0) continue;
                        const double waterline = sample->water.height();
                        const double depth =
                            std::max(0.0, waterline - (sample->ground + 1));
                        if (depth <= 1e-6) continue;
                        SurfaceIceState state;
                        state.frozen = 1;
                        state.waterline = float(waterline);
                        state.thickness =
                            float(std::min<double>(depth, target));
                        state.through = depth <= target;
                        project({x, z}, state, cells, true);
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

void IceCover::cutColumn(int x, int z) {
    cutColumns_.insert({x, z});
    lids_.erase({x, z});
}

void IceCover::clear() {
    changed_.clear();
    for (const auto& [coord, chunk] : *environment_) {
        (void)chunk;
        changed_.push_back(coord);
    }
    environment_ = std::make_shared<const EnvironmentMap>();
    lids_.clear();
    cutColumns_.clear();
    ++revision_;
}

void IceCover::fillTops(unsigned chunkX, unsigned chunkZ,
                        std::map<std::pair<int, int>, int32_t>& out) const {
    const int x0 = int(chunkX) * Chunk::SIZE_X;
    const int z0 = int(chunkZ) * Chunk::SIZE_Z;
    for (int x = x0; x < x0 + Chunk::SIZE_X; ++x)
        for (int z = z0; z < z0 + Chunk::SIZE_Z; ++z) {
            if (const auto* lid = lidAt(x, z); lid && !lid->regional)
                out.insert_or_assign(std::pair{x, z}, lid->top);
        }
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
