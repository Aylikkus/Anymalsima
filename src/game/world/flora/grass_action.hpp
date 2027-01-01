#pragma once
#include "items/item_store.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/flora/grass.hpp"

namespace grass {
enum class Action { Cut, Uproot, Sow };

// A durable developer inventory until the walk probe has a character.
inline uint64_t inventory(anym::items::ItemStore& store) {
    constexpr uint64_t Owner = 0x4752415353;
    for (const auto& inv : store.snapshot().inventories)
        if (inv.owner == Owner) return inv.id;
    return store.createInventory(Owner, 10000);
}

// Called with the supporting chunk locked, after headroom and sky checks.
// Complete the fallible item transfer before changing the tile and roots.
inline std::optional<ForageYield> apply(
    Action action, TilePos p, ShapedTile& target, uint8_t suitableCover,
    const FloraSpeciesTable& table, const World& world, TerrainEdits& edits,
    double day, anym::items::ItemStore& store, uint64_t inventory,
    int quality) {
    auto cell = target;
    const auto snapshot = edits.snapshot();
    auto old = snapshot->grassAt(p);
    bool sow = action == Action::Sow;
    if (sow) {
        if (cell.tile.cover || !suitableCover) return {};
        auto density = soil_quality::coverDensity(quality);
        if (!density) return {};
        cell.tile.setCover(suitableCover, density);
    }
    auto patch = at(table, world, p.x, p.y, p.z, cell.tile, sow ? nullptr : old,
                    day, quality);
    if (!patch.rule || !floraSupportHeight(patch.rule->site, cell, .5f, .5f))
        return {};
    const auto& g = patch.rule->recipe;
    Event event{State::Cut,      patch.rule->site.id,      cell.tile.block_id,
                cell.tile.cover, cell.tile.coverDensity(), day};
    ForageYield yield;
    if (sow) {
        uint64_t seed = 0;
        for (auto id : store.inventoryEntries(inventory)) {
            const auto* item = store.find(id);
            if (item && item->definition == g.seed && !item->reservation) {
                seed = id;
                break;
            }
        }
        if (!seed || !store.consumeItem(seed, 1)) return {};
        event.state = State::Planted;
        yield = {g.seed, -1};
    } else {
        if (action == Action::Uproot) {
            event.state = State::Cleared;
            if (patch.growth >= g.minimum) yield = {g.seed, 1};
        } else {
            if (patch.growth < g.minimum) return {};
            if (old && (old->state == State::Planted ||
                        old->state == State::PlantedCut))
                event.state = State::PlantedCut;
            yield = {g.item, int(std::round(g.yield.sample(patch.biomass /
                                                           g.tallForm.max)))};
        }
        if (yield.count) {
            auto id = store.createItem(yield.item, yield.count);
            if (!id) return {};
            if (!store.moveToInventory(id, inventory)) {
                store.removeItem(id);
                return {};
            }
        }
        if (event.state == State::Cleared) cell.tile.clearCover();
    }
    target = cell;
    edits.setGrass(p, event);
    return yield;
}
}  // namespace grass
