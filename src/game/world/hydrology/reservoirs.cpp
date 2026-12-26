#include "world/hydrology/reservoirs.hpp"

#include <chrono>
#include <limits>
#include <queue>
#include <set>
#include <stdexcept>
#include <tuple>

#include "core/profiling.hpp"
#include "serialization/section_container.hpp"
#include "world/chunk/chunk.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace {
constexpr auto MaxVolume = std::numeric_limits<WaterVolume>::max();
constexpr uint64_t ReachFlag = uint64_t{1} << 32;

WaterVolume add(WaterVolume a, WaterVolume b) {
    if (b > 0 && a > MaxVolume - b) return MaxVolume;
    if (b < 0 && a < -MaxVolume - b) return -MaxVolume;
    return a + b;
}

WaterVolume scale(WaterVolume rate, uint64_t steps) {
    if (!rate || !steps) return 0;
    return steps > uint64_t(MaxVolume / rate) ? MaxVolume
                                              : rate * WaterVolume(steps);
}

// Opening- and head-limited delivery. `rateQ` is water units * 1000 per game
// second; `remainder` carries the sub-unit part between budget steps.
WaterVolume scaledUnits(int64_t rateQ, uint64_t seconds, unsigned& remainder) {
    if (rateQ <= 0 || !seconds) return 0;
    const auto maxSeconds =
        uint64_t(std::numeric_limits<int64_t>::max() / rateQ);
    const auto used = std::min(seconds, maxSeconds);
    const auto numerator = rateQ * int64_t(used) + remainder;
    remainder = unsigned(numerator % 1000);
    return WaterVolume(numerator / 1000);
}
}  // namespace

StorageCurve::StorageCurve(Levels storage) : storage(std::move(storage)) {
    if (this->storage.front() != 0 ||
        !std::is_sorted(this->storage.begin(), this->storage.end()))
        throw std::invalid_argument("Invalid reservoir storage curve");
}

StorageCurve StorageCurve::constantArea(WaterVolume area, int floor, int top) {
    if (area <= 0 || floor < 0 || floor >= top || top > WORLD_HEIGHT_Y ||
        area > MaxVolume / WaterUnitsPerBlock / (top - floor))
        throw std::invalid_argument("Invalid reservoir dimensions");
    Levels storage{};
    for (int y = floor + 1; y <= WORLD_HEIGHT_Y; ++y)
        storage[y] = area * WaterUnitsPerBlock * (std::min(y, top) - floor);
    return StorageCurve(std::move(storage));
}

int StorageCurve::levelAt(WaterVolume volume) const {
    if (volume <= 0) return -1;
    const auto cap =
        std::lower_bound(storage.begin(), storage.end(), capacity());
    return int(std::lower_bound(storage.begin(), cap, volume) -
               storage.begin());
}

double StorageCurve::hydraulicHead(WaterVolume volume) const {
    if (volume <= 0) return levelAt(1) - 1;
    const int top = levelAt(volume);
    const auto lower = storage[top - 1];
    return top - 1 + double(volume - lower) / (storage[top] - lower);
}

uint8_t StorageCurve::fillAtSurface(WaterVolume volume) const {
    const int top = levelAt(volume);
    if (top <= 0) return 255;
    const auto lower = storage[top - 1];
    const auto band = storage[top] - lower;
    // Quantize visibility to roughly 1/16 block to bound remesh frequency.
    const auto bins = int(std::ceil(16.0 * double(volume - lower) / band));
    return uint8_t(std::clamp((bins * 255 + 15) / 16, 1, 255));
}

