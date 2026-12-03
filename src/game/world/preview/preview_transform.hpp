#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "core/geometry.hpp"
#include "world/world_wrap.hpp"

// One CPU projection shared by preview drawing, hover and click handling.
//
// Coordinates are horizontal map units in X/Z. Y is elevation and never takes
// part. The unit is chosen by the caller: the world overview uses region
// columns, the closer maps use terrain tiles. `centerX`/`centerZ` stay
// unwrapped so regional navigation can cross the world seams; callers
// canonicalise positions for storage and lookup with WorldWrap.
//
// A unit square [x, x + 1) x [z, z + 1) covers one column. Pixel edges are
// half-open: right and bottom edges are exclusive.
class PreviewTransform {
   public:
    // Fits a whole `mapWidth x mapHeight` world inside `panel`, leaving at
    // least `margin` logical pixels on every side, then centres the result.
    static PreviewTransform fitWorld(Rect panel, float margin, double mapWidth,
                                     double mapHeight) {
        PreviewTransform result;
        result.mapWidth = mapWidth;
        result.mapHeight = mapHeight;

        const double availableWidth = double(panel.width) - 2.0 * margin;
        const double availableHeight = double(panel.height) - 2.0 * margin;
        if (mapWidth <= 0.0 || mapHeight <= 0.0 || availableWidth <= 0.0 ||
            availableHeight <= 0.0)
            return result;

        result.scale =
            std::min(availableWidth / mapWidth, availableHeight / mapHeight);
        if (!(result.scale > 0.0)) return result;

        const double width = mapWidth * result.scale;
        const double height = mapHeight * result.scale;
        result.mapRect = {
            float(double(panel.x) + (double(panel.width) - width) * 0.5),
            float(double(panel.y) + (double(panel.height) - height) * 0.5),
            float(width), float(height)};
        result.originPx = double(result.mapRect.x);
        result.originPz = double(result.mapRect.y);
        result.centerUnitX = mapWidth * 0.5;
        result.centerUnitZ = mapHeight * 0.5;
        return result;
    }

    // A view centred on an unwrapped map coordinate. The panel is the actual
    // draw and hit-test rectangle; the map may extend beyond every edge.
    static PreviewTransform centered(Rect panel, double centerX, double centerZ,
                                     double pixelsPerUnit, double mapWidth,
                                     double mapHeight) {
        PreviewTransform result;
        result.fit = false;
        result.mapRect = panel;
        result.mapWidth = mapWidth;
        result.mapHeight = mapHeight;
        result.centerUnitX = centerX;
        result.centerUnitZ = centerZ;
        if (!(pixelsPerUnit > 0.0)) return result;

        result.scale = pixelsPerUnit;
        result.originPx = double(panel.x) + double(panel.width) * 0.5 -
                          centerX * pixelsPerUnit;
        result.originPz = double(panel.y) + double(panel.height) * 0.5 -
                          centerZ * pixelsPerUnit;
        return result;
    }

    // The fitted world rectangle (overview), the clipped panel (regional) or
    // the fitted square inside the panel (site). Right and bottom edges are
    // exclusive for hit testing and drawing.
    const Rect& drawRect() const { return mapRect; }

    // Narrows drawing and hit testing to a rectangle while keeping the same
    // world origin and scale. The fixed site footprint uses this to leave
    // letterboxed margins outside the square untouchable.
    PreviewTransform withClip(Rect clip) const {
        PreviewTransform result = *this;
        result.mapRect = clip;
        return result;
    }
    double pixelsPerUnit() const { return scale; }
    bool valid() const { return scale > 0.0; }
    bool fitted() const { return fit; }

    double originX() const { return originPx; }
    double originZ() const { return originPz; }
    double centerX() const { return centerUnitX; }
    double centerZ() const { return centerUnitZ; }

    // Maps an unwrapped map coordinate to drawable pixels.
    Vec2 toScreen(double x, double z) const {
        return {float(originPx + x * scale), float(originPz + z * scale)};
    }

    // Screen rectangle of a unit-square footprint.
    Rect toScreenRect(double x, double z, double width = 1.0,
                      double height = 1.0) const {
        return {float(originPx + x * scale), float(originPz + z * scale),
                float(width * scale), float(height * scale)};
    }

    // True when the pixel lies inside the actual draw rectangle. The right
    // and bottom edges are exclusive, matching the usual half-open pixel
    // ranges.
    bool contains(float x, float y) const {
        if (!valid()) return false;
        return x >= mapRect.x && x < mapRect.x + mapRect.width &&
               y >= mapRect.y && y < mapRect.y + mapRect.height;
    }

    // Unwrapped unit column under the pointer, floored. Returns nullopt for a
    // margin click, a point outside the panel, or a degenerate projection.
    std::optional<Vec2i> unitAt(float x, float y) const {
        if (!contains(x, y)) return std::nullopt;
        const double u = std::floor((double(x) - originPx) / scale);
        const double v = std::floor((double(y) - originPz) / scale);
        constexpr double minIndex = double(std::numeric_limits<int>::min());
        constexpr double maxIndex = double(std::numeric_limits<int>::max());
        if (u < minIndex || u > maxIndex || v < minIndex || v > maxIndex)
            return std::nullopt;
        return Vec2i{int(u), int(v)};
    }

    // Canonicalises an unwrapped column for lookup or storage. A positive
    // period wraps that axis; a zero period keeps it bounded to the map and
    // rejects a point outside.
    std::optional<Vec2i> canonicalUnitAt(float x, float y, int64_t periodX,
                                         int64_t periodZ) const {
        const auto unit = unitAt(x, y);
        if (!unit) return std::nullopt;

        int64_t cx = unit->x;
        int64_t cz = unit->y;
        if (periodX > 0) {
            cx = WorldWrap::mod(cx, periodX);
        } else if (double(cx) < 0.0 || double(cx) >= mapWidth) {
            return std::nullopt;
        }
        if (periodZ > 0) {
            cz = WorldWrap::mod(cz, periodZ);
        } else if (double(cz) < 0.0 || double(cz) >= mapHeight) {
            return std::nullopt;
        }
        return Vec2i{int(cx), int(cz)};
    }

    // Canonical region column for an overview in region units.
    std::optional<Vec2i> canonicalRegionAt(float x, float y,
                                           const WorldWrap& wrap) const {
        return canonicalUnitAt(x, y, wrap.regions(),
                               wrap.wrapsZ() ? wrap.regionsZ() : 0);
    }

    // Canonical terrain tile column for the closer views in tile units.
    std::optional<Vec2i> canonicalTileAt(float x, float y,
                                         const WorldWrap& wrap) const {
        return canonicalUnitAt(x, y, wrap.tiles,
                               wrap.wrapsZ() ? wrap.depth : 0);
    }

   private:
    Rect mapRect{};
    double originPx = 0.0;
    double originPz = 0.0;
    double centerUnitX = 0.0;
    double centerUnitZ = 0.0;
    double scale = 0.0;
    double mapWidth = 0.0;
    double mapHeight = 0.0;
    bool fit = true;
};
