#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "core/geometry.hpp"
#include "world/consts.hpp"
#include "world/tile.hpp"

// BlockVertex::layer for the shared liquid pass. Keep these in sync
// with world_surface.sh and the river displacement in both vertex shaders.
namespace LiquidLayer {
constexpr float Still = -2, River = -3, Current = -4, Lava = -5, LavaFlow = -6;
}

// Integer boundary above the last occupied tile. Body IDs identify generated
// water and are absent for legacy water and local edit summaries.
struct WaterSurface {
    static constexpr int SeaBoundary = SEA_LEVEL_Y + 1;
    int surfaceY = -1;
    uint32_t body = 0;
    uint32_t reach = 0;
    Vec2 flow{0, 0};
    bool edited = false;
    static constexpr uint8_t RestingFill = 223;
    uint8_t topFill = body && !reach ? RestingFill : 255;
    uint8_t riverDepth = 0;  // centerline depth for reach-wide drawdown
    bool gradedRiver = false;

    // A real drop keeps its side. A small stage difference at a mouth
    // belongs to the river ramp, with the standing side held level.
    bool joinsPool(const WaterSurface& pool) const {
        return reach && pool.wet() && !pool.reach &&
               std::abs(height() - pool.height()) <= 1.01f;
    }

    // A lattice corner has the same four contributors in every incident
    // tile, including when the mesh samples it across a chunk boundary.
    template <class Sample>
    std::array<float, 4> riverCorners(
        int x, int z, Sample sample,
        std::array<Vec2, 4>* currents = nullptr) const {
        std::array<float, 4> corners;
        corners.fill(height());
        if (currents) currents->fill(flow);
        if (!reach) return corners;
        std::array<WaterSurface, 9> nearby;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
                nearby[(dz + 1) * 3 + dx + 1] =
                    dx || dz ? sample(x + dx, z + dz) : *this;
        for (int i = 0; i < 4; ++i) {
            float low = height(), high = height(), sum = 0;
            int count = 0;
            const auto center = (1 - (i & 1)) + 2 * (1 - (i >> 1));
            const auto tile = [&](int j) -> const WaterSurface& {
                return nearby[3 * ((i >> 1) + (j >> 1)) + (i & 1) + (j & 1)];
            };
            const auto joins = [&](int j) {
                return tile(j).reach == reach &&
                       tile(j).gradedRiver == gradedRiver;
            };
            Vec2 current{};
            float poolSum = 0;
            int pools = 0;
            for (int j = 0; j < 4; ++j) {
                const auto& s = tile(j);
                if (joinsPool(s) && ((j ^ center) != 3 || joins(center ^ 1) ||
                                     joins(center ^ 2))) {
                    poolSum += s.height();
                    ++pools;
                }
            }
            if (pools) {
                corners[i] = poolSum / pools;
                if (currents) (*currents)[i] = {};
                continue;
            }

            for (int j = 0; j < 4; ++j) {
                if (!joins(j) || ((j ^ center) == 3 && !joins(center ^ 1) &&
                                  !joins(center ^ 2)))
                    continue;
                const float level = tile(j).height();
                low = std::min(low, level);
                high = std::max(high, level);
                current.x += tile(j).flow.x;
                current.y += tile(j).flow.y;
                sum += level;
                ++count;
            }
            if (currents)
                (*currents)[i] = {current.x / count, current.y / count};
            // Two one-block steps can meet diagonally at a bend.
            // Keep terraces exactly level. Only a corner shared by
            // different stages belongs to a ramp. At a dry edge the
            // midpoint keeps a third high tile from lifting the shore.
            if (gradedRiver && high != low && high - low <= 2.01f)
                corners[i] = count < 4 ? (low + high) * .5f : sum / count;
        }
        return corners;
    }

