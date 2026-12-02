#include "world_preview.hpp"

#include <bx/math.h>

#include <array>
#include <span>

void WorldPreview::setWorld(const World* w) {
    world = w;
    hoveredRegion = nullptr;
    selectedRegion = nullptr;
    dragging = false;
    offsetX = 0;
    offsetY = 0;
    zoom = 1.0f;
    wrapOffset();
    cacheDirty = true;
    terrain_verts.clear();
    river_verts.clear();
    if (!world) return;

    u_min_temp_c.setFloat(world->min_temp_c);
    u_max_temp_c.setFloat(world->max_temp_c);
    u_world_width.setFloat(world->width);
}

void WorldPreview::draw(RenderTarget& target, const UIContext& context) {
    if (!visible || !enabled || !world) return;

    target.drawRect(computedRect, background);
    target.pushClip(computedRect);

    uint64_t ms = context.platform->getTimeMs();

    int timeSinceBuild = ms - lastRebuildTime;

    if (prevWindowSize != context.getWindowSize() && timeSinceBuild > 32) {
        cacheDirty = true;
        wrapOffset();
    }

    prevWindowSize = context.getWindowSize();

    if (cacheDirty && timeSinceBuild > 7) {
        buildCache(target);
        cacheDirty = false;
        lastRebuildTime = ms;
    }

    if (world) {
        float sec = ms / 1000.0f;

        u_time.setFloat(sec);
        u_zoom.setFloat(zoom);

        std::vector<ShaderProperty*> u1{&u_time, &u_zoom, &u_min_temp_c,
                                        &u_max_temp_c, &u_world_width};

        std::array<float, 16> transform;
        float tx = computedRect.x - offsetX + 0.5f * zoom;
        float ty = computedRect.y - offsetY + 0.5f * zoom;

        bx::mtxIdentity(transform.data());
        transform[0] = zoom;  // scale X
        transform[5] = zoom;  // scale Y
        transform[12] = tx;   // translate X
        transform[13] = ty;   // translate Y

        if (!terrain_verts.empty())
            target.drawVertexBuffer(terrainMesh.get(), &preview_shader,
                                    std::move(u1), false, std::move(transform));

        std::vector<ShaderProperty*> u2{&u_time, &u_zoom};

        std::array<float, 16> transform_r;

        bx::mtxIdentity(transform_r.data());
        transform_r[0] = zoom;  // scale X
        transform_r[5] = zoom;  // scale Y
        transform_r[12] = tx;   // translate X
        transform_r[13] = ty;   // translate Y
        if (!river_verts.empty())
            target.drawVertexBuffer(riverMesh.get(), &river_shader,
                                    std::move(u2), false,
                                    std::move(transform_r));
    }

    if (debugHighlight && hoveredRegion) {
        float worldW = float(world->width);

        // determine visible repeats
        float viewL = (offsetX - computedRect.x) / zoom;
        float viewR = viewL + computedRect.width / zoom;

        int repeatMin = int(std::floor(viewL / worldW)) - 1;
        int repeatMax = int(std::floor(viewR / worldW)) + 1;

        for (int k = repeatMin; k <= repeatMax; ++k) {
            float offsetXWorld = k * worldW;

            float sx =
                computedRect.x + (hoveredX + offsetXWorld) * zoom - offsetX;
            float sy = computedRect.y + hoveredY * zoom - offsetY;

            Rect r;
            r.x = sx;
            r.y = sy;
            r.width = zoom;
            r.height = zoom;

            target.drawRect(r, {255, 0, 0, 80});
        }
    }

    if (debugHighlight && selectedRegion) {
        float worldW = float(world->width);

        // determine visible repeats
        float viewL = (offsetX - computedRect.x) / zoom;
        float viewR = viewL + computedRect.width / zoom;

        int repeatMin = int(std::floor(viewL / worldW)) - 1;
        int repeatMax = int(std::floor(viewR / worldW)) + 1;

        for (int k = repeatMin; k <= repeatMax; ++k) {
            float offsetXWorld = k * worldW;

            float sx =
                computedRect.x + (selectedX + offsetXWorld) * zoom - offsetX;
            float sy = computedRect.y + selectedY * zoom - offsetY;

            Rect r;
            r.x = sx;
            r.y = sy;
            r.width = zoom;
            r.height = zoom;

            target.drawRect(r, {0, 255, 0, 80});
        }
    }

    target.popClip();
}

