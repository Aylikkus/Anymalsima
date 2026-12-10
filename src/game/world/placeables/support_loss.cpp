#include "world/placeables/support_loss.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "items/item_registry.hpp"

namespace anym::placeables {
namespace {

bool unsupportedDecisionKnown(PlacementFailure failure) {
    switch (failure) {
        case PlacementFailure::UnsupportedFloor:
        case PlacementFailure::UnsupportedWall:
        case PlacementFailure::UnsupportedCeiling:
        case PlacementFailure::SupportCycle:
            return true;
        default:
            return false;
    }
}

std::string describe(const PlacedItemRecord& record) {
    return std::to_string(record.id) + " (" + record.definition + ")";
}

}  // namespace

SupportLoss::SupportLoss(PlacedItemStore& placed, items::ItemStore& items,
                         LooseDropStore& drops)
    : placed_(placed), items_(items), drops_(drops) {}

bool SupportLoss::removeDrop(LooseDropId id) {
    const auto* drop = drops_.find(id);
    if (!drop) return false;
    const auto item = drop->item;
    if (!drops_.remove(id)) return false;
    const auto* instance = items_.find(item);
    if (instance && instance->location.kind == items::ItemLocationKind::World &&
        instance->holder == 0)
        items_.removeItem(item);
    return true;
}

SupportLoss::Graph SupportLoss::buildGraph() const {
    Graph graph;
    for (const auto& [id, record] : placed_.recordMap()) {
        graph.parent.emplace(id, record.support);
        if (record.support != 0) graph.dependents[record.support].push_back(id);
    }
    return graph;
}

uint64_t SupportLoss::beginOperation(const SupportLossOptions& options) {
    if (options.operation != 0) return options.operation;
    return drops_.allocateOperationId();
}

void SupportLoss::enqueueDependents(const Graph& graph, PlacedItemId id,
                                    std::set<PlacedItemId>& pending) const {
    const auto found = graph.dependents.find(id);
    if (found == graph.dependents.end()) return;
    for (PlacedItemId dependent : found->second) pending.insert(dependent);
}

bool SupportLoss::ancestorRetired(const Graph& graph, PlacedItemId id,
                                  const std::set<PlacedItemId>& retired) const {
    PlacedItemId current = id;
    std::size_t guard = 0;
    while (current != 0 && guard <= graph.parent.size()) {
        const auto found = graph.parent.find(current);
        if (found == graph.parent.end()) return false;
        current = found->second;
        if (current == 0) return false;
        if (retired.contains(current)) return true;
        ++guard;
    }
    return false;
}

bool SupportLoss::retireWithBehavior(PlacedItemId id, const Graph&,
                                     const PlacementTerrain& terrain,
                                     const SupportLossOptions& options,
                                     uint64_t operation,
                                     SupportLossResult& result) {
    const PlacedItemRecord* found = placed_.find(id);
    if (!found) return false;
    const PlacedItemRecord record = *found;

    // A construction site owns no completed item yet; there is nothing to
    // drop or break, so retiring its reservation is enough.
    if (record.phase != ConstructionPhase::Complete || record.item == 0) {
        if (!placed_.remove(id)) return false;
        result.retired.push_back(id);
        return true;
    }

    const items::ItemRegistry* registry = placed_.registry();
    const items::ItemDefinition* definition =
        registry ? registry->find(record.definition) : nullptr;
    if (!definition || !definition->valid || !definition->placeable) {
        result.diagnostics.push_back(
            "placed item " + describe(record) +
            " has no valid definition; its record is preserved");
        return false;
    }

    const items::UnsupportedBehavior behavior =
        definition->placeable->unsupported;
    const items::ItemRecord* item = items_.find(record.item);

    if (behavior == items::UnsupportedBehavior::Drop) {
        LooseDropId drop = 0;
        bool created = false;
        if (item && item->location.kind == items::ItemLocationKind::World &&
            item->holder == 0) {
            const LooseDrop* existing =
                drops_.findByOperationSource(operation, id);
            if (existing && existing->item != record.item) existing = nullptr;
            if (!existing) existing = drops_.findByItem(record.item);
            if (existing) {
                drop = existing->id;
            } else {
                LooseDropInit init;
                init.item = record.item;
                init.definition = record.definition;
                init.pose = resolvedPose(record.pose);
                init.operation = operation;
                init.source = id;
                std::string error;
                drop = drops_.create(std::move(init), &error);
                if (drop == 0) {
                    result.ok = false;
                    result.diagnostics.push_back(
                        "placed item " + describe(record) +
                        " could not become a loose drop: " + error);
                    return false;
                }
                created = true;
            }
            if (options.motion == SupportLossMotion::Settle)
                settleDrop(drops_, placed_, terrain, drop,
                           options.max_fall_tiles);
        } else {
            result.diagnostics.push_back(
                "placed item " + describe(record) +
                " has no world item; its record is retired without a drop");
        }

        if (!placed_.remove(id)) {
            if (created) drops_.remove(drop);
            return false;
        }
        result.retired.push_back(id);
        SupportRetirement retirement;
        retirement.placed = id;
        retirement.item = record.item;
        retirement.behavior = behavior;
        retirement.drop = drop;
        result.affected.push_back(retirement);
        if (drop != 0) result.drops.push_back(drop);
        return true;
    }

    if (!placed_.remove(id)) return false;
    bool destroyed = false;
    if (item && item->location.kind == items::ItemLocationKind::World &&
        item->holder == 0) {
        destroyed = items_.removeItem(record.item);
    } else if (item) {
        result.diagnostics.push_back(
            "broken placed item " + describe(record) +
            " was not in the world; its item was left untouched");
    }
    result.retired.push_back(id);
    SupportRetirement retirement;
    retirement.placed = id;
    retirement.item = record.item;
    retirement.behavior = behavior;
    retirement.item_destroyed = destroyed;
    result.affected.push_back(retirement);
    return true;
}

void SupportLoss::cascade(std::set<PlacedItemId>& pending, const Graph& graph,
                          const PlacementTerrain& terrain,
                          const SupportLossOptions& options, uint64_t operation,
                          SupportLossResult& result) {
    std::set<PlacedItemId> retired(result.retired.begin(),
                                   result.retired.end());
    while (!pending.empty()) {
        const PlacedItemId id = *pending.begin();
        pending.erase(pending.begin());
        if (retired.contains(id)) continue;

        const PlacedItemRecord* record = placed_.find(id);
        if (!record) {
            retired.insert(id);
            continue;
        }

        bool lost = ancestorRetired(graph, id, retired);
        if (!lost) {
            const RecordSupport support =
                checkRecordSupport(placed_, terrain, *record);
            if (support.supported) continue;
            if (!unsupportedDecisionKnown(support.failure)) {
                result.diagnostics.push_back(
                    "placed item " + describe(*record) +
                    " support could not be revalidated: " +
                    placementFailureText(support.failure));
                continue;
            }
            lost = true;
        }
        if (!lost) continue;

        if (!retireWithBehavior(id, graph, terrain, options, operation, result))
            continue;
        retired.insert(id);
        enqueueDependents(graph, id, pending);
    }
}

SupportLossResult SupportLoss::removePlaced(PlacedItemId id,
                                            const PlacementTerrain& terrain,
                                            SupportLossOptions options) {
    return removePlaced(std::span{&id, std::size_t(1)}, terrain, options);
}

SupportLossResult SupportLoss::removePlaced(std::span<const PlacedItemId> ids,
                                            const PlacementTerrain& terrain,
                                            SupportLossOptions options) {
    SupportLossResult result;
    result.operation = beginOperation(options);
    const Graph graph = buildGraph();
    std::set<PlacedItemId> roots(ids.begin(), ids.end());
    std::set<PlacedItemId> pending;
    for (PlacedItemId id : roots) {
        enqueueDependents(graph, id, pending);
        if (!placed_.find(id)) continue;
        if (placed_.remove(id)) result.retired.push_back(id);
    }
    cascade(pending, graph, terrain, options, result.operation, result);
    return result;
}

SupportLossResult SupportLoss::loseSupport(PlacedItemId id,
                                           const PlacementTerrain& terrain,
                                           SupportLossOptions options) {
    return loseSupport(std::span{&id, std::size_t(1)}, terrain, options);
}

SupportLossResult SupportLoss::loseSupport(std::span<const PlacedItemId> ids,
                                           const PlacementTerrain& terrain,
                                           SupportLossOptions options) {
    SupportLossResult result;
    result.operation = beginOperation(options);
    const Graph graph = buildGraph();
    std::set<PlacedItemId> roots(ids.begin(), ids.end());
    std::set<PlacedItemId> pending;
    std::set<PlacedItemId> retired;
    for (PlacedItemId id : roots) {
        if (retired.contains(id)) continue;
        if (!placed_.find(id)) continue;
        if (!retireWithBehavior(id, graph, terrain, options, result.operation,
                                result))
            continue;
        retired.insert(id);
        enqueueDependents(graph, id, pending);
    }
    cascade(pending, graph, terrain, options, result.operation, result);
    return result;
}

SupportLossResult SupportLoss::terrainChanged(
    std::span<const WorldCell> changed, const PlacementTerrain& terrain,
    SupportLossOptions options) {
    SupportLossResult result;
    if (changed.empty()) return result;
    result.operation = beginOperation(options);
    const Graph graph = buildGraph();
    std::set<PlacedItemId> pending;
    for (const auto& [id, record] : placed_.recordMap()) {
        if (!record.active() || record.support != 0) continue;
        const items::PlaceableDefinition* definition =
            placed_.placeable(record);
        if (!definition) continue;
        const bool needsSupport =
            std::any_of(definition->support.begin(), definition->support.end(),
                        [](const items::SupportRequirement& requirement) {
                            return requirement.kind != items::SupportKind::None;
                        });
        if (needsSupport) pending.insert(id);
    }
    cascade(pending, graph, terrain, options, result.operation, result);
    return result;
}

bool SupportLoss::settleDrop(LooseDropStore& drops,
                             const PlacedItemStore& placed,
                             const PlacementTerrain& terrain, LooseDropId id,
                             double maxFallTiles) {
    const LooseDrop* drop = drops.find(id);
    if (!drop) return false;
    if (drop->phase == LooseDropPhase::Settled) return true;
    const std::optional<WorldAabb> bounds = drops.worldBounds(*drop);
    if (!bounds) return false;
    if (!std::isfinite(maxFallTiles) || maxFallTiles < 0.0) return false;

    SurfaceTopology topology = drops.topology();
    if (!topology.enabled()) topology = placed.topology();
    const WorldAabb area = *bounds;
    const Vec3d center = area.center();
    int64_t cellX = 0;
    int64_t cellZ = 0;
    if (topology.isSphere()) {
        const TileImage image = topology.canonicalTile(
            int64_t(std::floor(center.x)), int64_t(std::floor(center.z)));
        cellX = image.canonical.x;
        cellZ = image.canonical.z;
    } else {
        cellX = topology.wrap().wrapTile(int64_t(std::floor(center.x)));
        cellZ = topology.wrap().wrapTileZ(int64_t(std::floor(center.z)));
    }

    const double bottom = area.min.y;
    const int64_t start = int64_t(std::floor(bottom - 1e-6));
    const int64_t limit = int64_t(std::floor(std::min(maxFallTiles, 1.0e6)));
    for (int64_t step = 0; step <= limit; ++step) {
        const int64_t cellY = start - step;
        const std::optional<bool> solid = terrain.solidAt(cellX, cellY, cellZ);
        if (!solid) return false;
        if (!*solid) continue;

        FreePose pose = drop->pose;
        pose.position.y += double(cellY + 1) - bottom;
        std::string error;
        if (!drops.settle(id, pose, &error)) return false;
        return true;
    }
    return false;
}

std::size_t SupportLoss::settleDrops(LooseDropStore& drops,
                                     const PlacedItemStore& placed,
                                     const PlacementTerrain& terrain,
                                     double maxFallTiles) {
    std::vector<LooseDropId> ids;
    ids.reserve(drops.recordMap().size());
    for (const auto& [id, drop] : drops.recordMap()) ids.push_back(id);
    std::size_t settled = 0;
    for (LooseDropId id : ids)
        if (settleDrop(drops, placed, terrain, id, maxFallTiles)) ++settled;
    return settled;
}

}  // namespace anym::placeables