    // Water vertices carry depth in their color alpha through a Reinhard
    // mapping. Six-tile linear saturation hid deep ocean beds overhead while
    // still quantizing shallow banks; DepthEncodeScale = depth at alpha 1/2.
    // Keep the scale in sync with waterDepthMetres in world_surface.sh.
    static constexpr float DepthEncodeScale = 8.f;
    static constexpr uint32_t depthTint(float depth) {
        depth = std::max(depth, 0.f);
        const float encoded = depth / (depth + DepthEncodeScale);
        return 0x00ffffffu |
               (uint32_t(std::clamp(encoded, 0.f, 1.f) * 255.f + .5f) << 24);
    }
    static constexpr float depthFromAlpha(float alpha) {
        return DepthEncodeScale * alpha / std::max(1.f - alpha, 1.f / 255.f);
    }
    // Blue is free on horizontal faces. Reserve zero for sea ripples.
    constexpr uint32_t surfaceTint(float depth) const {
        const bool ocean =
            !reach &&
            (body == 1 || (!body && surfaceY == SeaBoundary && !edited));
        return depthTint(depth) & (ocean ? 0xff00ffffu : 0xffffffffu);
    }
    constexpr float height() const {
        return wet() ? topTile() + topFill / 255.f : float(surfaceY);
    }
    // Instantaneous waterline at a point in the reach. Keep the displacement
    // in sync with river_wave.sh; storage records the mean stage.
    float surfaceRise(float x, float z, float seconds) const {
        if (!reach) return 0;
        constexpr float phase = 0.3926990817f;
        x = std::fmod(x, 16.f) * phase;
        z = std::fmod(z, 16.f) * phase;
        return .045f * std::sin(x + 2 * z - 2.1f * seconds) +
               .022f * std::sin(2 * x - z + 1.4f * seconds);
    }
    uint8_t surfaceFill(float x, float z, float seconds) const {
        return uint8_t(std::clamp(
            std::lround(topFill + 255 * surfaceRise(x, z, seconds)), 1l, 255l));
    }
    constexpr uint8_t fillAt(int y, int groundY) const {
        return fills(y, groundY) ? (y == topTile() ? topFill : 255) : 0;
    }

    // A vertical face is owned by the higher column. The lower water or
    // neighboring solid terrain covers the portion beneath this boundary.
    // A natural shore returns surfaceY (no face); two standing bodies at
    // different levels, a drained neighbor or a river step need one.
    constexpr int dropBottom(WaterSurface neighbor, int neighborGround) const {
        if (!wet()) return surfaceY;
        return std::min(surfaceY,
                        std::max(neighbor.surfaceY, neighborGround + 1));
    }

    // A falling sheet can extend below the upstream bed only where the
    // channel flows over a lip toward lower water.
    constexpr bool fallsToward(WaterSurface neighbor, int dx, int dz) const {
        return reach && neighbor.wet() && surfaceY > neighbor.surfaceY &&
               flow.x * dx + flow.y * dz > .5f;
    }

    constexpr int depth(int groundY) const {
        return wet() ? surfaceY - groundY - 1 : 0;
    }

    static constexpr WaterSurface sea(int groundY) {
        return {groundY < SEA_LEVEL_Y ? SeaBoundary : -1};
    }
    constexpr bool wet() const { return surfaceY > 0; }
    constexpr LiquidType kind() const {
        return wet() ? LiquidType::Water : LiquidType::None;
    }
    constexpr int topTile() const { return wet() ? surfaceY - 1 : -1; }
    constexpr bool fills(int y, int groundY) const {
        return y > groundY && y < surfaceY;
    }
    static constexpr float cellHeight(const Tile& tile) {
        // Older chunks can encode water with a zero level. Preserve their
        // full-cell behavior until finite-volume cells have provenance.
        return tile.liquidLevel ? tile.liquidLevel / 255.f : 1.f;
    }
    bool submerged(float y, int groundY, const Tile* cell = nullptr) const {
        if (cell)
            return !cell->isSolid() && cell->liquid == LiquidType::Water &&
                   y - std::floor(y) < cellHeight(*cell);
        return y >= groundY + 1 && y < height();
    }
};

// A mesh covering one continuous lake surface can follow its waterline
// while adjacent chunks and LOD patches upload at different times.
struct LakeMeshSurface {
    uint32_t body = 0;
    Vec2i tile{};
    float height = 0;
    bool mixed = false;

    void include(WaterSurface water, int x, int z) {
        if (mixed) return;
        if (water.body <= 1 || water.body >= 0x80000000u || water.reach ||
            water.edited ||
            (body && (water.body != body || water.height() != height))) {
            mixed = true;
        } else if (!body) {
            body = water.body;
            tile = {x, z};
            height = water.height();
        }
    }
    float offset(WaterSurface current) const {
        return !mixed && body && current.body == body && !current.reach
                   ? current.height() - height
                   : 0.f;
    }
};