bool WorldPreview::handleInput(const InputEvent& e, const UIContext& context) {
    if (!enabled || !visible) return false;

    if (e.type == InputEvent::MouseClick && e.pressed) {
        if (!contains(e.x, e.y)) return false;

        if (e.button == InputEvent::MouseButton::LEFT_BUTTON) {
            if (hoveredRegion && selectedRegion != hoveredRegion) {
                selectedRegion = hoveredRegion;
                selectedX = hoveredX;
                selectedY = hoveredY;
                onRegionSelected.emit(*selectedRegion);
            }
            dragging = true;
            lastMouseX = e.x;
            lastMouseY = e.y;
            return true;
        }
    }

    if (e.type == InputEvent::MouseClick && !e.pressed) {
        dragging = false;
    }

    if (e.type == InputEvent::MouseMove && dragging) {
        int dx = e.x - lastMouseX;
        int dy = e.y - lastMouseY;

        offsetX -= dx;
        offsetY -= dy;

        lastMouseX = e.x;
        lastMouseY = e.y;

        wrapOffset();

        cacheDirty = true;
        return true;
    }
    if (e.type == InputEvent::MouseWheel && contains(e.x, e.y)) {
        float oldZoom = zoom;

        zoom += e.delta * 0.5f;
        zoom = std::clamp(zoom, minZoom, maxZoom);

        // зум к курсору
        float mx = e.x - computedRect.x;
        float my = e.y - computedRect.y;

        offsetX = (offsetX + mx) * (zoom / oldZoom) - mx;
        offsetY = (offsetY + my) * (zoom / oldZoom) - my;

        wrapOffset();

        cacheDirty = true;
        return true;
    }

    if (e.type == InputEvent::MouseMove && contains(e.x, e.y)) {
        if (!world) return false;
        wp = screenToWorld(e.x, e.y);

        int gx = (int)std::floor(wp.x);
        int gy = (int)std::floor(wp.y);

        gx %= world->width;
        if (gx < 0) gx += world->width;

        if (gy >= 0 && gy < world->height) {
            if (gx != hoveredX || gy != hoveredY) {
                hoveredX = gx;
                hoveredY = gy;

                hoveredRegion = &world->regions[gy * world->width + gx];

                onRegionHovered.emit(*hoveredRegion);
            }
        } else {
            hoveredX = hoveredY = -1;
            hoveredRegion = nullptr;
        }
    }

    return false;
}

void WorldPreview::wrapOffset() {
    if (!world) return;
    float worldPixelW = world->width * zoom;
    // fmod keeps offsetX in [0, worldPixelW)
    offsetX = std::fmod(offsetX, worldPixelW);
    if (offsetX < 0) offsetX += worldPixelW;
}