uint64_t ReservoirSnapshot::columnKey(int x, int z) {
    return (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
}

const PhaseState* ReservoirSnapshot::phase(const PhaseKey& key) const {
    const auto it = phases.find(key);
    return it == phases.end() ? nullptr : &it->second;
}

WaterVolume ReservoirSnapshot::frozen(const PhaseKey& key) const {
    const auto* state = phase(key);
    return state ? state->frozen : 0;
}

const SurfaceIceState* ReservoirSnapshot::surfaceIceAt(int x, int z) const {
    const auto it = surfaceIce.find(SurfaceKey{x, z});
    return it == surfaceIce.end() ? nullptr : &it->second;
}

WaterVolume ReservoirSnapshot::frozenSurfaceTotal() const {
    WaterVolume total = 0;
    for (const auto& [key, state] : surfaceIce) {
        (void)key;
        total = std::max<WaterVolume>(0, total + state.frozen);
    }
    return total;
}

void PoolFootprint::add(Vec2i tile, int period, int anchorX, int floor,
                        int sill) {
    columns.emplace(ReservoirSnapshot::columnKey(tile.x, tile.y),
                    std::pair{floor, sill});
    const int x = anchorX + int(WorldWrap::delta(tile.x, anchorX, period));
    minX = std::min(minX, x);
    maxX = std::max(maxX, x);
    minZ = std::min(minZ, tile.y);
    maxZ = std::max(maxZ, tile.y);
}

bool PoolFootprint::intersects(int x0, int z0, int x1, int z1,
                               int period) const {
    if (z0 > maxZ || z1 <= minZ) return false;
    const auto inside = [&](int shift) {
        return x0 <= maxX + shift && x1 > minX + shift;
    };
    return inside(0) || (period > 0 && (inside(period) || inside(-period)));
}

bool ReservoirSnapshot::poolIntersects(int x0, int z0, int x1, int z1,
                                       int period) const {
    return std::any_of(pools.begin(), pools.end(), [&](const auto& entry) {
        const auto& pool = entry.second;
        return (pool.level >= 0 || pool.parent) &&
               pool.footprint->intersects(x0, z0, x1, z1, period);
    });
}

int ReservoirSnapshot::localTop(int x, int z) const { return cells.top(x, z); }

int ReservoirSnapshot::level(uint32_t body, int baseline) const {
    const auto it = levels.find(body);
    return it == levels.end() ? baseline : it->second;
}

namespace {
constexpr uint64_t RiverStageInterval = 216;
constexpr uint64_t RiverStageDuration = 100 * RiverStageInterval;
constexpr uint64_t MaxRiverDelay = 43200;
constexpr uint64_t MaxRiverAge = RiverStageDuration + MaxRiverDelay;

uint64_t riverDelay(Vec2i start, Vec2i end, int periodX, int periodZ) {
    const auto distance = std::abs(WorldWrap::delta(end.x, start.x, periodX)) +
                          std::abs(WorldWrap::delta(end.y, start.y, periodZ));
    return std::min<uint64_t>(distance * 4, MaxRiverDelay);
}

// Integral of a linear 0..100% recovery, in whole game seconds. Taking the
// difference at the two budget endpoints also works when time fast-forwards.
uint64_t recoveredSeconds(uint64_t age, uint64_t delay) {
    const auto active = age > delay ? age - delay : 0;
    const auto ramp = std::min(active, RiverStageDuration);
    return active - ramp + ramp * ramp / (2 * RiverStageDuration);
}

unsigned riverTransition(uint64_t age, uint64_t delay) {
    return unsigned(
        std::min(RiverStageDuration, age > delay ? age - delay : 0) /
        RiverStageInterval);
}
}  // namespace

bool ReservoirSnapshot::RiverStage::belowCut(int x, int z, int surface) const {
    const auto dx = WorldWrap::delta(x, cut.x, periodX);
    const auto dz = WorldWrap::delta(z, cut.z, periodZ);
    if (damUpstream && std::abs(dx) <= DamRadius && std::abs(dz) <= DamRadius)
        return !std::binary_search(damUpstream->begin(), damUpstream->end(),
                                   columnKey(int(WorldWrap::mod(x, periodX)),
                                             int(WorldWrap::mod(z, periodZ))));
    if (surface == head && (downstream.x || downstream.y))
        return dx * downstream.x + dz * downstream.y > 0;
    return surface <= head;
}

bool ReservoirSnapshot::RiverStage::isolatesLake(uint32_t body, int x,
                                                 int z) const {
    return body && outletLake == body && damUpstream &&
           std::abs(WorldWrap::delta(x, cut.x, periodX)) <= DamRadius &&
           std::abs(WorldWrap::delta(z, cut.z, periodZ)) <= DamRadius &&
           belowCut(x, z, head);
}

int ReservoirSnapshot::RiverStage::backwaterAt(int x, int z, int bottom,
                                               int full, uint32_t* source,
                                               Vec2* direction) const {
    int highest = bottom;
    const Backwater* supplier = nullptr;
    constexpr int Reach = 32;
    int nearest = Reach;
    for (const auto& bank : banks) {
        const auto distance =
            std::abs(WorldWrap::delta(x, bank.tile.x, periodX)) +
            std::abs(int64_t(z) - bank.tile.y);
        if (distance >= Reach) continue;
        const int depth = std::min(full, bank.head) - bottom;
        const int head =
            bottom + depth *
                         int(std::min<int64_t>(Reach - 2, Reach - distance)) /
                         (Reach - 2);
        if (head <= bottom || head < highest ||
            (head == highest && distance >= nearest))
            continue;
        highest = head;
        nearest = int(distance);
        supplier = &bank;
    }
    if (supplier) {
        if (source) *source = supplier->reach;
        if (direction && nearest) {
            const float dx =
                float(WorldWrap::delta(x, supplier->tile.x, periodX));
            const float dz = float(z - supplier->tile.y);
            const float length = std::hypot(dx, dz);
            *direction = {dx / length, dz / length};
        }
    }
    return highest;
}

WaterSurface ReservoirSnapshot::projectStanding(
    const GeneratedHydrology* hydrology, int x, int z, int ground,
    WaterSurface baseline, bool includeBackwater, bool partialFloor) const {
    if (baseline.body && !baseline.reach) {
        for (const auto& [reach, stage] : riverStages)
            if (stage.isolatesLake(baseline.body, x, z)) return {};
        const auto key = columnKey(x, z);
        for (const auto& [id, pool] : pools)
            if (pool.parent == baseline.body &&
                pool.footprint->columns.contains(key))
                return {};
        // A standing body's store can only lower a column. Cap it at the
        // column's generated waterline so a body level derived from a higher
        // part of a shallow-wetland mosaic cannot raise a low pool into a
        // water column. Refill stops at the same natural capacity.
        const int requested = level(baseline.body, baseline.surfaceY);
        const bool capped = requested > baseline.surfaceY;
        const int height = capped ? baseline.surfaceY : requested;
        // A partial solid at the waterline owns free volume inside the cell,
        // so its surface boundary may sit exactly one metre above the floor.
        if (height < ground + 1 || (height == ground + 1 && !partialFloor) ||
            (height < baseline.surfaceY && hydrology &&
             !hydrology->connectedAt(baseline.body, x, z, height)))
            baseline = {};
        else {
            const bool naturalTop = !capped && height == baseline.surfaceY;
            baseline.surfaceY = height;
            // A capped column is already at its own full waterline. The
            // body's top-band fill describes the pools that are actually
            // receding, not this one; leaving it alone also avoids remeshing
            // the whole region whenever the representative fill changes.
            if (!capped) {
                if (!naturalTop) baseline.topFill = 255;
                if (const auto it = surfaceFills.find(baseline.body);
                    it != surfaceFills.end())
                    baseline.topFill =
                        naturalTop
                            ? uint8_t(std::max(
                                  1, it->second * int(baseline.topFill) / 255))
                            : it->second;
            }
        }
    } else if (const auto it = riverStages.find(baseline.reach);
               it != riverStages.end()) {
        const auto& stage = it->second;
        const bool belowCut = stage.belowCut(x, z, baseline.surfaceY);
        unsigned limit = belowCut ? stage.percent : 100;
        if (belowCut && stage.damAge) {
            const auto delay = riverDelay({stage.cut.x, stage.cut.z}, {x, z},
                                          stage.periodX, stage.periodZ);
            limit = 100 - (100 - stage.percent) *
                              riverTransition(*stage.damAge, delay) / 100;
        }
        unsigned percent = stage.damAge && belowCut
                               ? limit * stage.lakeSupplyPercent / 100
                               : std::min(limit, stage.lakeSupplyPercent);
        if (stage.receding || stage.recovering ||
            stage.lakeSupplyPercent < 100 || stage.damAge) {
            if (stage.receding || stage.recovering) {
                const auto delay = riverDelay(stage.spring, {x, z},
                                              stage.periodX, stage.periodZ);
                if (stage.recovering && stage.recoveryAge >= delay) {
                    const auto deficit = riverTransition(stage.recessionAge, 0);
                    const auto recovered =
                        riverTransition(stage.recoveryAge, delay);
                    percent = std::min(
                        limit, 100 - deficit + std::min(deficit, recovered));
                } else {
                    const auto drained = riverTransition(
                        stage.recessionAge + stage.recoveryAge, delay);
                    percent = std::min(limit, 100 - drained);
                }
            }
            unsigned tributaryPercent = 0;
            for (const auto& inlet : stage.inlets) {
                if (stage.damAge && belowCut &&
                    !stage.belowCut(inlet.tile.x, inlet.tile.y, inlet.height))
                    continue;
                if (baseline.surfaceY > inlet.height) continue;
                const auto dx =
                    WorldWrap::delta(x, inlet.tile.x, stage.periodX);
                if (baseline.surfaceY < inlet.height ||
                    dx * inlet.downstream.x +
                            WorldWrap::delta(z, inlet.tile.y, stage.periodZ) *
                                inlet.downstream.y >=
                        0)
                    tributaryPercent += inlet.percent;
            }
            percent =
                stage.damAge && belowCut
                    ? std::min(100u, percent + tributaryPercent *
                                                   (100 - percent) / 100)
                    : std::max(percent, std::min(limit, tributaryPercent));
        }
        const int depthAtCenter =
            (std::max<int>(1, baseline.riverDepth) - 1) * 255 +
            baseline.topFill;
        const int bottom = (ground + 1) * 255;
        const int full = baseline.topTile() * 255 + baseline.topFill;
        int head =
            percent
                ? full - (depthAtCenter - depthAtCenter * int(percent) / 100)
                : bottom;
        // A side cut cannot create a vertical wall across a graded
        // terrace. Keep the inlet level across its width and introduce
        // at most a quarter metre of drawdown per metre of fall.
        if (baseline.gradedRiver &&
            (stage.downstream.x || stage.downstream.y) && !stage.damAge &&
            !stage.receding && !stage.recovering &&
            stage.lakeSupplyPercent == 100) {
            const int fall = std::max(0, stage.head - baseline.surfaceY);
            head = std::max(head, full - fall * 255 / 4);
        }
        if (includeBackwater && (!stage.damUpstream || belowCut)) {
            // The receiving lake supports the mouth up to its natural
            // grade. Fade the support upstream without creating a second
            // river source or changing the delivery ledger.
            if (const auto& lake = stage.lakeMouth) {
                const auto dx =
                    std::abs(WorldWrap::delta(x, lake->tile.x, stage.periodX));
                const auto dz =
                    std::abs(WorldWrap::delta(z, lake->tile.y, stage.periodZ));
                const int distance = int(std::max(dx, dz));
                const int support = std::min(full, lake->head);
                if (support > head && distance < 32)
                    head += (support - head) * std::min(16, 32 - distance) / 16;
            }
            Vec2 direction = baseline.flow;
            const int backwater =
                stage.backwaterAt(x, z, bottom, full, nullptr, &direction);
            if (backwater > head) {
                head = backwater;
                baseline.flow = direction;
            }
        }
        const int depth = head - bottom;
        if (depth <= 0) return {};
        baseline.surfaceY = ground + 1 + (depth + 254) / 255;
        baseline.topFill = uint8_t((depth - 1) % 255 + 1);
    }
    return baseline;
}

WaterSurface ReservoirSnapshot::project(const GeneratedHydrology* hydrology,
                                        int x, int z, int ground,
                                        WaterSurface baseline,
                                        bool partialFloor) const {
    auto standing =
        projectStanding(hydrology, x, z, ground, baseline, true, partialFloor);
    if (!standing.wet())
        standing = projectLakeInflow(hydrology, x, z, ground, baseline.body);
    return projectLocal(x, z, ground, standing);
}

WaterSurface ReservoirSnapshot::projectLakeInflow(
    const GeneratedHydrology* hydrology, int x, int z, int ground,
    uint32_t body) const {
    if (!hydrology || !body || !levels.contains(body)) return {};
    for (const auto& [reach, stage] : riverStages)
        if (stage.isolatesLake(body, x, z)) return {};
    const auto* inlet = hydrology->lakeInflowAt(x, z);
    if (!inlet || inlet->body != body) {
        if (hydrology->lakeSpringAt(body, x, z) &&
            std::none_of(
                hydrology->riverReaches().begin(),
                hydrology->riverReaches().end(), [body](const auto& r) {
                    return r.end == GeneratedHydrology::RiverEnd::Lake &&
                           r.receiver == body;
                }))
            return {ground + 2, 0, 0, {}, true, 32};
        return {};
    }
    const auto& channel = inlet->channel;
    const auto source = projectStanding(
        hydrology, inlet->mouth.x, inlet->mouth.y, channel.bedY, channel.water);
    if (!source.wet()) return {};
    // This is the moving inlet's surface, not extra stored water. The reach
    // still delivers its volume exactly once through the budget graph.
    const auto fill = uint8_t(std::clamp(
        (source.topTile() - channel.bedY - 1) * 255 + source.topFill, 1, 64));
    return {ground + 2, 0, source.reach, source.flow, true, fill, 1};
}

WaterSurface ReservoirSnapshot::projectLocal(
    int x, int z, int ground, WaterSurface baseline, int* poolGround,
    std::optional<uint8_t> localFill) const {
    // A runtime pool covers exactly its certified footprint columns; its
    // level moves with the pool's storage without a hydrology survey.
    if (!pools.empty()) {
        const auto key = ReservoirSnapshot::columnKey(x, z);
        for (const auto& [body, pool] : pools) {
            if (pool.level < 0) continue;
            const auto& columns = pool.footprint->columns;
            if (const auto c = columns.find(key); c != columns.end()) {
                const auto [storedFloor, sill] = c->second;
                const int floor = storedFloor < 0 ? ground + 1 : storedFloor;
                const int level = pool.closedCrest < 0
                                      ? pool.level
                                      : std::min(pool.level, pool.closedCrest);
                if (level <= floor || (!poolGround && level <= ground + 1))
                    continue;
                if (level <= sill) continue;
                const WaterSurface surface{
                    level, body,
                    0,     {0, 0},
                    true,  level < pool.level ? uint8_t(255) : pool.fill};
                if (surface.height() > baseline.height()) {
                    baseline = surface;
                    if (poolGround) *poolGround = floor - 1;
                }
            }
        }
    }
    // Reconciliation looks up exact local credits per voxel separately.
    if (poolGround) return baseline;
    if (const auto it = streams.find(columnKey(x, z)); it != streams.end()) {
        const auto& s = it->second;
        WaterSurface sheet{s.top + 1, 0, 0, s.flow, true, 64};
        if (sheet.height() > baseline.height() && s.top > ground)
            baseline = sheet;
    }
    const int local = localTop(x, z);
    if (local > ground + 1 || (local == ground + 1 && localFill)) {
        const auto fill = localFill.value_or(cells.at({x, local - 1, z}));
        const WaterSurface surface{local, 0, 0, {}, true, fill};
        if (fill && surface.height() > baseline.height()) return surface;
    }
    return baseline;
}

bool ReservoirChange::affects(const GeneratedHydrology* hydrology, int x0,
                              int z0, int x1, int z1, int period) const {
    const auto contains = [&](TilePos p) {
        if (p.z < z0 || p.z >= z1) return false;
        const auto inside = [&](int x) { return x >= x0 && x < x1; };
        return inside(p.x) ||
               (period > 0 && (inside(p.x + period) || inside(p.x - period)));
    };
    if ((local && contains(*local)) ||
        std::any_of(locals.begin(), locals.end(), contains))
        return true;
    for (const auto& owner : phaseOwners) {
        if (owner.local()) {
            if (contains(TilePos{owner.x, owner.y, owner.z})) return true;
        } else if (hydrology &&
                   hydrology->mayContainBody(owner.body, x0, z0, x1, z1)) {
            return true;
        }
    }
    for (const auto& key : surfaceOwners)
        if (contains(TilePos{key.x, 0, key.z})) return true;
    if (hydrology && !reaches.empty() &&
        hydrology->hasChannel(x0, z0, x1, z1, reaches))
        return true;
    if (hydrology &&
        std::any_of(bodies.begin(), bodies.end(), [&](uint32_t id) {
            return hydrology->mayContainBody(id, x0, z0, x1, z1);
        }))
        return true;
    // Pool bodies have no generated region membership: their certified
    // footprint decides.
    return pools && std::any_of(bodies.begin(), bodies.end(), [&](uint32_t id) {
               const auto it = pools->find(id);
               if (it == pools->end()) return false;
               for (const auto& tile : it->second)
                   if (contains(TilePos{tile.x, 0, tile.y})) return true;
               return false;
           });
}

Reservoirs::Reservoirs(std::shared_ptr<const GeneratedHydrology> generated,
                       uint64_t initialStep)
    : generated(std::move(generated)), budgetStep(initialStep) {
    if (this->generated) {
        const auto& reaches = this->generated->riverReaches();
        for (size_t i = 0; i < reaches.size(); ++i) {
            const auto& reach = reaches[i];
            reachIndices.emplace(reach.id, i);
            if (reach.end == GeneratedHydrology::RiverEnd::Confluence)
                tributaries[reach.receiver].push_back(i);
            if (reach.lakeSource)
                lakeOutletReaches.emplace(reach.lakeSource->body, reach.id);
            springRates.emplace(
                reach.id, reach.lakeSource ? 0 : reach.spring.unitsPerStep);
        }
    }
    auto natural = routes({});
    if (!natural) throw std::logic_error("Generated river routing has a cycle");
    order = std::move(*natural);
    buildNaturalBudget();
}

void Reservoirs::setTopology(SurfaceTopology topology) {
    topology_ = std::move(topology);
}

TilePos Reservoirs::canonicalCell(TilePos cell) const {
    if (topology_.enabled())
        return topology_.canonicalTile(cell.x, cell.z, cell.y).canonical;
    if (generated) cell.x = int(WorldWrap::mod(cell.x, generated->periodX()));
    return cell;
}

bool Reservoirs::seaBoundary() const {
    return seaBoundary_ && generated &&
           !stores.contains(GeneratedHydrology::Sea);
}

void Reservoirs::define(uint32_t body, StorageCurve curve) {
    if (!body || !curve.capacity() || curves.contains(body) ||
        stores.contains(body))
        throw std::invalid_argument("Invalid reservoir definition");
    // An explicitly modelled sea is a finite body for fixtures that cross
    // exact thresholds.
    if (generated && body == GeneratedHydrology::Sea) seaBoundary_ = false;
    curves.emplace(body, std::move(curve));
}

const StorageCurve* Reservoirs::curve(uint32_t body) {
    if (const auto it = curves.find(body); it != curves.end())
        return &it->second;
    if (!generated || !body) return nullptr;
    auto storage = generated->storageCurve(body);
    if (!storage.capacity()) return nullptr;
    return &curves.emplace(body, std::move(storage)).first->second;
}

WaterVolume Reservoirs::volume(uint32_t body) {
    if (const auto it = stores.find(body); it != stores.end())
        return it->second;
    const auto* shape = curve(body);
    return shape ? shape->capacity() : 0;
}

WaterVolume Reservoirs::exchanged(ReservoirExchange reason) const {
    return totals.at(size_t(reason));
}

namespace {
// Small pools can share an edge with individual cells. Give them the
// same 255 height increments. Keep coarse remesh bands for larger areas.
uint8_t poolFill(const PoolState& pool, const StorageCurve& shape, int level,
                 WaterVolume volume) {
    if (level <= 0) return 255;
    const auto lower = shape.volumeAt(level - 1);
    const auto band = shape.volumeAt(level) - lower;
    // A half tile rounds to 128 units, even in a one-column pool.
    // Keep that midpoint on the same display band for large pools.
    if (volume - lower == band / 2 + band % 2 && band > 1) return 128;
    if (pool.footprint->columns.size() > Chunk::SIZE_X * Chunk::SIZE_Z)
        return shape.fillAtSurface(volume);
    return uint8_t(std::ceil(255.0 * (volume - lower) / band));
}
}  // namespace

void Reservoirs::updateLevel(ReservoirSnapshot& next, const StorageCurve& shape,
                             uint32_t body, ReservoirChange& change) {
    const int baseline = shape.levelAt(shape.capacity());
    const auto volume = stores.at(body);
    const int level = shape.levelAt(volume);
    // Runtime pools publish their level through the pool entry, which also
    // certifies the footprint; generated bodies use the levels map.
    if (const auto pool = next.pools.find(body); pool != next.pools.end()) {
        const auto fill = poolFill(pool->second, shape, level, volume);
        if (pool->second.level == level && pool->second.fill == fill) return;
        pool->second.level = level;
        pool->second.fill = fill;
        change.bodies.push_back(body);
        return;
    }
    const auto fill = shape.fillAtSurface(volume);
    const auto oldFill = next.surfaceFills.find(body);
    if (next.level(body, baseline) == level &&
        (oldFill == next.surfaceFills.end() ? 255 : oldFill->second) == fill)
        return;
    if (level == baseline && fill == 255)
        next.levels.erase(body);
    else
        next.levels[body] = level;
    if (fill == 255)
        next.surfaceFills.erase(body);
    else
        next.surfaceFills[body] = fill;
    change.bodies.push_back(body);
}

void Reservoirs::publish(std::shared_ptr<ReservoirSnapshot> next,
                         const ReservoirChange& change) {
    if (change.local) filmSince.erase(*change.local);
    for (const auto cell : change.locals) filmSince.erase(cell);
    auto emitted = change;
    for (const auto body : change.bodies)
        if (const auto it = lakeOutletReaches.find(body);
            it != lakeOutletReaches.end())
            updateRiverStage(it->second, next, emitted);
    const auto wake = [&](TilePos p) {
        for (auto q :
             {p, TilePos{p.x + 1, p.y, p.z}, TilePos{p.x - 1, p.y, p.z},
              TilePos{p.x, p.y, p.z + 1}, TilePos{p.x, p.y, p.z - 1},
              TilePos{p.x, p.y + 1, p.z}, TilePos{p.x, p.y - 1, p.z}}) {
            q = canonicalCell(q);
            unparkFilm(q);
            if (next->cells.contains(q))
                wakeFlowCell(q,
                             change.deferFlowWake && !activeCells.contains(q));
            else {
                activeCells.erase(q);
                deferredFlowCells.erase(q);
            }
        }
    };
    if (change.wakeLocals && (!next->cells.empty() || hasActiveLocalWater())) {
        if (change.local) wake(*change.local);
        for (const auto p : change.locals) wake(p);
    }
    view.store(std::move(next));
    if (surfaceIceBatch) {
        auto& batch = *surfaceIceBatch;
        batch.bodies.insert(batch.bodies.end(), emitted.bodies.begin(),
                            emitted.bodies.end());
        batch.reaches.insert(batch.reaches.end(), emitted.reaches.begin(),
                             emitted.reaches.end());
        if (emitted.local) batch.locals.push_back(*emitted.local);
        batch.locals.insert(batch.locals.end(), emitted.locals.begin(),
                            emitted.locals.end());
        batch.transfers.insert(batch.transfers.end(), emitted.transfers.begin(),
                               emitted.transfers.end());
        batch.phaseOwners.insert(batch.phaseOwners.end(),
                                 emitted.phaseOwners.begin(),
                                 emitted.phaseOwners.end());
        batch.surfaceOwners.insert(batch.surfaceOwners.end(),
                                   emitted.surfaceOwners.begin(),
                                   emitted.surfaceOwners.end());
        return;
    }
    notifyChange(emitted);
}

void Reservoirs::notifyChange(const ReservoirChange& change) {
    if (change.bodies.empty() && change.reaches.empty() && !change.local &&
        change.locals.empty() && change.phaseOwners.empty())
        return;
    if (!change.pools && !change.bodies.empty() && !poolFootprints.empty()) {
        if (!publishedFootprints)
            publishedFootprints =
                std::make_shared<const std::map<uint32_t, std::vector<Vec2i>>>(
                    poolFootprints);
        auto withPools = change;
        withPools.pools = publishedFootprints;
        changed.emit(withPools);
    } else {
        changed.emit(change);
    }
}

void Reservoirs::batchSurfaceIce(const std::function<void()>& update) {
    if (surfaceIceBatch) {
        update();
        return;
    }
    ReservoirChange batch;
    surfaceIceBatch = &batch;
    const auto finish = [&] {
        surfaceIceBatch = nullptr;
        const auto deduplicate = [](auto& values, auto less) {
            std::sort(values.begin(), values.end(), less);
            values.erase(std::unique(values.begin(), values.end()),
                         values.end());
        };
        deduplicate(batch.bodies, std::less<>{});
        deduplicate(batch.reaches, std::less<>{});
        deduplicate(batch.locals, TilePosLess{});
        notifyChange(batch);
    };
    try {
        update();
    } catch (...) {
        finish();
        throw;
    }
    finish();
}

WaterVolume Reservoirs::transfer(uint32_t body, WaterVolume amount,
                                 ReservoirExchange reason) {
    const bool source = reason == ReservoirExchange::Input ||
                        reason == ReservoirExchange::River;
    const bool sink = reason == ReservoirExchange::Disposal ||
                      reason == ReservoirExchange::Evaporation;
    if ((!source && !sink) || (source && amount <= 0) || (sink && amount >= 0))
        return 0;
    const auto* shape = curve(body);
    if (!shape) return 0;
    // An explicit ledger transfer may still move a modelled sea; gameplay
    // breach drainage uses the boundary rule instead.
    if (generated && body == GeneratedHydrology::Sea) seaBoundary_ = false;
    const auto before = volume(body);
    const auto accepted =
        std::clamp(amount, -before, shape->capacity() - before);
    if (!accepted) return 0;
    stores[body] = before + accepted;
    totals[size_t(reason)] = add(totals[size_t(reason)], accepted);
    ++serial;
    if (snapshot()->pools.contains(body) ||
        shape->levelAt(before) != shape->levelAt(stores.at(body)) ||
        shape->fillAtSurface(before) != shape->fillAtSurface(stores.at(body))) {
        auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
        ReservoirChange change;
        updateLevel(*next, *shape, body, change);
        publish(std::move(next), change);
    }
    return accepted;
}

WaterVolume Reservoirs::divert(uint32_t body, TilePos recipient,
                               WaterVolume amount) {
    if (amount <= 0 || recipient.x < 0 || recipient.z < 0 || recipient.y < 0 ||
        recipient.y >= WORLD_HEIGHT_Y)
        return 0;
    const auto* shape = curve(body);
    if (!shape) return 0;
    const auto current = snapshot();
    const auto fill = current->cells.fill(recipient);
    const auto before = volume(body);
    int capacity = WaterUnitsPerBlock;
    if (profileQuery)
        if (const auto profile = profileQuery(recipient))
            capacity = std::clamp(
                int(std::lround(profile->capacity * WaterUnitsPerBlock)), 0,
                int(WaterUnitsPerBlock));
    const auto accepted = std::min<WaterVolume>(
        {amount, before, std::max(0, capacity - int(fill))});
    if (accepted <= 0) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    next->cells.set(recipient, uint8_t(fill + accepted));
    stores[body] = before - accepted;
    ++serial;
    ReservoirChange change;
    change.local = recipient;
    updateLevel(*next, *shape, body, change);
    publish(std::move(next), change);
    return accepted;
}

namespace {

// Per-operation profile cache. Query results are bounded by the cells the
// solver visits, and geometry is rebuilt only for partial solids.
class ProfileView {
   public:
    ProfileView(const Reservoirs::ProfileQuery& query, int period)
        : query(query), periodX(period) {}

    const fluid::Profile* at(TilePos p) {
        if (!query) return nullptr;
        const auto found = cache.find(p);
        if (found != cache.end())
            return found->second ? &*found->second : nullptr;
        const auto inserted = cache.emplace(p, query(p)).first;
        return inserted->second ? &*inserted->second : nullptr;
    }

    int capacity(TilePos p) {
        const auto* profile = at(p);
        if (!profile) return WaterUnitsPerBlock;
        return std::clamp(
            int(std::lround(profile->capacity * WaterUnitsPerBlock)), 0,
            int(WaterUnitsPerBlock));
    }

    int unitsAt(TilePos p, float level) {
        const auto* profile = at(p);
        if (!profile)
            return std::clamp(int(std::lround(level * WaterUnitsPerBlock)), 0,
                              int(WaterUnitsPerBlock));
        return profile->unitsAt(level);
    }

    float levelOf(TilePos p, int fill) {
        const auto* profile = at(p);
        if (!profile) return float(fill) / WaterUnitsPerBlock;
        return profile->levelForUnits(fill);
    }

    std::optional<float> opening(TilePos a, TilePos b) {
        const auto* pa = at(a);
        const auto* pb = at(b);
        static const fluid::Profile open = fluid::Profile::open();
        const auto& first = pa ? *pa : open;
        const auto& second = pb ? *pb : open;
        int dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
        if (periodX > 0) dx = int(WorldWrap::delta(b.x, a.x, periodX));
        Face face = Face::PosX;
        if (dx)
            face = dx > 0 ? Face::PosX : Face::NegX;
        else if (dy)
            face = dy > 0 ? Face::PosY : Face::NegY;
        else if (dz)
            face = dz > 0 ? Face::PosZ : Face::NegZ;
        else
            return std::nullopt;
        return fluid::sharedOpening(first, second, face);
    }

    // Turn-aware opening for a topology step. `bTurn` is the image turn of
    // the canonical target as seen from the source image, so a Rotate180
    // target swaps its X and Z openings before the shared face is measured.
    std::optional<float> opening(TilePos a, TilePos b, int dx, int dz,
                                 SurfaceTurn bTurn) {
        if (!dx && !dz) return opening(a, b);
        static const fluid::Profile open = fluid::Profile::open();
        const auto* pa = at(a);
        const auto* pb = at(b);
        const fluid::Profile& source = pa ? *pa : open;
        fluid::Profile target = pb ? *pb : open;
        if (bTurn == SurfaceTurn::Rotate180) target = target.rotated180();
        Face face = Face::PosY;
        if (dx)
            face = dx > 0 ? Face::PosX : Face::NegX;
        else if (dz)
            face = dz > 0 ? Face::PosZ : Face::NegZ;
        else
            return opening(a, b);
        return fluid::sharedOpening(source, target, face);
    }

    float area(TilePos a, TilePos b, int dx, int dz, SurfaceTurn turn) {
        static const fluid::Profile open = fluid::Profile::open();
        const auto* pa = at(a);
        const auto* pb = at(b);
        const auto& source = pa ? *pa : open;
        const auto& target = pb ? *pb : open;
        const Face face = dx > 0      ? Face::PosX
                          : dx < 0    ? Face::NegX
                          : dz > 0    ? Face::PosZ
                          : dz < 0    ? Face::NegZ
                          : b.y < a.y ? Face::NegY
                                      : Face::PosY;
        return fluid::sharedOpeningArea(
            source,
            turn == SurfaceTurn::Rotate180 ? target.rotated180() : target,
            face);
    }

   private:
    const Reservoirs::ProfileQuery& query;
    int periodX = 0;
    std::unordered_map<TilePos, std::optional<fluid::Profile>> cache;
};

template <typename Capacity, typename Connected>
WaterVolume fillCut(const ReservoirSnapshot& current,
                    std::shared_ptr<ReservoirSnapshot>& next,
                    ReservoirChange& change, TilePos mouth,
                    WaterVolume remaining, uint64_t distanceLimit,
                    size_t cellLimit, const Reservoirs::CellQuery& access,
                    int periodX, const SurfaceTopology& topology,
                    const Capacity& capacity, const Connected& connected,
                    size_t* cellsMoved) {
    // Fill low ground first. Only a full cell can feed the cell above, and
    // only up to the source head. Unknown voxels have no receiving capacity.
    using Node = std::tuple<int, int, int, int>;
    std::priority_queue<Node, std::vector<Node>, std::greater<>> pending;
    const auto canonical = [&](TilePos p) {
        if (topology.isSphere())
            return topology.canonicalTile(p.x, p.z, p.y).canonical;
        if (periodX > 0) p.x = int(WorldWrap::mod(p.x, periodX));
        return p;
    };
    struct Step {
        TilePos cell;
        int dx = 0, dz = 0;
        SurfaceTurn turn = SurfaceTurn::Identity;
    };
    // A horizontal step uses the canonical cell's identity image, so a seam
    // target keeps its oriented face. Vertical steps are never turned.
    const auto step = [&](TilePos p, int dx, int dz) {
        if (!topology.isSphere()) {
            TilePos q{p.x + dx, p.y, p.z + dz};
            if (periodX > 0) q.x = int(WorldWrap::mod(q.x, periodX));
            return Step{q, dx, dz, SurfaceTurn::Identity};
        }
        const TileImage image =
            topology.stepTile(TileImage{p, p, SurfaceTurn::Identity}, dx, dz);
        return Step{image.canonical, dx, dz, image.turn};
    };
    const auto faces = [&](TilePos p) {
        return std::array<Step, 6>{{Step{{p.x, p.y - 1, p.z}}, step(p, -1, 0),
                                    step(p, 1, 0), step(p, 0, -1),
                                    step(p, 0, 1), Step{{p.x, p.y + 1, p.z}}}};
    };
    // Bound the survey by distance before prioritizing low cells. Otherwise
    // a broad low floor can use the entire budget before we even see the
    // upper chambers along a nearby, already submerged tunnel.
    std::unordered_set<TilePos> surveyed;
    std::vector<std::pair<TilePos, int>> frontier;
    const auto survey = [&](TilePos p, int distance) {
        p = canonical(p);
        if (p.x < 0 || p.z < 0 || p.y < 0 || p.y >= WORLD_HEIGHT_Y ||
            surveyed.size() >= cellLimit || !capacity(p, 0) ||
            surveyed.contains(p) || access(p) != Reservoirs::CellAccess::Open)
            return;
        surveyed.insert(p);
        frontier.emplace_back(p, distance);
    };
    survey(mouth, 0);
    if (frontier.empty()) return 0;
    for (size_t i = 0; i < frontier.size() && surveyed.size() < cellLimit;
         ++i) {
        const auto [p, distance] = frontier[i];
        if (uint64_t(distance + 1) >= distanceLimit) continue;
        for (const auto& q : faces(p)) {
            if (!connected(p, q.cell, q.dx, q.dz, q.turn)) continue;
            survey(q.cell, distance + 1);
        }
    }
    std::unordered_set<TilePos> seen;
    WaterVolume moved = 0;
    const auto enqueue = [&](TilePos p, int distance) {
        p = canonical(p);
        if (uint64_t(distance) >= distanceLimit || !surveyed.contains(p) ||
            !capacity(p, moved) || !seen.insert(p).second)
            return false;
        pending.emplace(p.y, distance, p.z, p.x);
        return true;
    };
    enqueue(mouth, 0);
    while (!pending.empty() && remaining > 0) {
        const auto [y, distance, z, x] = pending.top();
        pending.pop();
        const TilePos p{x, y, z};
        // Let a newly discovered drop fill before its downspout.
        const TilePos below{x, y - 1, z};
        if (connected(p, below, 0, 0, SurfaceTurn::Identity) &&
            enqueue(below, distance + 1)) {
            pending.emplace(y, distance, z, x);
            continue;
        }
        for (const int dx : {-1, 1}) {
            const auto q = step(p, dx, 0);
            if (connected(p, q.cell, q.dx, q.dz, q.turn))
                enqueue(q.cell, distance + 1);
        }
        for (const int dz : {-1, 1}) {
            const auto q = step(p, 0, dz);
            if (connected(p, q.cell, q.dx, q.dz, q.turn))
                enqueue(q.cell, distance + 1);
        }
        const auto& cells = next ? next->cells : current.cells;
        const int fill = cells.fill(p);
        auto accepted =
            std::clamp<WaterVolume>(capacity(p, moved) - fill, 0, remaining);
        // A finite source may recede during this very transfer.
        if (accepted && fill + accepted > capacity(p, moved + accepted)) {
            WaterVolume low = 0, high = accepted;
            while (low < high) {
                const auto mid = (low + high + 1) / 2;
                if (fill + mid <= capacity(p, moved + mid))
                    low = mid;
                else
                    high = mid - 1;
            }
            accepted = low;
        }
        if (accepted) {
            if (cellsMoved) ++*cellsMoved;
            if (!next) next = std::make_shared<ReservoirSnapshot>(current);
            next->cells.set(p, uint8_t(fill + accepted));
            change.locals.push_back(p);
            remaining -= accepted;
            moved += accepted;
        }
        if (fill + accepted >= capacity(p, moved))
            enqueue({x, y + 1, z}, distance + 1);
    }
    return moved;
}
}  // namespace

WaterVolume Reservoirs::drainCut(uint32_t body, TilePos mouth, uint64_t elapsed,
                                 const CellQuery& access, int periodX,
                                 uint8_t opening, size_t cellLimit,
                                 size_t* cellsVisited, bool gameTime,
                                 std::optional<uint8_t> fallingFill) {
    const auto* shape = curve(body);
    if (!shape || !elapsed || !opening || access(mouth) != CellAccess::Open)
        return 0;
    const auto before = volume(body);
    const int level = shape->levelAt(before);
    if (level <= 0) return 0;
    const auto headMilli = std::lround(
        1000 * std::clamp(shape->hydraulicHead(before) - mouth.y, 0., 1.));
    if (!headMilli) return 0;
    auto& remainder = cutRemainders[mouth];
    const int64_t rate = int64_t(opening) * headMilli;
    auto available = fallingFill
                         ? WaterVolume(*fallingFill)
                         : scaledUnits(gameTime ? rate * CutUnitsPerSecond /
                                                      WaterUnitsPerBlock
                                                : rate,
                                       elapsed, remainder);
    const auto limit = before - shape->volumeAt(mouth.y);
    if (limit <= 0) return 0;
    if (available >= limit) {
        available = limit;
        remainder = 0;
    }
    if (available <= 0) return 0;
    const bool poolSource = snapshot()->pools.contains(body);
    const int restingLayer =
        generated && (body == GeneratedHydrology::Sea || generated->basin(body))
            ? shape->levelAt(shape->capacity()) - 1
            : -1;
    ProfileView profiles(profileQuery, periodX);
    const auto capacity = [&](TilePos p, WaterVolume moved) -> int {
        // Water that has already crossed the sill can fall even as the
        // reservoir runs dry. Below the sill there is no head constraint.
        const int y = p.y;
        if (y < mouth.y) return profiles.capacity(p);
        const auto left = before - moved;
        if (left <= shape->volumeAt(y)) return 0;
        // The return flow across this face uses the same physical head.
        // A rounded-up display band would repeatedly refill the local cell.
        if (poolSource)
            return profiles.unitsAt(
                p, float(std::clamp(shape->hydraulicHead(left) - y, 0., 1.)));
        const int fill =
            left >= shape->volumeAt(y + 1) ? 255 : shape->fillAtSurface(left);
        const auto level =
            float(y == restingLayer
                      ? std::max(1, fill * WaterSurface::RestingFill / 255)
                      : fill) /
            255.f;
        return profiles.unitsAt(p, level);
    };
    const auto connected = [&](TilePos a, TilePos b, int dx, int dz,
                               SurfaceTurn turn) {
        return profiles.opening(a, b, dx, dz, turn).has_value();
    };
    const auto current = snapshot();
    const int fill = current->cells.fill(mouth);
    // Keep the one-second intake at the mouth until it backs up. A backed-up
    // opening can transmit head through a filled tunnel in either time mode.
    const bool backedUp =
        current->cells.fill({mouth.x, mouth.y - 1, mouth.z}) == 255;
    const auto distanceLimit =
        elapsed == 1 &&
                (backedUp || fill >= std::max(1, capacity(mouth, 0) - 1))
            ? MaxVolume
            : elapsed;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    const auto moved =
        fillCut(*current, next, change, mouth, available, distanceLimit,
                std::min<size_t>(cellLimit, elapsed == 1 ? 512 : 4096), access,
                periodX, topology_, capacity, connected, cellsVisited);
    if (!moved) return 0;
    if (seaBoundary() && body == GeneratedHydrology::Sea) {
        totals[size_t(ReservoirExchange::Input)] =
            add(totals[size_t(ReservoirExchange::Input)], moved);
    } else {
        stores[body] = before - moved;
        updateLevel(*next, *shape, body, change);
    }
    ++serial;
    publish(std::move(next), change);
    return moved;
}

WaterVolume Reservoirs::creditLocal(TilePos recipient, WaterVolume amount,
                                    ReservoirExchange reason) {
    recipient = canonicalCell(recipient);
    if (reason != ReservoirExchange::Input || amount <= 0 || recipient.x < 0 ||
        recipient.y < 0 || recipient.y >= WORLD_HEIGHT_Y || recipient.z < 0)
        return 0;
    const auto current = snapshot();
    ProfileView profiles(profileQuery, 0);
    const int fill = current->cells.fill(recipient);
    const auto accepted =
        std::min<WaterVolume>(amount, profiles.capacity(recipient) - fill);
    if (accepted <= 0) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(recipient, uint8_t(fill + accepted));
    totals[size_t(reason)] = add(totals[size_t(reason)], accepted);
    ++serial;
    ReservoirChange change;
    change.local = recipient;
    publish(std::move(next), change);
    return accepted;
}

WaterVolume Reservoirs::freeze(uint32_t body, WaterVolume amount, double day) {
    if (!body || amount <= 0) return 0;
    const auto* shape = curve(body);
    if (!shape) return 0;
    const auto before = volume(body);
    const auto accepted = std::min(amount, before);
    if (accepted <= 0) return 0;
    stores[body] = before - accepted;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    auto& state = next->phases[PhaseKey{body}];
    state.frozen = add(state.frozen, accepted);
    if (day >= 0) state.appliedDay = day;
    ReservoirChange change;
    updateLevel(*next, *shape, body, change);
    change.phaseOwners.push_back(PhaseKey{body});
    ++serial;
    publish(std::move(next), change);
    return accepted;
}

WaterVolume Reservoirs::thaw(uint32_t body, WaterVolume amount, double day) {
    if (!body || amount <= 0) return 0;
    const auto* shape = curve(body);
    if (!shape) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    const auto found = next->phases.find(PhaseKey{body});
    if (found == next->phases.end() || found->second.frozen <= 0) return 0;
    const auto available = std::min(amount, found->second.frozen);
    const auto before = volume(body);
    const auto accepted = std::max<WaterVolume>(
        0, std::min(available, shape->capacity() - before));
    const auto overflow = available - accepted;
    if (accepted > 0) stores[body] = before + accepted;
    found->second.frozen -= available;
    if (day >= 0) found->second.appliedDay = day;
    if (overflow > 0)
        totals[size_t(ReservoirExchange::Disposal)] =
            add(totals[size_t(ReservoirExchange::Disposal)], -overflow);
    ReservoirChange change;
    if (accepted > 0) updateLevel(*next, *shape, body, change);
    change.phaseOwners.push_back(PhaseKey{body});
    ++serial;
    publish(std::move(next), change);
    return available;
}

WaterVolume Reservoirs::freezeLocal(TilePos cell, WaterVolume amount,
                                    double day) {
    if (amount <= 0 || cell.x < 0 || cell.z < 0 || cell.y < 0 ||
        cell.y >= WORLD_HEIGHT_Y)
        return 0;
    const auto current = snapshot();
    const int fill = current->cells.fill(cell);
    const auto accepted = std::min<WaterVolume>(amount, fill);
    if (accepted <= 0) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(cell, uint8_t(fill - accepted));
    auto& state = next->phases[PhaseKey{0, cell.x, int16_t(cell.y), cell.z}];
    state.frozen = add(state.frozen, accepted);
    if (day >= 0) state.appliedDay = day;
    ReservoirChange change;
    change.local = cell;
    change.locals.push_back(cell);
    change.phaseOwners.push_back(PhaseKey{0, cell.x, int16_t(cell.y), cell.z});
    ++serial;
    publish(std::move(next), change);
    return accepted;
}

WaterVolume Reservoirs::thawLocal(TilePos cell, WaterVolume amount,
                                  double day) {
    if (amount <= 0 || cell.x < 0 || cell.z < 0 || cell.y < 0 ||
        cell.y >= WORLD_HEIGHT_Y)
        return 0;
    const auto current = snapshot();
    const PhaseKey key{0, cell.x, int16_t(cell.y), cell.z};
    const auto found = current->phases.find(key);
    if (found == current->phases.end() || found->second.frozen <= 0) return 0;
    const auto available = std::min(amount, found->second.frozen);
    ProfileView profiles(profileQuery, generated ? generated->periodX() : 0);
    const int fill = current->cells.fill(cell);
    const auto accepted = std::max<WaterVolume>(
        0, std::min<WaterVolume>(available,
                                 WaterVolume(profiles.capacity(cell) - fill)));
    const auto overflow = available - accepted;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(cell, uint8_t(fill + accepted));
    next->phases[key].frozen -= available;
    if (day >= 0) next->phases[key].appliedDay = day;
    if (overflow > 0)
        totals[size_t(ReservoirExchange::Disposal)] =
            add(totals[size_t(ReservoirExchange::Disposal)], -overflow);
    ReservoirChange change;
    change.local = cell;
    change.locals.push_back(cell);
    change.phaseOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return available;
}

WaterVolume Reservoirs::freezeSurface(const SurfaceKey& key, WaterVolume amount,
                                      const SurfaceIceInput& input,
                                      double day) {
    if (amount <= 0 || key.x < 0 || key.z < 0) return 0;
    if (input.body && input.reach) return 0;
    const auto current = snapshot();
    const auto* prior = current->surfaceIceAt(key.x, key.z);
    if (prior && prior->frozen > 0 &&
        (prior->body != input.body || prior->reach != input.reach ||
         (!input.body && !input.reach && prior->cellY != input.cellY)))
        return 0;
    WaterVolume accepted = 0;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    ReservoirChange change;
    if (input.body <= GeneratedHydrology::Sea && input.body != 0) {
        // Feature sea ice (SEA_ICE/ICE_SHEET) is a generated cover, not a
        // conversion of the single global sea body. Booking it as input
        // avoids draining the ocean by the ice thickness.
        accepted = amount;
        totals[size_t(ReservoirExchange::Input)] =
            add(totals[size_t(ReservoirExchange::Input)], accepted);
    } else if (input.body) {
        const auto* shape = curve(input.body);
        if (!shape) return 0;
        const auto before = volume(input.body);
        accepted = std::min(amount, before);
        if (accepted <= 0) return 0;
        stores[input.body] = before - accepted;
        updateLevel(*next, *shape, input.body, change);
    } else if (input.reach) {
        if (!springRates.contains(input.reach)) return 0;
        accepted = amount;
        totals[size_t(ReservoirExchange::Input)] =
            add(totals[size_t(ReservoirExchange::Input)], accepted);
    } else {
        const TilePos cell{key.x, input.cellY, key.z};
        if (cell.y < 0 || cell.y >= WORLD_HEIGHT_Y) return 0;
        const int fill = current->cells.fill(cell);
        accepted = std::min<WaterVolume>(amount, fill);
        if (accepted <= 0) return 0;
        next->cells.set(cell, uint8_t(fill - accepted));
        change.local = cell;
        change.locals.push_back(cell);
    }
    auto& state = next->surfaceIce[key];
    state.body = input.body;
    state.reach = input.reach;
    state.cellY = input.cellY;
    state.frozen = add(state.frozen, accepted);
    state.progress = input.progress;
    state.waterline = input.waterline;
    if (accepted == amount) {
        state.thickness = input.thickness;
        state.stage = input.stage;
        state.through = input.through;
    } else {
        state.thickness = std::lerp(state.thickness, input.thickness,
                                    float(accepted) / float(amount));
    }
    state.stranded = input.stranded;
    if (day >= 0) state.appliedDay = day;
    change.surfaceOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return accepted;
}

WaterVolume Reservoirs::thawSurface(const SurfaceKey& key, WaterVolume amount,
                                    const SurfaceIceInput& input, double day,
                                    std::optional<int> openCapacity) {
    return thawSurface(key, amount, input, day, openCapacity, false);
}

WaterVolume Reservoirs::thawSurface(const SurfaceKey& key, WaterVolume amount,
                                    const SurfaceIceInput& input, double day,
                                    std::optional<int> openCapacity,
                                    bool fracture) {
    if (amount <= 0 || key.x < 0 || key.z < 0) return 0;
    const auto current = snapshot();
    const auto found = current->surfaceIce.find(key);
    if (found == current->surfaceIce.end() || found->second.frozen <= 0)
        return 0;
    const auto available = std::min(amount, found->second.frozen);
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    auto& state = next->surfaceIce[key];
    WaterVolume accepted = 0;
    ReservoirChange change;
    if (state.body && state.body <= GeneratedHydrology::Sea) {
        accepted = available;
        totals[size_t(ReservoirExchange::Input)] =
            add(totals[size_t(ReservoirExchange::Input)], -available);
    } else if (state.body) {
        const auto* shape = curve(state.body);
        if (!shape) return 0;
        const auto before = volume(state.body);
        accepted = std::max<WaterVolume>(
            0, std::min(available, shape->capacity() - before));
        if (accepted > 0) {
            stores[state.body] = before + accepted;
            updateLevel(*next, *shape, state.body, change);
        }
        if (accepted < available)
            pendingInflow[state.body] =
                add(pendingInflow[state.body], available - accepted);
        accepted = available;
    } else if (state.reach) {
        accepted = available;
        totals[size_t(ReservoirExchange::Input)] =
            add(totals[size_t(ReservoirExchange::Input)], -accepted);
    } else {
        const TilePos cell{key.x, state.cellY, key.z};
        if (cell.y < 0 || cell.y >= WORLD_HEIGHT_Y) return 0;
        ProfileView profiles(profileQuery,
                             generated ? generated->periodX() : 0);
        const int fill = next->cells.fill(cell);
        const int capacity =
            openCapacity ? *openCapacity : profiles.capacity(cell);
        accepted = std::max<WaterVolume>(
            0, std::min<WaterVolume>(available, capacity - fill));
        if (accepted > 0) {
            next->cells.set(cell, uint8_t(fill + accepted));
            change.local = cell;
            change.locals.push_back(cell);
        }
    }
    if (accepted <= 0) return 0;
    state.frozen -= accepted;
    state.progress = input.progress;
    if (accepted == available) {
        state.thickness = input.thickness;
        state.stage = input.stage;
        state.through = input.through;
    } else {
        state.thickness = std::lerp(state.thickness, input.thickness,
                                    float(accepted) / float(available));
    }
    state.stranded = input.stranded;
    if (fracture) state.fractured = true;
    if (day >= 0) state.appliedDay = day;
    if (state.frozen <= 0 && state.progress == 0 && !state.fractured)
        next->surfaceIce.erase(key);
    change.surfaceOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return accepted;
}

bool Reservoirs::breakSurface(const SurfaceKey& key, int cellY,
                              int openCapacity, double day) {
    if (key.x < 0 || key.z < 0 || cellY < 0 || cellY >= WORLD_HEIGHT_Y ||
        openCapacity < 0 || openCapacity > WaterUnitsPerBlock ||
        !std::isfinite(day) || day < 0)
        return false;
    const auto current = snapshot();
    const auto* state = current->surfaceIceAt(key.x, key.z);
    if (state && state->frozen > 0)
        return thawSurface(key, state->frozen, {}, day, openCapacity, true) > 0;
    if (state && state->fractured) return false;

    // A seasonal projection has no frozen credit. Its liquid is already
    // accounted for, so only publish the opening and reset phase progress.
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    auto& opening = next->surfaceIce[key];
    opening = {};
    opening.cellY = int16_t(cellY);
    opening.appliedDay = day;
    opening.fractured = true;
    ReservoirChange change;
    change.surfaceOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return true;
}

void Reservoirs::setSurfaceIce(
    std::span<const std::pair<SurfaceKey, SurfaceIceInput>> updates,
    double day) {
    if (updates.empty()) return;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    for (const auto& [key, input] : updates) {
        auto& state = next->surfaceIce[key];
        if (!state.frozen && !input.progress && !state.fractured) {
            next->surfaceIce.erase(key);
            continue;
        }
        state.body = input.body;
        state.reach = input.reach;
        state.cellY = input.cellY;
        state.progress = input.progress;
        state.waterline = input.waterline;
        state.thickness = input.thickness;
        state.stage = input.stage;
        state.through = input.through;
        state.stranded = input.stranded;
        state.appliedDay = day;
    }
    ++serial;
    publish(std::move(next), {});
}

bool Reservoirs::clearSurfaceIce(const SurfaceKey& key) {
    const auto current = snapshot();
    const auto* state = current->surfaceIceAt(key.x, key.z);
    if (!state || state->frozen > 0) return false;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->surfaceIce.erase(key);
    ReservoirChange change;
    change.surfaceOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return true;
}

const SurfaceIceState* Reservoirs::surfaceIceAt(int x, int z) const {
    return snapshot()->surfaceIceAt(x, z);
}

WaterVolume Reservoirs::adoptLocal(TilePos cell, uint8_t fill, bool wake) {
    cell = canonicalCell(cell);
    if (!fill || cell.x < 0 || cell.z < 0 || cell.y < 0 ||
        cell.y >= WORLD_HEIGHT_Y)
        return 0;
    const auto current = snapshot();
    if (current->cells.contains(cell)) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(cell, fill);
    ReservoirChange change;
    change.local = cell;
    change.locals.push_back(cell);
    change.wakeLocals = wake;
    ++serial;
    publish(std::move(next), change);
    return fill;
}

WaterVolume Reservoirs::adoptLocal(
    std::span<const std::pair<TilePos, uint8_t>> cells, bool wake) {
    if (cells.empty()) return 0;
    const auto current = snapshot();
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    change.wakeLocals = wake;
    WaterVolume adopted = 0;
    for (const auto& [cell, fill] : cells) {
        if (!fill || cell.x < 0 || cell.z < 0 || cell.y < 0 ||
            cell.y >= WORLD_HEIGHT_Y || current->cells.contains(cell) ||
            (next && next->cells.contains(cell)))
            continue;
        if (!next) next = std::make_shared<ReservoirSnapshot>(*current);
        next->cells.set(cell, fill);
        change.locals.push_back(cell);
        adopted += fill;
    }
    if (!next || !adopted) return 0;
    ++serial;
    publish(std::move(next), change);
    return adopted;
}

WaterVolume Reservoirs::frozen(uint32_t body) const {
    return body ? snapshot()->frozen(PhaseKey{body}) : 0;
}

WaterVolume Reservoirs::frozenLocal(TilePos cell) const {
    return snapshot()->frozen(PhaseKey{0, cell.x, int16_t(cell.y), cell.z});
}

WaterVolume Reservoirs::frozenTotal() const {
    WaterVolume total = 0;
    const auto current = snapshot();
    for (const auto& [key, state] : current->phases) {
        (void)key;
        total = add(total, state.frozen);
    }
    return add(total, current->frozenSurfaceTotal());
}

WaterVolume Reservoirs::liquidTotal() const {
    WaterVolume total = 0;
    std::set<uint32_t> ids;
    for (const auto& [id, volume] : stores) {
        (void)volume;
        ids.insert(id);
    }
    for (const auto& [id, shape] : curves) {
        (void)shape;
        ids.insert(id);
    }
    for (const auto id : ids) {
        if (const auto it = stores.find(id); it != stores.end())
            total = add(total, it->second);
        else if (const auto it = curves.find(id); it != curves.end())
            total = add(total, it->second.capacity());
    }
    snapshot()->cells.forEach([&](TilePos p, uint8_t fill) {
        (void)p;
        total = add(total, fill);
    });
    return total;
}

WaterVolume Reservoirs::pendingTransfers() const {
    WaterVolume total = 0;
    for (const auto& [body, amount] : pendingInflow) {
        (void)body;
        total = add(total, amount);
    }
    for (const auto& [reach, delivery] : deliveries) {
        (void)reach;
        total = add(total, delivery.held);
    }
    return total;
}

void Reservoirs::setPhaseProgress(const PhaseKey& key, int64_t progress,
                                  double day) {
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    auto& state = next->phases[key];
    if (state.progress == progress && (day < 0 || state.appliedDay == day))
        return;
    state.progress = progress;
    if (day >= 0) state.appliedDay = day;
    ReservoirChange change;
    change.phaseOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
}

bool Reservoirs::clearPhase(const PhaseKey& key) {
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    if (!next->phases.erase(key)) return false;
    ReservoirChange change;
    change.phaseOwners.push_back(key);
    ++serial;
    publish(std::move(next), change);
    return true;
}

bool Reservoirs::clearLocal(TilePos cell) {
    if (cell.x < 0 || cell.z < 0 || cell.y < 0 || cell.y >= WORLD_HEIGHT_Y)
        return false;
    const auto current = snapshot();
    const PhaseKey key{0, cell.x, int16_t(cell.y), cell.z};
    const int fill = current->cells.fill(cell);
    const auto found = current->phases.find(key);
    WaterVolume ice = found == current->phases.end() ? 0 : found->second.frozen;
    const SurfaceKey column{cell.x, cell.z};
    const auto* surface = current->surfaceIceAt(cell.x, cell.z);
    const bool ownsSurface = surface && !surface->body && !surface->reach &&
                             surface->cellY == cell.y;
    if (!fill && !ice && found == current->phases.end() && !ownsSurface)
        return false;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(cell, 0);
    next->phases.erase(key);
    if (ownsSurface) {
        ice = add(ice, surface->frozen);
        next->surfaceIce.erase(column);
    }
    if (fill)
        totals[size_t(ReservoirExchange::Disposal)] =
            add(totals[size_t(ReservoirExchange::Disposal)], -fill);
    removedIce_ = add(removedIce_, ice);
    ReservoirChange change;
    change.local = cell;
    change.locals.push_back(cell);
    change.phaseOwners.push_back(key);
    if (ownsSurface) change.surfaceOwners.push_back(column);
    ++serial;
    publish(std::move(next), change);
    return true;
}

WaterVolume Reservoirs::acceptInput(const WaterInput& input,
                                    WaterVolume amount) {
    if (amount <= 0) return 0;
    if (input.reach) {
        // Reach input joins the next budget step exactly like a portal or
        // channel arrival; the reach graph owns downstream delivery.
        if (!springRates.contains(input.reach)) return 0;
        deliveries[input.reach].held =
            add(deliveries[input.reach].held, amount);
        return amount;
    }
    if (input.body) {
        const auto* shape = curve(input.body);
        if (!shape) return 0;
        const auto before = volume(input.body);
        const auto accepted =
            std::min<WaterVolume>(amount, shape->capacity() - before);
        if (accepted <= 0) return 0;
        stores[input.body] = before + accepted;
        auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
        ReservoirChange change;
        updateLevel(*next, *shape, input.body, change);
        ++serial;
        publish(std::move(next), change);
        return accepted;
    }
    if (input.cell.x < 0 || input.cell.z < 0 || input.cell.y < 0 ||
        input.cell.y >= WORLD_HEIGHT_Y)
        return 0;
    const auto current = snapshot();
    ProfileView profiles(profileQuery, generated ? generated->periodX() : 0);
    const int fill = current->cells.fill(input.cell);
    const auto accepted = std::max<WaterVolume>(
        0, std::min<WaterVolume>(amount, profiles.capacity(input.cell) - fill));
    if (accepted <= 0) return 0;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->cells.set(input.cell, uint8_t(fill + accepted));
    ReservoirChange change;
    change.local = input.cell;
    change.locals.push_back(input.cell);
    ++serial;
    publish(std::move(next), change);
    return accepted;
}

WaterInputResult Reservoirs::applyInput(const WaterInput& input) {
    WaterInputResult result;
    if (input.amount <= 0) return result;
    TilePos cell = input.cell;
    if (generated && cell.x >= 0)
        cell.x = int(WorldWrap::mod(cell.x, generated->periodX()));
    const InputKey key{cell.x, cell.z, input.body, input.reach,
                       uint8_t(input.kind)};
    const auto cursor = inputCursors.find(key);
    if (cursor != inputCursors.end() && input.interval <= cursor->second) {
        result.duplicate = true;
        return result;
    }
    auto request = input;
    request.cell = cell;
    result.accepted = acceptInput(request, input.amount);
    result.overflow = input.amount - result.accepted;
    totals[size_t(ReservoirExchange::Input)] =
        add(totals[size_t(ReservoirExchange::Input)], input.amount);
    if (result.overflow > 0) {
        // A full body keeps its surplus as a pending transfer; a local or
        // unresolved receiver books the surplus as accounted outflow.
        if (input.body && curve(input.body))
            pendingInflow[input.body] =
                add(pendingInflow[input.body], result.overflow);
        else
            totals[size_t(ReservoirExchange::Disposal)] = add(
                totals[size_t(ReservoirExchange::Disposal)], -result.overflow);
    }
    inputCursors[key] = input.interval;
    ++serial;
    return result;
}

WaterVolume Reservoirs::addMeltwater(TilePos cell, uint32_t body,
                                     uint32_t reach, int64_t bulkSnowCm3,
                                     int64_t interval) {
    if (bulkSnowCm3 <= 0) return 0;
    if (generated && cell.x >= 0)
        cell.x = int(WorldWrap::mod(cell.x, generated->periodX()));
    const InputKey key{cell.x, cell.z, body, reach,
                       uint8_t(WaterInput::Kind::Meltwater)};
    if (const auto cursor = inputCursors.find(key);
        cursor != inputCursors.end() && interval <= cursor->second)
        return 0;
    const auto numerator = bulkSnowCm3 * 255 + inputRemainder_;
    const auto units = numerator / InputRemainderDenominator;
    inputRemainder_ = numerator % InputRemainderDenominator;
    ++serial;
    if (units <= 0) return 0;
    WaterInput input;
    input.interval = interval;
    input.cell = cell;
    input.body = body;
    input.reach = reach;
    input.amount = units;
    input.kind = WaterInput::Kind::Meltwater;
    return applyInput(input).accepted;
}

WaterVolume Reservoirs::addRain(TilePos cell, uint32_t body, uint32_t reach,
                                int64_t liquidCm3, int64_t interval) {
    if (liquidCm3 <= 0) return 0;
    if (generated && cell.x >= 0)
        cell.x = int(WorldWrap::mod(cell.x, generated->periodX()));
    const InputKey key{cell.x, cell.z, body, reach,
                       uint8_t(WaterInput::Kind::Rain)};
    if (const auto cursor = inputCursors.find(key);
        cursor != inputCursors.end() && interval <= cursor->second)
        return 0;
    const auto numerator = liquidCm3 * 255 * 5 + inputRemainder_;
    const auto units = numerator / InputRemainderDenominator;
    inputRemainder_ = numerator % InputRemainderDenominator;
    ++serial;
    if (units <= 0) return 0;
    WaterInput input;
    input.interval = interval;
    input.cell = cell;
    input.body = body;
    input.reach = reach;
    input.amount = units;
    input.kind = WaterInput::Kind::Rain;
    return applyInput(input).accepted;
}

bool Reservoirs::setReachDelivery(uint32_t reach, unsigned percent,
                                  uint32_t receiver) {
    if (!springRates.contains(reach) || percent > 100 ||
        (receiver && !curve(receiver)))
        return false;
    auto proposed = deliveries;
    auto& delivery = proposed[reach];
    if (delivery.percent == percent && delivery.receiver == receiver)
        return true;
    delivery.percent = percent;
    delivery.receiver = receiver;
    auto newOrder = routes(proposed);
    if (!newOrder) return false;
    order = std::move(*newOrder);
    deliveries = std::move(proposed);
    ++serial;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    updateRiverStage(reach, next, change);
    if (next) publish(std::move(next), change);
    return true;
}

bool Reservoirs::setSpringOpen(uint32_t reach, bool open) {
    const auto it = springRates.find(reach);
    if (it == springRates.end() || !it->second) return false;
    if (!(open ? sealedSprings.erase(reach)
               : sealedSprings.insert(reach).second))
        return true;
    if (open) {
        springReopenedAt[reach] = budgetStep;
    } else {
        springReopenedAt.erase(reach);
        springClosedAt[reach] = budgetStep;
    }
    ++serial;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    updateRiverStage(reach, next, change);
    if (next) publish(std::move(next), change);
    return true;
}

Reservoirs::BasinSurvey::BasinSurvey(Vec2i opening, int head, int periodX,
                                     SurfaceFloor floor, bool needRoute,
                                     bool needOutlet, SinkQuery receiver,
                                     size_t maxSamples,
                                     SurfaceTopology topology)
    : opening(opening),
      head(head),
      periodX(periodX),
      topology(std::move(topology)),
      floor(std::move(floor)),
      needRoute(needRoute),
      needOutlet(needOutlet),
      receiver(std::move(receiver)),
      maxSamples(maxSamples),
      landing(opening) {
    result.head = head;
    if (this->topology.isSphere()) {
        const auto tile =
            this->topology.canonicalTile(opening.x, opening.y).canonical;
        this->opening = landing = {tile.x, tile.z};
    }
    if (!this->floor || head <= 0 || head > WORLD_HEIGHT_Y)
        state = Status::Failed;
}

Reservoirs::BasinSurvey::Neighbors Reservoirs::BasinSurvey::neighbors(
    Vec2i p) const {
    Neighbors result{
        {{p.x - 1, p.y}, {p.x + 1, p.y}, {p.x, p.y - 1}, {p.x, p.y + 1}}};
    if (topology.isSphere()) {
        for (auto& q : result) {
            const auto tile = topology.canonicalTile(q.x, q.y).canonical;
            q = {tile.x, tile.z};
        }
    } else if (periodX > 0) {
        for (auto& q : result) q.x = int(WorldWrap::mod(q.x, periodX));
    }
    return result;
}

std::optional<int> Reservoirs::BasinSurvey::cached(Vec2i p) const {
    const auto it = sampleCache.find(key(p));
    return it == sampleCache.end() ? std::nullopt : it->second;
}

std::optional<int> Reservoirs::BasinSurvey::sample(Vec2i p) {
    if (const auto it = sampleCache.find(key(p)); it != sampleCache.end())
        return it->second;
    if (usedThisStep >= sampleBudget) {
        exhausted = true;
        return std::nullopt;
    }
    if (sampleCache.size() >= maxSamples) {
        capped = true;
        return std::nullopt;
    }
    ++usedThisStep;
    auto value = floor(p);
    sampleCache.emplace(key(p), value);
    minX = std::min(minX, p.x);
    maxX = std::max(maxX, p.x);
    minZ = std::min(minZ, p.y);
    maxZ = std::max(maxZ, p.y);
    return value;
}

bool Reservoirs::BasinSurvey::touches(int x, int z, int radius) const {
    if (minX == INT_MAX) return true;  // nothing sampled yet
    if (topology.isSphere()) {
        for (int dz = -radius; dz <= radius; ++dz)
            for (int dx = -radius; dx <= radius; ++dx) {
                const auto tile =
                    topology.canonicalTile(x + dx, z + dz).canonical;
                if (sampleCache.contains(key({tile.x, tile.z}))) return true;
            }
        return false;
    }
    if (z < minZ - radius || z > maxZ + radius) return false;
    if (periodX <= 0) return x >= minX - radius && x <= maxX + radius;
    for (const int shift : {0, -periodX, periodX}) {
        const int px = x + shift;
        if (px >= minX - radius && px <= maxX + radius) return true;
    }
    return false;
}

bool Reservoirs::BasinSurvey::intersectsBox(int x0, int z0, int x1,
                                            int z1) const {
    if (minX == INT_MAX) return true;  // nothing sampled yet
    if (maxZ < z0 || minZ > z1) return false;
    if (topology.isSphere() || periodX <= 0) return !(maxX < x0 || minX > x1);
    for (const int shift : {0, -periodX, periodX})
        if (!(maxX + shift < x0 || minX + shift > x1)) return true;
    return false;
}

Reservoirs::BasinSurvey::Status Reservoirs::BasinSurvey::step(
    size_t sampleBudget) {
    if (state != Status::Running) return state;
    usedThisStep = 0;
    this->sampleBudget = sampleBudget;
    exhausted = false;
    capped = false;
    if (sampleCache.size() >= maxSamples) {
        state = Status::Blocked;
        return state;
    }
    if (!started) {
        const auto inlet = sample(opening);
        if (exhausted) return state;
        if (!inlet || *inlet >= head) {
            state = Status::Failed;
            return state;
        }
        elevation = *inlet;
        landing = opening;
        flatColumn = {opening};
        flatSeen = {key(opening)};
        climbIndex = 0;
        neighborIndex = 0;
        started = true;
    }
    if (phase == Phase::Climb) stepClimb();
    if (state != Status::Running) return state;
    if (capped) {
        state = Status::Blocked;
        return state;
    }
    if (exhausted) return state;
    if (phase == Phase::Bowl) stepBowl();
    if (state == Status::Running && capped) state = Status::Blocked;
    return state;
}

void Reservoirs::BasinSurvey::stepClimb() {
    // Find the nearest downhill exit on each flat. Don't start a lake in an
    // unrelated low spot across a sill that the stream hasn't reached.
    while (true) {
        if (climbIndex >= flatColumn.size()) {
            finishClimb();
            return;
        }
        const Vec2i p = flatColumn[climbIndex];
        const auto around = neighbors(p);
        bool restarted = false;
        while (neighborIndex < around.size()) {
            const Vec2i q = around[neighborIndex];
            const auto y = sample(q);
            if (!y) {
                if (exhausted || capped) return;
                state = Status::Failed;  // unknown terrain
                return;
            }
            ++neighborIndex;
            if (*y < elevation) {
                parents[key(q)] = p;
                landing = q;
                elevation = *y;
                flatColumn = {q};
                flatSeen = {key(q)};
                climbIndex = 0;
                neighborIndex = 0;
                restarted = true;
                break;
            }
            if (*y == elevation && flatSeen.insert(key(q)).second) {
                parents[key(q)] = p;
                flatColumn.push_back(q);
            }
        }
        if (restarted) continue;
        ++climbIndex;
        neighborIndex = 0;
    }
}

void Reservoirs::BasinSurvey::finishClimb() {
    if (landing == opening && !needRoute) {
        state = Status::Failed;
        return;
    }
    if (needRoute) {
        climbRoute.clear();
        for (auto p = landing; p != opening;) {
            const auto parent = parents.find(key(p));
            if (parent == parents.end()) {
                state = Status::Failed;
                return;
            }
            const auto floorP = cached(p);
            const auto floorParent = cached(parent->second);
            if (!floorP || !floorParent) {
                state = Status::Failed;
                return;
            }
            for (int y = *floorP; y <= *floorParent; ++y) {
                if (climbRoute.size() >= MaxRouteCells) {
                    state = Status::Blocked;
                    return;
                }
                climbRoute.push_back({p.x, y, p.y});
            }
            p = parent->second;
        }
    }
    parents.clear();
    pending = {};
    bowlSeen = {key(landing)};
    processed.clear();
    const auto floorLanding = cached(landing);
    if (!floorLanding) {
        state = Status::Failed;
        return;
    }
    pending.emplace(*floorLanding, landing.x, landing.y);
    processing = false;
    bowlNeighborIndex = 0;
    phase = Phase::Bowl;
}

void Reservoirs::BasinSurvey::closeFrontier(int sill, Vec2i at) {
    if (!needRoute) {
        state = Status::Failed;
        return;
    }
    result.head = sill;
    std::erase_if(result.columns,
                  [sill](const auto& col) { return col.sill >= sill; });
    if (result.columns.empty()) {
        state = Status::Failed;
        return;
    }
    if (needOutlet && receiver) {
        const auto sink = receiver({at.x, sill, at.y});
        if (sink && sink->reach && sink->surfaceY <= sill) {
            drain.receiver = *sink;
            const auto floorAt = cached(at);
            if (!floorAt) {
                state = Status::Failed;
                return;
            }
            for (int y = sink->surfaceY - 1; y <= *floorAt; ++y)
                drain.path.push_back({at.x, y, at.y});
            for (auto v = at;; v = parents.at(key(v))) {
                const auto floorV = cached(v);
                if (!floorV) {
                    drain = {};
                    break;
                }
                drain.path.push_back({v.x, *floorV, v.y});
                if (v == landing) break;
                const auto parent = parents.find(key(v));
                if (parent == parents.end()) {
                    drain = {};
                    break;
                }
                const auto floorParent = cached(parent->second);
                if (!floorParent) {
                    drain = {};
                    break;
                }
                for (int y = *floorV + 1; y <= *floorParent; ++y)
                    drain.path.push_back({v.x, y, v.y});
                if (drain.path.size() > MaxRouteCells) {
                    drain = {};
                    break;
                }
            }
        }
    }
    state = Status::Complete;
}

void Reservoirs::BasinSurvey::stepBowl() {
    // Certify the connected bowl and each column's admission height. If the
    // frontier is unknown or too large, do not invent a closed reservoir.
    while (true) {
        if (!processing) {
            while (!pending.empty()) {
                const auto& top = pending.top();
                const auto topKey =
                    key(Vec2i{std::get<1>(top), std::get<2>(top)});
                if (!processed.contains(topKey)) break;
                pending.pop();
            }
            if (pending.empty()) break;
            currentEntry = pending.top();
            const auto [sill, x, z] = currentEntry;
            const Vec2i p{x, z};
            const auto floorP = cached(p);
            if (!floorP) {
                state = Status::Failed;
                return;
            }
            result.columns.push_back({p, *floorP, sill});
            processing = true;
            bowlNeighborIndex = 0;
        }
        const auto [sill, x, z] = currentEntry;
        const Vec2i p{x, z};
        const auto around = neighbors(p);
        while (bowlNeighborIndex < around.size()) {
            const Vec2i q = around[bowlNeighborIndex];
            const auto qkey = key(q);
            if (bowlSeen.contains(qkey)) {
                ++bowlNeighborIndex;
                continue;
            }
            const auto y = sample(q);
            if (!y) {
                if (exhausted || capped) return;  // q stays unresolved
                closeFrontier(sill, p);
                return;
            }
            ++bowlNeighborIndex;
            bowlSeen.insert(qkey);
            if (*y < head) {
                pending.emplace(std::max(sill, *y), q.x, q.y);
                if (needOutlet) parents[qkey] = p;
            }
        }
        processed.insert(key(p));
        processing = false;
    }
    state = Status::Complete;
}

std::optional<Reservoirs::BreachSurvey> Reservoirs::surveyBreach(
    Vec2i opening, int head, int periodX, const SurfaceFloor& floor,
    std::vector<TilePos>* route, ValleyOutlet* outlet,
    const SinkQuery& receiver, SurfaceTopology topology) {
    BasinSurvey walker(opening, head, periodX, floor, route != nullptr,
                       outlet != nullptr, receiver, 8192, std::move(topology));
    while (walker.step(4096) == BasinSurvey::Status::Running) {
    }
    if (walker.status() != BasinSurvey::Status::Complete) return {};
    if (route) *route = walker.route();
    if (outlet) *outlet = walker.outlet();
    return walker.survey();
}

StorageCurve Reservoirs::breachCurve(const BreachSurvey& survey) {
    StorageCurve::Levels storage{}, addedArea{}, addedFloors{};
    for (const auto& c : survey.columns) {
        ++addedArea[c.sill + 1];
        addedFloors[c.sill + 1] += c.floor;
    }
    WaterVolume area = 0, floors = 0;
    for (int y = 1; y <= survey.head; ++y) {
        area += addedArea[y];
        floors += addedFloors[y];
        storage[y] = (area * y - floors) * WaterUnitsPerBlock;
    }
    std::fill(storage.begin() + survey.head + 1, storage.end(),
              storage[survey.head]);
    return StorageCurve(std::move(storage));
}

bool Reservoirs::gradedInletAt(TilePos opening, const Breach& breach) const {
    if (!breach.reach || breach.dam) return false;
    for (auto d : std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const auto cell =
            canonicalCell({opening.x + d.x, opening.y, opening.z + d.y});
        const auto channel = generated->riverAt(cell.x, cell.z);
        if (channel && channel->water.reach == breach.reach &&
            channel->water.surfaceY == breach.survey.head &&
            channel->water.gradedRiver)
            return true;
    }
    return false;
}

WaterVolume Reservoirs::breachLimit(const Breach& breach) const {
    const auto& shape = curves.at(breach.pool);
    const auto atSill = shape.volumeAt(breach.survey.head - 1);
    // Graded rivers run halfway up their top tile. The integer survey
    // boundary is the ceiling of that tile, above the actual inlet.
    if (!breach.dam)
        return breach.gradedInlet ? atSill + (shape.capacity() - atSill + 1) / 2
                                  : shape.capacity();
    // A flowing spillway needs only a shallow sheet above its sill.
    return atSill + (shape.capacity() - atSill + 15) / 16;
}

bool Reservoirs::hasBreach(TilePos p) const {
    const auto it = breaches.find(p);
    return it != breaches.end() && it->second.open;
}

bool Reservoirs::openBreach(uint32_t reach, TilePos p, BreachSurvey survey) {
    return openConnection(reach, p, std::move(survey), false);
}

bool Reservoirs::openDam(uint32_t reach, TilePos p, BreachSurvey survey,
                         const std::function<bool(TilePos)>& solid) {
    const auto before = snapshot();
    const bool wasSealed = damAt(reach).has_value();
    auto pockets = std::move(survey.downstreamPockets);
    if (!openConnection(reach, p, std::move(survey), true)) return false;
    auto current = snapshot();
    if (before == current) return true;
    const auto found = current->riverStages.find(reach);
    if (found == current->riverStages.end() || breaches.at(p).survey.damOpening)
        return true;
    const auto stage = found->second;
    if (!wasSealed && !pockets.empty()) {
        std::shared_ptr<ReservoirSnapshot> next;
        ReservoirChange change;
        ProfileView profiles(profileQuery, generated->periodX());
        for (const auto& pocket : pockets) {
            const auto [bed, baseline] =
                generated->sampleColumn(pocket.tile.x, pocket.tile.y);
            const auto water = before->projectStanding(
                generated.get(), pocket.tile.x, pocket.tile.y, bed, baseline);
            for (int y = pocket.floor;
                 y < std::min(pocket.sill, water.surfaceY); ++y) {
                const TilePos cell{pocket.tile.x, y, pocket.tile.y};
                if (solid && solid(cell)) continue;
                const int fill =
                    profiles.unitsAt(cell, water.fillAt(y, bed) / 255.f);
                if (fill <= current->cells.fill(cell)) continue;
                if (!next) next = std::make_shared<ReservoirSnapshot>(*current);
                next->cells.set(cell, uint8_t(fill));
                change.locals.push_back(cell);
            }
        }
        if (next) {
            publish(std::move(next), change);
            current = snapshot();
        }
    }
    if (!stage.outletLake) return true;
    const auto body = stage.outletLake;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    // Transfer each newly isolated lake cell once. Its remaining water can
    // now run out through the mouth, or stay behind if completely enclosed.
    constexpr int radius = ReservoirSnapshot::RiverStage::DamRadius;
    WaterVolume remaining = 0;
    ProfileView profiles(profileQuery, stage.periodX);
    for (int dz = -radius; dz <= radius; ++dz)
        for (int dx = -radius; dx <= radius; ++dx) {
            const int x = int(WorldWrap::mod(p.x + dx, stage.periodX)),
                      z = int(WorldWrap::mod(p.z + dz, stage.periodZ));
            if (!stage.isolatesLake(body, x, z)) continue;
            if (const auto old = before->riverStages.find(reach);
                old != before->riverStages.end() &&
                old->second.isolatesLake(body, x, z))
                continue;
            const auto [ground, base] = generated->sampleColumn(x, z);
            if (base.body != body || base.reach) continue;
            const auto water =
                before->projectStanding(generated.get(), x, z, ground, base);
            for (int y = ground + 1; y < water.surfaceY; ++y) {
                const TilePos cell{x, y, z};
                if (solid && solid(cell)) continue;
                if (!next) {
                    next = std::make_shared<ReservoirSnapshot>(*current);
                    remaining = volume(body);
                }
                const auto fill = next->cells.fill(cell);
                const int target =
                    profiles.unitsAt(cell, water.fillAt(y, ground) / 255.f);
                const int moved = int(std::min<WaterVolume>(
                    remaining, std::max(0, target - fill)));
                if (!moved) continue;
                next->cells.set(cell, uint8_t(fill + moved));
                remaining -= moved;
                change.locals.push_back(cell);
            }
        }
    for (auto it = channels.begin(); it != channels.end();) {
        auto& channel = it->second;
        if (channel.from == body &&
            std::erase_if(channel.mouths, [&](const auto& entry) {
                const auto intake = entry.second.path.back();
                return stage.isolatesLake(body, intake.x, intake.z);
            }))
            channelPathsChanged = true;
        it = channel.mouths.empty() ? channels.erase(it) : std::next(it);
    }
    if (next && !change.locals.empty()) {
        stores[body] = remaining;
        updateLevel(*next, *curve(body), body, change);
        publish(std::move(next), change);
    }
    return true;
}

bool Reservoirs::connectValley(uint32_t source, TilePos gate, TilePos intake,
                               BreachSurvey survey, std::vector<TilePos> route,
                               ValleyOutlet outlet) {
    if (!generated || !source || survey.columns.empty() ||
        survey.columns.front().floor >= gate.y || survey.head <= 0 ||
        survey.head > WORLD_HEIGHT_Y ||
        !generated->containsColumn(gate.x, gate.z) ||
        !generated->containsColumn(intake.x, intake.z) || gate.y < 0 ||
        gate.y >= WORLD_HEIGHT_Y)
        return false;
    for (const auto& c : survey.columns)
        if (!generated->containsColumn(c.tile.x, c.tile.y) || c.floor < 0 ||
            c.sill < c.floor || c.sill >= survey.head)
            return false;
    route.push_back(gate);
    route.push_back(intake);
    if (route.size() > 8194) return false;
    const auto landing = survey.columns.front().tile;
    const auto key = ReservoirSnapshot::columnKey(landing.x, landing.y);
    const int crest = survey.head;
    const auto connect = [&](uint32_t pool) {
        if (!setChannelMouth(source, {pool, 0, -1}, gate, gate.y,
                             std::move(route)))
            return false;
        if (!outlet.path.empty() && outlet.receiver.reach &&
            outlet.receiver.surfaceY <= crest) {
            const auto spill = std::max_element(
                outlet.path.begin(), outlet.path.end(),
                [](TilePos a, TilePos b) { return a.y < b.y; });
            const auto mouth = *spill;
            if (mouth.y == crest && mouth != gate)
                setChannelMouth(pool, outlet.receiver, mouth, crest,
                                std::move(outlet.path));
        }
        return true;
    };
    for (const auto& [id, pool] : snapshot()->pools)
        if (pool.footprint->columns.contains(key))
            return pool.parent == source && connect(id);
    const auto existing = snapshot();
    for (const auto& c : survey.columns)
        for (const auto& [id, pool] : existing->pools)
            if (pool.footprint->columns.contains(
                    ReservoirSnapshot::columnKey(c.tile.x, c.tile.y)))
                return false;
    const TilePos seed{landing.x, survey.columns.front().floor, landing.y};
    if (!detachLake(source, seed, std::move(survey), 0)) return false;
    return connect(breaches.at(seed).pool);
}

bool Reservoirs::detachLake(uint32_t parent, TilePos seed, BreachSurvey survey,
                            WaterVolume trapped) {
    const auto* parentCurve = curve(parent);
    if (!parentCurve || breaches.contains(seed) || survey.columns.empty() ||
        trapped < 0 || trapped > volume(parent))
        return false;
    auto shape = breachCurve(survey);
    if (trapped > shape.capacity()) return false;
    uint32_t body = 0x80000000u;
    while (curves.contains(body)) ++body;
    auto geometry = std::make_shared<PoolFootprint>();
    auto& footprint = poolFootprints[body];
    for (const auto& c : survey.columns) {
        footprint.push_back(c.tile);
        geometry->add(c.tile, generated->periodX(), seed.x, c.floor, c.sill);
    }
    publishedFootprints.reset();
    curves.emplace(body, shape);
    const bool seaParent = seaBoundary() && parent == GeneratedHydrology::Sea;
    if (!seaParent) stores[parent] = volume(parent) - trapped;
    stores[body] = trapped;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    next->pools.emplace(body, PoolState{-1, 255, std::move(geometry), parent});
    breaches.emplace(
        seed, Breach{0, body, std::move(survey), false, false, false, parent});
    ReservoirChange change;
    if (!trapped) {
        for (const auto& c : breaches.at(seed).survey.columns) {
            const auto x = c.tile.x, z = c.tile.y;
            snapshot()->cells.visitRow(x, z, z, [&](TilePos p, uint8_t fill) {
                if (p.y < c.floor || p.y >= breaches.at(seed).survey.head)
                    return;
                stores[body] += fill;
                change.locals.push_back(p);
                next->cells.set(p, 0);
            });
        }
    }
    if (!seaParent) updateLevel(*next, *parentCurve, parent, change);
    updateLevel(*next, shape, body, change);
    ++serial;
    publish(std::move(next), change);
    return true;
}

void Reservoirs::rejoinLake(uint32_t body) {
    const auto current = snapshot();
    const auto pool = current->pools.find(body);
    if (pool == current->pools.end() || !pool->second.parent) return;
    const uint32_t parent = pool->second.parent;
    auto volumeToReturn = volume(body);
    if (const auto pending = pendingInflow.find(body);
        pending != pendingInflow.end()) {
        volumeToReturn = add(volumeToReturn, pending->second);
        pendingInflow.erase(pending);
    }

    // Channels touching the old compartment need a new survey against the
    // parent lake's head. Local intakes will still run in the meantime.
    channelPathsChanged |=
        std::erase_if(channels, [body](const auto& entry) {
            return entry.second.from == body || entry.second.to.body == body;
        }) != 0;
    std::erase_if(breaches, [body](const auto& entry) {
        return entry.second.pool == body;
    });
    stores.erase(body);
    curves.erase(body);
    publishedFootprints.reset();

    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->pools.erase(body);
    for (auto& [cell, target] : next->portals)
        if (target == body) target = parent;
    auto footprint = poolFootprints.extract(body);
    ReservoirChange change;
    change.bodies.push_back(body);
    auto removedFootprint =
        std::make_shared<std::map<uint32_t, std::vector<Vec2i>>>();
    removedFootprint->insert(std::move(footprint));
    change.pools = std::move(removedFootprint);
    receive({parent}, volumeToReturn, next, change);
    ++serial;
    publish(std::move(next), change);
}

bool Reservoirs::hasLakeOutletFlow(WaterSurface source) const {
    if (!source.reach) return lakeOutletReaches.contains(source.body);
    const auto it = reachIndices.find(source.reach);
    return it != reachIndices.end() &&
           generated->riverReaches()[it->second].lakeSource.has_value();
}

std::optional<size_t> Reservoirs::lakeOutletIndex(uint32_t body) const {
    const auto it = lakeOutletReaches.find(body);
    if (it == lakeOutletReaches.end()) return {};
    return reachIndices.at(it->second);
}

std::optional<TilePos> Reservoirs::damAt(uint32_t reach) const {
    for (const auto& [p, breach] : breaches)
        if (breach.reach == reach && breach.open && breach.dam &&
            !breach.survey.damOpening)
            return p;
    return {};
}

std::optional<TilePos> Reservoirs::riverControlAt(uint32_t reach) const {
    for (const auto& [p, breach] : breaches)
        if (breach.reach == reach && breach.open && breach.dam) return p;
    return {};
}

std::vector<std::pair<uint32_t, TilePos>> Reservoirs::damSites() const {
    std::vector<std::pair<uint32_t, TilePos>> result;
    for (const auto& [p, breach] : breaches)
        if (breach.dam) result.emplace_back(breach.reach, p);
    return result;
}

bool Reservoirs::openConnection(uint32_t reach, TilePos p, BreachSurvey survey,
                                bool dam) {
    if (!springRates.contains(reach) || survey.head <= (dam ? 0 : p.y) ||
        survey.head > WORLD_HEIGHT_Y || survey.columns.empty() ||
        survey.columns.size() > 8192 || p.y < 0 || p.y >= WORLD_HEIGHT_Y ||
        !generated->containsColumn(p.x, p.z))
        return false;
    auto existing = breaches.find(p);
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    if (auto it = existing; it != breaches.end()) {
        if (it->second.reach != reach || it->second.dam != dam) return false;
        const auto& old = it->second.survey;
        const bool sameSide = old.damUpstream == survey.damUpstream ||
                              (old.damUpstream && survey.damUpstream &&
                               *old.damUpstream == *survey.damUpstream);
        const bool same = old.head == survey.head &&
                          old.columns == survey.columns && sameSide &&
                          old.damOpening == survey.damOpening;
        if (!same && !dam) return false;
        if (same) {
            if (it->second.open) return true;
            it->second.open = true;
            it->second.closedAt = budgetStep;
            ++serial;
            if (dam) {
                next = std::make_shared<ReservoirSnapshot>(*snapshot());
                next->pools.at(it->second.pool).closedCrest = -1;
                change.bodies.push_back(it->second.pool);
            }
            updateRiverStage(reach, next, change);
            if (next) publish(std::move(next), change);
            return true;
        }
    }
    {
        const bool replacing = existing != breaches.end();
        uint32_t body = replacing ? existing->second.pool : 0x80000000u;
        if (!replacing)
            while (curves.contains(body)) ++body;
        std::vector<Vec2i> footprint;
        footprint.reserve(survey.columns.size());
        auto geometry = std::make_shared<PoolFootprint>();
        const auto current = snapshot();
        for (const auto& c : survey.columns) {
            const auto key = ReservoirSnapshot::columnKey(c.tile.x, c.tile.y);
            if (!generated->containsColumn(c.tile.x, c.tile.y) || c.floor < 0 ||
                c.sill < c.floor || c.sill >= survey.head ||
                geometry->columns.contains(key))
                return false;
            // A second cut needs to connect to the same store, not certify
            // and fill identical capacity a second time. Until merging is
            // supported, do not create an overlapping terminal lake.
            if (!dam &&
                std::any_of(current->pools.begin(), current->pools.end(),
                            [&](const auto& entry) {
                                return entry.second.footprint->columns.contains(
                                    key);
                            }))
                return false;
            geometry->add(c.tile, generated->periodX(), p.x, c.floor, c.sill);
            footprint.push_back(c.tile);
        }
        const auto shape = breachCurve(survey);
        if (!shape.capacity()) return false;
        next = std::make_shared<ReservoirSnapshot>(*current);
        const auto before = replacing ? volume(body) : 0;
        const auto priorStage = current->riverStages.find(reach);
        const uint64_t closedAt =
            replacing && existing->second.open &&
                    priorStage != current->riverStages.end() &&
                    priorStage->second.damAge &&
                    priorStage->second.percent < 100
                ? existing->second.closedAt
                : budgetStep;
        if (replacing)
            for (const auto& c : existing->second.survey.columns)
                for (int slab = c.floor / Chunk::SIZE_Y;
                     slab <= (existing->second.survey.head - 1) / Chunk::SIZE_Y;
                     ++slab)
                    change.locals.push_back(
                        {c.tile.x, slab * Chunk::SIZE_Y, c.tile.y});
        curves.insert_or_assign(body, shape);
        stores[body] = std::min(before, shape.capacity());
        if (before > stores.at(body))
            deliveries[reach].held =
                add(deliveries[reach].held, before - stores.at(body));
        poolFootprints.insert_or_assign(body, std::move(footprint));
        publishedFootprints.reset();
        next->pools.insert_or_assign(body,
                                     PoolState{-1, 255, std::move(geometry)});
        updateLevel(*next, shape, body, change);
        breaches.insert_or_assign(p, Breach{reach, body, std::move(survey),
                                            true, false, dam, 0, closedAt});
        auto& opened = breaches.at(p);
        opened.gradedInlet = gradedInletAt(p, opened);
    }
    ++serial;
    if (dam) beginRiverTransit(reach, p, breaches.at(p).survey);
    updateRiverStage(reach, next, change);
    if (next) publish(std::move(next), change);
    return true;
}

bool Reservoirs::closeBreach(TilePos p) {
    const auto it = breaches.find(p);
    if (it == breaches.end() || !it->second.open) return false;
    it->second.open = false;
    ++serial;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    if (it->second.dam) {
        next = std::make_shared<ReservoirSnapshot>(*snapshot());
        next->pools.at(it->second.pool).closedCrest =
            it->second.survey.head - 1;
        change.bodies.push_back(it->second.pool);
    }
    updateRiverStage(it->second.reach, next, change);
    if (next) publish(std::move(next), change);
    return true;
}

const std::vector<Reservoirs::JunctionColumn>& Reservoirs::junctionBanks(
    uint32_t reach) {
    auto [entry, inserted] = junctionColumns.try_emplace(reach);
    if (!inserted) return entry->second;
    const auto& route = generated->riverReaches()[reachIndices.at(reach)];
    // A tributary can stop beside the receiving channel when that channel
    // is above its grade. The delivery graph stays downhill, but water can
    // still enter the lower reach across their shared edge.
    std::vector<Vec2i> joins{route.outlet};
    if (const auto it = tributaries.find(reach); it != tributaries.end())
        for (auto index : it->second)
            joins.push_back(generated->riverReaches()[index].outlet);
    std::set<std::pair<int, int>> sampled;
    for (auto join : joins)
        for (int dz = -16; dz <= 16; ++dz)
            for (int dx = -16; dx <= 16; ++dx) {
                const int x =
                    int(WorldWrap::mod(join.x + dx, generated->periodX()));
                const int z = join.y + dz;
                const auto other = generated->riverAt(x, z);
                if (!other || other->water.reach == reach ||
                    other->distance > other->radius)
                    continue;
                for (auto d :
                     std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                    const auto own = generated->riverAt(x + d.x, z + d.y);
                    if (!own || own->water.reach != reach ||
                        own->distance > own->radius)
                        continue;
                    if (sampled.emplace(x, z).second) {
                        const auto [ground, water] =
                            generated->sampleRiverColumn(x, z);
                        if (water.reach == other->water.reach)
                            entry->second.push_back({{x, z}, ground, water});
                    }
                    break;
                }
            }
    return entry->second;
}

void Reservoirs::updateRiverStage(uint32_t reach,
                                  std::shared_ptr<ReservoirSnapshot>& next,
                                  ReservoirChange& change) {
    ReservoirSnapshot::RiverStage stage;
    stage.periodZ = generated->wrapPeriodZ();
    const auto& route = generated->riverReaches()[reachIndices.at(reach)];
    if (const auto it = deliveries.find(reach); it != deliveries.end())
        stage.percent = it->second.percent;
    bool hasBreachStage = false;
    for (const auto& [p, breach] : breaches)
        if (breach.reach == reach && breach.open &&
            (breach.dam || volume(breach.pool) < breachLimit(breach))) {
            if (breach.dam && stage.percent) {
                const auto channel = generated->riverAt(p.x, p.z);
                if (!channel) continue;
                stage.head = channel->water.surfaceY;
                stage.percent = unsigned(breach.survey.damOpening) * 100 / 255;
                stage.cut = p;
                stage.downstream = channel->water.flow;
                stage.periodX = generated->periodX();
                stage.damUpstream = breach.survey.damUpstream;
                if (volume(breach.pool) >= breachLimit(breach)) {
                    stage.percent = 100;
                    stage.damAge = MaxRiverAge;
                } else {
                    stage.damAge =
                        std::min(MaxRiverAge, (budgetStep - breach.closedAt) /
                                                  RiverStageInterval *
                                                  RiverStageInterval);
                }
                if (route.lakeSource && !breach.survey.damOpening)
                    stage.outletLake = route.lakeSource->body;
                break;
            }
            if (stage.percent == 100 || hasBreachStage) {
                stage.head = hasBreachStage
                                 ? std::max(stage.head, breach.survey.head)
                                 : breach.survey.head;
                // A bypass returning to this reach only removes its net
                // diversion. Use the continuous return rate so whole-unit
                // rounding cannot flicker the river between stages.
                const unsigned diverted = stage.percent - stage.percent / 2;
                stage.percent -= diverted;
                const auto normal = naturalReachRates.at(reach);
                if (const auto back = channels.find({breach.pool, 0, reach});
                    normal && back != channels.end()) {
                    const auto head = curves.at(breach.pool)
                                          .hydraulicHead(volume(breach.pool));
                    double sill = -1;
                    const auto state = next ? next : snapshot();
                    const auto rate =
                        channelRate(back->second, *state, head, true, sill);
                    stage.percent += std::min<int64_t>(
                        diverted, (rate + normal * 5) / (normal * 10));
                }
                if (!hasBreachStage) {
                    const int period = generated->periodX();
                    for (const auto d : std::array<Vec2i, 4>{
                             {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                        const auto channel = generated->riverAt(
                            int(WorldWrap::mod(p.x + d.x, period)), p.z + d.y);
                        if (!channel || channel->water.reach != reach) continue;
                        stage.cut = p;
                        stage.periodX = period;
                        stage.downstream = channel->water.flow;
                        break;
                    }
                }
                hasBreachStage = true;
            }
        }
    stage.receding = sealedSprings.contains(reach);
    const auto reopened = springReopenedAt.find(reach);
    stage.recovering = reopened != springReopenedAt.end();
    if (route.lakeSource)
        stage.lakeSupplyPercent =
            lakeOutletRate(route.lakeSource->body) ? 100 : 0;
    if (stage.receding || stage.recovering || stage.lakeSupplyPercent < 100 ||
        stage.damAge) {
        stage.spring =
            route.lakeSource ? route.lakeSource->tile : route.spring.tile;
        stage.periodX = generated->periodX();
        // Coalesce projection invalidations rather than remeshing on each
        // fixed second. A v5 seal without a timestamp has already drained.
        const auto closed = springClosedAt.find(reach);
        const auto age = [](uint64_t elapsed) {
            return std::min(MaxRiverAge,
                            elapsed / RiverStageInterval * RiverStageInterval);
        };
        stage.recessionAge =
            closed == springClosedAt.end()
                ? MaxRiverAge
                : age((stage.recovering ? reopened->second : budgetStep) -
                      closed->second);
        if (stage.recovering)
            stage.recoveryAge = age(budgetStep - reopened->second);
        if (const auto it = tributaries.find(reach); it != tributaries.end())
            for (size_t index : it->second) {
                const auto& branch = generated->riverReaches()[index];
                auto rate = springRates.at(branch.id);
                if (branch.lakeSource)
                    rate = lakeOutletRate(branch.lakeSource->body);
                if (!rate || sealedSprings.contains(branch.id)) continue;
                if (const auto open = springReopenedAt.find(branch.id);
                    open != springReopenedAt.end()) {
                    const auto delay =
                        riverDelay(branch.spring.tile, branch.outlet,
                                   stage.periodX, stage.periodZ);
                    rate = rate *
                           riverTransition(budgetStep - open->second, delay) /
                           100;
                }
                if (const auto control = riverControlAt(branch.id)) {
                    const auto& dam = breaches.at(*control);
                    if (volume(dam.pool) < breachLimit(dam))
                        rate = rate * dam.survey.damOpening / 255;
                }
                if (const auto delivery = deliveries.find(branch.id);
                    delivery != deliveries.end()) {
                    if (delivery->second.receiver) continue;
                    rate = rate * delivery->second.percent / 100;
                }
                if (!rate) continue;
                const auto junction =
                    generated->riverAt(branch.outlet.x, branch.outlet.y);
                if (!junction || junction->water.reach != reach) continue;
                const auto flow = junction->water.flow;
                const Vec2i downstream = std::abs(flow.x) >= std::abs(flow.y)
                                             ? Vec2i{flow.x > 0 ? 1 : -1, 0}
                                             : Vec2i{0, flow.y > 0 ? 1 : -1};
                const auto normal = naturalReachRates.at(reach);
                const auto supply =
                    std::clamp<WaterVolume>(rate * 100 / normal, 1, 100);
                stage.inlets.push_back({branch.outlet, downstream,
                                        junction->water.surfaceY,
                                        unsigned(supply)});
            }
        const auto current = snapshot();
        const auto& projection = next ? *next : *current;
        for (const auto& bank : junctionBanks(reach)) {
            const auto wet = projection.projectStanding(
                generated.get(), bank.tile.x, bank.tile.y, bank.ground,
                bank.water, false);
            if (wet.wet())
                stage.banks.push_back(
                    {bank.tile, wet.topTile() * 255 + wet.topFill, wet.reach});
        }
    }
    const auto view = snapshot();
    const auto* current = next ? next.get() : view.get();
    const auto it = current->riverStages.find(reach);
    const bool natural = stage.percent == 100 && !stage.receding &&
                         !stage.recovering && stage.lakeSupplyPercent == 100 &&
                         !stage.outletLake && !stage.damAge;
    if (!natural && hasBreachStage &&
        route.end == GeneratedHydrology::RiverEnd::Lake) {
        const auto body = route.receiver;
        const int top = generated->lake(body).surfaceY;
        const int level = std::min(top, current->level(body, top));
        const auto fill = current->surfaceFills.find(body);
        const int fraction =
            fill == current->surfaceFills.end() ? 255 : fill->second;
        const int head =
            (level - 1) * 255 +
            (level == top ? fraction * WaterSurface::RestingFill / 255
                          : fraction);
        stage.lakeMouth =
            ReservoirSnapshot::RiverStage::Backwater{route.outlet, head, reach};
        stage.periodX = generated->periodX();
    }
    if (natural ? it == current->riverStages.end()
                : it != current->riverStages.end() && it->second == stage)
        return;
    const bool lakeMaskChanged =
        route.lakeSource &&
        (it == current->riverStages.end()
             ? stage.outletLake != 0
             : it->second.outletLake != stage.outletLake ||
                   it->second.damUpstream != stage.damUpstream);
    if (!next) next = std::make_shared<ReservoirSnapshot>(*snapshot());
    if (natural)
        next->riverStages.erase(reach);
    else
        next->riverStages[reach] = stage;
    change.reaches.push_back(reach);
    if (lakeMaskChanged) change.bodies.push_back(route.lakeSource->body);
    if (route.end == GeneratedHydrology::RiverEnd::Lake &&
        next->levels.contains(route.receiver))
        change.bodies.push_back(route.receiver);
}

WaterVolume Reservoirs::held(uint32_t reach) const {
    const auto it = deliveries.find(reach);
    return it == deliveries.end() ? 0 : it->second.held;
}

void Reservoirs::beginRiverTransit(uint32_t reach, TilePos wall,
                                   const BreachSurvey& survey) {
    if (riverTransit.contains(reach)) return;
    const auto& route = generated->riverReaches()[reachIndices.at(reach)];
    if (!route.receiver) return;
    const auto channel = generated->riverAt(wall.x, wall.z);
    if (!channel) return;
    ReservoirSnapshot::RiverStage cut;
    cut.cut = wall;
    cut.head = channel->water.surfaceY;
    cut.downstream = channel->water.flow;
    cut.periodX = generated->periodX();
    cut.periodZ = generated->wrapPeriodZ();
    cut.damUpstream = survey.damUpstream;
    const auto delay = unsigned(
        riverDelay({wall.x, wall.z}, route.outlet, cut.periodX, cut.periodZ));
    if (!delay) return;
    auto rate = naturalReachRates.at(reach);
    if (const auto it = tributaries.find(reach); it != tributaries.end())
        for (const auto index : it->second) {
            const auto& branch = generated->riverReaches()[index];
            const auto join =
                generated->riverAt(branch.outlet.x, branch.outlet.y);
            if (join && cut.belowCut(branch.outlet.x, branch.outlet.y,
                                     join->water.surfaceY))
                rate -= naturalReachRates.at(branch.id);
        }
    riverTransit.emplace(reach, RiverTransit{delay, {{delay, rate}}});
}

WaterVolume Reservoirs::advanceRiverTransit(uint32_t reach, WaterVolume amount,
                                            uint64_t elapsed) {
    const auto it = riverTransit.find(reach);
    if (it == riverTransit.end()) return amount;
    auto& bands = it->second.bands;
    const auto append = [&](uint64_t seconds, WaterVolume rate) {
        if (!seconds) return;
        if (!bands.empty() && bands.back().rate == rate &&
            seconds <= UINT64_MAX - bands.back().seconds)
            bands.back().seconds += seconds;
        else
            bands.push_back({seconds, rate});
    };
    const auto extra = uint64_t(amount) % elapsed;
    const auto rate = WaterVolume(uint64_t(amount) / elapsed);
    if (extra) append(extra, rate + 1);
    append(elapsed - extra, rate);
    WaterVolume delivered = 0;
    while (elapsed && !bands.empty()) {
        auto& band = bands.front();
        const auto seconds = std::min(elapsed, band.seconds);
        delivered = add(delivered, scale(band.rate, seconds));
        elapsed -= seconds;
        band.seconds -= seconds;
        if (!band.seconds) bands.pop_front();
    }
    return delivered;
}

WaterVolume Reservoirs::inTransit(uint32_t reach) const {
    WaterVolume amount = 0;
    if (const auto it = riverTransit.find(reach); it != riverTransit.end())
        for (const auto& band : it->second.bands)
            amount = add(amount, scale(band.rate, band.seconds));
    return amount;
}

bool Reservoirs::definePool(uint32_t body, const StorageCurve& shape,
                            std::vector<Vec2i> footprint) {
    if (!body || footprint.empty() || curves.contains(body) ||
        !shape.capacity() || poolFootprints.contains(body))
        return false;
    curves.emplace(body, shape);
    poolFootprints.emplace(body, footprint);
    publishedFootprints.reset();
    // The pool starts empty: a store entry at zero overrides the generated
    // "full by default" convention for bodies without one.
    stores.emplace(body, 0);
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    auto geometry = std::make_shared<PoolFootprint>();
    for (const auto& tile : footprint)
        geometry->add(tile, generated ? generated->periodX() : 0,
                      footprint.front().x);
    next->pools.emplace(body, PoolState{-1, 255, std::move(geometry)});
    ++serial;
    publish(std::move(next), ReservoirChange{});
    return true;
}

bool Reservoirs::setSpillRoute(uint32_t reach, uint32_t poolBody,
                               uint32_t receiver, int height,
                               WaterVolume ratePerStep) {
    if (!reach || !poolBody || !receiver || !curve(poolBody) ||
        !curve(receiver) || height <= 0 || height >= WORLD_HEIGHT_Y ||
        ratePerStep <= 0)
        return false;
    auto& spill = spills[reach];
    spill.pool = poolBody;
    spill.body = receiver;
    spill.height = height;
    spill.rate = ratePerStep;
    ++serial;
    return true;
}

std::optional<int> Reservoirs::spillHeight(uint32_t reach) const {
    const auto it = spills.find(reach);
    if (it == spills.end()) return std::nullopt;
    return it->second.height;
}

uint32_t Reservoirs::registerOutlet(uint32_t reachId, Vec2i rockSite, int rockY,
                                    TilePos face, WaterVolume ratePerStep) {
    if (ratePerStep <= 0) return 0;
    // One generated rock site, one outlet: a second exposed face or a chunk
    // reload adopts the existing key instead of duplicating the source. The
    // flow follows the newest exposed face; reopening re-opens the outlet.
    for (auto& [id, outlet] : outlets)
        if (outlet.reach == reachId) {
            outlet.face = face;
            outlet.open = true;
            return id;
        }
    const auto id = nextOutletId + 1;
    outlets[id] =
        Outlet{id, reachId, rockSite, face, rockY, ratePerStep, 0, 0, true};
    nextOutletId = id;
    ++serial;
    return id;
}

bool Reservoirs::closeAtRock(int x, int z, int rockY) {
    for (auto& [id, outlet] : outlets)
        if (outlet.rock.x == x && outlet.rock.y == z && outlet.rockY == rockY &&
            outlet.open)
            return closeOutlet(id);
    return false;
}

bool Reservoirs::closeOutlet(uint32_t outletId) {
    const auto it = outlets.find(outletId);
    if (it == outlets.end() || !it->second.open) return false;
    it->second.open = false;
    ++serial;
    return true;
}

WaterVolume Reservoirs::outletRate(uint32_t outletId) const {
    const auto it = outlets.find(outletId);
    return it == outlets.end() || !it->second.open ? 0 : it->second.rate;
}

bool Reservoirs::setPortal(TilePos cell, uint32_t body) {
    if (cell.x < 0 || cell.y < 0 || cell.y >= WORLD_HEIGHT_Y || cell.z < 0 ||
        !curve(body))
        return false;
    auto next = std::make_shared<ReservoirSnapshot>(*snapshot());
    next->portals[cell] = body;
    ++serial;
    ReservoirChange change;
    change.local = cell;
    publish(std::move(next), change);
    return true;
}

bool Reservoirs::clearPortal(TilePos cell) {
    const auto current = snapshot();
    if (!current->portals.contains(cell)) return false;
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    next->portals.erase(cell);
    ++serial;
    ReservoirChange change;
    change.local = cell;
    publish(std::move(next), change);
    return true;
}

void Reservoirs::reconcile() {
    bool any = false;
    // Open aquifer outlets feed surface cells at their registered face. The
    // credit is the same boundary input as creditLocal, so repeated small
    // deliveries keep their volume and the Input total stays exact.
    for (auto& [id, outlet] : outlets) {
        if (!outlet.open || outlet.rate <= 0) continue;
        const auto accepted =
            creditLocal(outlet.face, outlet.rate, ReservoirExchange::Input);
        (void)id;
        any = any || accepted > 0;
    }
    // Portal exchanges run before reach delivery each step: a confirmed
    // connection moves volume through the ledger in one operation, without
    // loading the voxels between the pocket and its receiver.
    const auto current = snapshot();
    if (current->portals.empty()) {
        (void)any;
        return;
    }
    auto next = std::make_shared<ReservoirSnapshot>(*current);
    ReservoirChange change;
    bool moved = any;
    ProfileView profiles(profileQuery, generated ? generated->periodX() : 0);
    for (const auto& [cell, body] : current->portals) {
        const auto* shape = curve(body);
        if (!shape) continue;
        const int fill = next->cells.fill(cell);
        const int capacity = profiles.capacity(cell);
        // The cell's head is its fill fraction of one block above the tile
        // floor (cell.y). The body's surface is its level. Water moves
        // toward the lower head: an empty cell fills only while the body's
        // surface covers the tile, and a full cell drains once the surface
        // drops below the tile.
        const int level = next->level(body, shape->levelAt(shape->capacity()));
        if (level <= cell.y) {
            // The reservoir stands below this tile entirely: the pocket
            // drains its remainder into it, up to the body's capacity.
            if (fill) {
                const auto before = volume(body);
                const auto accepted =
                    std::min<WaterVolume>(1, shape->capacity() - before);
                if (accepted > 0) {
                    if (fill == 1)
                        next->cells.set(cell, 0);
                    else
                        next->cells.set(cell, uint8_t(fill - 1));
                    stores[body] = before + accepted;
                    totals[size_t(ReservoirExchange::River)] =
                        add(totals[size_t(ReservoirExchange::River)], accepted);
                    updateLevel(*next, *shape, body, change);
                    change.locals.push_back(cell);
                    moved = true;
                }
            }
            continue;
        }
        const bool refill = level > cell.y + 1 || !fill;
        const auto delta =
            refill ? std::max<WaterVolume>(
                         0, std::min<WaterVolume>(capacity - fill, 1))
                   : -std::min<WaterVolume>(fill, 1);
        if (!delta) continue;
        const auto before = volume(body);
        const auto net = -delta;
        if (net > before) continue;
        stores[body] = before + net;
        if (delta > 0) {
            next->cells.set(cell, uint8_t(fill + int(delta)));
        } else if (fill == 1) {
            next->cells.set(cell, 0);
        } else {
            next->cells.set(cell, uint8_t(fill - 1));
        }
        totals[size_t(ReservoirExchange::River)] =
            add(totals[size_t(ReservoirExchange::River)], delta);
        updateLevel(*next, *shape, body, change);
        change.locals.push_back(cell);
        moved = true;
    }
    if (moved) {
        ++serial;
        publish(std::move(next), change);
    }
}

void Reservoirs::wakeLocalBox(TilePos lo, TilePos hi, int periodX) {
    const auto state = snapshot();
    if (state->cells.empty()) return;
    for (int x = lo.x; x <= hi.x; ++x) {
        int wx = periodX > 0 ? int(WorldWrap::mod(x, periodX)) : x;
        state->cells.visitRow(wx, lo.z, hi.z, [&](TilePos p, uint8_t) {
            if (p.y < lo.y || p.y > hi.y) return;
            unparkFilm(p);
            wakeFlowCell(p, false);
        });
    }
}

void Reservoirs::wakeFlowCell(TilePos cell, bool defer) {
    if (defer || processedFlowCells.contains(cell)) {
        activeCells.erase(cell);
        deferredFlowCells.insert(cell);
    } else if (!deferredFlowCells.contains(cell)) {
        activeCells.insert(cell);
    }
}

void Reservoirs::unparkFilm(TilePos p) {
    if (const auto it = dormantFilms.find(p); it != dormantFilms.end()) {
        evaporationDeadlines.erase({it->second + 300, p.x, p.y, p.z});
        dormantFilms.erase(it);
    }
}

size_t Reservoirs::flow(size_t budget, const CellQuery& access, int periodX,
                        const SinkQuery& sink, bool gameTime) {
    if (!budget || !access) return 0;
    if (gameTime && localFlowStep < budgetStep) {
        activeCells.merge(deferredFlowCells);
        deferredFlowCells.clear();
        processedFlowCells.clear();
        localFlowStep = budgetStep;
    }
    ANYM_PROFILE_PLOT("Water/Active cells", int64_t(activeCells.size()));
    const auto current = snapshot();
    // A parked film only needs another visit once its evaporation deadline
    // is due. Waking them in a bounded pass keeps a large thin spill from
    // keeping the entire solver hot for hundreds of game seconds.
    for (size_t i = 0; i < budget && !evaporationDeadlines.empty(); ++i) {
        const auto [due, x, y, z] = *evaporationDeadlines.begin();
        if (due > budgetStep) break;
        evaporationDeadlines.erase(evaporationDeadlines.begin());
        dormantFilms.erase({x, y, z});
        wakeFlowCell({x, y, z}, false);
    }
    if (activeCells.empty()) return 0;
    auto cursor =
        flowCursor ? activeCells.upper_bound(*flowCursor) : activeCells.begin();
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    change.deferFlowWake = gameTime;
    const auto visited = std::min(budget, activeCells.size());
    ProfileView profiles(profileQuery, periodX);
    auto fillAt = [&](TilePos p) -> int {
        const auto& cells = next ? next->cells : current->cells;
        return cells.fill(p);
    };
    struct Step {
        TilePos cell;
        int dx = 0, dz = 0;
        SurfaceTurn turn = SurfaceTurn::Identity;
    };
    const auto step = [&](TilePos p, int dx, int dz) {
        if (!topology_.enabled()) {
            TilePos q{p.x + dx, p.y, p.z + dz};
            if (periodX > 0) q.x = int(WorldWrap::mod(q.x, periodX));
            return Step{q, dx, dz, SurfaceTurn::Identity};
        }
        const TileImage image =
            topology_.stepTile(TileImage{p, p, SurfaceTurn::Identity}, dx, dz);
        return Step{image.canonical, dx, dz, image.turn};
    };
    const auto canonical = [&](TilePos p) {
        if (topology_.enabled())
            return topology_.canonicalTile(p.x, p.z, p.y).canonical;
        if (periodX > 0) {
            p.x %= periodX;
            if (p.x < 0) p.x += periodX;
        }
        return p;
    };
    // A wet pool voxel blocks ordinary local storage, but its open faces
    // can still accept flow. Also recognize a dry, loaded part of the
    // surveyed basin before the first water band becomes visible.
    const auto riverPool = [&](TilePos dest) -> const Breach* {
        if (current->pools.empty() || fillAt(dest)) return nullptr;
        const auto key = ReservoirSnapshot::columnKey(dest.x, dest.z);
        for (const auto& [gate, breach] : breaches) {
            if (!breach.reach || breach.dam || dest.y >= breach.survey.head)
                continue;
            const auto& columns =
                current->pools.at(breach.pool).footprint->columns;
            const auto column = columns.find(key);
            if (column == columns.end() || dest.y < column->second.second)
                continue;
            const auto status = access(dest);
            if (status == CellAccess::Open) return &breach;
            if (status == CellAccess::Blocked && sink) {
                const auto target = sink(dest);
                if (target && target->body == breach.pool) return &breach;
            }
            return nullptr;
        }
        return nullptr;
    };
    for (size_t i = 0; i < visited; ++i) {
        if (cursor == activeCells.end()) cursor = activeCells.begin();
        const TilePos source = *cursor;
        cursor = activeCells.erase(cursor);
        flowCursor = source;
        if (!fillAt(source) || access(source) != CellAccess::Open) continue;
        if (gameTime) processedFlowCells.insert(source);
        int allowance = gameTime ? LocalUnitsPerSecond : WaterUnitsPerBlock;
        const auto open = [&](TilePos p) {
            return p.x >= 0 && p.z >= 0 && p.y >= 0 && p.y < WORLD_HEIGHT_Y &&
                   access(p) == CellAccess::Open;
        };
        const auto remove = [&](int amount) {
            const int from = fillAt(source);
            if (!next) next = std::make_shared<ReservoirSnapshot>(*current);
            if (from == amount)
                next->cells.set(source, 0);
            else
                next->cells.set(source, uint8_t(from - amount));
            allowance = std::max(0, allowance - amount);
            change.locals.push_back(source);
        };
        const auto absorb = [&](TilePos dest, int amount) {
            if (!sink || amount <= 0) return false;
            const auto target = sink(dest);
            if (!target) return false;
            remove(amount);
            receive(*target, amount, next, change);
            if (gameTime && dest != source)
                change.transfers.push_back({source, dest, uint8_t(amount)});
            return true;
        };
        if (absorb(source, std::min<int>(fillAt(source), allowance))) continue;
        const auto transfer = [&](TilePos dest, bool downward, int dx, int dz,
                                  SurfaceTurn turn) {
            dest = canonical(dest);
            if (dest == source || dest.y < 0 || (gameTime && !allowance))
                return;
            const int from = fillAt(source);
            const auto shared = profiles.opening(source, dest, dx, dz, turn);
            if (!shared) return;
            const auto* pool = downward ? nullptr : riverPool(dest);
            int offered = 0;
            if (pool) {
                const auto& shape = curves.at(pool->pool);
                const auto before = volume(pool->pool);
                const auto room = breachLimit(*pool) - before;
                if (room <= 0) return;
                // Match the lateral cell rate, but spread the credit across
                // the entire pool. Stop before the heads cross or the
                // donor falls below the opening in a partial solid.
                int high = int(std::min<WaterVolume>({from, 32, room}));
                while (offered < high) {
                    const int mid = (offered + high + 1) / 2;
                    const double receiver =
                        shape.hydraulicHead(before + mid) - dest.y;
                    if (profiles.levelOf(source, from - mid) + 1e-5 >=
                        std::max(double(*shared), receiver))
                        offered = mid;
                    else
                        high = mid - 1;
                }
            } else if (downward) {
                offered = from;
            } else {
                const float sourceLevel = profiles.levelOf(source, from);
                const float destLevel = profiles.levelOf(dest, fillAt(dest));
                if (sourceLevel <= destLevel + 1e-4f ||
                    std::max(sourceLevel, destLevel) <= *shared + 1e-4f)
                    return;
                offered = std::clamp((from - fillAt(dest)) / 2, 0, 32);
                // Do not raise the receiver past the source, nor drain the
                // source below the receiver on a geometry-dependent curve.
                offered =
                    std::min(offered, profiles.unitsAt(dest, sourceLevel) -
                                          fillAt(dest));
                offered = std::min(offered,
                                   from - profiles.unitsAt(source, destLevel));
                // The source level falls as it drains. With unequal
                // capacities the fixed rate cap can overshoot the receiver;
                // reduce it until the two levels meet.
                int low = 0, high = std::max(0, offered);
                while (low < high) {
                    const auto mid = (low + high + 1) / 2;
                    const auto afterSource = from - mid;
                    const auto afterDest = fillAt(dest) + mid;
                    if (profiles.levelOf(source, afterSource) + 1e-4f >=
                        profiles.levelOf(dest, afterDest))
                        low = mid;
                    else
                        high = mid - 1;
                }
                offered = low;
            }
            if (gameTime && !downward) {
                const auto area = profiles.area(source, dest, dx, dz, turn);
                const int faceLimit =
                    std::max(1, int(LocalUnitsPerSecond * area));
                offered = std::min({offered, allowance, faceLimit});
            }
            if (offered <= 0) return;
            if (pool) {
                remove(offered);
                receive({pool->pool, 0, pool->survey.head}, offered, next,
                        change);
                if (gameTime)
                    change.transfers.push_back(
                        {source, dest, uint8_t(offered)});
                return;
            }
            if ((downward && absorb(dest, offered)) || !open(dest) ||
                fillAt(dest) >= profiles.capacity(dest))
                return;
            const int entryY = dest.y;
            // A parcel can fall through a loaded air column in one sweep.
            // Never leap over a full cell, a solid block or an unloaded slab.
            for (TilePos below{dest.x, dest.y - 1, dest.z};
                 !gameTime && below.y >= 0; --below.y) {
                if (absorb(below, offered)) return;
                if (!open(below) || fillAt(below) >= profiles.capacity(below) ||
                    !profiles.opening(dest, below))
                    break;
                dest = below;
            }
            int remaining = offered;
            for (; remaining && dest.y <= entryY; ++dest.y) {
                const int to = fillAt(dest);
                const int amount =
                    std::min(remaining, profiles.capacity(dest) - to);
                if (amount <= 0) break;
                remove(amount);
                next->cells.set(dest, uint8_t(to + amount));
                change.locals.push_back(dest);
                if (gameTime)
                    change.transfers.push_back({source, dest, uint8_t(amount)});
                remaining -= amount;
            }
        };
        transfer({source.x, source.y - 1, source.z}, true, 0, 0,
                 SurfaceTurn::Identity);
        const int film = fillAt(source);
        const TilePos above{source.x, source.y + 1, source.z};
        if (film > 0 && film < WaterFilmUnits &&
            profiles.levelOf(source, film) < WaterFilmUnits / 255.f &&
            open(above) && !fillAt(above) && profiles.opening(source, above) &&
            !current->portals.contains(source)) {
            const auto since = filmSince.try_emplace(source, budgetStep).first;
            if (budgetStep - since->second >= 300) {
                unparkFilm(source);
                remove(film);
                totals[size_t(ReservoirExchange::Evaporation)] -= film;
                continue;
            }
            // Park it until the deadline. A real movement path will wake it
            // through wakeLocalBox or a future flow pass.
            dormantFilms[source] = since->second;
            evaporationDeadlines.emplace(since->second + 300, source.x,
                                         source.y, source.z);
        } else {
            filmSince.erase(source);
            unparkFilm(source);
        }
        if (film < 2 || (gameTime && !allowance)) continue;
        // Alternating axes avoids a fixed directional preference across steps.
        const int sign = (budgetStep & 1) ? -1 : 1;
        const std::array<Vec2i, 4> directions{
            {{sign, 0}, {0, sign}, {-sign, 0}, {0, -sign}}};
        struct Search {
            TilePos cell, first;
            int distance;
            int firstDx, firstDz;
            SurfaceTurn firstTurn;
        };
        constexpr int Radius = 3;
        std::array<Search, 1 + 2 * Radius*(Radius + 1)> pending{};
        pending[0] = {source, source, 0, 0, 0, SurfaceTurn::Identity};
        size_t count = 1;
        std::optional<Search> preferred;
        for (size_t i = 0; i < count && !preferred; ++i) {
            const auto& entry = pending[i];
            const auto [at, first, distance] =
                std::tuple{entry.cell, entry.first, entry.distance};
            const TilePos below{at.x, at.y - 1, at.z};
            if (distance && open(below) && fillAt(below) < 255) {
                preferred = entry;
                break;
            }
            if (distance == Radius) continue;
            for (const auto d : directions) {
                const Step next = step(at, d.x, d.y);
                const TilePos p = next.cell;
                if (std::any_of(pending.begin(), pending.begin() + count,
                                [&](const Search& e) { return e.cell == p; }) ||
                    fillAt(p) + 1 >= fillAt(source) || !open(p) ||
                    !profiles.opening(at, p, next.dx, next.dz, next.turn))
                    continue;
                pending[count++] = {p,
                                    distance ? first : p,
                                    distance + 1,
                                    distance ? entry.firstDx : d.x,
                                    distance ? entry.firstDz : d.y,
                                    distance ? entry.firstTurn : next.turn};
            }
        }
        if (preferred)
            transfer(preferred->first, false, preferred->firstDx,
                     preferred->firstDz, preferred->firstTurn);
        else
            for (const auto d : directions) {
                const Step next = step(source, d.x, d.y);
                transfer(next.cell, false, next.dx, next.dz, next.turn);
            }
    }
    if (!next) return visited;
    ++serial;
    publish(std::move(next), change);
    return visited;
}

void Reservoirs::receive(Sink to, WaterVolume amount,
                         std::shared_ptr<ReservoirSnapshot>& next,
                         ReservoirChange& change) {
    if (amount <= 0) return;
    // A boundary sea absorbs arrivals without changing its level. The source
    // debit already happened, so record the loss rather than inventing a
    // store below the generated sea surface.
    if (seaBoundary() && to.body == GeneratedHydrology::Sea) {
        totals[size_t(ReservoirExchange::Disposal)] =
            add(totals[size_t(ReservoirExchange::Disposal)], -amount);
        return;
    }
    if (to.reach) {
        // Joins the reach's delivery on the next budget step.
        if (!springRates.contains(to.reach)) return;
        auto& delivery = deliveries[to.reach];
        delivery.held = add(delivery.held, amount);
        return;
    }
    // A full body (no store entry) passes arrivals over its spill without
    // building its curve; the sea's curve is expensive on first use.
    if (const auto it = stores.find(to.body); it != stores.end()) {
        if (const auto* shape = curve(to.body)) {
            const auto accepted =
                std::min(amount, shape->capacity() - it->second);
            if (accepted > 0) {
                it->second += accepted;
                amount -= accepted;
                if (!next)
                    next = std::make_shared<ReservoirSnapshot>(*snapshot());
                updateLevel(*next, *shape, to.body, change);
                if (it->second == shape->capacity()) stores.erase(it);
            }
        }
    }
    if (amount > 0)
        pendingInflow[to.body] = add(pendingInflow[to.body], amount);
}

bool Reservoirs::setChannelMouth(uint32_t from, Sink to, TilePos mouth,
                                 int threshold, std::vector<TilePos> path) {
    if (!from || from == to.body ||
        (!to.body && !to.reach &&
         (to.surfaceY < 0 || to.surfaceY >= mouth.y)) ||
        (to.reach && !springRates.contains(to.reach)) || !curve(from) ||
        path.empty() || path.size() > 8194 || threshold < mouth.y ||
        threshold < to.surfaceY || threshold >= WORLD_HEIGHT_Y)
        return false;
    // A mouth feeds one channel; a new survey may find a different receiver.
    const ChannelKey key{from, to.body, to.reach};
    for (auto it = channels.begin(); it != channels.end();) {
        if (it->first != key) it->second.mouths.erase(mouth);
        it = it->second.mouths.empty() && it->first != key ? channels.erase(it)
                                                           : std::next(it);
    }
    auto& channel = channels[key];
    channel.from = from;
    channel.to = to;
    Channel::Mouth certificate{threshold, std::move(path), 255};
    const auto existing = channel.mouths.find(mouth);
    if (existing != channel.mouths.end())
        certificate.opening = existing->second.opening;
    auto [entry, inserted] =
        channel.mouths.try_emplace(mouth, std::move(certificate));
    if (!inserted) {
        if (entry->second == certificate) return true;
        // A fresh survey keeps the measured opening of the same mouth.
        entry->second = std::move(certificate);
    }
    channelPathsChanged = true;
    ++serial;
    return true;
}

bool Reservoirs::setChannelOpening(TilePos mouth, uint8_t opening) {
    for (auto& [key, channel] : channels) {
        (void)key;
        const auto it = channel.mouths.find(mouth);
        if (it == channel.mouths.end() || it->second.opening == opening)
            continue;
        it->second.opening = opening;
        channel.remainder = 0;
        channelPathsChanged = true;
        ++serial;
        return true;
    }
    return false;
}

uint8_t Reservoirs::channelOpening(TilePos mouth) const {
    for (const auto& [key, channel] : channels) {
        (void)key;
        const auto it = channel.mouths.find(mouth);
        if (it != channel.mouths.end()) return it->second.opening;
    }
    return 0;
}

bool Reservoirs::hasChannelMouth(TilePos mouth) const {
    return std::any_of(
        channels.begin(), channels.end(),
        [&](const auto& entry) { return entry.second.mouths.contains(mouth); });
}

bool Reservoirs::feedsPool(TilePos mouth) const {
    const auto state = snapshot();
    return std::any_of(
        channels.begin(), channels.end(), [&](const auto& entry) {
            const auto pool = state->pools.find(entry.second.to.body);
            return pool != state->pools.end() && pool->second.parent &&
                   entry.second.mouths.contains(mouth);
        });
}

void Reservoirs::blockChannelCell(TilePos cell) {
    for (auto it = channels.begin(); it != channels.end();) {
        if (std::erase_if(it->second.mouths, [&](const auto& entry) {
                const auto& path = entry.second.path;
                return entry.first == cell ||
                       std::find(path.begin(), path.end(), cell) != path.end();
            }))
            ++serial;
        it = it->second.mouths.empty() ? channels.erase(it) : std::next(it);
    }
}

bool Reservoirs::clearChannelMouth(TilePos mouth) {
    bool removed = false;
    for (auto it = channels.begin(); it != channels.end();) {
        removed |= it->second.mouths.erase(mouth) > 0;
        it = it->second.mouths.empty() ? channels.erase(it) : std::next(it);
    }
    if (removed) ++serial;
    return removed;
}

// Thousandths of a water unit per second. The same opening and pressure
// determine both the stored transfer and its effect on downstream supply.
int64_t Reservoirs::channelRate(const Channel& channel,
                                const ReservoirSnapshot& state, double head,
                                bool gameTime, double& sill) const {
    int64_t rate = 0;
    const int runoff = channel.to.body || channel.to.reach ? 1 : 8;
    for (const auto& [mouth, cert] : channel.mouths) {
        double threshold = cert.threshold;
        // A second river cut can keep water standing in the return
        // mouth. Only the difference between the two surfaces drives
        // outflow. The local cell keeps its own volume.
        if (channel.to.reach && state.pools.contains(channel.from) &&
            mouth.y == cert.threshold) {
            if (const auto fill = state.cells.fill(mouth)) {
                const auto profile =
                    profileQuery ? profileQuery(mouth) : std::nullopt;
                threshold +=
                    profile ? profile->levelForUnits(fill) : double(fill) / 255;
            }
        }
        const double depth = std::clamp(head - threshold, 0., 1.);
        if (!cert.opening || depth <= 0) continue;
        const auto face = 1000 * depth * cert.opening;
        rate += std::llround(gameTime
                                 ? face * CutUnitsPerSecond / WaterUnitsPerBlock
                                 : face * runoff);
        sill = std::max(sill, threshold);
    }
    return rate;
}

void Reservoirs::drainChannels(uint64_t elapsed,
                               std::shared_ptr<ReservoirSnapshot>& next,
                               ReservoirChange& change, bool gameTime) {
    std::set<TilePos, TilePosLess> moving;
    const auto previous = snapshot();
    const bool seaFixed = seaBoundary();
    for (auto& [key, channel] : channels) {
        const auto* shape = curve(channel.from);
        if (!shape) continue;
        const bool seaSource =
            seaFixed && channel.from == GeneratedHydrology::Sea;
        const auto before = volume(channel.from);
        auto current = before;
        const int initialLevel = shape->levelAt(before);
        if (initialLevel <= 0) continue;
        const auto sourceLevel = shape->hydraulicHead(before);
        uint64_t remaining = elapsed;
        while (remaining && current > 0) {
            const double head =
                seaSource ? sourceLevel : shape->hydraulicHead(current);
            double sill = -1;
            const auto rateQ =
                channelRate(channel, *previous, head, gameTime, sill);
            if (!rateQ || sill < 0) break;
            // Drain to the highest active sill first so a shallow notch
            // goes dry before a deeper cut keeps releasing water.
            const int floor = int(sill);
            const auto lower = shape->volumeAt(floor);
            const auto band = shape->volumeAt(floor + 1) - lower;
            const auto limit =
                current - lower - std::llround((sill - floor) * band);
            if (limit <= 0) break;
            // Re-evaluate the falling head each second for ordinary
            // updates. Bound long skips to 64 slices plus sill crossings.
            const auto interval = std::min(remaining, 1 + (elapsed - 1) / 64);
            auto proposed = scaledUnits(rateQ, interval, channel.remainder);
            const bool spent = proposed < limit;
            if (!spent) {
                proposed = limit;
                channel.remainder = 0;
            }
            current -= proposed;
            if (spent) {
                remaining -= interval;
                continue;
            }
            // Approximate the time this band needed; a real-time step uses
            // the same rates, and a bulk skip only advances to the next
            // known sill. Integer division avoids overflowing a wide map's
            // storage volume.
            const auto perSecond = std::max<int64_t>(1, rateQ / 1000);
            const auto used =
                std::max<uint64_t>(1, uint64_t(limit / perSecond));
            remaining -= std::min(used, interval);
        }
        if (current == before) continue;
        // A depleted receiving body may rise above the surveyed tailwater
        // during one long step. Stop at equal head, even while unloaded. A
        // runtime pool's crest and spill are handled below.
        const bool runtimePool = previous->pools.contains(channel.to.body);
        const bool seaDestination =
            seaFixed && channel.to.body == GeneratedHydrology::Sea;
        if (!seaDestination && !runtimePool)
            if (const auto it = curves.find(channel.to.body);
                it != curves.end()) {
                const auto& dest = it->second;
                const auto stored = volume(channel.to.body);
                WaterVolume low = 0;
                WaterVolume high = std::min<WaterVolume>(
                    before - current,
                    std::max<WaterVolume>(0, dest.capacity() - stored));
                while (low < high) {
                    const auto mid = low + (high - low) / 2 + 1;
                    const auto arrival =
                        std::min(add(stored, mid), dest.capacity());
                    const auto sourceHead =
                        seaSource ? sourceLevel
                                  : shape->hydraulicHead(before - mid);
                    if (sourceHead >= dest.hydraulicHead(arrival))
                        low = mid;
                    else
                        high = mid - 1;
                }
                current = before - low;
            }
        const Channel* spill = nullptr;
        WaterVolume retained = before - current;
        if (const auto pool = previous->pools.find(channel.to.body);
            pool != previous->pools.end() && pool->second.parent) {
            const auto& dest = curves.at(channel.to.body);
            retained =
                std::min(retained, dest.capacity() - volume(channel.to.body));
            const auto crest = dest.levelAt(dest.capacity());
            auto out = channels.lower_bound({channel.to.body, 0, 0});
            for (; out != channels.end() && out->second.from == channel.to.body;
                 ++out) {
                if (out->second.to.reach &&
                    std::any_of(out->second.mouths.begin(),
                                out->second.mouths.end(),
                                [crest](const auto& entry) {
                                    return entry.second.threshold == crest;
                                })) {
                    spill = &out->second;
                    break;
                }
            }
            if (!spill) current = before - retained;
        }
        const auto moved = before - current;
        if (moved <= 0) continue;
        if (const auto pool = previous->pools.find(channel.to.body);
            pool != previous->pools.end() && pool->second.parent) {
            for (const auto& [mouth, cert] : channel.mouths)
                if (current > shape->volumeAt(cert.threshold) &&
                    (spill || volume(channel.to.body) + moved <
                                  curves.at(channel.to.body).capacity()))
                    moving.insert(mouth);
        }
        if (seaSource) {
            // The sea stays at its generated level. Water delivered over the
            // bank is an explicit boundary input.
            totals[size_t(ReservoirExchange::Input)] =
                add(totals[size_t(ReservoirExchange::Input)], moved);
        } else {
            stores[channel.from] = current;
            if (!next) next = std::make_shared<ReservoirSnapshot>(*snapshot());
            updateLevel(*next, *shape, channel.from, change);
        }
        if (spill && moved > retained) {
            receive(spill->to, moved - retained, next, change);
            const auto crest =
                curves.at(channel.to.body)
                    .levelAt(curves.at(channel.to.body).capacity());
            for (const auto& [mouth, cert] : spill->mouths)
                if (cert.threshold == crest) moving.insert(mouth);
        }
        if (channel.to.body || channel.to.reach)
            receive(channel.to, retained, next, change);
        else
            totals[size_t(ReservoirExchange::Disposal)] =
                add(totals[size_t(ReservoirExchange::Disposal)], -moved);
    }
    if (moving == flowingMouths && (!channelPathsChanged || moving.empty()))
        return;
    flowingMouths = std::move(moving);
    channelPathsChanged = false;
    if (!next) next = std::make_shared<ReservoirSnapshot>(*previous);
    auto invalidate = [&] {
        for (const auto& [key, column] : next->streams)
            for (int y = column.bottom; y <= column.top; ++y)
                change.locals.push_back(
                    {int(key >> 32), y, int(uint32_t(key))});
    };
    invalidate();
    next->streams.clear();
    for (const auto& [key, channel] : channels) {
        for (const auto& [mouth, cert] : channel.mouths) {
            if (!flowingMouths.contains(mouth)) continue;
            Vec2 direction{};
            for (size_t i = cert.path.size(); i > 1; --i) {
                const auto upstream = cert.path[i - 1], p = cert.path[i - 2];
                const int dx = generated
                                   ? int(WorldWrap::delta(p.x, upstream.x,
                                                          generated->periodX()))
                                   : p.x - upstream.x;
                if (dx || p.z != upstream.z)
                    direction = {float(dx), float(p.z - upstream.z)};
                auto [it, inserted] = next->streams.try_emplace(
                    ReservoirSnapshot::columnKey(p.x, p.z),
                    ReservoirSnapshot::StreamColumn{p.y, p.y, direction});
                if (!inserted) {
                    it->second.bottom = std::min(it->second.bottom, p.y);
                    it->second.top = std::max(it->second.top, p.y);
                }
            }
        }
    }
    invalidate();
}

bool Reservoirs::needsFixedSteps() const {
    // Local cells are a continuous solver, not part of the one-second river
    // budget. Advancing the graph to the target and sweeping a bounded local
    // cell budget once per update is enough; running the whole 512-cell
    // sweep for every catch-up second made a large thin film cost hundreds
    // of milliseconds per frame. Portals, spills and open outlets still
    // need the exact step-by-step path.
    const auto state = snapshot();
    return !state->portals.empty() || !spills.empty() ||
           std::any_of(outlets.begin(), outlets.end(),
                       [](const auto& entry) { return entry.second.open; });
}

bool Reservoirs::hasActiveLocalWater() const {
    return !activeCells.empty() || !deferredFlowCells.empty();
}

std::optional<std::vector<Reservoirs::Route>> Reservoirs::routes(
    const std::map<uint32_t, ReachDelivery>& state) const {
    std::vector<Route> sorted;
    if (!generated) return sorted;
    using End = GeneratedHydrology::RiverEnd;
    std::map<Node, Node> edges;
    std::map<Node, unsigned> incoming;
    for (const auto& reach : generated->riverReaches()) {
        const Node id = reach.id | ReachFlag;
        if (reach.lakeSource) edges[reach.lakeSource->body] = id;
        Node next = 0;
        if (const auto it = state.find(reach.id); it != state.end())
            next = it->second.receiver;
        if (!next) {
            if (reach.end == End::Sea || reach.end == End::Lake)
                next = reach.receiver;
            else if (reach.end == End::Confluence)
                next = reach.receiver | ReachFlag;
        }
        edges[id] = next;
    }
    for (const auto& [id, loss] : lossRates) edges.try_emplace(id, 0);
    for (const auto& [node, next] : edges) {
        incoming.try_emplace(node, 0);
        if (next) ++incoming[next];
    }
    for (const auto& [node, degree] : incoming)
        if (!degree) sorted.push_back({node, edges[node]});
    for (size_t i = 0; i < sorted.size(); ++i) {
        const auto next = sorted[i].next;
        if (next && !--incoming.at(next)) sorted.push_back({next, edges[next]});
    }
    if (sorted.size() != edges.size()) return std::nullopt;
    return sorted;
}

void Reservoirs::buildNaturalBudget() {
    std::unordered_map<Node, WaterVolume> incoming;
    for (const auto [node, next] : order) {
        auto amount = incoming[node];
        if (node & ReachFlag) {
            amount += springRates.at(uint32_t(node));
            naturalReachRates[uint32_t(node)] = amount;
        } else {
            // Through-lakes pass their normal inflow through the outlet.
            const auto loss = next ? 0 : amount;
            if (loss) lossRates[uint32_t(node)] = loss;
            amount -= loss;
        }
        if (next) incoming[next] += amount;
    }
}

int Reservoirs::lakeOutletSill(uint32_t body) const {
    const auto outlet = lakeOutletIndex(body);
    const auto& source = *generated->riverReaches()[*outlet].lakeSource;
    return generated->sampleColumn(source.tile.x, source.tile.y).first + 1;
}

WaterVolume Reservoirs::lakeOutletRate(uint32_t body) const {
    const auto reach = lakeOutletReaches.at(body);
    if (const auto it = deliveries.find(reach);
        it != deliveries.end() && !it->second.percent)
        return 0;
    const auto rate = std::max<WaterVolume>(1, naturalReachRates.at(reach) / 2);
    const auto stored = stores.find(body);
    if (stored == stores.end()) return rate;
    const auto& shape = curves.at(body);
    return std::clamp(stored->second - shape.volumeAt(lakeOutletSill(body)),
                      WaterVolume(0), rate);
}

void Reservoirs::applyBudget(uint32_t body, WaterVolume amount,
                             WaterVolume loss, bool outlet, uint64_t elapsed,
                             WaterVolume& overflow,
                             std::shared_ptr<ReservoirSnapshot>& next,
                             ReservoirChange& change) {
    if (outlet && lakeOutletReaches.contains(body)) {
        const auto reach = lakeOutletReaches.at(body);
        const auto normal = naturalReachRates.at(reach);
        const auto delivery = deliveries.find(reach);
        const bool open =
            delivery == deliveries.end() || delivery->second.percent;
        // Leave room for inflow to refill a drawn-down lake. At full stage
        // additional inflow passes over the sill without raising the lake.
        const auto capacity =
            open ? scale(std::max<WaterVolume>(1, normal / 2), elapsed) : 0;
        if (!stores.contains(body) && open && normal &&
            amount == scale(normal, elapsed)) {
            overflow = amount;
            return;
        }
        if (const auto* shape = curve(body)) {
            const auto before = volume(body);
            const auto available = add(before, amount);
            const auto sill = shape->volumeAt(lakeOutletSill(body));
            const auto delivered =
                std::min(capacity, std::max<WaterVolume>(0, available - sill));
            const auto after =
                std::min(shape->capacity(), available - delivered);
            overflow = available - after;
            totals[size_t(ReservoirExchange::River)] =
                add(totals[size_t(ReservoirExchange::River)], after - before);
            if (after != before) {
                stores[body] = after;
                if (!next)
                    next = std::make_shared<ReservoirSnapshot>(*snapshot());
                updateLevel(*next, *shape, body, change);
                if (after == shape->capacity()) stores.erase(body);
            }
            return;
        }
    }
    // A full, undisturbed basin can be balanced without surveying its curve.
    if (!stores.contains(body) && amount >= loss) {
        if (outlet)
            overflow = amount - loss;
        else if (amount > loss)
            totals[size_t(ReservoirExchange::Disposal)] =
                add(totals[size_t(ReservoirExchange::Disposal)], loss - amount);
        totals[size_t(ReservoirExchange::River)] =
            add(totals[size_t(ReservoirExchange::River)], amount - overflow);
        totals[size_t(ReservoirExchange::Evaporation)] =
            add(totals[size_t(ReservoirExchange::Evaporation)], -loss);
        return;
    }
    const auto* shape = curve(body);
    if (!shape) {
        // Unavailable receivers do not spend the arriving water.
        overflow = amount;
        return;
    }
    const auto before = volume(body);
    const auto used = std::min(loss, add(before, amount));
    const auto net =
        std::clamp(amount - used, -before, shape->capacity() - before);
    const auto excess = amount - used - net;
    if (outlet) overflow = excess;
    if (excess && !outlet)
        totals[size_t(ReservoirExchange::Disposal)] =
            add(totals[size_t(ReservoirExchange::Disposal)], -excess);
    totals[size_t(ReservoirExchange::River)] =
        add(totals[size_t(ReservoirExchange::River)], amount - overflow);
    totals[size_t(ReservoirExchange::Evaporation)] =
        add(totals[size_t(ReservoirExchange::Evaporation)], -used);
    if (net) {
        stores[body] = before + net;
        if (shape->levelAt(before) != shape->levelAt(stores.at(body)) ||
            shape->fillAtSurface(before) !=
                shape->fillAtSurface(stores.at(body))) {
            if (!next) next = std::make_shared<ReservoirSnapshot>(*snapshot());
            updateLevel(*next, *shape, body, change);
        }
        if (stores.at(body) == shape->capacity()) stores.erase(body);
    }
}

void Reservoirs::advanceTo(uint64_t step, std::span<const RiverIntake> intakes,
                           const CellQuery& access, int periodX,
                           bool gameTime) {
    if (step <= budgetStep) return;
    const auto elapsed = step - budgetStep;
    budgetStep = step;
    ++serial;
    std::unordered_map<Node, WaterVolume> incoming;
    std::shared_ptr<ReservoirSnapshot> next;
    ReservoirChange change;
    ProfileView profiles(profileQuery, periodX);
    ANYM_PROFILE_PLOT("Water/Advance seconds", double(elapsed));
    ANYM_PROFILE_PLOT("Water/Channels", int64_t(channels.size()));
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water drain channels");
        drainChannels(elapsed, next, change, gameTime);
    }
    // Arrivals at full bodies continue through the budget graph; a body
    // outside it is terminal, so they leave as disposal.
    if (!pendingInflow.empty()) {
        std::unordered_set<Node> routed;
        for (const auto& route : order) routed.insert(route.node);
        for (const auto& [body, amount] : pendingInflow)
            if (routed.contains(body))
                incoming[body] = add(incoming[body], amount);
            else
                totals[size_t(ReservoirExchange::Disposal)] =
                    add(totals[size_t(ReservoirExchange::Disposal)], -amount);
        pendingInflow.clear();
    }
    if (order.empty()) {
        if (next) publish(std::move(next), change);
        return;
    }
    const auto previousStages = snapshot();
    std::unordered_map<Node, WaterVolume> belowDam;
    std::unordered_map<uint32_t, std::vector<const RiverIntake*>> byReach;
    for (const auto& intake : intakes)
        if (intake.cell.x >= 0 && intake.cell.z >= 0 && intake.cell.y >= 0 &&
            intake.cell.y < WORLD_HEIGHT_Y)
            byReach[intake.reach].push_back(&intake);
    ANYM_PROFILE_PLOT("Water/Budget nodes", int64_t(order.size()));
    const auto graphStarted = std::chrono::steady_clock::now();
    for (const auto [node, target] : order) {
        auto amount = incoming[node];
        if (node & ReachFlag) {
            const auto id = uint32_t(node);
            // An open runtime outlet redirects the generated spring through
            // the exposed face; closing it resumes the original bed's feed.
            WaterVolume rate = springRates.at(id);
            for (const auto& [outletId, outlet] : outlets)
                if (outlet.reach == id) rate = outlet.open ? outlet.rate : rate;
            if (sealedSprings.contains(id)) rate = 0;
            auto sourceTime = elapsed;
            if (const auto reopened = springReopenedAt.find(id);
                reopened != springReopenedAt.end()) {
                const auto& reach =
                    generated->riverReaches()[reachIndices.at(id)];
                const auto delay =
                    riverDelay(reach.spring.tile, reach.outlet,
                               generated->periodX(), generated->wrapPeriodZ());
                const auto age = budgetStep - reopened->second;
                sourceTime =
                    recoveredSeconds(age, delay) -
                    recoveredSeconds(age - std::min(age, elapsed), delay);
            }
            amount = add(amount, scale(rate, sourceTime));
            const auto offerIntakes = [&](bool downstream) {
                const auto it = byReach.find(id);
                if (it == byReach.end()) return false;
                bool blocked = false;
                const auto& candidates = it->second;
                const size_t first =
                    gameTime ? budgetStep % candidates.size() : 0;
                for (size_t i = 0; i < candidates.size(); ++i) {
                    const auto* intake =
                        candidates[(first + i) % candidates.size()];
                    if (intake->belowDam != downstream || !intake->opening)
                        continue;
                    blocked |= intake->blocked;
                    const auto current = snapshot();
                    const auto& cells = next ? next->cells : current->cells;
                    const int fill = cells.fill(intake->cell);
                    const auto head = [&](TilePos p, WaterVolume) {
                        return profiles.unitsAt(
                            p, intake->head.fillAt(p.y, -1) / 255.f);
                    };
                    const auto connected = [&](TilePos a, TilePos b, int dx,
                                               int dz, SurfaceTurn turn) {
                        return profiles.opening(a, b, dx, dz, turn).has_value();
                    };
                    const bool falling =
                        gameTime && intake->fallingFill.has_value();
                    const auto offered = std::min(
                        amount, falling ? WaterVolume(*intake->fallingFill)
                                        : scale(intake->opening, elapsed));
                    if (!gameTime && access && offered &&
                        (elapsed > 1 || fill >= head(intake->cell, 0))) {
                        const auto distanceLimit =
                            elapsed == 1 ? uint64_t(MaxVolume) : elapsed;
                        amount -= fillCut(
                            *current, next, change, intake->cell, offered,
                            distanceLimit, elapsed == 1 ? 512 : 4096, access,
                            periodX, topology_, head, connected, nullptr);
                        continue;
                    }
                    const auto accepted = std::clamp<WaterVolume>(
                        int(head(intake->cell, 0)) - fill, 0, offered);
                    if (!accepted) continue;
                    if (!next)
                        next = std::make_shared<ReservoirSnapshot>(*current);
                    next->cells.set(intake->cell, uint8_t(fill + accepted));
                    change.locals.push_back(intake->cell);
                    if (gameTime && intake->source)
                        change.transfers.push_back(
                            {*intake->source, intake->cell, uint8_t(accepted)});
                    amount -= accepted;
                }
                return blocked;
            };
            if (offerIntakes(false)) {
                auto& delivery = deliveries[id];
                delivery.held = add(delivery.held, amount);
                amount = 0;
            }
            // Retained head releases once if the wall has been removed.
            for (auto it = breaches.begin(); it != breaches.end();) {
                const auto& breach = it->second;
                if (breach.reach != id || !breach.dam || breach.open) {
                    ++it;
                    continue;
                }
                const auto before = volume(breach.pool);
                const auto released = std::min(before, scale(255, elapsed));
                amount = add(amount, released);
                if (!next)
                    next = std::make_shared<ReservoirSnapshot>(*snapshot());
                // Keep the owner available to thaw water associated with
                // the old pool. Its last liquid unit may be frozen elsewhere.
                const auto ownsIce = [&](const auto& entry) {
                    return entry.second.body == breach.pool;
                };
                const auto ownsPhase = [&](const auto& entry) {
                    return entry.first.body == breach.pool;
                };
                if (released < before ||
                    std::any_of(next->surfaceIce.begin(),
                                next->surfaceIce.end(), ownsIce) ||
                    std::any_of(next->phases.begin(), next->phases.end(),
                                ownsPhase) ||
                    std::any_of(
                        next->portals.begin(), next->portals.end(),
                        [&](const auto& entry) {
                            return entry.second == breach.pool;
                        }) ||
                    std::any_of(
                        deliveries.begin(), deliveries.end(),
                        [&](const auto& entry) {
                            return entry.second.receiver == breach.pool;
                        }) ||
                    std::any_of(
                        spills.begin(), spills.end(),
                        [&](const auto& entry) {
                            return entry.second.pool == breach.pool ||
                                   entry.second.body == breach.pool;
                        })) {
                    stores[breach.pool] = before - released;
                    updateLevel(*next, curves.at(breach.pool), breach.pool,
                                change);
                    ++it;
                    continue;
                }
                channelPathsChanged |=
                    std::erase_if(channels, [&](const auto& entry) {
                        return entry.second.from == breach.pool ||
                               entry.second.to.body == breach.pool;
                    }) != 0;
                for (const auto& column : breach.survey.columns)
                    for (int y = column.floor / Chunk::SIZE_Y;
                         y <= (breach.survey.head - 1) / Chunk::SIZE_Y; ++y)
                        change.locals.push_back(
                            {column.tile.x, y * Chunk::SIZE_Y, column.tile.y});
                stores.erase(breach.pool);
                curves.erase(breach.pool);
                poolFootprints.erase(breach.pool);
                publishedFootprints.reset();
                next->pools.erase(breach.pool);
                it = breaches.erase(it);
            }
            for (auto& [opening, breach] : breaches) {
                if (breach.reach != id || !breach.open) continue;
                const auto& shape = curves.at(breach.pool);
                const auto before = volume(breach.pool);
                const auto limit = breachLimit(breach);
                // Older saves may hold a full voxel above the spillway.
                // Route that excess through the same downstream budget.
                if (before > limit) {
                    stores[breach.pool] = limit;
                    amount = add(amount, before - limit);
                    if (!next)
                        next = std::make_shared<ReservoirSnapshot>(*snapshot());
                    updateLevel(*next, shape, breach.pool, change);
                }
                if (before >= limit || !amount) continue;
                auto available = amount;
                if (breach.dam) {
                    const auto normal = naturalReachRates.at(id);
                    const auto gap = scale(normal, elapsed);
                    const auto area = breach.survey.damOpening;
                    const auto partial = gap % 255 * area + breach.gapRemainder;
                    const auto passed = gap / 255 * area + partial / 255;
                    breach.gapRemainder = unsigned(partial % 255);
                    available -= std::min(available, passed);
                }
                const auto offered =
                    breach.dam ? available
                               : amount / 2 + (amount % 2 && breach.oddUnit);
                if (!breach.dam) breach.oddUnit ^= bool(amount % 2);
                const auto accepted = std::min(offered, limit - before);
                if (!accepted) continue;
                stores[breach.pool] = before + accepted;
                amount -= accepted;
                if (!next)
                    next = std::make_shared<ReservoirSnapshot>(*snapshot());
                updateLevel(*next, shape, breach.pool, change);
                if (stores.at(breach.pool) == limit)
                    updateRiverStage(id, next, change);
            }
            amount = advanceRiverTransit(id, amount, elapsed);
            if (const auto it = belowDam.find(node); it != belowDam.end())
                amount = add(amount, it->second);
            offerIntakes(true);
            if (!target && amount) {
                // Closed generated routes retain arrivals until a confirmed
                // receiver becomes available.
                auto& delivery = deliveries[id];
                delivery.held = add(delivery.held, amount);
                continue;
            }
            if (auto it = deliveries.find(id); it != deliveries.end()) {
                auto& delivery = it->second;
                const auto partial =
                    amount % 100 * delivery.percent + delivery.remainder;
                const auto passed =
                    amount / 100 * delivery.percent + partial / 100;
                delivery.remainder = unsigned(partial % 100);
                delivery.held = add(delivery.held, amount - passed);
                amount = passed;
                if (delivery.percent == 100) {
                    amount = add(amount, delivery.held);
                    delivery.held = 0;
                }
            }
        } else {
            const auto id = uint32_t(node);
            const auto loss = lossRates.find(id);
            WaterVolume overflow = 0;
            applyBudget(
                id, amount,
                loss == lossRates.end() ? 0 : scale(loss->second, elapsed),
                target != 0, elapsed, overflow, next, change);
            amount = overflow;
        }
        if (target && amount) {
            // Water entering below the wall bypasses its upstream pool.
            auto* arrivals = &incoming;
            if ((node & ReachFlag) && (target & ReachFlag)) {
                const auto stage =
                    previousStages->riverStages.find(uint32_t(target));
                if (stage != previousStages->riverStages.end() &&
                    stage->second.damAge) {
                    const auto join =
                        generated
                            ->riverReaches()[reachIndices.at(uint32_t(node))]
                            .outlet;
                    const auto column = generated->riverAt(join.x, join.y);
                    if (column && stage->second.belowCut(
                                      join.x, join.y, column->water.surfaceY))
                        arrivals = &belowDam;
                }
            }
            auto& received = (*arrivals)[target];
            received = add(received, amount);
        }
    }
    const double graphMs = std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - graphStarted)
                               .count();
    ANYM_PROFILE_PLOT("Water/Graph ms", graphMs);
    // Dam spills drain the reach's held delivery into their upstream pool
    // band by band until the pool reaches the crest; the surplus crosses
    // into the spill's receiver at a bounded rate. A full receiver holds
    // the water upstream until its level drops.
    for (auto& [reachId, spill] : spills) {
        auto& delivery = deliveries[reachId];
        // Fill the upstream pool band by band up to the crest height.
        if (const auto* poolShape = curve(spill.pool)) {
            const auto before = volume(spill.pool);
            const auto room = poolShape->capacity() - before;
            const auto filled = std::min(delivery.held, room);
            if (filled > 0) {
                stores[spill.pool] = before + filled;
                delivery.held -= filled;
                next = next ? next
                            : std::make_shared<ReservoirSnapshot>(*snapshot());
                updateLevel(*next, *poolShape, spill.pool, change);
            }
        }
        // The pool stands at the crest: the surplus crosses at the spill's
        // bounded rate into the receiver below.
        if (delivery.held > 0) {
            const auto partial =
                delivery.held % WaterUnitsPerBlock * spill.rate +
                spill.remainder;
            const auto whole = delivery.held / WaterUnitsPerBlock * spill.rate +
                               partial / WaterUnitsPerBlock;
            spill.remainder = unsigned(partial % WaterUnitsPerBlock);
            if (const auto* shape = curve(spill.body)) {
                const auto before = volume(spill.body);
                const auto accepted = std::min(
                    {whole, delivery.held, shape->capacity() - before});
                if (accepted <= 0) continue;
                stores[spill.body] = before + accepted;
                totals[size_t(ReservoirExchange::River)] =
                    add(totals[size_t(ReservoirExchange::River)], accepted);
                if (!next)
                    next = std::make_shared<ReservoirSnapshot>(*snapshot());
                updateLevel(*next, *shape, spill.body, change);
                delivery.held -= accepted;
            }
        }
    }
    // A returning side channel can reach steady flow while its pool
    // remains below capacity, or be plugged again after that point.
    std::set<uint32_t> affected;
    for (const auto& [opening, breach] : breaches)
        if (breach.open && !breach.dam && breach.reach)
            affected.insert(breach.reach);
    // Downstream stages are needed first when projecting junction backwater.
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        if (!(it->node & ReachFlag)) continue;
        const auto id = uint32_t(it->node);
        const auto& reach = generated->riverReaches()[reachIndices.at(id)];
        const auto reopened = springReopenedAt.find(id);
        const bool recovering = reopened != springReopenedAt.end();
        if (recovering && budgetStep - reopened->second >= MaxRiverAge) {
            springReopenedAt.erase(reopened);
            springClosedAt.erase(id);
        }
        if (affected.contains(id) || sealedSprings.contains(id) || recovering ||
            reach.lakeSource ||
            (previousStages->riverStages.contains(id) &&
             previousStages->riverStages.at(id).damAge))
            updateRiverStage(id, next, change);
    }
    if (next) publish(std::move(next), change);
}

