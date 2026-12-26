#pragma once

#include "items/ground_cover.hpp"
#include "world/editing/world_editor.hpp"
#include "world/lighting/light_sources.hpp"

// Smoke harness. Replace just the enclosure between comparisons, retaining
// the camera, grass, bare soil and stone samples across all three times.
struct DiffuseScene {
    enum { Open, Branch, Cliff, Roof, Shaft, Tunnel, Room, Lamp, Count };
    static constexpr int LastPhase = Count * 3 - 1;
    int placed = -1;
    std::vector<EditRequest> clear;

    bool place(int scene, TilePos origin, ChunkManager& chunks,
               WorldEditor& editor, const IAssets& assets,
               LightSourceRegistry& lights) {
        if (placed == scene) return true;
        const auto [cx, cy, cz] = origin;
        // All columns spanning the fixture must be ready before a bulk edit.
        for (int x = -16; x <= 16; x += 8)
            for (int z = -16; z <= 16; z += 8)
                for (int y : {0, 12, 22})
                    if (!chunks.tileAt(cx + x, cy + y, cz + z)) return false;
        const auto& blocks = assets.getStorage<Block>();
        const auto stone = blocks.get("blocks.limestone").id;
        const auto soil = blocks.get("blocks.loam_topsoil").id;
        const auto wood = blocks.get("blocks.oak_wood").id;
        std::vector<EditRequest> edits;
        auto box = [&](int x0, int y0, int z0, int x1, int y1, int z1,
                       uint8_t id) {
            for (int z = z0; z <= z1; ++z)
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                        edits.push_back(
                            {{cx + x, cy + y, cz + z}, EditMode::Replace, id});
        };
        if (placed < 0) {
            box(-16, 0, -16, 16, 0, 16, soil);
            box(2, 0, -16, 3, 0, 16, stone);
            editor.apply(edits);
            edits.clear();
        }
        if (scene != Lamp) {
            editor.apply(clear);
            // A wall clears cover under its footprint. Restore the sample
            // strips after removal, before building the next enclosure.
            const auto grass = assets.getStorage<GroundCover>()
                                   .get("ground_covers.meadow_grass")
                                   .id;
            for (int x = (cx - 16) / 16; x <= (cx + 16) / 16; ++x)
                for (int z = (cz - 16) / 16; z <= (cz + 16) / 16; ++z) {
                    const ChunkCoord coord{unsigned(x), unsigned(cy / 16),
                                           unsigned(z)};
                    bool updated = false;
                    chunks.withChunkLocked(coord, [&](Chunk& chunk) {
                        for (int lx = 0; lx < 16; ++lx)
                            for (int lz = 0; lz < 16; ++lz) {
                                const int dx = x * 16 + lx - cx,
                                          dz = z * 16 + lz - cz;
                                if (std::abs(dx) > 16 || std::abs(dz) > 16 ||
                                    (dx >= 0 && dx <= 3))
                                    continue;
                                auto& tile = chunk.tiles[lz][cy % 16][lx];
                                if (tile.cover == grass &&
                                    tile.coverDensity() == 15)
                                    continue;
                                tile.setCover(grass, 15);
                                updated = true;
                            }
                    });
                    if (updated) chunks.markModified(coord);
                }
        }
        if (scene == Branch) box(-16, 22, -16, 16, 22, 16, wood);
        if (scene == Cliff) {
            box(-16, 13, -16, 16, 13, 10, stone);
            box(-6, 1, -16, -6, 12, 10, stone);
        }
        if (scene == Roof) box(-16, 4, -16, 16, 4, 16, wood);
        if (scene == Shaft) {
            for (int s : {-2, 2}) {
                box(s, 1, -2, s, 22, 2, stone);
                box(-1, 1, s, 1, 22, s, stone);
            }
        }
        if (scene == Tunnel) {
            box(-2, 1, -2, -2, 5, 13, stone);
            box(2, 1, -2, 2, 5, 9, stone);
            box(-1, 1, -2, 1, 5, -2, stone);
            box(-1, 1, 13, 16, 5, 13, stone);
            box(3, 1, 9, 16, 5, 9, stone);
            box(-1, 5, -1, 1, 5, 12, stone);
            box(2, 5, 10, 16, 5, 12, stone);
        }
        if (scene == Room) {
            box(-6, 6, -6, 6, 6, 6, stone);
            for (int s : {-6, 6}) {
                box(s, 1, -6, s, 5, 6, stone);
                box(-5, 1, s, 5, 5, s, wood);
            }
        }
        if (scene == Lamp) {
            LightSource lamp;
            lamp.owner = LightSource::Owner::Entity;
            lamp.emission.radius = 10;
            lamp.emission.color = {1, .68f, .36f};
            lamp.position = {cx - .5, cy + 3., cz + 3.5};
            lights.add(lamp);
        } else {
            editor.apply(edits);
            clear = std::move(edits);
            for (auto& edit : clear) edit.block = 0;
        }
        placed = scene;
        return true;
    }
};