void WorldPreview::buildCache(RenderTarget& target) {
    if (!world || world->previewWater.size() != world->regions.size()) return;

    const float scale = zoom;

    terrain_verts.resize(0);
    terrain_indices.resize(0);

    const float margin = 2.0f;
    const float viewL = (offsetX - computedRect.x) / scale - margin;
    const float viewT = (offsetY - computedRect.y) / scale - margin;
    const float viewR = viewL + computedRect.width / scale + margin * 2.0f;
    const float viewB = viewT + computedRect.height / scale + margin * 2.0f;

    int w = world->width;
    int h = world->height;

    const int step = zoom > 15.f   ? 1
                     : zoom > 10.f ? 2
                     : zoom > 5.f  ? 3
                     : zoom > 3.5f ? 4
                     : zoom > 2.f  ? 5
                     : zoom > 1.f  ? 6
                                   : 7;
    const int cols = (w + step - 1) / step;
    const int rows = (h + step - 1) / step;
    const auto regionAt = [&](int x, int z) -> const Region& {
        return world
            ->regions[std::clamp(z, 0, h - 1) * w + WorldWrap::mod(x, w)];
    };
    const auto isWater = [&](int x, int z) {
        const int x0 = (x % cols) * step;
        const int z0 = std::min(z, rows - 1) * step;
        int wet = 0;
        const int x1 = std::min(x0 + step, w), z1 = std::min(z0 + step, h);
        for (int row = z0; row < z1; ++row)
            for (int col = x0; col < x1; ++col)
                wet += world->previewWater[row * w + col];
        return wet * 2 >= (x1 - x0) * (z1 - z0);
    };
    const auto polygon = [&](std::span<const Vec2> points, float imageX,
                             bool water) {
        const auto base = uint32_t(terrain_verts.size());
        for (const auto& point : points) {
            const int x = int(std::floor(point.x)),
                      z = int(std::floor(point.y));
            const auto& region = regionAt(x, z);
            const float fx = point.x - x, fz = point.y - z;
            const float diagonal = regionAt(x + 1, z + 1).height;
            const float height =
                fx > fz
                    ? (1 - fx) * region.height +
                          (fx - fz) * regionAt(x + 1, z).height + fz * diagonal
                    : (1 - fz) * region.height +
                          (fz - fx) * regionAt(x, z + 1).height + fx * diagonal;
            const int biome = region.land == LandType::DEPRESSION         ? -255
                              : region.hasFeature(FeatureMask::ICE_SHEET) ? 250
                              : region.hasFeature(FeatureMask::SEA_ICE)   ? 220
                              : region.hasFeature(FeatureMask::DESERT_DUNES)
                                  ? 100
                                  : 0;
            const float temperature =
                std::clamp((region.temperature_c - world->min_temp_c) /
                               (world->max_temp_c - world->min_temp_c),
                           0.f, 1.f);
            const float worldX = point.x + imageX;
            terrain_verts.emplace_back(
                worldX, point.y, 0, worldX, point.y, biome / 255.f,
                uint8_t(region.humidity * 255.f) / 255.f,
                uint8_t(temperature * 255.f) / 255.f,
                water ? std::min(height, .499f) : std::max(height, .5f));
        }
        for (uint32_t i = 1; i + 1 < points.size(); ++i)
            terrain_indices.insert(terrain_indices.end(),
                                   {base, base + i, base + i + 1});
    };

    // March only cells intersecting the viewport, independently for each
    // visible image of the cylindrical map. Match vertices at the X seam
    // even when the selected grid step doesn't divide the world width.
    const int firstZ = std::max(0, int(std::floor(viewT / step)));
    const int endZ = std::min(rows, int(std::ceil(viewB / step)));
    for (int image = int(std::floor(viewL / w));
         image <= int(std::floor(viewR / w)); ++image) {
        const float imageX = float(image) * w;
        const int firstX =
            std::max(0, int(std::floor((viewL - imageX) / step)));
        const int endX =
            std::min(cols, int(std::ceil((viewR - imageX) / step)));
        if (endX <= firstX || endZ <= firstZ) continue;
        const int pitch = endX - firstX + 1;
        std::vector<uint8_t> water((endZ - firstZ + 1) * pitch);
        for (int z = firstZ; z <= endZ; ++z)
            for (int x = firstX; x <= endX; ++x)
                water[(z - firstZ) * pitch + x - firstX] = isWater(x, z);

        for (int z = firstZ; z < endZ; ++z)
            for (int x = firstX; x < endX; ++x) {
                const int i = (z - firstZ) * pitch + x - firstX;
                const std::array<bool, 4> wet{
                    bool(water[i]), bool(water[i + 1]),
                    bool(water[i + pitch + 1]), bool(water[i + pitch])};
                const float x0 = float(x * step), z0 = float(z * step);
                const float x1 = float(std::min((x + 1) * step, w));
                const float z1 = float(std::min((z + 1) * step, h));
                const std::array<Vec2, 4> corners{
                    {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}}};
                const std::array<Vec2, 4> mids{{{(x0 + x1) / 2, z0},
                                                {x1, (z0 + z1) / 2},
                                                {(x0 + x1) / 2, z1},
                                                {x0, (z0 + z1) / 2}}};
                for (const bool fillWater : {true, false}) {
                    const bool saddle = wet[0] == wet[2] && wet[1] == wet[3] &&
                                        wet[0] != wet[1];
                    std::array<Vec2, 6> points;
                    size_t count = 0;
                    for (int k = 0; k < 4; ++k) {
                        if (fillWater && saddle) {
                            if (wet[k]) {
                                const std::array triangle{corners[k], mids[k],
                                                          mids[(k + 3) % 4]};
                                polygon(triangle, imageX, true);
                            }
                        } else {
                            if (wet[k] == fillWater)
                                points[count++] = corners[k];
                            if (wet[k] != wet[(k + 1) % 4])
                                points[count++] = mids[k];
                        }
                    }
                    if (count >= 3)
                        polygon(std::span(points).first(count), imageX,
                                fillWater);
                }
            }
    }

    river_verts.clear();
    river_indices.clear();
    if (zoom > 4.0f && !world->riverMesh.chunks.empty()) {
        const RiverMesh& rm = world->riverMesh;

        int minCX = int(std::floor(viewL / rm.chunk_size.x)) - 1;
        int maxCX = int(std::floor(viewR / rm.chunk_size.x)) + 1;

        int minCY = int(std::floor(viewT / rm.chunk_size.y)) - 1;
        int maxCY = int(std::floor(viewB / rm.chunk_size.y)) + 1;

        minCY = std::max(0, minCY);
        maxCY = std::min(rm.chunks_y - 1, maxCY);

        auto wrapChunkX = [&](int cx) {
            int m = cx % rm.chunks_x;
            if (m < 0) m += rm.chunks_x;
            return m;
        };

        auto chunkWorldRect = [&](int cx, int cy) {
            int tileIndex = int(std::floor(float(cx) / float(rm.chunks_x)));
            float worldOffsetX = float(tileIndex) * w;
            int wrappedCX = ((cx % rm.chunks_x) + rm.chunks_x) % rm.chunks_x;

            return Rect{float(wrappedCX * rm.chunk_size.x) + worldOffsetX,
                        float(cy * rm.chunk_size.y), float(rm.chunk_size.x),
                        float(rm.chunk_size.y)};
        };

        size_t approxChunkCount = (maxCX - minCX + 1) * (maxCY - minCY + 1);
        river_verts.reserve(approxChunkCount * 256);
        river_indices.reserve(approxChunkCount * 384);

        for (int cy = minCY; cy <= maxCY; ++cy) {
            for (int cx = minCX; cx <= maxCX; ++cx) {
                int wrappedCX = wrapChunkX(cx);

                const RiverChunk& chunk = rm.getChunk(wrappedCX, cy);

                if (chunk.vertices.empty()) {
                    continue;
                }

                int tileIndex = int(std::floor(float(cx) / float(rm.chunks_x)));
                float offsetXWorld = float(tileIndex) * w;

                // chunk-level culling (важно)
                Rect cb = chunkWorldRect(cx, cy);
                if (cb.x > viewR || cb.x + cb.width < viewL || cb.y > viewB ||
                    cb.y + cb.height < viewT)
                    continue;
                for (size_t t = 0; t + 2 < chunk.vertices.size(); t += 3) {
                    const auto& a = chunk.vertices[t + 0];
                    const auto& b = chunk.vertices[t + 1];
                    const auto& c = chunk.vertices[t + 2];

                    float ax = a.x + offsetXWorld;
                    float bx = b.x + offsetXWorld;
                    float cx = c.x + offsetXWorld;

                    float txMin = std::min(std::min(ax, bx), cx);
                    float txMax = std::max(std::max(ax, bx), cx);
                    float tyMin = std::min(std::min(a.y, b.y), c.y);
                    float tyMax = std::max(std::max(a.y, b.y), c.y);

                    if (txMax < viewL || txMin > viewR || tyMax < viewT ||
                        tyMin > viewB)
                        continue;

                    uint32_t baseIndex = (uint32_t)river_verts.size();

                    river_verts.push_back({ax, a.y, a.z, ax, a.y, a.placeholder,
                                           a.flow, a.side, a.height});

                    river_verts.push_back({bx, b.y, b.z, bx, b.y, b.placeholder,
                                           b.flow, b.side, b.height});

                    river_verts.push_back({cx, c.y, c.z, cx, c.y, c.placeholder,
                                           c.flow, c.side, c.height});

                    river_indices.push_back(baseIndex + 0);
                    river_indices.push_back(baseIndex + 1);
                    river_indices.push_back(baseIndex + 2);
                }
            }
        }
    }

    if (!terrain_verts.empty()) {
        terrainMesh.update(terrain_verts.data(), terrain_verts.size(),
                           terrain_indices.data(), terrain_indices.size());
    }
    if (!river_verts.empty()) {
        riverMesh.update(river_verts.data(), river_verts.size(),
                         river_indices.data(), river_indices.size());
    }
}