Bytes Reservoirs::encode() const {
    BinaryWriter out;
    out.write(budgetStep);
    for (auto value : totals) out.write(value);
    out.write(uint32_t(breaches.size()));
    for (const auto& [p, breach] : breaches) {
        out.write(int32_t(p.x));
        out.write(int16_t(p.y));
        out.write(int32_t(p.z));
        out.write(breach.reach);
        out.write(breach.pool);
        out.write(breach.parent);
        out.write(int16_t(breach.survey.head));
        out.write(uint8_t(breach.open | (breach.dam ? 2 : 0)));
        out.write(uint8_t(breach.oddUnit));
        out.write(uint32_t(breach.survey.columns.size()));
        for (const auto& c : breach.survey.columns) {
            out.write(int32_t(c.tile.x));
            out.write(int32_t(c.tile.y));
            out.write(int16_t(c.floor));
            out.write(int16_t(c.sill));
        }
        const auto& upstream = breach.survey.damUpstream;
        out.write(uint32_t(upstream ? upstream->size() : 0));
        if (upstream)
            for (const auto key : *upstream) out.write(key);
        out.write(breach.closedAt);
        out.write(breach.survey.damOpening);
        out.write(uint8_t(breach.gapRemainder));
    }
    const std::set<uint32_t> orderedSprings(sealedSprings.begin(),
                                            sealedSprings.end());
    out.write(uint32_t(orderedSprings.size()));
    for (const auto reach : orderedSprings) out.write(reach);
    out.write(uint32_t(stores.size()));
    for (const auto& [id, volume] : stores) {
        out.write(id);
        out.write(volume);
    }
    const auto current = snapshot();
    out.write(uint32_t(current->cells.size()));
    std::map<std::tuple<int, int, int>, uint8_t> ordered;
    current->cells.forEach(
        [&](TilePos p, uint8_t fill) { ordered[{p.x, p.y, p.z}] = fill; });
    for (const auto& [key, fill] : ordered) {
        const auto [x, y, z] = key;
        out.write(int32_t(x));
        out.write(int16_t(y));
        out.write(int32_t(z));
        out.write(fill);
    }
    out.write(uint32_t(deliveries.size()));
    for (const auto& [id, state] : deliveries) {
        out.write(id);
        out.write(uint8_t(state.percent));
        out.write(state.receiver);
        out.write(state.held);
        out.write(uint8_t(state.remainder));
    }
    out.write(uint32_t(current->portals.size()));
    for (const auto& [cell, body] : current->portals) {
        out.write(int32_t(cell.x));
        out.write(int16_t(cell.y));
        out.write(int32_t(cell.z));
        out.write(body);
    }
    out.write(uint32_t(outlets.size()));
    for (const auto& [id, outlet] : outlets) {
        out.write(id);
        out.write(outlet.reach);
        out.write(int32_t(outlet.rock.x));
        out.write(int32_t(outlet.rock.y));
        out.write(int32_t(outlet.face.x));
        out.write(int16_t(outlet.face.y));
        out.write(int32_t(outlet.face.z));
        out.write(int16_t(outlet.rockY));
        out.write(outlet.rate);
        out.write(outlet.held);
        out.write(uint8_t(outlet.remainder));
        out.write(uint8_t(outlet.open));
    }
    out.write(uint32_t(spills.size()));
    for (const auto& [reach, spill] : spills) {
        out.write(reach);
        out.write(spill.pool);
        out.write(spill.body);
        out.write(int32_t(spill.height));
        out.write(spill.rate);
        out.write(uint8_t(spill.remainder));
    }
    out.write(uint32_t(channels.size()));
    for (const auto& [key, channel] : channels) {
        out.write(channel.from);
        out.write(channel.to.body);
        out.write(channel.to.reach);
        out.write(int16_t(channel.to.surfaceY));
        out.write(uint32_t(channel.remainder));
        out.write(uint32_t(channel.mouths.size()));
        for (const auto& [mouth, cert] : channel.mouths) {
            out.write(int32_t(mouth.x));
            out.write(int16_t(mouth.y));
            out.write(int32_t(mouth.z));
            out.write(int16_t(cert.threshold));
            out.write(cert.opening);
            out.write(uint16_t(cert.path.size()));
            for (const auto p : cert.path) {
                out.write(int32_t(p.x));
                out.write(int16_t(p.y));
                out.write(int32_t(p.z));
            }
        }
    }
    out.write(uint32_t(pendingInflow.size()));
    for (const auto& [body, amount] : pendingInflow) {
        out.write(body);
        out.write(amount);
    }
    out.write(uint32_t(springClosedAt.size()));
    for (const auto& [reach, step] : springClosedAt) {
        out.write(reach);
        out.write(step);
    }
    out.write(uint32_t(springReopenedAt.size()));
    for (const auto& [reach, step] : springReopenedAt) {
        out.write(reach);
        out.write(step);
    }
    // v10 records whether partial solids share their cell with liquid. Older
    // ledgers keep the whole-cell barrier rule so a saved dam cannot drain
    // through a newly recognised side gap.
    out.write(uint8_t(partialCells ? 1 : 0));
    // v11 keeps authoritative ice state beside the liquid it was converted
    // from, plus the exact conversion remainder and dated input cursors.
    out.write<int64_t>(inputRemainder_);
    out.write<WaterVolume>(removedIce_);
    const auto phaseSnapshot = snapshot();
    out.write<uint32_t>(phaseSnapshot->phases.size());
    for (const auto& [key, state] : phaseSnapshot->phases) {
        out.write(key.body);
        out.write(key.x);
        out.write(key.y);
        out.write(key.z);
        out.write(state.frozen);
        out.write(state.progress);
        out.write(state.appliedDay);
    }
    out.write<uint32_t>(inputCursors.size());
    for (const auto& [key, interval] : inputCursors) {
        out.write(key.x);
        out.write(key.z);
        out.write(key.body);
        out.write(key.reach);
        out.write(key.kind);
        out.write(interval);
    }
    // v12 adds per-column surface ice. Its owner and presentation metadata
    // travel with the frozen water equivalent. v13 adds the fracture flag.
    out.write<uint32_t>(phaseSnapshot->surfaceIce.size());
    for (const auto& [key, state] : phaseSnapshot->surfaceIce) {
        out.write(key.x);
        out.write(key.z);
        out.write(state.body);
        out.write(state.reach);
        out.write(state.cellY);
        out.write(state.frozen);
        out.write(state.progress);
        out.write(state.appliedDay);
        out.write(state.waterline);
        out.write(state.thickness);
        out.write(state.stage);
        out.write(state.through);
        out.write(state.stranded);
        out.write(state.fractured);
    }
    out.write(uint32_t(riverTransit.size()));
    for (const auto& [reach, transit] : riverTransit) {
        out.write(reach);
        out.write(uint32_t(transit.delay));
        out.write(uint32_t(transit.bands.size()));
        for (const auto& band : transit.bands) {
            out.write(uint32_t(band.seconds));
            out.write(band.rate);
        }
    }
    SectionContainer file;
    file.put("RSVR", 15, out.take());
    if (lava.revision()) file.put("LAVA", 2, lava.encode());
    if (!processedFlowCells.empty() || !deferredFlowCells.empty() ||
        !cutRemainders.empty()) {
        BinaryWriter flow;
        flow.write(localFlowStep);
        const auto writeCells = [&](const auto& cells) {
            flow.write(uint32_t(cells.size()));
            for (const auto& p : cells) {
                flow.write(int32_t(p.x));
                flow.write(int16_t(p.y));
                flow.write(int32_t(p.z));
            }
        };
        writeCells(processedFlowCells);
        writeCells(deferredFlowCells);
        flow.write(uint32_t(cutRemainders.size()));
        for (const auto& [p, remainder] : cutRemainders) {
            flow.write(int32_t(p.x));
            flow.write(int16_t(p.y));
            flow.write(int32_t(p.z));
            flow.write(uint16_t(remainder));
        }
        file.put("WFLW", 1, flow.take());
    }
    return file.encode();
}

void Reservoirs::restore(ByteView bytes) {
    const auto file = SectionContainer::decode(bytes);
    LavaFlow savedLava;
    if (const auto* section = file.find("LAVA")) {
        if (section->version != 1 && section->version != 2)
            throw SerializationError("Unsupported lava ledger");
        savedLava.restore(section->data);
    }
    const auto* section = file.find("RSVR");
    if (!section || section->version > 15 || !section->version)
        throw SerializationError("Unsupported reservoir ledger");
    BinaryReader in(section->data);
    const auto savedStep = in.read<uint64_t>();
    Totals savedTotals{};
    for (auto& value : savedTotals) in.read(value);
    std::map<uint32_t, WaterVolume> savedStores;
    auto next = std::make_shared<ReservoirSnapshot>();
    decltype(breaches) savedBreaches;
    decltype(sealedSprings) savedSealed;
    std::map<uint32_t, StorageCurve> savedCurves;
    std::map<uint32_t, std::vector<Vec2i>> savedFootprints;
    if (section->version >= 3) {
        const auto count = in.read<uint32_t>();
        for (uint32_t i = 0; i < count; ++i) {
            const TilePos p{in.read<int32_t>(), in.read<int16_t>(),
                            in.read<int32_t>()};
            const auto reach = in.read<uint32_t>();
            const auto body = in.read<uint32_t>();
            const auto parent = section->version >= 4 ? in.read<uint32_t>() : 0;
            const int head = in.read<int16_t>();
            const auto open = in.read<uint8_t>();
            const auto odd = in.read<uint8_t>();
            const auto columns = in.read<uint32_t>();
            if (p.y < 0 || p.y >= WORLD_HEIGHT_Y ||
                head <= ((open & 2) ? 0 : p.y) || head > WORLD_HEIGHT_Y ||
                (parent ? (reach || open || odd || parent == body ||
                           parent >= 0x80000000u || !curve(parent))
                        : !springRates.contains(reach)) ||
                !generated->containsColumn(p.x, p.z) || body < 0x80000000u ||
                savedCurves.contains(body) || open > 3 || odd > 1 || !columns ||
                columns > 8192)
                throw SerializationError("Invalid river breach");
            auto geometry = std::make_shared<PoolFootprint>();
            auto& footprint = savedFootprints[body];
            BreachSurvey survey{head, {}};
            for (uint32_t j = 0; j < columns; ++j) {
                const Vec2i tile{in.read<int32_t>(), in.read<int32_t>()};
                const int floor = in.read<int16_t>(), sill = in.read<int16_t>();
                const auto key = ReservoirSnapshot::columnKey(tile.x, tile.y);
                if (!generated->containsColumn(tile.x, tile.y) || floor < 0 ||
                    sill < floor || sill >= head ||
                    geometry->columns.contains(key))
                    throw SerializationError("Invalid river breach footprint");
                geometry->add(tile, generated->periodX(), p.x, floor, sill);
                footprint.push_back(tile);
                survey.columns.push_back({tile, floor, sill});
            }
            if (section->version >= 8) {
                const auto count = in.read<uint32_t>();
                constexpr int Radius = ReservoirSnapshot::RiverStage::DamRadius;
                if (count > (2 * Radius + 1) * (2 * Radius + 1) ||
                    (count && !(open & 2)))
                    throw SerializationError("Invalid dam cut size");
                if (count) {
                    auto upstream = std::make_shared<std::vector<uint64_t>>();
                    upstream->reserve(count);
                    for (uint32_t k = 0; k < count; ++k) {
                        const auto key = in.read<uint64_t>();
                        const int x = int(key >> 32), z = int(uint32_t(key));
                        if (!generated->containsColumn(x, z) ||
                            std::abs(WorldWrap::delta(
                                x, p.x, generated->periodX())) > Radius ||
                            std::abs(WorldWrap::delta(
                                z, p.z, generated->wrapPeriodZ())) > Radius ||
                            (!upstream->empty() && upstream->back() >= key))
                            throw SerializationError("Invalid dam cut column");
                        upstream->push_back(key);
                    }
                    survey.damUpstream = std::move(upstream);
                }
            }
            const uint64_t closedAt =
                section->version >= 9 ? in.read<uint64_t>() : 0;
            survey.damOpening = section->version >= 15 ? in.read<uint8_t>() : 0;
            const auto gapRemainder =
                section->version >= 15 ? in.read<uint8_t>() : 0;
            if (closedAt > savedStep || gapRemainder >= 255 ||
                (survey.damOpening &&
                 (!(open & 2) || survey.damOpening == 255)))
                throw SerializationError("Invalid dam state");
            next->pools.emplace(
                body, PoolState{-1, 255, std::move(geometry), parent,
                                (open & 2) && !(open & 1) ? head - 1 : -1});
            savedCurves.emplace(body, breachCurve(survey));
            if (!savedBreaches
                     .emplace(p,
                              Breach{reach, body, std::move(survey),
                                     bool(open & 1), bool(odd), bool(open & 2),
                                     parent, closedAt, unsigned(gapRemainder)})
                     .second)
                throw SerializationError("Duplicate river breach");
        }
        const auto sealed = in.read<uint32_t>();
        for (uint32_t i = 0; i < sealed; ++i) {
            const auto reach = in.read<uint32_t>();
            if (!springRates.contains(reach) ||
                !savedSealed.insert(reach).second)
                throw SerializationError("Invalid sealed spring");
        }
    }
    const auto savedCurve = [&](uint32_t body) -> const StorageCurve* {
        if (const auto it = savedCurves.find(body); it != savedCurves.end())
            return &it->second;
        return curve(body);
    };
    const auto bodies = in.read<uint32_t>();
    for (uint32_t i = 0; i < bodies; ++i) {
        const auto id = in.read<uint32_t>();
        const auto volume = in.read<WaterVolume>();
        // Generator-38 swamp/marsh water is independent tile water. Older
        // saves still carry its former body storage; drop those records so a
        // stale region level cannot come back as water on load.
        if (generated && generated->wetlandBody(id)) continue;
        const auto* shape = savedCurve(id);
        if (!shape || volume < 0 || volume > shape->capacity() ||
            !savedStores.emplace(id, volume).second)
            throw SerializationError("Invalid reservoir store");
        if (!next->pools.contains(id) && volume != shape->capacity()) {
            next->levels[id] = shape->levelAt(volume);
            const auto fill = shape->fillAtSurface(volume);
            if (fill != 255) next->surfaceFills[id] = fill;
        }
    }
    for (auto& [id, pool] : next->pools) {
        const auto& shape = savedCurves.at(id);
        const auto volume =
            savedStores.contains(id) ? savedStores.at(id) : shape.capacity();
        pool.level = shape.levelAt(volume);
        pool.fill = poolFill(pool, shape, pool.level, volume);
    }
    const auto cells = in.read<uint32_t>();
    for (uint32_t i = 0; i < cells; ++i) {
        const TilePos p{in.read<int32_t>(), in.read<int16_t>(),
                        in.read<int32_t>()};
        const auto fill = in.read<uint8_t>();
        if (p.x < 0 || p.z < 0 || p.y < 0 || p.y >= WORLD_HEIGHT_Y || !fill ||
            next->cells.contains(p))
            throw SerializationError("Invalid local water store");
        next->cells.set(p, fill);
    }
    std::map<uint32_t, ReachDelivery> savedDeliveries;
    const auto count = in.read<uint32_t>();
    for (uint32_t i = 0; i < count; ++i) {
        const auto id = in.read<uint32_t>();
        const ReachDelivery state{in.read<uint8_t>(), in.read<uint32_t>(),
                                  in.read<WaterVolume>(), in.read<uint8_t>()};
        if (!springRates.contains(id) || state.percent > 100 ||
            state.remainder >= 100 || state.held < 0 ||
            (state.receiver && !savedCurve(state.receiver)) ||
            !savedDeliveries.emplace(id, state).second)
            throw SerializationError("Invalid reach delivery");
    }
    std::map<TilePos, uint32_t, TilePosLess> savedPortals;
    std::map<uint32_t, Outlet> savedOutlets;
    uint32_t savedNextOutlet = 0;
    std::map<uint32_t, Spill> savedSpills;
    if (section->version >= 2) {
        const auto portalCount = in.read<uint32_t>();
        for (uint32_t i = 0; i < portalCount; ++i) {
            const TilePos cell{in.read<int32_t>(), in.read<int16_t>(),
                               in.read<int32_t>()};
            const auto body = in.read<uint32_t>();
            if (cell.x < 0 || cell.y < 0 || cell.y >= WORLD_HEIGHT_Y ||
                cell.z < 0 || !savedCurve(body) ||
                !savedPortals.emplace(cell, body).second)
                throw SerializationError("Invalid reservoir portal");
        }
        const auto outletCount = in.read<uint32_t>();
        for (uint32_t i = 0; i < outletCount; ++i) {
            Outlet outlet;
            outlet.id = in.read<uint32_t>();
            outlet.reach = in.read<uint32_t>();
            outlet.rock = {in.read<int32_t>(), in.read<int32_t>()};
            outlet.face = {in.read<int32_t>(), in.read<int16_t>(),
                           in.read<int32_t>()};
            outlet.rockY = in.read<int16_t>();
            outlet.rate = in.read<WaterVolume>();
            outlet.held = in.read<WaterVolume>();
            outlet.remainder = in.read<uint8_t>();
            outlet.open = in.read<uint8_t>() != 0;
            if (outlet.rate <= 0 || outlet.remainder >= WaterUnitsPerBlock ||
                outlet.held < 0 || outlet.rockY < 0 || outlet.rock.x < 0 ||
                outlet.rock.y < 0 || outlet.face.x < 0 || outlet.face.y < 0 ||
                outlet.face.z < 0 ||
                !savedOutlets.emplace(outlet.id, outlet).second)
                throw SerializationError("Invalid aquifer outlet");
            savedNextOutlet = std::max(savedNextOutlet, outlet.id);
        }
        const auto spillCount = in.read<uint32_t>();
        for (uint32_t i = 0; i < spillCount; ++i) {
            Spill spill;
            const auto reach = in.read<uint32_t>();
            spill.pool = in.read<uint32_t>();
            spill.body = in.read<uint32_t>();
            spill.height = in.read<int32_t>();
            spill.rate = in.read<WaterVolume>();
            spill.remainder = in.read<uint8_t>();
            if (!reach || !spill.pool || !spill.body || spill.height <= 0 ||
                spill.height >= WORLD_HEIGHT_Y || spill.rate <= 0 ||
                spill.remainder >= WaterUnitsPerBlock ||
                !savedCurve(spill.pool) || !savedCurve(spill.body) ||
                !savedSpills.emplace(reach, spill).second)
                throw SerializationError("Invalid spill route");
        }
    }
    decltype(channels) savedChannels;
    decltype(pendingInflow) savedPending;
    if (section->version >= 5) {
        const auto channelCount = in.read<uint32_t>();
        for (uint32_t i = 0; i < channelCount; ++i) {
            Channel channel;
            channel.from = in.read<uint32_t>();
            channel.to.body = in.read<uint32_t>();
            channel.to.reach = in.read<uint32_t>();
            channel.to.surfaceY = in.read<int16_t>();
            channel.remainder =
                section->version >= 14 ? in.read<uint32_t>() : 0;
            if (channel.remainder >= 1000)
                throw SerializationError("Invalid channel remainder");
            const auto mouths = in.read<uint32_t>();
            if (!channel.from || channel.from == channel.to.body ||
                !savedCurve(channel.from) ||
                (section->version < 6 && !channel.to.body &&
                 !channel.to.reach) ||
                (channel.to.reach && !springRates.contains(channel.to.reach)) ||
                !mouths || mouths > 65536)
                throw SerializationError("Invalid reservoir channel");
            for (uint32_t j = 0; j < mouths; ++j) {
                const TilePos mouth{in.read<int32_t>(), in.read<int16_t>(),
                                    in.read<int32_t>()};
                const int threshold = in.read<int16_t>();
                const auto opening =
                    section->version >= 14 ? in.read<uint8_t>() : uint8_t(255);
                const auto count = in.read<uint16_t>();
                if (!count || count > 8194)
                    throw SerializationError("Invalid reservoir channel path");
                Channel::Mouth cert{threshold, {}, opening};
                for (unsigned k = 0; k < count; ++k) {
                    const TilePos p{in.read<int32_t>(), in.read<int16_t>(),
                                    in.read<int32_t>()};
                    if (p.x < 0 || p.z < 0 || p.y < 0 || p.y >= WORLD_HEIGHT_Y)
                        throw SerializationError("Invalid channel cell");
                    cert.path.push_back(p);
                }
                if (mouth.x < 0 || mouth.z < 0 || mouth.y < 0 ||
                    mouth.y >= WORLD_HEIGHT_Y || threshold < mouth.y ||
                    threshold >= WORLD_HEIGHT_Y ||
                    (!channel.to.body && !channel.to.reach &&
                     (channel.to.surfaceY < 0 ||
                      channel.to.surfaceY >= mouth.y)) ||
                    !channel.mouths.emplace(mouth, std::move(cert)).second)
                    throw SerializationError("Invalid reservoir channel mouth");
            }
            const ChannelKey key{channel.from, channel.to.body,
                                 channel.to.reach};
            if (!savedChannels.emplace(key, std::move(channel)).second)
                throw SerializationError("Duplicate reservoir channel");
        }
        const auto pending = in.read<uint32_t>();
        for (uint32_t i = 0; i < pending; ++i) {
            const auto body = in.read<uint32_t>();
            const auto amount = in.read<WaterVolume>();
            if (!body || amount <= 0 ||
                !savedPending.emplace(body, amount).second)
                throw SerializationError("Invalid pending reservoir inflow");
        }
    }
    decltype(springClosedAt) savedClosedAt;
    if (section->version >= 6) {
        const auto count = in.read<uint32_t>();
        for (uint32_t i = 0; i < count; ++i) {
            const auto reach = in.read<uint32_t>();
            const auto step = in.read<uint64_t>();
            if ((section->version < 7 && !savedSealed.contains(reach)) ||
                step > savedStep || !savedClosedAt.emplace(reach, step).second)
                throw SerializationError("Invalid spring closure time");
        }
    }
    decltype(springReopenedAt) savedReopenedAt;
    if (section->version >= 7) {
        const auto count = in.read<uint32_t>();
        for (uint32_t i = 0; i < count; ++i) {
            const auto reach = in.read<uint32_t>();
            const auto step = in.read<uint64_t>();
            const auto closed = savedClosedAt.find(reach);
            const auto rate = springRates.find(reach);
            if (rate == springRates.end() || !rate->second ||
                savedSealed.contains(reach) || step > savedStep ||
                (closed != savedClosedAt.end() && step < closed->second) ||
                !savedReopenedAt.emplace(reach, step).second)
                throw SerializationError("Invalid spring reopening time");
        }
        for (const auto& [reach, step] : savedClosedAt)
            if (!savedSealed.contains(reach) &&
                !savedReopenedAt.contains(reach))
                throw SerializationError("Orphaned spring closure time");
    }
    const bool savedPartialCells =
        section->version >= 10 ? in.read<uint8_t>() != 0 : false;
    int64_t savedRemainder = 0;
    WaterVolume savedRemovedIce = 0;
    std::map<PhaseKey, PhaseState> savedPhases;
    std::map<InputKey, int64_t> savedCursors;
    std::map<SurfaceKey, SurfaceIceState> savedSurface;
    if (section->version >= 11) {
        savedRemainder = in.read<int64_t>();
        savedRemovedIce = in.read<WaterVolume>();
        if (savedRemainder < 0 || savedRemainder >= InputRemainderDenominator ||
            savedRemovedIce < 0)
            throw SerializationError("Invalid water input remainder");
        const auto phaseCount = in.read<uint32_t>();
        if (phaseCount > (1u << 20))
            throw SerializationError("Invalid water phase count");
        for (uint32_t i = 0; i < phaseCount; ++i) {
            PhaseKey key;
            key.body = in.read<uint32_t>();
            key.x = in.read<int32_t>();
            key.y = in.read<int16_t>();
            key.z = in.read<int32_t>();
            PhaseState state;
            state.frozen = in.read<WaterVolume>();
            state.progress = in.read<int64_t>();
            state.appliedDay = in.read<double>();
            if (state.frozen < 0 || !std::isfinite(state.appliedDay) ||
                state.appliedDay < 0 ||
                (key.body ? !savedCurve(key.body)
                          : (key.x < 0 || key.z < 0 || key.y < 0 ||
                             key.y >= WORLD_HEIGHT_Y)) ||
                !savedPhases.emplace(key, state).second)
                throw SerializationError("Invalid water phase");
        }
        const auto cursorCount = in.read<uint32_t>();
        if (cursorCount > (1u << 21))
            throw SerializationError("Invalid water input cursor count");
        for (uint32_t i = 0; i < cursorCount; ++i) {
            InputKey key;
            key.x = in.read<int32_t>();
            key.z = in.read<int32_t>();
            key.body = in.read<uint32_t>();
            key.reach = in.read<uint32_t>();
            key.kind = in.read<uint8_t>();
            const auto interval = in.read<int64_t>();
            if (key.x < 0 || key.z < 0 || key.kind > 2 || interval < 0 ||
                (key.body && key.reach) ||
                !savedCursors.emplace(key, interval).second)
                throw SerializationError("Invalid water input cursor");
        }
        if (section->version >= 12) {
            const auto surfaceCount = in.read<uint32_t>();
            if (surfaceCount > (1u << 21))
                throw SerializationError("Invalid surface ice count");
            for (uint32_t i = 0; i < surfaceCount; ++i) {
                SurfaceKey key;
                key.x = in.read<int32_t>();
                key.z = in.read<int32_t>();
                SurfaceIceState state;
                state.body = in.read<uint32_t>();
                state.reach = in.read<uint32_t>();
                state.cellY = in.read<int16_t>();
                state.frozen = in.read<WaterVolume>();
                state.progress = in.read<int64_t>();
                state.appliedDay = in.read<double>();
                state.waterline = in.read<float>();
                state.thickness = in.read<float>();
                state.stage = in.read<uint8_t>();
                state.through = in.read<uint8_t>() != 0;
                state.stranded = in.read<uint8_t>() != 0;
                const auto fractured =
                    section->version >= 13 ? in.read<uint8_t>() : uint8_t(0);
                state.fractured = fractured != 0;
                if (key.x < 0 || key.z < 0 || (state.body && state.reach) ||
                    state.cellY < 0 || state.cellY >= WORLD_HEIGHT_Y ||
                    state.frozen < 0 || !std::isfinite(state.appliedDay) ||
                    state.appliedDay < 0 || !std::isfinite(state.waterline) ||
                    !std::isfinite(state.thickness) || state.thickness < 0 ||
                    state.stage > 8 || fractured > 1 ||
                    (state.body && !savedCurve(state.body)) ||
                    !savedSurface.emplace(key, state).second)
                    throw SerializationError("Invalid surface ice");
            }
        }
    }
    std::map<uint32_t, RiverTransit> savedTransit;
    if (section->version >= 15) {
        const auto count = in.read<uint32_t>();
        if (count > reachIndices.size())
            throw SerializationError("Invalid river transit count");
        for (uint32_t i = 0; i < count; ++i) {
            const auto reach = in.read<uint32_t>();
            const auto delay = in.read<uint32_t>();
            const auto count = in.read<uint32_t>();
            if (!reachIndices.contains(reach) || !delay ||
                delay > MaxRiverDelay || !count || count > delay ||
                savedTransit.contains(reach))
                throw SerializationError("Invalid river transit");
            auto& transit = savedTransit.emplace(reach, RiverTransit{delay, {}})
                                .first->second;
            auto remaining = delay;
            for (uint32_t b = 0; b < count; ++b) {
                const auto seconds = in.read<uint32_t>();
                const auto rate = in.read<WaterVolume>();
                if (!seconds || seconds > remaining || rate < 0)
                    throw SerializationError("Invalid river transit band");
                remaining -= seconds;
                transit.bands.push_back({seconds, rate});
            }
            if (remaining) throw SerializationError("Incomplete river transit");
        }
    }
    if (!in.atEnd()) throw SerializationError("Trailing reservoir data");
    uint64_t savedFlowStep = savedStep;
    decltype(processedFlowCells) savedProcessed, savedDeferred;
    decltype(cutRemainders) savedCutRemainders;
    if (const auto* section = file.find("WFLW")) {
        if (section->version != 1)
            throw SerializationError("Unsupported local flow schedule");
        BinaryReader flow(section->data);
        savedFlowStep = flow.read<uint64_t>();
        if (savedFlowStep > savedStep)
            throw SerializationError("Invalid local flow time");
        const auto readCells = [&](auto& cells) {
            const auto count = flow.read<uint32_t>();
            if (count > flow.remaining() / 10)
                throw SerializationError("Invalid local flow count");
            for (uint32_t i = 0; i < count; ++i) {
                const TilePos p{flow.read<int32_t>(), flow.read<int16_t>(),
                                flow.read<int32_t>()};
                if (p.y < 0 || p.y >= WORLD_HEIGHT_Y || !cells.insert(p).second)
                    throw SerializationError("Invalid local flow position");
            }
        };
        readCells(savedProcessed);
        readCells(savedDeferred);
        const auto count = flow.read<uint32_t>();
        if (count > flow.remaining() / 12)
            throw SerializationError("Invalid water cut credit count");
        for (uint32_t i = 0; i < count; ++i) {
            const TilePos p{flow.read<int32_t>(), flow.read<int16_t>(),
                            flow.read<int32_t>()};
            const auto credit = flow.read<uint16_t>();
            if (p.y < 0 || p.y >= WORLD_HEIGHT_Y || credit >= 1000 ||
                !savedCutRemainders.emplace(p, credit).second)
                throw SerializationError("Invalid water cut credit");
        }
        if (!flow.atEnd()) throw SerializationError("Trailing local flow data");
    }
    partialCells = savedPartialCells;
    auto recoveredOrder = routes(savedDeliveries);
    if (!recoveredOrder) throw SerializationError("Cyclic reservoir route");
    order = std::move(*recoveredOrder);
    stores = std::move(savedStores);
    // A saved sea store means it was explicitly modelled; otherwise the new
    // ledger keeps sea level as the breach boundary.
    seaBoundary_ = !stores.contains(GeneratedHydrology::Sea);
    deliveries = std::move(savedDeliveries);
    totals = savedTotals;
    budgetStep = savedStep;
    riverTransit = std::move(savedTransit);
    activeCells.clear();
    localFlowStep = savedFlowStep;
    cutRemainders = std::move(savedCutRemainders);
    processedFlowCells = std::move(savedProcessed);
    deferredFlowCells.clear();
    next->cells.forEach([&](TilePos p, uint8_t) {
        wakeFlowCell(p, savedDeferred.contains(p));
    });
    flowCursor.reset();
    filmSince.clear();
    dormantFilms.clear();
    evaporationDeadlines.clear();
    next->portals = std::move(savedPortals);
    outlets = std::move(savedOutlets);
    if (section->version == 2)
        for (auto& [id, outlet] : outlets)
            if (springRates.contains(outlet.reach)) outlet.open = false;
    nextOutletId = savedNextOutlet;
    spills = std::move(savedSpills);
    for (const auto& [p, breach] : breaches) {
        curves.erase(breach.pool);
        poolFootprints.erase(breach.pool);
    }
    curves.merge(savedCurves);
    poolFootprints.merge(savedFootprints);
    publishedFootprints.reset();
    breaches = std::move(savedBreaches);
    for (auto& [opening, breach] : breaches)
        breach.gradedInlet = gradedInletAt(opening, breach);
    sealedSprings = std::move(savedSealed);
    springClosedAt = std::move(savedClosedAt);
    springReopenedAt = std::move(savedReopenedAt);
    // Older shoreline surveys could persist a runoff mouth inside the
    // lake's own outlet. The reach already accounts for that delivery.
    for (auto& [key, channel] : savedChannels) {
        const auto outlet = lakeOutletReaches.find(channel.from);
        if (outlet == lakeOutletReaches.end()) continue;
        std::erase_if(channel.mouths, [&](const auto& entry) {
            const auto p = entry.first;
            const auto [bed, surface] = generated->sampleColumn(p.x, p.z);
            return surface.fills(p.y, bed) && (surface.body == channel.from ||
                                               surface.reach == outlet->second);
        });
    }
    std::erase_if(savedChannels, [&](const auto& entry) {
        const auto& c = entry.second;
        return c.mouths.empty() ||
               (c.from == GeneratedHydrology::Sea && !c.to.body &&
                !c.to.reach) ||
               (generated && (generated->wetlandBody(c.from) ||
                              generated->wetlandBody(c.to.body)));
    });
    channels = std::move(savedChannels);
    flowingMouths.clear();
    channelPathsChanged = true;
    pendingInflow = std::move(savedPending);
    ReservoirChange change;
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        if (it->node & ReachFlag)
            updateRiverStage(uint32_t(it->node), next, change);
    // Side-by-side channels can supply backwater without a delivery edge.
    // Recheck against the restored stages, regardless of graph order.
    const auto stagedReaches = change.reaches;
    for (const auto reach : stagedReaches)
        updateRiverStage(reach, next, change);
    next->phases = std::move(savedPhases);
    next->surfaceIce = std::move(savedSurface);
    inputCursors = std::move(savedCursors);
    inputRemainder_ = savedRemainder;
    removedIce_ = savedRemovedIce;
    view.store(std::move(next));
    lava = std::move(savedLava);
    ++serial;
}