WorldPreview::~WorldPreview() {}

WorldPreview::WorldPreview(const UIContext& context) {
    terrainMesh.initDynamic<TerrainVertex>(context.renderer, 2048, 2048 * 3);
    riverMesh.initDynamic<RiverVertex>(context.renderer, 1024, 1024 * 3);
    u_zoom.initFloat("u_zoom", zoom);
    u_time.initFloat("u_time", context.platform->getTimeMs() / 1000.0f);
    u_min_temp_c.initFloat("u_min_temp_c", 0);
    u_max_temp_c.initFloat("u_max_temp_c", 0);
    u_world_width.initFloat("u_world_width", 0);

    terrain_verts.reserve(10000);
    terrain_indices.reserve(15000);

    river_verts.reserve(1000);
    river_indices.reserve(500);
}

Vec2 WorldPreview::screenToWorld(int mx, int my) const {
    float x = (mx - computedRect.x + offsetX) / zoom;
    float y = (my - computedRect.y + offsetY) / zoom;

    float worldW = float(world->width);

    // wrap X into [0, worldW)
    x = std::fmod(x, worldW);
    if (x < 0) x += worldW;

    return {x, y};
}

std::optional<const Region*> WorldPreview::getSelectedRegion() {
    if (!selectedRegion) return std::nullopt;
    return selectedRegion;
}
