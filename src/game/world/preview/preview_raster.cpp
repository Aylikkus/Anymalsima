#include "world/preview/preview_raster.hpp"

#include <BS_thread_pool.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "core/measurement.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/preview/preview_trees.hpp"
#include "world/topology/surface_topology.hpp"

namespace preview_raster {
namespace {

int clampByte(double value) {
    return std::clamp(int(std::lround(value)), 0, 255);
}

Color mix(const Color& a, const Color& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {clampByte(a.r + (b.r - a.r) * t), clampByte(a.g + (b.g - a.g) * t),
            clampByte(a.b + (b.b - a.b) * t), clampByte(255)};
}

float smoothstep(float edge0, float edge1, float x) {
    if (edge0 == edge1) return x < edge0 ? 0.0f : 1.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool cellHas(const PreviewCell& cell, FeatureMask feature) {
    return cell.hasFeature(feature);
}

bool landIce(const PreviewCell& cell) {
    return (cell.snowDepth < 0.f || cell.wet()) &&
           cellHas(cell, FeatureMask::ICE_SHEET);
}

bool isIce(const PreviewCell& cell) {
    return landIce(cell) || cellHas(cell, FeatureMask::SEA_ICE);
}

float frozenWaterCover(const PreviewCell& cell) {
    if (!cell.wet()) return 0.f;
    if (cell.snowDepth >= 0.f) return float(isIce(cell));
    return cell.temperatureC < .5f ? smoothstep(1.f, -6.f, cell.temperatureC)
                                   : 0.f;
}

bool frameCancelled(const Request& request) {
    return request.cancelled && request.cancelled();
}

}  // namespace

SurfaceFamily classifySurface(const PreviewCell& cell) {
    if (landIce(cell)) return SurfaceFamily::IceSheet;
    if (cellHas(cell, FeatureMask::SEA_ICE)) return SurfaceFamily::SeaIce;

    if (cell.wet()) {
        if (cell.land == int8_t(LandType::DEEP_WATER) || cell.height < 0.34f)
            return SurfaceFamily::DeepWater;
        if (cell.land == int8_t(LandType::SHORE))
            return SurfaceFamily::ShallowWater;
        return SurfaceFamily::Water;
    }

    if (cell.land == int8_t(LandType::DEPRESSION))
        return SurfaceFamily::DryBasin;
    if (cellHas(cell, FeatureMask::DESERT_DUNES) ||
        cellHas(cell, FeatureMask::SALT_FLATS))
        return SurfaceFamily::Sand;
    if (cell.land == int8_t(LandType::PEAK) || cell.height >= 0.86f)
        return SurfaceFamily::Peak;
    if (cell.land == int8_t(LandType::MOUNTAINS) || cell.height >= 0.72f)
        return SurfaceFamily::Rock;

    switch (VegetationType(cell.vegetation)) {
        case VegetationType::GRASS:
            return SurfaceFamily::Grass;
        case VegetationType::SHRUB:
            return SurfaceFamily::Shrub;
        case VegetationType::FOREST:
            return SurfaceFamily::Forest;
        case VegetationType::RAINFOREST:
            return SurfaceFamily::Rainforest;
        case VegetationType::NONE:
            break;
    }
    if (cell.height >= 0.62f) return SurfaceFamily::Rock;
    return SurfaceFamily::Soil;
}

Color waterColor(int depthMetres) {
    if (depthMetres <= 2) return {55, 112, 170, 255};
    if (depthMetres <= 24) return {32, 71, 128, 255};
    return {20, 40, 82, 255};
}

Color surfaceColor(SurfaceFamily family, float reliefTone) {
    Color color{};
    switch (family) {
        case SurfaceFamily::DeepWater:
            color = {20, 40, 82, 255};
            break;
        case SurfaceFamily::Water:
            color = {32, 71, 128, 255};
            break;
        case SurfaceFamily::ShallowWater:
            color = {55, 112, 170, 255};
            break;
        case SurfaceFamily::IceSheet:
            color = {205, 219, 230, 255};
            break;
        case SurfaceFamily::SeaIce:
            color = {170, 196, 208, 255};
            break;
        case SurfaceFamily::DryBasin:
            color = {150, 116, 74, 255};
            break;
        case SurfaceFamily::Sand:
            color = {214, 193, 138, 255};
            break;
        case SurfaceFamily::Soil:
            color = {108, 99, 79, 255};
            break;
        case SurfaceFamily::Rock:
            color = {124, 124, 124, 255};
            break;
        case SurfaceFamily::Peak:
            color = {224, 234, 242, 255};
            break;
        case SurfaceFamily::Snow:
            color = {228, 236, 243, 255};
            break;
        case SurfaceFamily::Grass:
            color = {75, 138, 64, 255};
            break;
        case SurfaceFamily::Shrub:
            color = {94, 108, 58, 255};
            break;
        case SurfaceFamily::Forest:
            color = {46, 96, 48, 255};
            break;
        case SurfaceFamily::Rainforest:
            color = {27, 148, 56, 255};
            break;
    }

    if (family == SurfaceFamily::DeepWater || family == SurfaceFamily::Water ||
        family == SurfaceFamily::ShallowWater ||
        family == SurfaceFamily::IceSheet || family == SurfaceFamily::SeaIce)
        return color;

    // Three discrete relief tones from the neighbouring region heights. The
    // slope-to-relief idea was inspired by _getSlopeSegments in Ryan L. Guy's
    // FantasyMapGenerator (revision 8539eab); this is an independent
    // implementation and no upstream code is copied. See THIRD-PARTY-NOTICES.
    const int step = reliefTone < -0.35f ? -8 : reliefTone > 0.35f ? 8 : 0;
    return {std::clamp(color.r + step, 0, 255),
            std::clamp(color.g + step, 0, 255),
            std::clamp(color.b + step, 0, 255), 255};
}

float snowCover(const PreviewCell& cell) {
    if (cell.wet()) return 0.0f;
    if (cell.snowDepth >= 0.f) return smoothstep(.025f, .50f, cell.snowDepth);
    // Settled snow follows annual temperature alone; humidity and elevation
    // are already folded into the generated temperature. A cold basin turns
    // white like the rest of the cold ground.
    return smoothstep(3.0f, -10.0f, cell.temperatureC);
}

Color applySnow(const Color& base, const PreviewCell& cell) {
    const float cover = snowCover(cell);
    if (cover <= 0.01f) return base;
    return mix(base, {228, 236, 243, 255}, cover * 0.85f);
}

TileSample atlasTileSample(const World& world, int x, int z) {
    TileSample sample;
    if (!world.hydrology) {
        sample.resolved = false;
        return sample;
    }
    if (world.isSphere() && world.hydrology->needsLocalGround(x, z)) {
        // A full water query can populate a survey midway through painting
        // other rows. Only sample the bed and use the same published masks
        // as every other atlas pixel.
        sample.groundY = world.hydrology->sampleGround(x, z);
    } else {
        const int rx = x / WorldWrap::RegionSize;
        const int rz = z / WorldWrap::RegionSize;
        sample.groundY =
            world.regions[size_t(rz) * world.width + rx].land_height_m;
    }
    const auto water = world.hydrology->previewWaterAt(x, z, sample.groundY,
                                                       false, &sample.resolved);
    sample.wet = water.wet();
    sample.waterSurfaceY = water.surfaceY;
    return sample;
}

AtlasDetail atlasDetail(int regionsX, int regionsZ, int pixelWidth,
                        int pixelHeight, bool provisional) {
    AtlasDetail detail;
    const int longest = std::max(regionsX, regionsZ);
    if (longest <= 0 || longest > 512) return detail;

    // A pocket world shown at several pixels per region would otherwise read
    // as a mosaic of 128-tile squares. Interpolate the reduced cells for both
    // the provisional stages and the finished atlas.
    detail.smoothSurface = true;
    if (provisional) return detail;

    // The finished small-world atlas spends its extra samples on every region
    // that touches water, not on a scan-order allowance that can run out
    // before the lower half of an enlarged pocket frame.
    detail.refineBoundaries = true;
    const long long pixels = std::max(1, pixelWidth) * std::max(1, pixelHeight);
    detail.maxRefinedPixels =
        int(std::min<long long>(pixels, std::numeric_limits<int>::max()));
    return detail;
}

// Brown basin paint is reserved for regions the generator classes as
// DEPRESSION. Sub-sea lake banks and other elevation land types keep their
// normal terrain palette while actual water is drawn over the wet footprint.
bool isDepressionCell(const PreviewCell& cell) {
    return cell.land == int8_t(LandType::DEPRESSION);
}

Color bankInk(bool wet, SurfaceFamily family) {
    if (wet) return {14, 32, 54, 255};
    if (family == SurfaceFamily::DryBasin) return {74, 57, 43, 255};
    return {32, 46, 44, 255};
}

Color illustratedLand(const PreviewCell& cell, float relief, bool depression) {
    const float grass = smoothstep(.14f, .60f, cell.humidity) *
                        (1.f - smoothstep(.66f, .86f, cell.height)) *
                        (depression ? .16f : 1.f);
    const auto earth = depression
                           ? mix({118, 96, 72, 255}, {96, 80, 62, 255},
                                 smoothstep(.15f, .60f, cell.height))
                           : mix({191, 159, 110, 255}, {145, 132, 112, 255},
                                 smoothstep(.55f, .82f, cell.height));
    auto color = mix(earth, {119, 147, 88, 255}, grass);

    // Snow is climate (temperature alone); the ice-sheet flag adds
    // permanent cover. A region may carry both sea ice and a land
    // ice sheet; the ice sheet still wins. Both land snow and ice read white,
    // and the relief tone is applied afterwards so ridges, rims and contour
    // lines stay visible through the cover instead of flattening into a blank
    // patch.
    float cover = snowCover(cell);
    if (landIce(cell)) cover = std::max(cover, .94f);
    if (cover > .01f) color = mix(color, {232, 240, 245, 255}, cover);
    const Color lit = cover > .5f  ? Color{246, 248, 249, 255}
                      : depression ? Color{150, 124, 92, 255}
                                   : Color{228, 205, 160, 255};
    const Color shade = cover > .5f  ? Color{176, 191, 202, 255}
                        : depression ? Color{58, 45, 35, 255}
                                     : Color{66, 87, 72, 255};
    color = mix(color, relief > 0.f ? lit : shade,
                std::abs(relief) * (depression ? .40f : .24f));
    return color;
}

// ---------------------------------------------------------------------------
// Atlas symbols
// ---------------------------------------------------------------------------

struct Projection {
    const Request& request;
    int width = 0;
    int height = 0;
    double spanX = 1.0;
    double spanZ = 1.0;
    double pixelsPerRegionX = 1.0;
    double pixelsPerRegionZ = 1.0;
    double pixelsPerTileX = 1.0;
    double pixelsPerTileZ = 1.0;

    Projection(const Request& value, int pixelWidth, int pixelHeight)
        : request(value), width(pixelWidth), height(pixelHeight) {
        spanX = std::max(request.x1 - request.x0, 1e-9);
        spanZ = std::max(request.z1 - request.z0, 1e-9);
        pixelsPerRegionX = double(width) / spanX;
        pixelsPerRegionZ = double(height) / spanZ;
        pixelsPerTileX = pixelsPerRegionX / double(WorldWrap::RegionSize);
        pixelsPerTileZ = pixelsPerRegionZ / double(WorldWrap::RegionSize);
    }

    double screenX(double tileX) const {
        return (tileX / double(WorldWrap::RegionSize) - request.x0) *
               pixelsPerRegionX;
    }
    double screenZ(double tileZ) const {
        return (tileZ / double(WorldWrap::RegionSize) - request.z0) *
               pixelsPerRegionZ;
    }
    double tileScale() const {
        return std::min(pixelsPerTileX, pixelsPerTileZ);
    }
    double regionScale() const {
        return std::min(pixelsPerRegionX, pixelsPerRegionZ);
    }
};

int64_t canonicalSymbolX(const Request& request, int64_t x) {
    if (request.wrap.enabled()) return WorldWrap::mod(x, request.regionsX);
    if (x < 0 || x >= request.regionsX) return -1;
    return x;
}

int64_t canonicalSymbolZ(const Request& request, int64_t z) {
    if (request.wrap.wrapsZ()) return WorldWrap::mod(z, request.regionsZ);
    if (z < 0 || z >= request.regionsZ) return -1;
    return z;
}

PreviewCell symbolCell(const Request& request, int64_t x, int64_t z) {
    if (request.sphere &&
        (x < 0 || z < 0 || x >= request.regionsX || z >= request.regionsZ)) {
        const auto folded =
            SurfaceTopology::forSphere(request.regionsX * WorldWrap::RegionSize)
                .canonicalRegion(x, z);
        return request.cellAt(folded.canonicalX, folded.canonicalZ);
    }
    const int64_t cx = canonicalSymbolX(request, x);
    const int64_t cz = canonicalSymbolZ(request, z);
    if (cx < 0 || cz < 0) return PreviewCell{};
    return request.cellAt(int(cx), int(cz));
}

double hashUnit(int64_t x, int64_t z, uint32_t seed) {
    uint64_t h = uint64_t(x) * 0x9e3779b97f4a7c15ULL;
    h ^= uint64_t(z) * 0xbf58476d1ce4e5b9ULL;
    h ^= seed;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return double(h >> 11) * 0x1.0p-53;
}

void blendPixel(Image& image, std::vector<uint8_t>* occupied, int x, int y,
                const Color& color, float alpha) {
    if (x < 0 || y < 0 || x >= image.width || y >= image.height) return;
    if (alpha <= 0.002f) return;
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const size_t index = size_t(y) * size_t(image.width) + size_t(x);
    uint8_t* pixel = image.rgba.data() + index * 4;
    const int channels[3] = {color.r, color.g, color.b};
    for (int channel = 0; channel < 3; ++channel) {
        const float base = pixel[channel];
        pixel[channel] =
            uint8_t(clampByte(base + (channels[channel] - base) * alpha));
    }
    if (occupied) (*occupied)[index] = 1;
}

bool pixelWet(const Image& image, int x, int y) {
    if (x < 0 || y < 0 || x >= image.width || y >= image.height) return false;
    return image.wet[size_t(y) * size_t(image.width) + size_t(x)] != 0;
}

// Symbol clearance against water and earlier marks. The idea of scoring a
// candidate footprint by the features it would overlap was inspired by
// _computeContourScores in Ryan L. Guy's FantasyMapGenerator (revision
// 8539eab); this occupancy test is independent and no upstream code is copied.
// See THIRD-PARTY-NOTICES.md.
bool bboxFits(const Image& image, const std::vector<uint8_t>& occupied, int x0,
              int y0, int x1, int y1, bool requireLand) {
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, image.width - 1);
    y1 = std::min(y1, image.height - 1);
    if (x1 < x0 || y1 < y0) return false;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const size_t index = size_t(y) * size_t(image.width) + size_t(x);
            if (occupied[index]) return false;
            if (requireLand && image.wet[index]) return false;
        }
    return true;
}

void drawSoftLine(Image& image, std::vector<uint8_t>* occupied, double x0,
                  double y0, double x1, double y1, const Color& color,
                  float alpha, double stroke, double endStroke = 0.0) {
    const double startRadius = std::max(0.5, stroke * 0.5);
    const double endRadius =
        endStroke > 0.0 ? std::max(0.5, endStroke * 0.5) : startRadius;
    const double radius = std::max(startRadius, endRadius);
    const int minX =
        std::max(0, int(std::floor(std::min(x0, x1) - radius)) - 1);
    const int maxX = std::min(int(image.width) - 1,
                              int(std::ceil(std::max(x0, x1) + radius)) + 1);
    const int minY =
        std::max(0, int(std::floor(std::min(y0, y1) - radius)) - 1);
    const int maxY = std::min(int(image.height) - 1,
                              int(std::ceil(std::max(y0, y1) + radius)) + 1);
    const double dx = x1 - x0, dy = y1 - y0;
    const double lengthSquared = dx * dx + dy * dy;
    for (int y = minY; y <= maxY; ++y)
        for (int x = minX; x <= maxX; ++x) {
            const double vx = x + 0.5 - x0, vy = y + 0.5 - y0;
            const double t =
                lengthSquared <= 1e-9
                    ? 0.0
                    : std::clamp((vx * dx + vy * dy) / lengthSquared, 0.0, 1.0);
            const double distance = std::hypot(vx - dx * t, vy - dy * t);
            const double coverage = std::clamp(
                std::lerp(startRadius, endRadius, t) + 0.5 - distance, 0.0,
                1.0);
            if (coverage <= 0.0) continue;
            blendPixel(image, occupied, x, y, color, float(alpha * coverage));
        }
}

void fillTriangle(Image& image, std::vector<uint8_t>* occupied, double ax,
                  double ay, double bx, double by, double cx, double cy,
                  const Color& color, float alpha) {
    const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (std::abs(area) < 1e-6) return;
    const int minX = int(std::floor(std::min({ax, bx, cx}))) - 1;
    const int maxX = int(std::ceil(std::max({ax, bx, cx}))) + 1;
    const int minY = int(std::floor(std::min({ay, by, cy}))) - 1;
    const int maxY = int(std::ceil(std::max({ay, by, cy}))) + 1;
    const double sign = area > 0 ? 1.0 : -1.0;
    for (int y = minY; y <= maxY; ++y)
        for (int x = minX; x <= maxX; ++x) {
            const double px = x + 0.5, py = y + 0.5;
            const double w0 =
                ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) * sign;
            const double w1 =
                ((cx - bx) * (py - by) - (cy - by) * (px - bx)) * sign;
            const double w2 =
                ((ax - cx) * (py - cy) - (ay - cy) * (px - cx)) * sign;
            if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) continue;
            blendPixel(image, occupied, x, y, color, alpha);
        }
}

void fillEllipse(Image& image, std::vector<uint8_t>* occupied, double cx,
                 double cy, double rx, double ry, const Color& color,
                 float alpha) {
    if (rx <= 0.0 || ry <= 0.0) return;
    const int minX = int(std::floor(cx - rx)) - 1;
    const int maxX = int(std::ceil(cx + rx)) + 1;
    const int minY = int(std::floor(cy - ry)) - 1;
    const int maxY = int(std::ceil(cy + ry)) + 1;
    const double edge = std::min(rx, ry);
    for (int y = minY; y <= maxY; ++y)
        for (int x = minX; x <= maxX; ++x) {
            const double nx = (x + 0.5 - cx) / rx;
            const double ny = (y + 0.5 - cy) / ry;
            const double distance = std::sqrt(nx * nx + ny * ny);
            const double coverage =
                std::clamp((1.0 - distance) * edge + 0.5, 0.0, 1.0);
            if (coverage <= 0.0) continue;
            blendPixel(image, occupied, x, y, color, float(alpha * coverage));
        }
}

struct SymbolAnchor {
    double x = 0.0;
    double y = 0.0;
};

bool farEnough(const std::vector<SymbolAnchor>& anchors, double x, double y,
               double minimumDistance) {
    const double squared = minimumDistance * minimumDistance;
    for (const auto& anchor : anchors) {
        const double dx = anchor.x - x;
        const double dy = anchor.y - y;
        if (dx * dx + dy * dy < squared) return false;
    }
    return true;
}

// Distinguish a snow-free crown from one that keeps a pale cap in the atlas.
bool snowyCrown(const PreviewCell& cell) { return snowCover(cell) > 0.15f; }

Color crownColor(const PreviewCell& cell) {
    const Color green = surfaceColor(classifySurface(cell));
    if (snowyCrown(cell)) return mix(green, {222, 232, 238, 255}, 0.72f);
    return green;
}

void drawEllipseShadow(Image& image, std::vector<uint8_t>* occupied, double cx,
                       double cy, double rx, double ry);

void drawConifer(Image& image, std::vector<uint8_t>& occupied, double x,
                 double y, double size, const PreviewCell& cell,
                 bool requireLand) {
    const double half = std::max(1.0, size * 0.5);
    const int x0 = int(std::floor(x - half)) - 1;
    const int x1 = int(std::ceil(x + half)) + 1;
    const int y0 = int(std::floor(y - size * 1.15)) - 1;
    const int y1 = int(std::ceil(y + size * 0.25)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, requireLand)) return;
    const Color body = crownColor(cell);
    const Color shade = snowyCrown(cell) ? mix(body, {150, 168, 176, 255}, 0.4f)
                                         : mix(body, {15, 40, 24, 255}, 0.45f);
    fillTriangle(image, &occupied, x, y - size * 1.15, x - half,
                 y - size * 0.15, x + half, y - size * 0.15, shade, 0.95f);
    fillTriangle(image, &occupied, x, y - size * 0.9, x - half * 0.72,
                 y + size * 0.05, x + half * 0.72, y + size * 0.05, body,
                 0.95f);
    drawSoftLine(image, &occupied, x, y - size * 0.05, x, y + size * 0.22,
                 {74, 52, 32, 255}, 0.9f, std::max(1.0, size * 0.12));
}

void drawBroadleaf(Image& image, std::vector<uint8_t>& occupied, double x,
                   double y, double size, const PreviewCell& cell,
                   bool requireLand) {
    const double radius = std::max(1.0, size * 0.5);
    const int x0 = int(std::floor(x - radius * 1.3)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.3)) + 1;
    const int y0 = int(std::floor(y - radius * 1.9)) - 1;
    const int y1 = int(std::ceil(y + radius * 0.35)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, requireLand)) return;
    const Color body = crownColor(cell);
    const Color shade = snowyCrown(cell) ? mix(body, {160, 176, 184, 255}, 0.4f)
                                         : mix(body, {18, 40, 22, 255}, 0.4f);
    drawSoftLine(image, &occupied, x, y + radius * 0.1, x, y + radius * 0.35,
                 {74, 52, 32, 255}, 0.9f, std::max(1.0, size * 0.12));
    fillEllipse(image, &occupied, x, y - radius * 0.75, radius * 0.9,
                radius * 0.85, shade, 0.92f);
    fillEllipse(image, &occupied, x - radius * 0.45, y - radius * 0.45,
                radius * 0.62, radius * 0.58, body, 0.95f);
    fillEllipse(image, &occupied, x + radius * 0.42, y - radius * 0.42,
                radius * 0.66, radius * 0.6, body, 0.95f);
    fillEllipse(image, &occupied, x, y - radius * 0.25, radius * 0.55,
                radius * 0.48, body, 0.9f);
}

void drawCanopyOverhead(Image& image, std::vector<uint8_t>& occupied, double x,
                        double y, double size, const PreviewCell& cell) {
    const double radius = std::max(1.0, size * 0.62);
    const int x0 = int(std::floor(x - radius * 1.25)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.25)) + 1;
    const int y0 = int(std::floor(y - radius * 1.2)) - 1;
    const int y1 = int(std::ceil(y + radius * 1.0)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, true)) return;

    const Color body = crownColor(cell);
    const Color shade = snowyCrown(cell) ? mix(body, {154, 170, 178, 255}, 0.4f)
                                         : mix(body, {16, 38, 22, 255}, 0.42f);
    fillEllipse(image, &occupied, x + radius * 0.18, y + radius * 0.22,
                radius * 0.95, radius * 0.32, {20, 32, 24, 255}, 0.30f);
    fillEllipse(image, &occupied, x, y, radius, radius * 0.88, shade, 0.92f);
    fillEllipse(image, &occupied, x - radius * 0.22, y - radius * 0.18,
                radius * 0.70, radius * 0.62, body, 0.95f);
    fillEllipse(image, &occupied, x + radius * 0.34, y - radius * 0.08,
                radius * 0.56, radius * 0.52, body, 0.90f);
    fillEllipse(image, &occupied, x + radius * 0.02, y - radius * 0.32,
                radius * 0.44, radius * 0.40, body, 0.88f);
}

void drawConiferOverhead(Image& image, std::vector<uint8_t>& occupied, double x,
                         double y, double size, const PreviewCell& cell) {
    const double radius = std::max(1.0, size * 0.55);
    const int x0 = int(std::floor(x - radius * 1.25)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.25)) + 1;
    const int y0 = int(std::floor(y - radius * 1.25)) - 1;
    const int y1 = int(std::ceil(y + radius * 1.25)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, false)) return;

    const Color body = crownColor(cell);
    const Color shade = mix(body, {16, 38, 24, 255}, 0.45f);
    fillEllipse(image, &occupied, x, y, radius, radius * 0.92, shade, 0.92f);
    // Needle spokes make a conifer read differently from a broad crown when
    // the site is zoomed in to a few pixels per tree.
    for (int i = 0; i < 8; ++i) {
        const double angle = double(i) * 0.7853981634;
        const double dx = std::cos(angle) * radius;
        const double dy = std::sin(angle) * radius;
        drawSoftLine(image, &occupied, x, y, x + dx, y + dy, body, 0.75f,
                     std::max(1.0, radius * 0.28));
    }
    fillEllipse(image, &occupied, x, y, radius * 0.38, radius * 0.34, body,
                0.95f);
}

// Full-world planet art repeats the exact same stamp at each texture join.
template <typename Draw>
void drawPeriodicStamp(const Image& image, double x, double y, double reach,
                       Draw draw, bool periodic = true) {
    if (!periodic) {
        if (x + reach < 0 || x - reach >= image.width || y + reach < 0 ||
            y - reach >= image.height)
            return;
        draw(x, y);
        return;
    }
    for (int dz = -1; dz <= 1; ++dz) {
        const double cy = y + dz * image.height;
        if (cy + reach < 0 || cy - reach >= image.height) continue;
        for (int dx = -1; dx <= 1; ++dx) {
            const double cx = x + dx * image.width;
            if (cx + reach < 0 || cx - reach >= image.width) continue;
            draw(cx, cy);
        }
    }
}

void drawVolcanoOverhead(Image& image, std::vector<uint8_t>& occupied, double x,
                         double y, double radius, const PreviewCell& cell,
                         bool planet = false) {
    const int x0 = int(std::floor(x - radius * 1.25)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.25)) + 1;
    const int y0 = int(std::floor(y - radius * 1.25)) - 1;
    const int y1 = int(std::ceil(y + radius * 1.25)) + 1;
    if (!planet && !bboxFits(image, occupied, x0, y0, x1, y1, true)) return;

    const Color outer = {96, 86, 76, 255};
    const Color inner = {126, 110, 96, 255};
    const Color rim = {70, 60, 54, 255};
    const Color caldera = {38, 30, 28, 255};
    fillEllipse(image, &occupied, x, y, radius, radius * 0.92, outer, 0.96f);
    fillEllipse(image, &occupied, x - radius * 0.10, y - radius * 0.08,
                radius * 0.72, radius * 0.66, inner, 0.92f);
    fillEllipse(image, &occupied, x - radius * (planet ? 0.0 : 0.05),
                y - radius * (planet ? 0.0 : 0.05), radius * 0.36,
                radius * 0.33, rim, 0.92f);
    fillEllipse(image, &occupied, x - radius * (planet ? 0.0 : 0.03),
                y - radius * (planet ? 0.0 : 0.04), radius * 0.21,
                radius * 0.19, caldera, 0.96f);
    if (snowCover(cell) > 0.12f)
        fillEllipse(image, &occupied, x + radius * 0.42, y - radius * 0.38,
                    radius * 0.32, radius * 0.26, {232, 239, 244, 255}, 0.86f);
}

void drawPeakOverhead(Image& image, std::vector<uint8_t>& occupied, double x,
                      double y, double size, const PreviewCell& cell,
                      bool planet = false) {
    const double radius = std::max(1.0, size * 0.55);
    const int x0 = int(std::floor(x - radius * 1.4)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.4)) + 1;
    const int y0 = int(std::floor(y - radius * 1.4)) - 1;
    const int y1 = int(std::ceil(y + radius * 1.4)) + 1;
    if (!planet && !bboxFits(image, occupied, x0, y0, x1, y1, true)) return;
    const Color light = {146, 140, 130, 255};
    const Color shade = {88, 84, 78, 255};
    fillEllipse(image, &occupied, x + radius * 0.2, y + radius * 0.25,
                radius * 1.0, radius * 0.42, {32, 34, 32, 255}, 0.25f);
    fillEllipse(image, &occupied, x, y, radius, radius * 0.78, shade, 0.95f);
    fillEllipse(image, &occupied, x - radius * 0.25, y - radius * 0.20,
                radius * 0.62, radius * 0.50, light, 0.94f);
    fillEllipse(image, &occupied, x + radius * 0.34, y - radius * 0.10,
                radius * 0.44, radius * 0.36, light, 0.88f);
    if (snowyCrown(cell))
        fillEllipse(image, &occupied, x - radius * 0.08, y - radius * 0.22,
                    radius * 0.42, radius * 0.30, {232, 239, 244, 255}, 0.90f);
}

void drawMarsh(Image& image, std::vector<uint8_t>& occupied, double x, double y,
               double size, const PreviewCell& cell) {
    (void)cell;
    const double half = std::max(1.0, size * 0.55);
    const int x0 = int(std::floor(x - half)) - 1;
    const int x1 = int(std::ceil(x + half)) + 1;
    const int y0 = int(std::floor(y - size)) - 1;
    const int y1 = int(std::ceil(y + size * 0.5)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, false)) return;
    const Color water = {58, 101, 132, 255};
    const Color reed =
        mix(surfaceColor(SurfaceFamily::Shrub), {70, 112, 54, 255}, 0.45f);
    drawSoftLine(image, &occupied, x - half, y + size * 0.2, x + half,
                 y - size * 0.15, water, 0.85f, std::max(1.0, size * 0.22));
    for (int i = -1; i <= 1; ++i) {
        const double px = x + i * half * 0.55;
        drawSoftLine(image, &occupied, px, y + size * 0.15, px + size * 0.05,
                     y - size * 0.55, reed, 0.9f, std::max(1.0, size * 0.16));
    }
    drawEllipseShadow(image, &occupied, x, y + size * 0.35, half * 0.6,
                      size * 0.12);
}

void drawSwamp(Image& image, std::vector<uint8_t>& occupied, double x, double y,
               double size, const PreviewCell& cell) {
    (void)cell;
    const double radius = std::max(1.0, size * 0.45);
    const int x0 = int(std::floor(x - radius * 1.3)) - 1;
    const int x1 = int(std::ceil(x + radius * 1.3)) + 1;
    const int y0 = int(std::floor(y - radius * 1.7)) - 1;
    const int y1 = int(std::ceil(y + radius * 0.4)) + 1;
    if (!bboxFits(image, occupied, x0, y0, x1, y1, false)) return;
    const Color water = {44, 82, 96, 255};
    const Color crown =
        mix(surfaceColor(SurfaceFamily::Forest), {20, 52, 38, 255}, 0.4f);
    drawSoftLine(image, &occupied, x - radius, y + radius * 0.15, x + radius,
                 y - radius * 0.05, water, 0.8f, std::max(1.0, size * 0.18));
    fillEllipse(image, &occupied, x - radius * 0.45, y - radius * 0.55,
                radius * 0.62, radius * 0.55, crown, 0.95f);
    fillEllipse(image, &occupied, x + radius * 0.4, y - radius * 0.4,
                radius * 0.58, radius * 0.52, crown, 0.95f);
    fillEllipse(image, &occupied, x, y - radius * 0.1, radius * 0.55,
                radius * 0.45, crown, 0.9f);
}

Color landmarkWood(const PreviewCell& cell) {
    return snowyCrown(cell) ? mix({78, 58, 40, 255}, {196, 202, 198, 255}, .35f)
                            : Color{78, 56, 38, 255};
}

Color landmarkWoodShade(const PreviewCell& cell) {
    return snowyCrown(cell) ? mix({50, 42, 32, 255}, {150, 166, 170, 255}, .25f)
                            : Color{47, 35, 25, 255};
}

void drawPlanetCrown(Image& image, std::vector<uint8_t>& occupied,
                     const preview_symbols::LandmarkTree& mark,
                     const preview_symbols::LandmarkShape& shape,
                     const Projection& projection, const PreviewCell& cell) {
    const double scale =
        std::clamp(shape.radius * projection.tileScale(), 5.0, 17.0) /
        shape.radius;
    const double x = projection.screenX(mark.x);
    const double y = projection.screenZ(mark.z);
    const double reach = shape.radius * scale + 2.0;
    if (x + reach < 0 || y + reach < 0 || x - reach >= image.width ||
        y - reach >= image.height)
        return;

    const Color body = mix(crownColor(cell), {34, 80, 42, 255}, .4f);
    const Color shade = mix(body, {14, 41, 22, 255}, .48f);
    fillEllipse(image, &occupied, x, y, reach * .85, reach * .85, shade, .28f);
    for (const auto& crown : shape.crowns) {
        const double cx = x + crown.x * scale;
        const double cy = y + crown.z * scale;
        const double radius = std::max(.55, crown.radius * scale);
        fillEllipse(image, &occupied, cx, cy, radius, radius, shade, .9f);
        fillEllipse(image, &occupied, cx - radius * .1, cy - radius * .15,
                    radius * .8, radius * .8, body, .95f);
    }
}

void drawLandmarkShapeOverhead(Image& image, std::vector<uint8_t>& occupied,
                               const preview_symbols::LandmarkTree& mark,
                               const preview_symbols::LandmarkShape& shape,
                               const Projection& projection,
                               const PreviewCell& cell) {
    const double scale = projection.tileScale();
    if (!(scale > 0.0)) return;
    const double x = projection.screenX(mark.x);
    const double y = projection.screenZ(mark.z);
    const double reach = shape.radius * scale + 2.0;
    if (x + reach < 0.0 || x - reach > image.width || y + reach < 0.0 ||
        y - reach > image.height)
        return;
    const Color wood = landmarkWood(cell);
    const Color woodShade = landmarkWoodShade(cell);

    // Only wood belongs on the closer maps. The crown is made of leaves, not
    // walkable blocks, so drawing it would hide the ground the player visits.
    std::vector<const preview_symbols::LandmarkLimb*> limbs;
    limbs.reserve(shape.limbs.size());
    for (const auto& limb : shape.limbs) limbs.push_back(&limb);
    std::sort(limbs.begin(), limbs.end(), [](const auto* a, const auto* b) {
        return std::max(a->ay, a->by) < std::max(b->ay, b->by);
    });
    for (const auto* limb : limbs) {
        const double ax = x + double(limb->ax) * scale;
        const double ay = y + double(limb->az) * scale;
        const double bx = x + double(limb->bx) * scale;
        const double by = y + double(limb->bz) * scale;
        const double aStroke = std::max(1.0, double(limb->ar) * 2.0 * scale);
        const double bStroke = std::max(1.0, double(limb->br) * 2.0 * scale);
        drawSoftLine(image, &occupied, ax, ay, bx, by, woodShade, .95f,
                     std::max(aStroke, bStroke) + 1.0);
        drawSoftLine(image, &occupied, ax, ay, bx, by, wood, .95f, aStroke,
                     bStroke);
    }
    if (shape.trunkRadius > 0.0f) {
        const double trunk = std::max(1.0, double(shape.trunkRadius) * scale);
        fillEllipse(image, &occupied, x, y, trunk, trunk * .9, woodShade, .95f);
    }
}

void drawLandmarkShapeAngled(Image& image, std::vector<uint8_t>& occupied,
                             const preview_symbols::LandmarkTree& mark,
                             const preview_symbols::LandmarkShape& shape,
                             const Projection& projection,
                             const PreviewCell& cell) {
    const double scale = projection.tileScale();
    if (!(scale > 0.0) || !(shape.radius > 0.0f)) return;
    const double x = projection.screenX(mark.x);
    const double y = projection.screenZ(mark.z);

    // Keep a massive tree readable among ordinary forest symbols, but never
    // let one crown swallow a whole ocean. The shape itself is not normalized:
    // a wide elder still looks wider than a tall conifer.
    const double rawWidth = 2.0 * double(shape.radius) * scale;
    const double width = std::clamp(rawWidth, 14.0, 30.0);
    const double reach = width * 4.5 + 4.0;
    if (x + reach < 0.0 || x - reach > image.width || y + reach < 0.0 ||
        y - reach > image.height)
        return;
    const double pixelsPerMetre = width / (2.0 * double(shape.radius));
    constexpr double sideX = .9063;
    constexpr double sideZ = -.4226;
    constexpr double depthX = .4226;
    constexpr double depthZ = .9063;
    // The atlas is an illustration, so the projected crown is deliberately
    // taller than a strict overhead-angled scale would make it. Without this
    // exaggeration a wide elder reads as a flat clamp rather than a tree.
    constexpr double vertical = 1.60;
    struct ScreenPoint {
        double x = 0.0, y = 0.0, depth = 0.0;
    };
    const auto project = [&](float px, float py, float pz) {
        const double side = sideX * px + sideZ * pz;
        const double depth = depthX * px + depthZ * pz;
        return ScreenPoint{
            x + side * pixelsPerMetre,
            y - py * pixelsPerMetre * vertical + depth * pixelsPerMetre * .13,
            depth};
    };

    const Color wood = landmarkWood(cell);
    const Color woodShade = landmarkWoodShade(cell);
    const Color body = mix(crownColor(cell), {34, 80, 42, 255}, .40f);
    const Color shade = snowyCrown(cell) ? mix(body, {168, 184, 190, 255}, .42f)
                                         : mix(body, {14, 41, 22, 255}, .48f);

    struct Item {
        double depth = 0.0;
        const preview_symbols::LandmarkLimb* limb = nullptr;
        const preview_symbols::LandmarkCrown* crown = nullptr;
        ScreenPoint a{};
        ScreenPoint b{};
        ScreenPoint c{};
    };
    std::vector<Item> items;
    items.reserve(shape.limbs.size() + shape.crowns.size());
    for (const auto& limb : shape.limbs) {
        Item item;
        item.limb = &limb;
        item.a = project(limb.ax, limb.ay, limb.az);
        item.b = project(limb.bx, limb.by, limb.bz);
        item.depth = .5 * (item.a.depth + item.b.depth);
        items.push_back(item);
    }
    for (const auto& crown : shape.crowns) {
        Item item;
        item.crown = &crown;
        item.c = project(crown.x, crown.y, crown.z);
        item.depth = item.c.depth - double(crown.y) * .22;
        items.push_back(item);
    }
    std::sort(items.begin(), items.end(),
              [](const Item& a, const Item& b) { return a.depth < b.depth; });

    fillEllipse(image, &occupied, x, y + width * .06, width * .44,
                std::max(.5, width * .12), {24, 36, 27, 255}, .22f);
    for (const Item& item : items) {
        if (item.limb) {
            const double aStroke =
                std::max(.7, double(item.limb->ar) * 2.0 * pixelsPerMetre);
            const double bStroke =
                std::max(.7, double(item.limb->br) * 2.0 * pixelsPerMetre);
            drawSoftLine(image, &occupied, item.a.x, item.a.y, item.b.x,
                         item.b.y, woodShade, .95f,
                         std::max(aStroke, bStroke) + .8);
            drawSoftLine(image, &occupied, item.a.x, item.a.y, item.b.x,
                         item.b.y, wood, .95f, aStroke, bStroke);
            continue;
        }
        if (!item.crown) continue;
        const double radius = double(item.crown->radius) * pixelsPerMetre * .96;
        if (radius < .28) continue;
        fillEllipse(image, &occupied, item.c.x, item.c.y, radius * 1.04,
                    radius * .92, shade, .94f);
        fillEllipse(image, &occupied, item.c.x - radius * .06,
                    item.c.y - radius * .08, radius * .82, radius * .72, body,
                    .96f);
        if (snowyCrown(cell) && radius > .9)
            fillEllipse(image, &occupied, item.c.x - radius * .22,
                        item.c.y - radius * .26, radius * .48, radius * .34,
                        {226, 235, 240, 255}, .78f);
    }
}

void drawLandmarkTree(Image& image, std::vector<uint8_t>& occupied, double x,
                      double y, double radius, const PreviewCell& cell) {
    // The crown may overhang a river or a coast, but the trunk's footing must
    // belong to this feature. Checking only the base keeps an elder visible
    // where its wide canopy crosses a bank.
    const double baseHalf = radius * 0.7;
    const int baseX0 = int(std::floor(x - baseHalf)) - 1;
    const int baseX1 = int(std::ceil(x + baseHalf)) + 1;
    const int baseY0 = int(std::floor(y - radius * 0.15)) - 1;
    const int baseY1 = int(std::ceil(y + radius * 0.4)) + 1;
    if (!bboxFits(image, occupied, baseX0, baseY0, baseX1, baseY1, true))
        return;

    const Color body = snowyCrown(cell)
                           ? mix({40, 78, 46, 255}, {220, 231, 236, 255}, 0.7f)
                           : Color{40, 78, 46, 255};
    const Color shade = snowyCrown(cell)
                            ? mix(body, {120, 144, 150, 255}, 0.35f)
                            : Color{25, 54, 34, 255};
    drawEllipseShadow(image, &occupied, x, y + radius * 0.3, radius * 0.85,
                      radius * 0.2);
    drawSoftLine(image, &occupied, x, y + radius * 0.2, x, y - radius * 0.35,
                 {82, 58, 36, 255}, 0.95f, std::max(1.0, radius * 0.2));
    fillEllipse(image, &occupied, x, y - radius * 1.0, radius * 0.82,
                radius * 0.72, shade, 0.95f);
    fillEllipse(image, &occupied, x - radius * 0.55, y - radius * 0.72,
                radius * 0.55, radius * 0.5, body, 0.95f);
    fillEllipse(image, &occupied, x + radius * 0.55, y - radius * 0.72,
                radius * 0.58, radius * 0.52, body, 0.95f);
    fillEllipse(image, &occupied, x - radius * 0.3, y - radius * 1.3,
                radius * 0.48, radius * 0.42, body, 0.9f);
    fillEllipse(image, &occupied, x + radius * 0.32, y - radius * 1.28,
                radius * 0.45, radius * 0.4, body, 0.9f);
}

void drawEllipseShadow(Image& image, std::vector<uint8_t>* occupied, double cx,
                       double cy, double rx, double ry) {
    fillEllipse(image, occupied, cx, cy, rx, ry, {18, 30, 22, 255}, 0.35f);
}

void drawSeaIceCracks(Image& image, const Request& request,
                      const Projection& projection) {
    const int64_t firstX = int64_t(std::floor(request.x0)) - 1;
    const int64_t lastX = int64_t(std::ceil(request.x1)) + 1;
    const int64_t firstZ = int64_t(std::floor(request.z0)) - 1;
    const int64_t lastZ = int64_t(std::ceil(request.z1)) + 1;
    const Color water = {48, 94, 138, 255};
    for (int64_t rz = firstZ; rz < lastZ; ++rz) {
        const int64_t cz = canonicalSymbolZ(request, rz);
        if (cz < 0) continue;
        for (int64_t rx = firstX; rx < lastX; ++rx) {
            const int64_t cx = canonicalSymbolX(request, rx);
            if (cx < 0) continue;
            const PreviewCell cell = request.cellAt(int(cx), int(cz));
            if (!cell.hasFeature(FeatureMask::SEA_ICE)) continue;
            const double left =
                projection.screenX(double(rx) * WorldWrap::RegionSize);
            const double top =
                projection.screenZ(double(rz) * WorldWrap::RegionSize);
            const double right =
                projection.screenX(double(rx + 1) * WorldWrap::RegionSize);
            const double bottom =
                projection.screenZ(double(rz + 1) * WorldWrap::RegionSize);
            const double width = right - left;
            const double height = bottom - top;
            if (width < 3.0 || height < 3.0) continue;
            const uint32_t seed = request.featureSeed ^ 0x5ea1ceu;
            for (int crack = 0; crack < 2; ++crack) {
                const double u = hashUnit(cx, cz, seed + uint32_t(crack) * 17u);
                const double v =
                    hashUnit(cx, cz, seed ^ (0x91u + uint32_t(crack) * 31u));
                const double x0 = left + width * (0.1 + u * 0.35);
                const double y0 = top + height * (0.15 + v * 0.7);
                const double x1 = left + width * (0.55 + v * 0.35);
                const double y1 = top + height * (0.15 + u * 0.7);
                drawSoftLine(image, nullptr, x0, y0, x1, y1, water, 0.62f, 1.0);
            }
        }
    }
}

void drawIceSheetEdges(Image& image) {
    if (image.families.size() < image.rgba.size() / 4) return;
    const Color edge = {105, 128, 147, 255};
    std::vector<uint8_t> edgeMask(image.families.size(), 0);
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            const size_t index = size_t(y) * image.width + size_t(x);
            if (image.families[index] != uint8_t(SurfaceFamily::IceSheet))
                continue;
            const auto solid = [&](int nx, int nz) {
                if (nx < 0 || nz < 0 || nx >= image.width || nz >= image.height)
                    return true;
                const size_t n = size_t(nz) * image.width + size_t(nx);
                return image.families[n] == uint8_t(SurfaceFamily::IceSheet);
            };
            if (!solid(x - 1, y) || !solid(x + 1, y) || !solid(x, y - 1) ||
                !solid(x, y + 1))
                edgeMask[index] = 1;
        }
    for (size_t i = 0; i < edgeMask.size(); ++i)
        if (edgeMask[i])
            blendPixel(image, nullptr, int(i % image.width),
                       int(i / image.width), edge, 0.45f);
}

void drawRivers(Image& image, const Request& request,
                const Projection& projection, std::vector<uint8_t>& occupied) {
    if (!request.symbols) return;
    const double pixelsPerRegion =
        0.5 * (projection.pixelsPerRegionX + projection.pixelsPerRegionZ);
    const Color water = request.regionalView ? Color{58, 112, 136, 255}
                                             : Color{54, 108, 162, 255};
    // A river that crosses a land ice sheet or a frozen water surface is
    // buried under it. Hide those spans so the white cover does not carry blue
    // water lines.
    const auto overIce = [&](double tileX, double tileZ) {
        if (!request.cellAt || request.regionsX <= 0 || request.regionsZ <= 0)
            return false;
        int64_t rx = int64_t(std::floor(tileX / double(WorldWrap::RegionSize)));
        int64_t rz = int64_t(std::floor(tileZ / double(WorldWrap::RegionSize)));
        if (request.wrap.enabled())
            rx = WorldWrap::mod(rx, request.regionsX);
        else if (rx < 0 || rx >= request.regionsX)
            return false;
        if (request.wrap.wrapsZ())
            rz = WorldWrap::mod(rz, request.regionsZ);
        else if (rz < 0 || rz >= request.regionsZ)
            return false;
        const PreviewCell cell = request.cellAt(int(rx), int(rz));
        return cell.hasFeature(FeatureMask::ICE_SHEET) ||
               (cell.wet() && cell.temperatureC < 0.0f);
    };
    const auto drawSpan = [&](const preview_symbols::RiverPoint& a,
                              const preview_symbols::RiverPoint& b,
                              double shiftX, double shiftZ) {
        if (overIce(0.5 * (double(a.x) + double(b.x)) + shiftX,
                    0.5 * (double(a.z) + double(b.z)) + shiftZ))
            return;
        const double startWidth =
            preview_symbols::riverWidthPixels(a.width, pixelsPerRegion);
        const double endWidth =
            preview_symbols::riverWidthPixels(b.width, pixelsPerRegion);
        const double coverage =
            preview_symbols::riverCoverage(.5 * (startWidth + endWidth));
        if (coverage <= 0.0) return;
        const double minimum = request.regionalView
                                   ? .85
                                   : std::max(.8, request.minimumRiverPixels);
        const double startStroke = std::max(minimum, startWidth);
        const double endStroke = std::max(minimum, endWidth);
        const double stroke = std::max(startStroke, endStroke);
        const double x0 = projection.screenX(double(a.x) + shiftX);
        const double y0 = projection.screenZ(double(a.z) + shiftZ);
        const double x1 = projection.screenX(double(b.x) + shiftX);
        const double y1 = projection.screenZ(double(b.z) + shiftZ);
        if (std::max(x0, x1) + stroke < 0.0 ||
            std::min(x0, x1) - stroke > double(image.width) ||
            std::max(y0, y1) + stroke < 0.0 ||
            std::min(y0, y1) - stroke > double(image.height))
            return;
        drawSoftLine(image, &occupied, x0, y0, x1, y1, water,
                     float((request.regionalView ? .65 : .92) * coverage),
                     startStroke, endStroke);
    };

    const auto& index = request.symbols->riverIndex;
    if (request.spatialSymbols && index.valid()) {
        std::vector<preview_symbols::RiverSpanRef> spans;
        request.symbols->queryRivers(request.x0 * double(WorldWrap::RegionSize),
                                     request.z0 * double(WorldWrap::RegionSize),
                                     request.x1 * double(WorldWrap::RegionSize),
                                     request.z1 * double(WorldWrap::RegionSize),
                                     double(WorldWrap::RegionSize), spans);
        const double referenceX =
            0.5 * (request.x0 + request.x1) * double(WorldWrap::RegionSize);
        const double referenceZ =
            0.5 * (request.z0 + request.z1) * double(WorldWrap::RegionSize);
        uint64_t processed = 0;
        for (const auto& span : spans) {
            if (span.path >= request.symbols->rivers.size()) continue;
            const preview_symbols::RiverPath& path =
                request.symbols->rivers[span.path];
            if (size_t(span.segment) + 1 >= path.points.size()) continue;
            const auto& a = path.points[span.segment];
            const auto& b = path.points[span.segment + 1];
            const double midX = 0.5 * (double(a.x) + double(b.x));
            const double midZ = 0.5 * (double(a.z) + double(b.z));
            const double shiftX =
                request.wrap.enabled()
                    ? request.wrap.imageX(midX, referenceX) - midX
                    : 0.0;
            const double shiftZ =
                request.wrap.wrapsZ()
                    ? request.wrap.imageZ(midZ, referenceZ) - midZ
                    : 0.0;
            drawSpan(a, b, shiftX, shiftZ);
            if ((++processed & 1023u) == 0 && request.cancelled &&
                request.cancelled())
                return;
        }
        return;
    }

    uint64_t processed = 0;
    for (const auto& path : request.symbols->rivers) {
        for (size_t i = 1; i < path.points.size(); ++i) {
            drawSpan(path.points[i - 1], path.points[i], 0.0, 0.0);
            if ((++processed & 1023u) == 0 && request.cancelled &&
                request.cancelled())
                return;
        }
    }
}

// A gently flared profile and a curved crest read as raised terrain even
// at atlas scale. The caldera occupies the flattened summit of a volcano.
void drawMountainProfile(Image& image, std::vector<uint8_t>& occupied,
                         double cx, double cy, double half, double height,
                         bool volcano, bool snow) {
    const double top = cy - height * .66;
    for (int y = std::max(0, int(std::floor(top)) - 1);
         y < std::min(image.height, int(std::ceil(top + height)) + 1); ++y) {
        for (int x = std::max(0, int(std::floor(cx - half)) - 1);
             x < std::min(image.width, int(std::ceil(cx + half)) + 1); ++x) {
            const double t = (y + .5 - top) / height;
            const double rise = std::clamp(t, 0.0, 1.0);
            const double u = (x + .5 - cx) / half;
            const double width = volcano ? .23 + .77 * std::pow(rise, .74)
                                         : .05 + .95 * std::pow(rise, .69);
            const double base = 1.0 - .21 * u * u;
            const float edge =
                float(std::clamp(std::min({(width - std::abs(u)) * half,
                                           (base - t) * height, t * height}) +
                                     .5,
                                 0., 1.));
            if (edge <= 0) continue;
            const float lit =
                smoothstep(-.12f, .22f, float(u + .14 * std::sin(rise * 4.9)));
            Color body =
                volcano ? mix({74, 71, 66, 255}, {145, 122, 95, 255}, lit)
                        : mix({102, 108, 103, 255}, {166, 153, 126, 255}, lit);
            if (snow)
                body = mix(body,
                           mix({177, 194, 198, 255}, {240, 237, 218, 255}, lit),
                           1.f - smoothstep(.20f, .42f, float(t + .24 * u)));
            const float foot = 1.f - .46f * smoothstep(.71f, 1.f, float(t));
            blendPixel(image, &occupied, x, y, body, edge * foot);
        }
    }
    if (volcano) {
        const double rim = top + height * .13;
        fillEllipse(image, &occupied, cx, rim, half * .33, height * .16,
                    {172, 137, 108, 255}, .94f);
        fillEllipse(image, &occupied, cx, rim - height * .04, half * .24,
                    height * .108, {58, 53, 51, 255}, .96f);
        fillEllipse(image, &occupied, cx, rim + height * .015, half * .10,
                    height * .057, {202, 109, 65, 255}, .92f);
    }
}

// Earlier, higher-ranked marks own their footprint. Check clearance on
// the neighbouring chart too, even when the stamp itself stops at the fold.
bool planetClear(const Image& image, const Request& request,
                 const std::vector<uint8_t>& occupied, double x, double y,
                 double reach) {
    const auto clear = [&](double u, double v) {
        return bboxFits(image, occupied, int(std::floor(u - reach)),
                        int(std::floor(v - reach)), int(std::ceil(u + reach)),
                        int(std::ceil(v + reach)), false);
    };
    if (!clear(x, y)) return false;
    const double w = image.width, h = image.height;
    if (request.sphere) {
        if (x < reach && !clear(-x, h - y)) return false;
        if (w - x < reach && !clear(2 * w - x, h - y)) return false;
        if (y < reach && !clear(w - x, -y)) return false;
        if (h - y < reach && !clear(w - x, 2 * h - y)) return false;
    }
    if (!request.periodicAtlas && !request.sphere) return true;
    bool free = true;
    drawPeriodicStamp(image, x, y, reach, [&](double u, double v) {
        // Only diagonal blocks keep their orientation on a sphere.
        if (!request.sphere || (u != x && v != y)) free &= clear(u, v);
    });
    return free;
}

void drawSimpleMountainSide(Image& image, std::vector<uint8_t>& occupied,
                            double cx, double cy, double half,
                            double heightPixels, const PreviewCell& cell) {
    const double apexX = cx;
    const double apexY = cy - heightPixels * 0.62;
    const double baseY = cy + heightPixels * 0.38;
    const Color rock = {92, 84, 77, 255};
    const Color shade = {58, 50, 46, 255};
    fillTriangle(image, &occupied, apexX, apexY, cx - half, baseY, cx, baseY,
                 shade, 0.96f);
    fillTriangle(image, &occupied, apexX, apexY, cx, baseY, cx + half, baseY,
                 rock, 0.96f);
    const Color caldera = {42, 34, 32, 255};
    fillEllipse(image, &occupied, cx, apexY + heightPixels * 0.12,
                std::max(1.0, (half * 2.0) * 0.11),
                std::max(0.7, heightPixels * 0.07), caldera, 0.95f);
    if (snowCover(cell) > 0.12f) {
        const Color snow = {232, 239, 244, 255};
        fillTriangle(image, &occupied, apexX, apexY - 0.5, cx - half * 0.34,
                     apexY + heightPixels * 0.28, cx,
                     apexY + heightPixels * 0.24, snow, 0.85f);
        fillTriangle(image, &occupied, apexX, apexY - 0.5, cx,
                     apexY + heightPixels * 0.24, cx + half * 0.34,
                     apexY + heightPixels * 0.28, snow, 0.8f);
    }
}

void drawTextureSymbol(Image& image, std::vector<uint8_t>& occupied,
                       const Request& request,
                       const preview_symbols::SymbolView& view, double anchorX,
                       double anchorY, double projectedWidth, bool topDown) {
    if (!view.image || view.image->width <= 0 || view.image->height <= 0)
        return;
    const auto& source = *view.image;
    const double width =
        std::clamp(projectedWidth, double(view.minPx), double(view.maxPx));
    const double height = width * double(source.height) / double(source.width);
    const double left = anchorX - view.pivotX * width;
    const double top = anchorY - view.pivotY * height;
    if (request.planetSymbols) {
        const double rx = std::max(std::abs(left - anchorX),
                                   std::abs(left + width - anchorX));
        const double ry =
            std::max(std::abs(top - anchorY), std::abs(top + height - anchorY));
        if (!planetClear(image, request, occupied, anchorX, anchorY,
                         std::max(rx, ry) + 1.0))
            return;
    } else if (topDown) {
        const int x0 = int(std::floor(left));
        const int y0 = int(std::floor(top));
        const int x1 = int(std::ceil(left + width)) - 1;
        const int y1 = int(std::ceil(top + height)) - 1;
        if (!bboxFits(image, occupied, x0, y0, x1, y1, true)) return;
    } else {
        const double half = width * 0.5;
        const int baseX0 = int(std::floor(anchorX - half * 0.45));
        const int baseX1 = int(std::ceil(anchorX + half * 0.45));
        const int baseY0 = int(std::floor(anchorY - 1.0));
        const int baseY1 = int(std::ceil(anchorY + 1.0));
        if (!bboxFits(image, occupied, baseX0, baseY0, baseX1, baseY1, true))
            return;
    }
    const int minX = std::max(0, int(std::floor(left)));
    const int maxX =
        std::min(image.width - 1, int(std::ceil(left + width)) - 1);
    const int minY = std::max(0, int(std::floor(top)));
    const int maxY =
        std::min(image.height - 1, int(std::ceil(top + height)) - 1);
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            int red = 0, green = 0, blue = 0, alpha = 0;
            for (double dz : {.125, .375, .625, .875})
                for (double dx : {.125, .375, .625, .875}) {
                    const int sx =
                        int(std::floor((x + dx - left) * source.width / width));
                    const int sy = int(
                        std::floor((y + dz - top) * source.height / height));
                    if (sx < 0 || sy < 0 || sx >= source.width ||
                        sy >= source.height)
                        continue;
                    const auto* pixel =
                        &source.rgba[(size_t(sy) * source.width + sx) * 4];
                    red += pixel[0] * pixel[3];
                    green += pixel[1] * pixel[3];
                    blue += pixel[2] * pixel[3];
                    alpha += pixel[3];
                }
            if (!alpha) continue;
            blendPixel(image, &occupied, x, y,
                       {red / alpha, green / alpha, blue / alpha, 255},
                       float(alpha) / (16.f * 255.f));
        }
    }
}

void drawFeatureSymbols(Image& image, const Request& request,
                        const Projection& projection,
                        std::vector<uint8_t>& occupied) {
    if (request.regionsX <= 0 || request.regionsZ <= 0) return;
    const features::Catalog* presentation = request.presentation;
    if (!presentation && request.featureContext)
        presentation = request.featureContext->catalog.get();
    if (!presentation) return;

    const bool topDown = request.overheadSymbols || request.planetSymbols;
    std::vector<preview_symbols::FeatureSymbol> local;
    std::vector<uint32_t> queried;
    const preview_symbols::FeatureSymbol* marks = nullptr;
    size_t markCount = 0;
    if (request.symbols && !request.symbols->featureSymbols.empty()) {
        if (request.spatialSymbols &&
            request.symbols->featureSymbolIndex.valid()) {
            const double scale = std::max(projection.tileScale(), 1e-9);
            const double margin =
                double(request.symbols->featureSymbolMaxExtentPx) / scale + 1.0;
            request.symbols->featureSymbolIndex.query(
                request.x0 * double(WorldWrap::RegionSize),
                request.z0 * double(WorldWrap::RegionSize),
                request.x1 * double(WorldWrap::RegionSize),
                request.z1 * double(WorldWrap::RegionSize), margin, queried);
        } else {
            marks = request.symbols->featureSymbols.data();
            markCount = request.symbols->featureSymbols.size();
        }
    } else if (request.cellAt) {
        const int extent = preview_symbols::symbolMaxExtentPx(*presentation);
        const double scale = std::max(projection.tileScale(), 1e-9);
        const int margin =
            std::max(2, int(std::ceil(double(extent) / scale /
                                      double(WorldWrap::RegionSize))) +
                            1);
        local = preview_symbols::scanFeatureSymbols(
            presentation, request.featureContext.get(), request.featureSeed,
            request.regionsX, request.regionsZ, request.sphere, request.wrap,
            request.cellAt, request.x0, request.z0, request.x1, request.z1,
            margin, request.cancelled);
        marks = local.data();
        markCount = local.size();
    }

    struct Candidate {
        const preview_symbols::FeatureSymbol* mark = nullptr;
        const preview_symbols::SymbolView* view = nullptr;
    };
    std::vector<Candidate> candidates;
    auto addIndex = [&](uint32_t index) {
        const preview_symbols::FeatureSymbol* mark = nullptr;
        if (request.symbols && !request.symbols->featureSymbols.empty() &&
            marks == nullptr) {
            if (index >= request.symbols->featureSymbols.size()) return;
            mark = &request.symbols->featureSymbols[index];
        } else {
            const preview_symbols::FeatureSymbol* base =
                marks
                    ? marks
                    : (request.symbols ? request.symbols->featureSymbols.data()
                                       : nullptr);
            if (!base || index >= markCount) return;
            mark = &base[index];
        }
        const preview_symbols::SymbolView* view = nullptr;
        if (topDown) {
            if (!mark->hasTopDown) return;
            view = &mark->topDown;
        } else {
            if (!mark->hasSide) return;
            view = &mark->side;
        }
        candidates.push_back({mark, view});
    };
    if (request.symbols && !request.symbols->featureSymbols.empty()) {
        if (request.spatialSymbols &&
            request.symbols->featureSymbolIndex.valid()) {
            for (uint32_t index : queried) addIndex(index);
        } else {
            marks = request.symbols->featureSymbols.data();
            markCount = request.symbols->featureSymbols.size();
            for (uint32_t i = 0; i < markCount; ++i) addIndex(i);
        }
    } else {
        for (uint32_t i = 0; i < markCount; ++i) addIndex(i);
    }
    if (candidates.empty()) return;
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  const auto& x = *a.mark;
                  const auto& y = *b.mark;
                  if (x.layer != y.layer) return x.layer < y.layer;
                  if (x.priority != y.priority) return x.priority > y.priority;
                  if (x.peak != y.peak) return x.peak > y.peak;
                  if (x.x != y.x) return x.x < y.x;
                  if (x.z != y.z) return x.z < y.z;
                  if (x.featureKey != y.featureKey)
                      return x.featureKey < y.featureKey;
                  return x.owner < y.owner;
              });

    const double scale = projection.tileScale();
    const double referenceX =
        0.5 * (request.x0 + request.x1) * double(WorldWrap::RegionSize);
    const double referenceZ =
        0.5 * (request.z0 + request.z1) * double(WorldWrap::RegionSize);
    const double periodX =
        request.periodicAtlas && request.wrap.enabled()
            ? double(request.wrap.tiles) * projection.pixelsPerTileX
            : 0.0;
    const double periodZ =
        request.periodicAtlas && request.wrap.wrapsZ()
            ? double(request.wrap.depth) * projection.pixelsPerTileZ
            : 0.0;

    for (const Candidate& candidate : candidates) {
        if (request.cancelled && request.cancelled()) return;
        const auto& mark = *candidate.mark;
        const auto& view = *candidate.view;
        double worldX = mark.x;
        double worldZ = mark.z;
        if (request.wrap.enabled())
            worldX = request.wrap.imageX(worldX, referenceX);
        if (request.wrap.wrapsZ())
            worldZ = request.wrap.imageZ(worldZ, referenceZ);
        const double anchorX = projection.screenX(worldX);
        const double anchorY = projection.screenZ(worldZ);
        const double projectedWidth = mark.footprint * 2.0 * scale;

        const int intrinsicExtent =
            preview_symbols::symbolViewMaxExtentPx(view);
        const double reach = double(intrinsicExtent) + 4.0;
        const int copiesX = periodX > 0.0 ? 1 : 0;
        const int copiesZ = periodZ > 0.0 ? 1 : 0;
        for (int dz = -copiesZ; dz <= copiesZ; ++dz) {
            const double baseY = anchorY + double(dz) * periodZ;
            if (baseY + reach < 0.0 || baseY - reach > image.height) continue;
            for (int dx = -copiesX; dx <= copiesX; ++dx) {
                const double baseX = anchorX + double(dx) * periodX;
                if (baseX + reach < 0.0 || baseX - reach > image.width)
                    continue;
                const PreviewCell cell =
                    symbolCell(request, int64_t(mark.x) / WorldWrap::RegionSize,
                               int64_t(mark.z) / WorldWrap::RegionSize);
                if (view.style == preview_symbols::SymbolStyle::Caldera) {
                    if (request.planetSymbols) {
                        const double minRadius =
                            std::max(5.0, double(view.minPx) * 0.5);
                        const double maxRadius = double(view.maxPx) * 0.5;
                        const double radius = std::clamp(projectedWidth * 0.5,
                                                         minRadius, maxRadius);
                        const double cx =
                            baseX + (0.5 - view.pivotX) * 2.0 * radius;
                        const double cy =
                            baseY + (0.5 - view.pivotY) * 2.0 * radius;
                        if (!planetClear(image, request, occupied, cx, cy,
                                         radius * 1.35))
                            continue;
                        drawVolcanoOverhead(image, occupied, cx, cy, radius,
                                            cell, true);
                        continue;
                    }
                    if (projectedWidth < 2.5) continue;
                    const double widthPixels = std::clamp(
                        projectedWidth, double(view.minPx), double(view.maxPx));
                    const double minRadius =
                        std::max(4.0, double(view.minPx) * 0.5);
                    const double maxRadius = double(view.maxPx) * 0.5;
                    const double radius =
                        std::clamp(projectedWidth * 0.5, minRadius, maxRadius);
                    const double heightPixels = std::clamp(
                        mark.relief * scale, 4.0, widthPixels * 0.85 + 6.0);
                    const double cx = baseX + (0.5 - view.pivotX) * widthPixels;
                    const double cy =
                        baseY + (0.5 - view.pivotY) * heightPixels;
                    const double half = widthPixels * 0.5;
                    const int x0 = int(std::floor(cx - half)) - 1;
                    const int x1 = int(std::ceil(cx + half)) + 1;
                    const int y0 = int(std::floor(cy - heightPixels * 0.7)) - 1;
                    const int y1 = int(std::ceil(cy + heightPixels * 0.45)) + 1;
                    if (!bboxFits(image, occupied, x0, y0, x1, y1, true))
                        continue;
                    drawVolcanoOverhead(image, occupied, cx, cy, radius, cell,
                                        false);
                    continue;
                }
                if (view.style == preview_symbols::SymbolStyle::Texture) {
                    drawTextureSymbol(image, occupied, request, view, baseX,
                                      baseY, projectedWidth, topDown);
                    continue;
                }
                if (view.style ==
                    preview_symbols::SymbolStyle::MountainProfile) {
                    const double widthPixels = std::clamp(
                        projectedWidth, double(view.minPx), double(view.maxPx));
                    const double heightPixels = std::clamp(
                        mark.relief * scale, 6.0, widthPixels * 0.85 + 6.0);
                    const double cx = baseX + (0.5 - view.pivotX) * widthPixels;
                    const double cy =
                        baseY + (0.66 - view.pivotY) * heightPixels;
                    const double half = widthPixels * 0.5;
                    const int baseX0 = int(std::floor(baseX - half * 0.45));
                    const int baseX1 = int(std::ceil(baseX + half * 0.45));
                    const int baseY0 = int(std::floor(baseY - 1.0));
                    const int baseY1 = int(std::ceil(baseY + 1.0));
                    if (!bboxFits(image, occupied, baseX0, baseY0, baseX1,
                                  baseY1, true))
                        continue;
                    if (request.illustratedAtlas) {
                        drawMountainProfile(image, occupied, cx, cy, half,
                                            heightPixels, true,
                                            snowCover(cell) > .12f);
                    } else {
                        drawSimpleMountainSide(image, occupied, cx, cy, half,
                                               heightPixels, cell);
                    }
                }
            }
        }
    }
}

// Sparse ridge accents ranked by local relief. The slope-direction emphasis
// follows the independently implemented relief idea noted beside surfaceColor.
void drawPeaks(Image& image, const Request& request,
               const Projection& projection, std::vector<uint8_t>& occupied) {
    struct Candidate {
        int64_t regionX = 0;
        int64_t regionZ = 0;
        double x = 0.0;
        double y = 0.0;
        double score = 0.0;
        PreviewCell cell;
    };
    const int margin = request.planetSymbols ? 0 : 1;
    const int64_t firstX = int64_t(std::floor(request.x0)) - margin;
    const int64_t lastX = int64_t(std::ceil(request.x1)) + margin;
    const int64_t firstZ = int64_t(std::floor(request.z0)) - margin;
    const int64_t lastZ = int64_t(std::ceil(request.z1)) + margin;
    std::vector<Candidate> candidates;
    for (int64_t rz = firstZ; rz < lastZ; ++rz) {
        if (request.cancelled && request.cancelled()) return;
        const int64_t cz = canonicalSymbolZ(request, rz);
        if (cz < 0) continue;
        for (int64_t rx = firstX; rx < lastX; ++rx) {
            const int64_t cx = canonicalSymbolX(request, rx);
            if (cx < 0) continue;
            const PreviewCell cell = request.cellAt(int(cx), int(cz));
            if (cell.wet() || isIce(cell) ||
                cell.land == int8_t(LandType::DEPRESSION))
                continue;
            const SurfaceFamily family = classifySurface(cell);
            if (family != SurfaceFamily::Rock && family != SurfaceFamily::Peak)
                continue;
            if (cell.height < 0.62f) continue;

            float maximum = cell.height;
            float sum = 0.0f;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) continue;
                    const float h =
                        symbolCell(request, cx + dx, cz + dz).height;
                    maximum = std::max(maximum, h);
                    sum += h;
                }
            const float average = sum / 8.0f;
            const float relief = cell.height - average;
            if (cell.height + 1e-4f < maximum && relief < 0.012f) continue;
            if (relief < 0.003f && (request.sphere || cell.height < 0.8f))
                continue;
            const uint32_t seed = request.featureSeed ^ 0xbeefu;
            const double jitterX = (hashUnit(cx, cz, seed) * 2.0 - 1.0) * 0.32;
            const double jitterZ =
                (hashUnit(cx, cz, seed ^ 0x71u) * 2.0 - 1.0) * 0.32;
            Candidate candidate;
            candidate.regionX = cx;
            candidate.regionZ = cz;
            candidate.x = projection.screenX(
                (double(cx) + 0.5 + (request.planetSymbols ? 0 : jitterX)) *
                WorldWrap::RegionSize);
            candidate.y = projection.screenZ(
                (double(cz) + 0.5 + (request.planetSymbols ? 0 : jitterZ)) *
                WorldWrap::RegionSize);
            candidate.score = double(cell.height) + double(relief) * 2.0;
            candidate.cell = cell;
            candidates.push_back(candidate);
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const auto& a, const auto& b) {
                  if (a.score != b.score) return a.score > b.score;
                  if (a.regionX != b.regionX) return a.regionX < b.regionX;
                  return a.regionZ < b.regionZ;
              });
    const double minimumDistance =
        request.overheadSymbols
            ? std::clamp(projection.regionScale() * 0.9, 4.0, 10.0)
        : request.illustratedAtlas
            ? std::clamp(projection.regionScale() * 1.65, 7.5, 15.0)
            : std::clamp(projection.regionScale() * 1.3, 5.0, 12.0);
    const double chainRadius =
        request.overheadSymbols
            ? 0.0
            : std::clamp(projection.regionScale() * 2.6, 6.0, 18.0);
    const double chainMinimum = std::max(2.0, minimumDistance * 0.9);
    std::vector<SymbolAnchor> anchors;
    for (const auto& candidate : candidates) {
        // Closer maps draw a deterministic local maximum per region instead of
        // thinning by the whole viewport. That keeps a peak visible in every
        // streamed tile it belongs to.
        if (!request.overheadSymbols &&
            !farEnough(anchors, candidate.x, candidate.y, minimumDistance))
            continue;
        if (!bboxFits(image, occupied, int(candidate.x) - 1,
                      int(candidate.y) - 1, int(candidate.x) + 1,
                      int(candidate.y) + 1, true))
            continue;
        const double size =
            std::clamp(projection.regionScale() *
                           (0.8 + double(candidate.cell.height) * 0.55),
                       request.overheadSymbols    ? 2.2
                       : request.illustratedAtlas ? 5.8
                                                  : 4.2,
                       request.overheadSymbols    ? 11.0
                       : request.illustratedAtlas ? 15.0
                                                  : 13.0);
        if (request.planetSymbols) {
            if (!planetClear(image, request, occupied, candidate.x, candidate.y,
                             std::max(5., size * .95)))
                continue;
            drawPeriodicStamp(
                image, candidate.x, candidate.y, size + 2,
                [&](double x, double y) {
                    drawPeakOverhead(image, occupied, x, y, size,
                                     candidate.cell, true);
                },
                request.periodicAtlas);
            continue;
        }
        if (request.overheadSymbols) {
            drawPeakOverhead(image, occupied, candidate.x, candidate.y, size,
                             candidate.cell);
            anchors.push_back({candidate.x, candidate.y});
            continue;
        }

        // Link a supported maximum to the nearest earlier peak when the gap
        // is short enough. The repeated lit/shadow strokes turn isolated
        // summits into the continuous chains a planetary atlas needs, without
        // inventing a range away from the generated high ground.
        if (chainRadius > 0.0 && !anchors.empty()) {
            size_t nearest = anchors.size();
            double bestDistance = chainRadius * chainRadius;
            for (size_t i = 0; i < anchors.size(); ++i) {
                const double dx = anchors[i].x - candidate.x;
                const double dy = anchors[i].y - candidate.y;
                const double distance = dx * dx + dy * dy;
                if (distance < bestDistance &&
                    distance >= chainMinimum * chainMinimum) {
                    bestDistance = distance;
                    nearest = i;
                }
            }
            if (nearest < anchors.size()) {
                const SymbolAnchor& other = anchors[nearest];
                const double midX = 0.5 * (candidate.x + other.x);
                const double midY = 0.5 * (candidate.y + other.y);
                if (!pixelWet(image, int(midX), int(midY))) {
                    const double dx = other.x - candidate.x;
                    const double dy = other.y - candidate.y;
                    const double length = std::max(std::hypot(dx, dy), 1e-6);
                    const double nx = -dy / length;
                    const double ny = dx / length;
                    const double offset = std::clamp(size * 0.16, 0.6, 1.6);
                    drawSoftLine(image, nullptr, candidate.x - nx * offset,
                                 candidate.y - ny * offset,
                                 other.x - nx * offset, other.y - ny * offset,
                                 {142, 134, 122, 255}, 0.42f,
                                 std::max(1.0, size * 0.22));
                    drawSoftLine(image, nullptr, candidate.x + nx * offset,
                                 candidate.y + ny * offset,
                                 other.x + nx * offset, other.y + ny * offset,
                                 {78, 74, 70, 255}, 0.38f,
                                 std::max(1.0, size * 0.18));
                }
            }
        }

        const double half = size * 0.46;
        if (request.illustratedAtlas) {
            drawMountainProfile(image, occupied, candidate.x, candidate.y, half,
                                size, false, snowyCrown(candidate.cell));
            anchors.push_back({candidate.x, candidate.y});
            continue;
        }
        const double apexY = candidate.y - size * 0.62;
        const double baseY = candidate.y + size * 0.34;
        const Color light = {146, 140, 130, 255};
        const Color shade = {92, 88, 82, 255};
        fillTriangle(image, &occupied, candidate.x, apexY, candidate.x - half,
                     baseY, candidate.x, baseY, shade, 0.95f);
        fillTriangle(image, &occupied, candidate.x, apexY, candidate.x, baseY,
                     candidate.x + half, baseY, light, 0.95f);
        if (snowyCrown(candidate.cell)) {
            fillTriangle(image, &occupied, candidate.x, apexY - 0.4,
                         candidate.x - half * 0.38, apexY + size * 0.3,
                         candidate.x, apexY + size * 0.25, {232, 239, 244, 255},
                         0.88f);
            fillTriangle(image, &occupied, candidate.x, apexY - 0.4,
                         candidate.x, apexY + size * 0.25,
                         candidate.x + half * 0.38, apexY + size * 0.3,
                         {232, 239, 244, 255}, 0.85f);
        }
        anchors.push_back({candidate.x, candidate.y});
    }
}

void drawForestAndWetlands(Image& image, const Request& request,
                           const Projection& projection,
                           std::vector<uint8_t>& occupied) {
    struct Candidate {
        int64_t regionX = 0;
        int64_t regionZ = 0;
        double x = 0.0;
        double y = 0.0;
        uint32_t order = 0;
        bool marsh = false;
        bool swamp = false;
        bool conifer = false;
        PreviewCell cell;
    };
    const int64_t firstX = int64_t(std::floor(request.x0)) - 1;
    const int64_t lastX = int64_t(std::ceil(request.x1)) + 1;
    const int64_t firstZ = int64_t(std::floor(request.z0)) - 1;
    const int64_t lastZ = int64_t(std::ceil(request.z1)) + 1;
    std::vector<Candidate> candidates;
    for (int64_t rz = firstZ; rz < lastZ; ++rz) {
        const int64_t cz = canonicalSymbolZ(request, rz);
        if (cz < 0) continue;
        for (int64_t rx = firstX; rx < lastX; ++rx) {
            const int64_t cx = canonicalSymbolX(request, rx);
            if (cx < 0) continue;
            const PreviewCell cell = request.cellAt(int(cx), int(cz));
            const bool marsh = cell.hasFeature(FeatureMask::MARSH);
            const bool swamp = cell.hasFeature(FeatureMask::SWAMP);
            const bool forest =
                cell.vegetation == int8_t(VegetationType::FOREST) ||
                cell.vegetation == int8_t(VegetationType::RAINFOREST) ||
                cell.hasFeature(FeatureMask::DENSE_FOREST);
            if (!marsh && !swamp && !forest) continue;
            // The start site already has the generated tree billboards, so
            // only keep the open-water wetland marks here. Generation stages
            // have no tree table yet and keep the aggregated canopy marks.
            const bool hasIndividualTrees = request.individualTrees &&
                                            request.symbols &&
                                            !request.symbols->trees.empty();
            if (hasIndividualTrees && !marsh && !swamp) continue;
            if (cell.wet() && !marsh && !swamp) continue;
            const uint32_t seed = request.featureSeed ^ 0x7ee5u;
            const int count = 1 + int(hashUnit(cx, cz, seed) * 2.0);
            for (int i = 0; i < count; ++i) {
                const double jitterX =
                    hashUnit(cx, cz, seed + uint32_t(i) * 2u + 1u) - 0.5;
                const double jitterZ =
                    hashUnit(cx, cz, seed + uint32_t(i) * 2u + 2u) - 0.5;
                Candidate candidate;
                candidate.regionX = cx;
                candidate.regionZ = cz;
                candidate.x =
                    projection.screenX((double(cx) + 0.5 + jitterX * 0.62) *
                                       WorldWrap::RegionSize);
                candidate.y =
                    projection.screenZ((double(cz) + 0.5 + jitterZ * 0.62) *
                                       WorldWrap::RegionSize);
                candidate.order = uint32_t(
                    hashUnit(cx, cz, seed ^ (uint32_t(i) * 0x9e37u + 3u)) *
                    4294967295.0);
                candidate.marsh = marsh;
                candidate.swamp = swamp;
                candidate.conifer = cell.biome == int8_t(BiomeType::POLAR) ||
                                    cell.biome == int8_t(BiomeType::TUNDRA) ||
                                    cell.temperatureC < 5.0f ||
                                    cell.height > 0.68f;
                candidate.cell = cell;
                candidates.push_back(candidate);
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const auto& a, const auto& b) {
                  if (a.order != b.order) return a.order < b.order;
                  if (a.regionX != b.regionX) return a.regionX < b.regionX;
                  return a.regionZ < b.regionZ;
              });
    const double minimumDistance =
        std::clamp(projection.regionScale() * 1.15, 4.5, 12.0);
    std::vector<SymbolAnchor> anchors;
    for (const auto& candidate : candidates) {
        if (!request.overheadSymbols &&
            !farEnough(anchors, candidate.x, candidate.y, minimumDistance))
            continue;
        const double size = std::clamp(
            projection.regionScale() * (candidate.swamp ? 1.15
                                        : candidate.marsh
                                            ? 0.95
                                            : 1.0 + candidate.order % 7 * 0.06),
            2.4, 14.0);
        if (candidate.marsh) {
            drawMarsh(image, occupied, candidate.x, candidate.y, size,
                      candidate.cell);
        } else if (candidate.swamp) {
            drawSwamp(image, occupied, candidate.x, candidate.y, size,
                      candidate.cell);
        } else if (request.overheadSymbols) {
            drawCanopyOverhead(image, occupied, candidate.x, candidate.y, size,
                               candidate.cell);
        } else if (candidate.conifer) {
            drawConifer(image, occupied, candidate.x, candidate.y, size,
                        candidate.cell, true);
        } else {
            drawBroadleaf(image, occupied, candidate.x, candidate.y, size,
                          candidate.cell, true);
        }
        anchors.push_back({candidate.x, candidate.y});
    }
}

void drawLandmarkTrees(Image& image, const Request& request,
                       const Projection& projection,
                       std::vector<uint8_t>& occupied) {
    if (!request.symbols) return;
    const auto drawMark = [&](const preview_symbols::LandmarkTree& mark) {
        const double projectedRadius =
            double(mark.radius) * projection.tileScale();
        const double radius = std::clamp(projectedRadius, 2.5, 42.0);
        const double x = projection.screenX(mark.x);
        const double y = projection.screenZ(mark.z);
        const PreviewCell cell = symbolCell(
            request, int64_t(std::floor(mark.x / WorldWrap::RegionSize)),
            int64_t(std::floor(mark.z / WorldWrap::RegionSize)));
        const auto& shapes = request.symbols->landmarkShapes;
        const preview_symbols::LandmarkShape* shape =
            mark.shape < shapes.size() && shapes[mark.shape].valid()
                ? &shapes[mark.shape]
                : nullptr;
        // Published shapes have already passed the gameplay footing test.
        // Screen-space water and tile edges only clip the projection.
        if (!shape &&
            (projectedRadius < 2.5 || cell.hasFeature(FeatureMask::ICE_SHEET) ||
             (cell.wet() && cell.temperatureC < 0.0f)))
            return;
        if (shape && request.planetSymbols && !shape->crowns.empty() &&
            shape->radius > 0) {
            drawPlanetCrown(image, occupied, mark, *shape, projection, cell);
        } else if (shape && request.overheadSymbols) {
            drawLandmarkShapeOverhead(image, occupied, mark, *shape, projection,
                                      cell);
        } else if (shape) {
            drawLandmarkShapeAngled(image, occupied, mark, *shape, projection,
                                    cell);
        } else if (request.overheadSymbols) {
            drawCanopyOverhead(image, occupied, x, y, radius * 1.2, cell);
        } else {
            drawLandmarkTree(image, occupied, x, y, radius, cell);
        }
    };

    const auto& index = request.symbols->landmarkIndex;
    if (request.spatialSymbols && index.valid()) {
        std::vector<uint32_t> marks;
        const double margin = 2.0 / projection.tileScale();
        index.query(request.x0 * WorldWrap::RegionSize - margin,
                    request.z0 * WorldWrap::RegionSize - margin,
                    request.x1 * WorldWrap::RegionSize + margin,
                    request.z1 * WorldWrap::RegionSize + margin, marks);
        const double referenceX =
            0.5 * (request.x0 + request.x1) * double(WorldWrap::RegionSize);
        const double referenceZ =
            0.5 * (request.z0 + request.z1) * double(WorldWrap::RegionSize);
        for (uint32_t markIndex : marks) {
            if (markIndex >= request.symbols->landmarkTrees.size()) continue;
            preview_symbols::LandmarkTree mark =
                request.symbols->landmarkTrees[markIndex];
            if (request.wrap.enabled())
                mark.x = request.wrap.imageX(mark.x, referenceX);
            if (request.wrap.wrapsZ())
                mark.z = request.wrap.imageZ(mark.z, referenceZ);
            drawMark(mark);
        }
        return;
    }

    // The fitted atlas draws the complete world in one frame. A landmark near
    // either seam therefore needs its wrapped copy, like an ordinary tree
    // billboard, so the coast on both sides shows the same giant tree.
    const double periodX = request.wrap.tiles;
    const double periodZ = request.wrap.depth;
    const int copiesX = request.wrap.enabled() ? 1 : 0;
    const int copiesZ = request.wrap.wrapsZ() ? 1 : 0;
    uint64_t processed = 0;
    for (const auto& mark : request.symbols->landmarkTrees) {
        if ((++processed & 63u) == 0 && request.cancelled &&
            request.cancelled())
            return;
        for (int dz = -copiesZ; dz <= copiesZ; ++dz) {
            for (int dx = -copiesX; dx <= copiesX; ++dx) {
                preview_symbols::LandmarkTree copy = mark;
                copy.x += double(dx) * periodX;
                copy.z += double(dz) * periodZ;
                drawMark(copy);
            }
        }
    }
}

void drawIndividualTrees(Image& image, const Request& request,
                         const Projection& projection,
                         std::vector<uint8_t>& occupied) {
    if (!request.individualTrees || !request.symbols) return;
    uint64_t processed = 0;
    for (const auto& mark : request.symbols->trees) {
        if ((++processed & 1023u) == 0 && request.cancelled &&
            request.cancelled())
            return;
        const double projectedRadius =
            double(mark.radius) * projection.tileScale();
        if (projectedRadius < 1.1) continue;
        const double radius = std::clamp(projectedRadius, 1.1, 34.0);
        const double x = projection.screenX(mark.x);
        const double y = projection.screenZ(mark.z);
        const PreviewCell cell = symbolCell(
            request, int64_t(std::floor(mark.x / WorldWrap::RegionSize)),
            int64_t(std::floor(mark.z / WorldWrap::RegionSize)));
        // Never stamp a tree crown on a land ice sheet or frozen water.
        if (cell.hasFeature(FeatureMask::ICE_SHEET) ||
            (cell.wet() && cell.temperatureC < 0.0f))
            return;
        if (mark.conifer) {
            drawConiferOverhead(image, occupied, x, y, radius / 0.55, cell);
        } else {
            drawCanopyOverhead(image, occupied, x, y, radius / 0.62, cell);
        }
    }
}

void stampTree(Image& image, const preview_trees::Sprite& sprite, double x,
               double y, double width, double height) {
    constexpr int size = preview_trees::Sprite::Size;
    const double left = x - width * .5;
    const double top = y - height * preview_trees::Sprite::Ground;
    for (int row = std::max(0, int(std::floor(top)));
         row < std::min(image.height, int(std::ceil(top + height))); ++row) {
        for (int col = std::max(0, int(std::floor(left)));
             col < std::min(image.width, int(std::ceil(left + width))); ++col) {
            int red = 0, green = 0, blue = 0, alpha = 0;
            // Average coverage with premultiplied color so tiny trees have
            // clean edges and transparent texels cannot darken their leaves.
            for (double dz : {.125, .375, .625, .875})
                for (double dx : {.125, .375, .625, .875}) {
                    const int sx =
                        int(std::floor((col + dx - left) * size / width));
                    const int sy =
                        int(std::floor((row + dz - top) * size / height));
                    if (sx < 0 || sy < 0 || sx >= size || sy >= size) continue;
                    const auto* p = &sprite.rgba[(size_t(sy) * size + sx) * 4];
                    red += p[0] * p[3];
                    green += p[1] * p[3];
                    blue += p[2] * p[3];
                    alpha += p[3];
                }
            if (alpha)
                blendPixel(image, nullptr, col, row,
                           {red / alpha, green / alpha, blue / alpha, 255},
                           float(alpha) / (16.f * 255.f));
        }
    }
}

void drawBillboards(Image& image, const Request& request,
                    const Projection& projection) {
    if (!request.treeSprite) return;
    struct Stamp {
        const preview_trees::Sprite* sprite;
        double x, y, width, height;
    };
    std::vector<Stamp> stamps;
    constexpr double size = WorldWrap::RegionSize;
    const double centerX = (request.x0 + request.x1) * .5 * size;
    const double centerZ = (request.z0 + request.z1) * .5 * size;
    const double scale = projection.tileScale();
    const auto add = [&](double x, double z, float radius, float height,
                         uint8_t species, bool landmark) {
        const bool atlas = request.illustratedAtlas;
        const bool site = request.individualTrees;
        // Nothing grows on an ice sheet or a frozen sea surface. A tree mark
        // whose anchor falls there would stamp a green crown onto the white
        // cover, so drop it instead.
        if (atlas && request.cellAt) {
            const PreviewCell anchor =
                symbolCell(request, int64_t(std::floor(x / size)),
                           int64_t(std::floor(z / size)));
            if (anchor.hasFeature(FeatureMask::ICE_SHEET) ||
                (anchor.wet() && anchor.temperatureC < 0.0f))
                return;
        }
        if (!atlas && !landmark && radius * scale < (site ? .7 : .42)) return;
        const double minimum = atlas      ? (landmark ? 14. : 7.)
                               : landmark ? 5.
                               : site     ? 2.7
                                          : 4.1;
        // Trees are map symbols at atlas scale. A kilometre-wide crown
        // still has a distinctive silhouette without obscuring an island.
        const double maximum =
            atlas ? (landmark ? 25. : 12.) : (landmark ? 156. : 30.);
        const double width = std::clamp(2. * radius * scale, minimum, maximum);
        const double ratio = std::clamp(
            double(height) / std::max(1., 2. * radius) + .27, .87, 2.05);
        const double tall = width * ratio;
        const double px = projection.screenX(request.wrap.imageX(x, centerX));
        const double py = projection.screenZ(request.wrap.imageZ(z, centerZ));
        const double periodX = request.wrap.tiles * projection.pixelsPerTileX;
        const double periodZ = request.wrap.depth * projection.pixelsPerTileZ;
        const int copiesX = atlas && periodX > 0 ? 1 : 0;
        const int copiesZ = atlas && periodZ > 0 ? 1 : 0;
        for (int dz = -copiesZ; dz <= copiesZ; ++dz)
            for (int dx = -copiesX; dx <= copiesX; ++dx) {
                const double sx = px + dx * periodX, sy = py + dz * periodZ;
                if (sx + width * .5 < 0 || sx - width * .5 > image.width ||
                    sy + tall * .17 < 0 || sy - tall * .83 > image.height)
                    continue;
                if (const auto* sprite = request.treeSprite(species))
                    stamps.push_back({sprite, sx, sy, width, tall});
            }
    };
    for (const auto& tree : request.trees)
        add(tree.x, tree.z, tree.radius, tree.height, tree.species, false);
    // Landmarks are drawn from their reduced skeleton by drawLandmarkTrees:
    // the atlas as an angled species silhouette, the closer maps overhead.
    std::sort(stamps.begin(), stamps.end(), [](const auto& a, const auto& b) {
        return std::tie(a.y, a.x, a.width) < std::tie(b.y, b.x, b.width);
    });
    for (const auto& stamp : stamps)
        fillEllipse(image, nullptr, stamp.x + stamp.width * .10,
                    stamp.y + stamp.width * .06, stamp.width * .35,
                    std::max(.55, stamp.width * .12), {44, 60, 43, 255}, .17f);
    for (const auto& stamp : stamps)
        stampTree(image, *stamp.sprite, stamp.x, stamp.y, stamp.width,
                  stamp.height);
}

void buildPlanetRelief(const Request& request, const Image& image,
                       std::vector<uint8_t>& relief) {
    const int width = image.width;
    const int height = image.height;
    const double stepX = (request.x1 - request.x0) / width;
    const double stepZ = (request.z1 - request.z0) / height;
    const auto sample = [&](int x, int z) {
        const auto cell = symbolCell(request, x, z);
        if (cell.wet() || isIce(cell) ||
            cell.hasFeature(FeatureMask::ICE_GRAVE))
            return 0.f;
        return smoothstep(48.f, 430.f, float(cell.landHeightSeaM));
    };

    std::vector<float> heightField(size_t(width) * height);
    for (int y = 0; y < height; ++y) {
        if (frameCancelled(request)) return;
        const double z = request.z0 + (y + .5) * stepZ - .5;
        const int z0 = int(std::floor(z));
        const float fz = float(z - z0);
        for (int x = 0; x < width; ++x) {
            const size_t index = size_t(y) * width + x;
            const auto family = SurfaceFamily(image.families[index]);
            if (image.wet[index] || family == SurfaceFamily::IceSheet ||
                family == SurfaceFamily::SeaIce)
                continue;
            const double at = request.x0 + (x + .5) * stepX - .5;
            const int x0 = int(std::floor(at));
            const float fx = float(at - x0);
            const auto cell = symbolCell(request, int(std::floor(at + .5)),
                                         int(std::floor(z + .5)));
            if (isIce(cell) || cell.hasFeature(FeatureMask::ICE_GRAVE))
                continue;
            const float top = std::lerp(sample(x0, z0), sample(x0 + 1, z0), fx);
            const float bottom =
                std::lerp(sample(x0, z0 + 1), sample(x0 + 1, z0 + 1), fx);
            heightField[index] = std::lerp(top, bottom, fz);
        }
    }

    relief.resize(heightField.size() * 4);
    const auto at = [&](int x, int y) {
        const int px = request.periodicAtlas ? (x % width + width) % width
                                             : std::clamp(x, 0, width - 1);
        const int py = request.periodicAtlas ? (y % height + height) % height
                                             : std::clamp(y, 0, height - 1);
        return heightField[size_t(py) * width + size_t(px)];
    };
    const float slopeX = float(std::clamp(.65 / stepX, .7, 4.5));
    const float slopeZ = float(std::clamp(.65 / stepZ, .7, 4.5));
    for (int y = 0; y < height; ++y) {
        if (frameCancelled(request)) return;
        for (int x = 0; x < width; ++x) {
            const float elevation = at(x, y);
            const float mask = smoothstep(0.f, .12f, elevation);
            const float dx = (at(x - 1, y) - at(x + 1, y)) * slopeX * mask;
            const float dz = (at(x, y - 1) - at(x, y + 1)) * slopeZ * mask;
            const float scale = 127.f / std::sqrt(1.f + dx * dx + dz * dz);
            auto* pixel = &relief[(size_t(y) * width + x) * 4];
            pixel[0] = uint8_t(std::lround(128.f + dx * scale));
            pixel[1] = uint8_t(std::lround(128.f + dz * scale));
            pixel[2] = uint8_t(std::lround(elevation * 255.f));
            pixel[3] = uint8_t(std::lround(mask * 255.f));
        }
    }
}

void drawSymbols(Image& image, const Request& request,
                 const Projection& projection) {
    std::vector<uint8_t> occupied(size_t(image.width) * size_t(image.height),
                                  0);
    if (request.surface) {
        if (request.regionalView)
            drawRivers(image, request, projection, occupied);
        // Ordinary billboards first; landmarks are larger and must stay on
        // top instead of disappearing below a neighbouring small crown.
        if (request.treeSprite) {
            drawBillboards(image, request, projection);
        } else {
            drawIndividualTrees(image, request, projection, occupied);
        }
        drawLandmarkTrees(image, request, projection, occupied);
        return;
    }
    if (request.illustratedAtlas) {
        drawRivers(image, request, projection, occupied);
        drawFeatureSymbols(image, request, projection, occupied);
        drawPeaks(image, request, projection, occupied);
        if (!request.planetSymbols) drawBillboards(image, request, projection);
        drawLandmarkTrees(image, request, projection, occupied);
        return;
    }
    if (!request.smoothSurface) drawIceSheetEdges(image);
    drawSeaIceCracks(image, request, projection);
    drawRivers(image, request, projection, occupied);
    drawFeatureSymbols(image, request, projection, occupied);
    drawPeaks(image, request, projection, occupied);
    drawIndividualTrees(image, request, projection, occupied);
    drawForestAndWetlands(image, request, projection, occupied);
    drawLandmarkTrees(image, request, projection, occupied);
}

// Closer maps sample every region 4 x 4 times and interpolate at display
// resolution. The sample lattice is anchored to world tile zero, so adjacent
// streamed tiles and a full-view render use identical sample positions.
Image rasterizeSampled(const Request& request) {
    Image image;
    if (request.pixelWidth <= 0 || request.pixelHeight <= 0 ||
        !(request.x1 > request.x0) || !(request.z1 > request.z0) ||
        !request.cellAt)
        return image;
    anym::measure::ScopedPhase totalPhase(
        "Preview raster/sampled total",
        size_t(std::max(request.pixelWidth, 0)) *
            size_t(std::max(request.pixelHeight, 0)));
    image.width = request.pixelWidth;
    image.height = request.pixelHeight;
    const size_t count = size_t(image.width) * size_t(image.height);
    image.rgba.assign(count * 4, 0);
    image.wet.assign(count, 0);
    image.families.assign(count, 0);

    const int regionsX = request.regionsX;
    const int regionsZ = request.regionsZ;
    if (regionsX <= 0 || regionsZ <= 0) return Image{};

    const auto canonicalRegionX = [&](int64_t x) -> int64_t {
        if (request.wrap.enabled()) return WorldWrap::mod(x, regionsX);
        if (x < 0 || x >= regionsX) return -1;
        return x;
    };
    const auto canonicalRegionZ = [&](int64_t z) -> int64_t {
        if (request.wrap.wrapsZ()) return WorldWrap::mod(z, regionsZ);
        if (z < 0 || z >= regionsZ) return -1;
        return z;
    };
    const auto canonicalTileX = [&](int64_t value) -> int64_t {
        if (request.wrap.enabled())
            return WorldWrap::mod(value,
                                  int64_t(regionsX) * WorldWrap::RegionSize);
        if (value < 0 || value >= int64_t(regionsX) * WorldWrap::RegionSize)
            return -1;
        return value;
    };
    const auto canonicalTileZ = [&](int64_t value) -> int64_t {
        if (request.wrap.wrapsZ())
            return WorldWrap::mod(value,
                                  int64_t(regionsZ) * WorldWrap::RegionSize);
        if (value < 0 || value >= int64_t(regionsZ) * WorldWrap::RegionSize)
            return -1;
        return value;
    };
    const auto heightAt = [&](int64_t x, int64_t z) -> float {
        const int64_t cx = canonicalRegionX(x);
        const int64_t cz = canonicalRegionZ(z);
        if (cx < 0 || cz < 0) return 0.0f;
        return request.cellAt(int(cx), int(cz)).height;
    };

    const int sampleAxis =
        std::clamp(request.samplesPerRegion, 1, WorldWrap::RegionSize);
    const int sampleStep = std::max(1, WorldWrap::RegionSize / sampleAxis);
    const double x0Tile = request.x0 * double(WorldWrap::RegionSize);
    const double z0Tile = request.z0 * double(WorldWrap::RegionSize);
    const double x1Tile = request.x1 * double(WorldWrap::RegionSize);
    const double z1Tile = request.z1 * double(WorldWrap::RegionSize);

    const int64_t firstKX = int64_t(std::floor(x0Tile / sampleStep)) - 2;
    const int64_t lastKX = int64_t(std::ceil(x1Tile / sampleStep)) + 2;
    const int64_t firstKZ = int64_t(std::floor(z0Tile / sampleStep)) - 2;
    const int64_t lastKZ = int64_t(std::ceil(z1Tile / sampleStep)) + 2;
    const int gridWidth = int(lastKX - firstKX + 1);
    const int gridHeight = int(lastKZ - firstKZ + 1);

    struct Sample {
        Color land{};
        Color water{};
        float wet = 0.0f;
        float publishedWet = 0.0f;
        uint8_t family = 0;
    };
    std::vector<Sample> grid(size_t(gridWidth) * size_t(gridHeight));
    {
        anym::measure::ScopedPhase gridPhase("Preview raster/sample grid",
                                             grid.size());
        for (int64_t kz = firstKZ; kz <= lastKZ; ++kz) {
            if (frameCancelled(request)) return Image{};
            for (int64_t kx = firstKX; kx <= lastKX; ++kx) {
                const int64_t rawX =
                    int64_t(std::floor((double(kx) + 0.5) * sampleStep));
                const int64_t rawZ =
                    int64_t(std::floor((double(kz) + 0.5) * sampleStep));
                const int64_t tileX = canonicalTileX(rawX);
                const int64_t tileZ = canonicalTileZ(rawZ);

                Sample sample;
                if (tileX < 0 || tileZ < 0) {
                    grid[size_t(kz - firstKZ) * gridWidth + (kx - firstKX)] =
                        sample;
                    continue;
                }
                const int64_t regionX =
                    canonicalRegionX(tileX / WorldWrap::RegionSize);
                const int64_t regionZ =
                    canonicalRegionZ(tileZ / WorldWrap::RegionSize);
                if (regionX < 0 || regionZ < 0) {
                    grid[size_t(kz - firstKZ) * gridWidth + (kx - firstKX)] =
                        sample;
                    continue;
                }
                const PreviewCell cell =
                    request.cellAt(int(regionX), int(regionZ));
                PreviewCell dry = cell;
                dry.flags &= uint8_t(~PreviewCell::Wet);
                const float tone = std::clamp((heightAt(regionX + 1, regionZ) -
                                               heightAt(regionX - 1, regionZ) +
                                               heightAt(regionX, regionZ + 1) -
                                               heightAt(regionX, regionZ - 1)) *
                                                  3.0f,
                                              -1.0f, 1.0f);

                const bool ice = isIce(cell);
                // The land side of a mixed pixel is the dry surface palette. A
                // wet sample's land colour is unused because the blend weights
                // it by (1 - coverage); using a beach tone there used to leave
                // yellow flecks inside open water.
                sample.land =
                    ice ? surfaceColor(classifySurface(cell))
                        : applySnow(surfaceColor(classifySurface(dry), tone),
                                    dry);
                sample.family = uint8_t(classifySurface(cell));

                bool wet = cell.wet();
                int depth = 6;
                if (request.tileAt) {
                    const TileSample exact = request.tileAt(tileX, tileZ);
                    wet = exact.wet;
                    const int depthGround = exact.depthGroundY >= 0
                                                ? exact.depthGroundY
                                                : exact.groundY;
                    depth = std::max(0, exact.waterSurfaceY - depthGround);
                } else if (cell.wet()) {
                    depth = std::max(0, cell.landHeightSeaM);
                }
                sample.wet = wet ? 1.0f : 0.0f;
                sample.publishedWet = cell.wet() ? 1.0f : 0.0f;
                sample.water = ice ? sample.land : waterColor(depth);
                grid[size_t(kz - firstKZ) * gridWidth + (kx - firstKX)] =
                    sample;
            }
        }
    }
    anym::measure::count("preview raster samples", grid.size());

    // Published water cells still contain dry shoreline columns; their dry
    // classification is not a land palette (it would read as bare soil). Fill
    // the land side of the sample grid from the nearest published-land sample
    // so a lake edge blends into the surrounding biome instead of drawing a
    // ring of yellow beach flecks.
    std::vector<Color> landFill(grid.size());
    {
        anym::measure::ScopedPhase fillPhase("Preview raster/land fill");
        for (size_t i = 0; i < grid.size(); ++i)
            if (grid[i].publishedWet < 0.5f) landFill[i] = grid[i].land;
        const auto fillLand = [&](int64_t ix, int64_t iz) {
            Color best{};
            double bestDistance = 1e30;
            for (int radius = 1; radius <= 3 && bestDistance > 1e29; ++radius) {
                for (int dz = -radius; dz <= radius; ++dz) {
                    for (int dx = -radius; dx <= radius; ++dx) {
                        if (dx == 0 && dz == 0) continue;
                        const int64_t nx = ix + dx;
                        const int64_t nz = iz + dz;
                        if (nx < 0 || nz < 0 || nx >= gridWidth ||
                            nz >= gridHeight)
                            continue;
                        const size_t ni =
                            size_t(nz) * size_t(gridWidth) + size_t(nx);
                        if (grid[ni].publishedWet >= 0.5f) continue;
                        const double distance = double(dx * dx + dz * dz);
                        if (distance < bestDistance) {
                            bestDistance = distance;
                            best = grid[ni].land;
                        }
                    }
                }
            }
            return bestDistance > 1e29 ? surfaceColor(SurfaceFamily::Sand)
                                       : best;
        };
        for (int64_t iz = 0; iz < gridHeight; ++iz)
            for (int64_t ix = 0; ix < gridWidth; ++ix) {
                const size_t i = size_t(iz) * size_t(gridWidth) + size_t(ix);
                if (grid[i].publishedWet >= 0.5f)
                    landFill[i] = fillLand(ix, iz);
            }

        // A region is a generation unit, not an art unit. Blur the land palette
        // across roughly half a region at sample resolution so adjacent biomes
        // flow into each other instead of showing the 128-tile grid.
        const int blurRadius = std::clamp(sampleAxis / 4, 1, 12);
        if (blurRadius > 0) {
            std::vector<Color> horizontal(landFill.size());
            const auto add = [](Color& sum, const Color& color) {
                sum.r += color.r;
                sum.g += color.g;
                sum.b += color.b;
            };
            for (int64_t iz = 0; iz < gridHeight; ++iz) {
                for (int64_t ix = 0; ix < gridWidth; ++ix) {
                    Color sum{};
                    int count = 0;
                    for (int d = -blurRadius; d <= blurRadius; ++d) {
                        const int64_t x =
                            std::clamp<int64_t>(ix + d, 0, gridWidth - 1);
                        add(sum, landFill[size_t(iz) * size_t(gridWidth) +
                                          size_t(x)]);
                        ++count;
                    }
                    Color& out =
                        horizontal[size_t(iz) * size_t(gridWidth) + size_t(ix)];
                    out = {sum.r / count, sum.g / count, sum.b / count, 255};
                }
            }
            for (int64_t iz = 0; iz < gridHeight; ++iz) {
                for (int64_t ix = 0; ix < gridWidth; ++ix) {
                    Color sum{};
                    int count = 0;
                    for (int d = -blurRadius; d <= blurRadius; ++d) {
                        const int64_t z =
                            std::clamp<int64_t>(iz + d, 0, gridHeight - 1);
                        add(sum, horizontal[size_t(z) * size_t(gridWidth) +
                                            size_t(ix)]);
                        ++count;
                    }
                    Color& out =
                        landFill[size_t(iz) * size_t(gridWidth) + size_t(ix)];
                    out = {sum.r / count, sum.g / count, sum.b / count, 255};
                }
            }
        }
    }
    anym::measure::count("preview raster land samples", landFill.size());

    const double pixelsPerRegionX =
        double(image.width) / (request.x1 - request.x0);
    const double pixelsPerRegionZ =
        double(image.height) / (request.z1 - request.z0);

    const auto sampleCoord = [&](double pixelX, double pixelZ, int64_t& ix,
                                 int64_t& iz, double& fx, double& fz) {
        const double worldX =
            x0Tile + pixelX * double(WorldWrap::RegionSize) / pixelsPerRegionX;
        const double worldZ =
            z0Tile + pixelZ * double(WorldWrap::RegionSize) / pixelsPerRegionZ;
        const double sx = worldX / sampleStep - 0.5 - double(firstKX);
        const double sz = worldZ / sampleStep - 0.5 - double(firstKZ);
        double clampedX = std::clamp(sx, 0.0, double(gridWidth - 1));
        double clampedZ = std::clamp(sz, 0.0, double(gridHeight - 1));
        ix = std::min<int64_t>(int64_t(std::floor(clampedX)), gridWidth - 1);
        iz = std::min<int64_t>(int64_t(std::floor(clampedZ)), gridHeight - 1);
        fx = clampedX - double(ix);
        fz = clampedZ - double(iz);
    };
    const auto sampleAt = [&](int64_t ix, int64_t iz) -> const Sample& {
        ix = std::clamp<int64_t>(ix, 0, gridWidth - 1);
        iz = std::clamp<int64_t>(iz, 0, gridHeight - 1);
        return grid[size_t(iz) * size_t(gridWidth) + size_t(ix)];
    };
    const auto bilinearWet = [&](double pixelX, double pixelZ) {
        int64_t ix = 0;
        int64_t iz = 0;
        double fx = 0.0;
        double fz = 0.0;
        sampleCoord(pixelX, pixelZ, ix, iz, fx, fz);
        const Sample& a = sampleAt(ix, iz);
        const Sample& b = sampleAt(ix + 1, iz);
        const Sample& c = sampleAt(ix, iz + 1);
        const Sample& d = sampleAt(ix + 1, iz + 1);
        const double top = a.wet + (b.wet - a.wet) * fx;
        const double bottom = c.wet + (d.wet - c.wet) * fx;
        return std::clamp(top + (bottom - top) * fz, 0.0, 1.0);
    };
    const auto bilinearLand = [&](int64_t ix, int64_t iz, double fx,
                                  double fz) {
        const auto at = [&](int64_t x, int64_t z) {
            x = std::clamp<int64_t>(x, 0, gridWidth - 1);
            z = std::clamp<int64_t>(z, 0, gridHeight - 1);
            return landFill[size_t(z) * size_t(gridWidth) + size_t(x)];
        };
        const Color a = at(ix, iz);
        const Color b = at(ix + 1, iz);
        const Color c = at(ix, iz + 1);
        const Color d = at(ix + 1, iz + 1);
        const auto channel = [&](int Color::* member) {
            const double top = double(a.*member) +
                               (double(b.*member) - double(a.*member)) * fx;
            const double bottom = double(c.*member) +
                                  (double(d.*member) - double(c.*member)) * fx;
            return clampByte(top + (bottom - top) * fz);
        };
        return Color{channel(&Color::r), channel(&Color::g), channel(&Color::b),
                     255};
    };

    {
        anym::measure::ScopedPhase pixelPhase(
            "Preview raster/pixels",
            size_t(image.width) * size_t(image.height));
        for (int py = 0; py < image.height; ++py) {
            if (frameCancelled(request)) return Image{};
            for (int px = 0; px < image.width; ++px) {
                int64_t ix = 0;
                int64_t iz = 0;
                double fx = 0.0;
                double fz = 0.0;
                sampleCoord(double(px) + 0.5, double(py) + 0.5, ix, iz, fx, fz);
                const Sample& a = sampleAt(ix, iz);
                const Sample& b = sampleAt(ix + 1, iz);
                const Sample& c = sampleAt(ix, iz + 1);
                const Sample& d = sampleAt(ix + 1, iz + 1);
                const auto bilinearWeightedColor = [&](Color Sample::* member,
                                                       float Sample::* mask,
                                                       bool invert) {
                    double totalWeight = 0.0;
                    double red = 0.0;
                    double green = 0.0;
                    double blue = 0.0;
                    const Sample* corners[4] = {&a, &b, &c, &d};
                    const double weights[4] = {(1.0 - fx) * (1.0 - fz),
                                               fx * (1.0 - fz), (1.0 - fx) * fz,
                                               fx * fz};
                    for (int i = 0; i < 4; ++i) {
                        double maskValue = double(corners[i]->*mask);
                        if (invert) maskValue = 1.0 - maskValue;
                        const double weight = weights[i] * maskValue;
                        if (weight <= 0.0) continue;
                        totalWeight += weight;
                        red += double((corners[i]->*member).r) * weight;
                        green += double((corners[i]->*member).g) * weight;
                        blue += double((corners[i]->*member).b) * weight;
                    }
                    if (totalWeight <= 1e-6) return Color{};
                    return Color{clampByte(red / totalWeight),
                                 clampByte(green / totalWeight),
                                 clampByte(blue / totalWeight), 255};
                };
                const double topWet = a.wet + (b.wet - a.wet) * fx;
                const double bottomWet = c.wet + (d.wet - c.wet) * fx;
                float coverage = float(
                    std::clamp(topWet + (bottomWet - topWet) * fz, 0.0, 1.0));
                Color land = bilinearLand(ix, iz, fx, fz);
                Color water =
                    bilinearWeightedColor(&Sample::water, &Sample::wet, false);
                if (water.r == 0 && water.g == 0 && water.b == 0) water = land;
                const Color color = mix(land, water, coverage);
                const size_t index = size_t(py) * image.width + size_t(px);
                image.rgba[index * 4 + 0] = uint8_t(color.r);
                image.rgba[index * 4 + 1] = uint8_t(color.g);
                image.rgba[index * 4 + 2] = uint8_t(color.b);
                image.rgba[index * 4 + 3] = 255;
                image.wet[index] = coverage >= 0.5f ? 1 : 0;
                const Sample& nearest =
                    sampleAt(int64_t(std::llround(double(ix) + fx)),
                             int64_t(std::llround(double(iz) + fz)));
                image.families[index] = nearest.family;
            }
        }
    }

    if (request.outline) {
        anym::measure::ScopedPhase outlinePhase(
            "Preview raster/outline",
            size_t(image.width) * size_t(image.height));
        // The outline follows the same interpolated coverage and asks the
        // sample grid about neighbours just outside the image. Adjacent
        // streamed tiles therefore meet with a continuous stroke instead of a
        // one-pixel gap at their shared edge.
        for (int py = 0; py < image.height; ++py) {
            if (frameCancelled(request)) return Image{};
            for (int px = 0; px < image.width; ++px) {
                const size_t index = size_t(py) * image.width + size_t(px);
                const bool wet = image.wet[index] != 0;
                bool edge = false;
                for (const auto [dx, dz] :
                     {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1},
                      std::pair{0, -1}}) {
                    const bool neighbour =
                        bilinearWet(double(px + dx) + 0.5,
                                    double(py + dz) + 0.5) >= 0.5;
                    if (neighbour != wet) {
                        edge = true;
                        break;
                    }
                }
                if (!edge) continue;
                const Color outline =
                    bankInk(wet, SurfaceFamily(image.families[index]));
                for (int channel = 0; channel < 3; ++channel) {
                    const int base = image.rgba[index * 4 + channel];
                    const int target = channel == 0   ? outline.r
                                       : channel == 1 ? outline.g
                                                      : outline.b;
                    image.rgba[index * 4 + channel] =
                        uint8_t((base * 2 + target) / 3);
                }
            }
        }
    }

    if (request.drawSymbols) {
        anym::measure::ScopedPhase symbolPhase(
            "Preview raster/symbols",
            size_t(image.width) * size_t(image.height));
        drawSymbols(image, request,
                    Projection(request, image.width, image.height));
    }
    return image;
}

Image rasterize(const Request& request) {
    if (request.surface) {
        Image image = preview_surface::rasterize(request);
        if (!image.empty() && request.drawSymbols)
            drawSymbols(image, request,
                        Projection(request, image.width, image.height));
        return image;
    }
    if (request.samplesPerRegion > 0) return rasterizeSampled(request);
    Image image;
    if (request.pixelWidth <= 0 || request.pixelHeight <= 0 ||
        !(request.x1 > request.x0) || !(request.z1 > request.z0) ||
        !request.cellAt)
        return image;
    anym::measure::ScopedPhase totalPhase(
        "Preview raster/atlas total",
        size_t(std::max(request.pixelWidth, 0)) *
            size_t(std::max(request.pixelHeight, 0)));

    image.width = request.pixelWidth;
    image.height = request.pixelHeight;
    const size_t count = size_t(image.width) * size_t(image.height);
    image.rgba.assign(count * 4, 0);
    image.wet.assign(count, 0);
    image.families.assign(count, 0);

    struct Accum {
        float r = 0;
        float g = 0;
        float b = 0;
        float weight = 0;
        float wet = 0;
        float frozen = 0;
    };
    std::vector<Accum> accum(count);

    const double spanX = request.x1 - request.x0;
    const double spanZ = request.z1 - request.z0;
    const double pixelsPerRegionX = double(image.width) / spanX;
    const double pixelsPerRegionZ = double(image.height) / spanZ;
    const int regionsX = request.regionsX;
    const int regionsZ = request.regionsZ;
    if (regionsX <= 0 || regionsZ <= 0) return Image{};

    const auto canonicalRegionX = [&](int64_t x) -> int64_t {
        if (request.wrap.enabled()) return WorldWrap::mod(x, regionsX);
        if (x < 0 || x >= regionsX) return -1;
        return x;
    };
    const auto canonicalRegionZ = [&](int64_t z) -> int64_t {
        if (request.wrap.wrapsZ()) return WorldWrap::mod(z, regionsZ);
        if (z < 0 || z >= regionsZ) return -1;
        return z;
    };
    const auto canonicalTileX = [&](int64_t value) -> int64_t {
        if (request.wrap.enabled())
            return WorldWrap::mod(value,
                                  int64_t(regionsX) * WorldWrap::RegionSize);
        return std::clamp<int64_t>(
            value, 0, int64_t(regionsX) * WorldWrap::RegionSize - 1);
    };
    const auto canonicalTileZ = [&](int64_t value) -> int64_t {
        if (request.wrap.wrapsZ())
            return WorldWrap::mod(value,
                                  int64_t(regionsZ) * WorldWrap::RegionSize);
        return std::clamp<int64_t>(
            value, 0, int64_t(regionsZ) * WorldWrap::RegionSize - 1);
    };
    const auto heightAt = [&](int64_t x, int64_t z, float fallback) -> float {
        const int64_t cx = canonicalRegionX(x);
        const int64_t cz = canonicalRegionZ(z);
        if (cx < 0 || cz < 0) return fallback;
        return request.cellAt(int(cx), int(cz)).height;
    };

    const int64_t firstRegionX = int64_t(std::floor(request.x0));
    const int64_t lastRegionX = int64_t(std::ceil(request.x1));
    const int64_t firstRegionZ = int64_t(std::floor(request.z0));
    const int64_t lastRegionZ = int64_t(std::ceil(request.z1));

    // The small-world atlas interpolates a continuous surface from the
    // reduced region cells. Flat area-weighted cells would expose the 128-tile
    // generation lattice at pocket and 512-region sizes.
    std::vector<uint8_t> coastMask;
    int64_t coastFirstX = 0;
    int64_t coastFirstZ = 0;
    int64_t coastWidth = 0;
    int64_t coastHeight = 0;
    const bool smoothSurface = request.smoothSurface &&
                               pixelsPerRegionX >= 1.0 &&
                               pixelsPerRegionZ >= 1.0;

    // Keep both continuous paint fields so shoreline probes can move the
    // blend without replacing either side with a region's flat swatch.
    const auto coastBlend = [&](float coverage) {
        if (!request.illustratedAtlas) return coverage;
        const float edge = std::clamp(
            float(.67 / std::min(pixelsPerRegionX, pixelsPerRegionZ)), .085f,
            .32f);
        return smoothstep(.5f - edge, .5f + edge, coverage);
    };
    std::vector<std::array<uint8_t, 6>> smoothPaint;
    if (smoothSurface) {
        if (request.tileAt && request.maxRefinedPixels > 0)
            smoothPaint.resize(count);
        anym::measure::ScopedPhase smoothPhase(
            "Preview raster/smooth surface",
            size_t(image.width) * size_t(image.height));
        constexpr int64_t margin = 2;
        const int64_t paintX0 = firstRegionX - margin;
        const int64_t paintX1 = lastRegionX + margin;
        const int64_t paintZ0 = firstRegionZ - margin;
        const int64_t paintZ1 = lastRegionZ + margin;
        const int64_t paintWidth = std::max<int64_t>(1, paintX1 - paintX0);
        const int64_t paintHeight = std::max<int64_t>(1, paintZ1 - paintZ0);

        const auto paintRegionX = [&](int64_t x) -> int64_t {
            if (request.wrap.enabled()) return WorldWrap::mod(x, regionsX);
            return std::clamp<int64_t>(x, 0, regionsX - 1);
        };
        const auto paintRegionZ = [&](int64_t z) -> int64_t {
            if (request.wrap.wrapsZ()) return WorldWrap::mod(z, regionsZ);
            return std::clamp<int64_t>(z, 0, regionsZ - 1);
        };
        const auto paintIndex = [&](int64_t x, int64_t z) {
            return size_t(z - paintZ0) * size_t(paintWidth) +
                   size_t(x - paintX0);
        };

        struct AtlasPaint {
            Color land{};
            Color water{};
            float elevation = 0;
            uint8_t wet = 0;
            uint8_t family = 0;
            uint8_t depression = 0;
            uint8_t cover = 0;
            uint8_t frozen = 0;
            bool coast = false;
        };
        std::vector<AtlasPaint> paint(size_t(paintWidth) * size_t(paintHeight));
        for (int64_t pz = 0; pz < paintHeight; ++pz) {
            if (frameCancelled(request)) return Image{};
            const int64_t regionZ = paintZ0 + pz;
            const int64_t cz = paintRegionZ(regionZ);
            for (int64_t px = 0; px < paintWidth; ++px) {
                const int64_t regionX = paintX0 + px;
                const int64_t cx = paintRegionX(regionX);
                const PreviewCell cell = request.cellAt(int(cx), int(cz));
                AtlasPaint& target = paint[paintIndex(regionX, regionZ)];
                target.wet = cell.wet() ? 1 : 0;
                target.family = uint8_t(classifySurface(cell));
                target.depression = isDepressionCell(cell);

                float tone = 0.0f;
                if (!cell.wet()) {
                    const float west =
                        heightAt(regionX - 1, regionZ, cell.height);
                    const float east =
                        heightAt(regionX + 1, regionZ, cell.height);
                    const float north =
                        heightAt(regionX, regionZ - 1, cell.height);
                    const float south =
                        heightAt(regionX, regionZ + 1, cell.height);
                    tone = std::clamp((east - west + south - north) * 3.0f,
                                      -1.0f, 1.0f);
                }
                PreviewCell dry = cell;
                dry.flags &= uint8_t(~PreviewCell::Wet);
                float cover = snowCover(dry);
                if (landIce(dry)) cover = std::max(cover, .94f);
                target.cover = uint8_t(clampByte(cover * 255.f));
                const bool sheet = landIce(cell);
                const float frozenWater = frozenWaterCover(cell);
                target.frozen =
                    request.illustratedAtlas &&
                    (sheet || (cell.wet() && (cell.snowDepth >= 0.f
                                                  ? frozenWater > 0.f
                                                  : cell.temperatureC < .5f)));
                target.land =
                    isIce(cell)
                        ? surfaceColor(classifySurface(cell))
                        : applySnow(surfaceColor(classifySurface(dry), tone),
                                    dry);
                const float depth = std::max(0.f, -float(cell.landHeightSeaM));
                target.water =
                    isIce(cell)
                        ? target.land
                        : mix(mix(waterColor(0), waterColor(12),
                                  smoothstep(1.f, 20.f, depth)),
                              waterColor(40), smoothstep(20.f, 52.f, depth));
                if (request.illustratedAtlas) {
                    target.land = illustratedLand(dry, tone, target.depression);
                    target.elevation = float(cell.landHeightM);
                    // Water under a land ice sheet is frozen to its surface:
                    // it must not punch blue holes through the white cover.
                    // Ordinary water freezes to a pale ice lid as its annual
                    // temperature falls below freezing, which closes the thin
                    // sea-ice gaps inside an ice sheet.
                    Color water = preview_surface::waterDepthColor(depth);
                    if (sheet) {
                        water = cell.snowDepth >= 0.f
                                    ? Color{232, 240, 245, 255}
                                    : target.land;
                    } else {
                        water = mix(water, {221, 232, 239, 255}, frozenWater);
                    }
                    target.water = water;
                }
                target.coast = cell.land == int8_t(LandType::SHORE) ||
                               cell.hasFeature(FeatureMask::LAKE) ||
                               cell.hasFeature(FeatureMask::OASIS) ||
                               cell.hasFeature(FeatureMask::SWAMP) ||
                               cell.hasFeature(FeatureMask::MARSH);
            }
        }

        // The land side of a wet cell is only visible in the narrow
        // interpolation band at a bank. Fill it from the nearest dry cell so
        // a coast blends into its biome instead of using a seabed/soil tone.
        for (int64_t pz = 0; pz < paintHeight; ++pz) {
            if (frameCancelled(request)) return Image{};
            for (int64_t px = 0; px < paintWidth; ++px) {
                const int64_t regionX = paintX0 + px;
                const int64_t regionZ = paintZ0 + pz;
                AtlasPaint& target = paint[paintIndex(regionX, regionZ)];
                if (!target.wet) continue;
                // An ice-covered water region keeps its own ice surface. It
                // must not borrow a green land palette from a far shore, or
                // partial coverage would paint vegetation into the ice.
                if (target.frozen || target.depression) continue;
                Color best = target.land;
                float elevation = target.elevation;
                uint8_t cover = target.cover;
                uint8_t depression = target.depression;
                uint8_t frozen = target.frozen;
                double bestDistance = 1e30;
                for (int dz = -3; dz <= 3; ++dz) {
                    for (int dx = -3; dx <= 3; ++dx) {
                        if (dx == 0 && dz == 0) continue;
                        const int64_t nx = regionX + dx;
                        const int64_t nz = regionZ + dz;
                        if (nx < paintX0 || nx >= paintX1 || nz < paintZ0 ||
                            nz >= paintZ1)
                            continue;
                        const AtlasPaint& neighbour = paint[paintIndex(nx, nz)];
                        if (neighbour.wet) continue;
                        const double distance = double(dx * dx + dz * dz);
                        if (distance < bestDistance) {
                            bestDistance = distance;
                            best = neighbour.land;
                            elevation = neighbour.elevation;
                            cover = neighbour.cover;
                            depression = neighbour.depression;
                            frozen = neighbour.frozen;
                        }
                    }
                }
                target.land = best;
                target.elevation = elevation;
                target.cover = cover;
                target.depression = depression;
                target.frozen = frozen;
            }
        }

        coastWidth = paintWidth;
        coastHeight = paintHeight;
        coastFirstX = paintX0;
        coastFirstZ = paintZ0;
        coastMask.assign(paint.size(), 0);
        for (size_t i = 0; i < paint.size(); ++i)
            if (paint[i].coast) coastMask[i] = 1;
        // Compare neighbouring water classifications. A wet cell beside dry
        // land (and the dry cell beside water) is a coast even when the whole
        // screen pixel stays inside one region.
        for (int64_t pz = 0; pz < paintHeight; ++pz) {
            for (int64_t px = 0; px < paintWidth; ++px) {
                const size_t index =
                    size_t(pz) * size_t(paintWidth) + size_t(px);
                const uint8_t wet = paint[index].wet;
                bool boundary = false;
                for (int dz = -1; dz <= 1 && !boundary; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dz == 0) continue;
                        const int64_t nx = px + dx;
                        const int64_t nz = pz + dz;
                        if (nx < 0 || nz < 0 || nx >= paintWidth ||
                            nz >= paintHeight)
                            continue;
                        if (paint[size_t(nz) * size_t(paintWidth) + size_t(nx)]
                                .wet != wet) {
                            boundary = true;
                            break;
                        }
                    }
                }
                if (boundary) coastMask[index] = 1;
            }
        }
        // One ring around each water/coast region is refined too, so the exact
        // mask can pull a bank into either side of the reduced classification.
        // Also mark cells adjacent to a lake/coast feature.
        const std::vector<uint8_t> seedCoast = coastMask;
        for (int64_t pz = 0; pz < paintHeight; ++pz) {
            for (int64_t px = 0; px < paintWidth; ++px) {
                const size_t index =
                    size_t(pz) * size_t(paintWidth) + size_t(px);
                if (seedCoast[index]) continue;
                bool coast = false;
                for (int dz = -1; dz <= 1 && !coast; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dz == 0) continue;
                        const int64_t nx = px + dx;
                        const int64_t nz = pz + dz;
                        if (nx < 0 || nz < 0 || nx >= paintWidth ||
                            nz >= paintHeight)
                            continue;
                        if (seedCoast[size_t(nz) * size_t(paintWidth) +
                                      size_t(nx)]) {
                            coast = true;
                            break;
                        }
                    }
                }
                if (coast) coastMask[index] = 1;
            }
        }

        const auto paintAt = [&](int64_t x, int64_t z) -> const AtlasPaint& {
            x = std::clamp<int64_t>(x, paintX0, paintX1 - 1);
            z = std::clamp<int64_t>(z, paintZ0, paintZ1 - 1);
            return paint[paintIndex(x, z)];
        };
        const auto bilinearColor = [](const Color& a, const Color& b,
                                      const Color& c, const Color& d, double fx,
                                      double fz) {
            const auto channel = [&](int Color::* member) {
                const double top = double(a.*member) +
                                   (double(b.*member) - double(a.*member)) * fx;
                const double bottom =
                    double(c.*member) +
                    (double(d.*member) - double(c.*member)) * fx;
                return clampByte(top + (bottom - top) * fz);
            };
            return Color{channel(&Color::r), channel(&Color::g),
                         channel(&Color::b), 255};
        };

        anym::measure::ScopedPhase pixelPhase(
            "Preview raster/smooth pixels",
            size_t(image.width) * size_t(image.height));
        for (int py = 0; py < image.height; ++py) {
            if (frameCancelled(request)) return Image{};
            const double unitZ =
                request.z0 + (double(py) + 0.5) / pixelsPerRegionZ;
            for (int px = 0; px < image.width; ++px) {
                const double unitX =
                    request.x0 + (double(px) + 0.5) / pixelsPerRegionX;
                double gx = unitX - .5, gz = unitZ - .5;
                if (request.illustratedAtlas) {
                    constexpr int side = WorldWrap::RegionSize;
                    const auto noise = [&](uint32_t salt) {
                        return SoilGenerator::field(
                            unitX * side, unitZ * side, 93,
                            request.featureSeed ^ salt, request.wrap.tiles,
                            request.wrap.depth);
                    };
                    gx += .45 * (noise(0x71ba3u) - .5);
                    gz += .45 * (noise(0x2b8f6u) - .5);
                }
                const int64_t iz = int64_t(std::floor(gz));
                const double fz = gz - double(iz);
                const int64_t ix = int64_t(std::floor(gx));
                const double fx = gx - double(ix);

                const AtlasPaint& a = paintAt(ix, iz);
                const AtlasPaint& b = paintAt(ix + 1, iz);
                const AtlasPaint& c = paintAt(ix, iz + 1);
                const AtlasPaint& d = paintAt(ix + 1, iz + 1);
                Color land =
                    bilinearColor(a.land, b.land, c.land, d.land, fx, fz);
                if (request.illustratedAtlas && !request.regionalView) {
                    const float height = float(std::lerp(
                        std::lerp(double(a.elevation), double(b.elevation), fx),
                        std::lerp(double(c.elevation), double(d.elevation), fx),
                        fz));
                    const auto [low, high] = std::minmax(
                        {a.elevation, b.elevation, c.elevation, d.elevation});
                    const float relief = smoothstep(4.f, 24.f, high - low);
                    const float room =
                        1.f - smoothstep(10.f, 25.f,
                                         float((high - low) /
                                               std::min(pixelsPerRegionX,
                                                        pixelsPerRegionZ)));
                    // Broad contour tones follow interpolated heights, and
                    // stay quiet on flats and tightly packed slopes.
                    const float line =
                        1.f -
                        smoothstep(0.f, 6.f,
                                   std::abs(std::remainder(height, 40.f)));
                    const float coverCoverage = std::clamp(
                        float(a.cover * (1.0 - fx) * (1.0 - fz) +
                              b.cover * fx * (1.0 - fz) +
                              c.cover * (1.0 - fx) * fz + d.cover * fx * fz) /
                            255.f,
                        0.f, 1.f);
                    // Snow keeps a cool ink so its contours read as shaded
                    // drifts rather than green terrain lines.
                    const Color contourInk = coverCoverage > .45f
                                                 ? Color{96, 112, 130, 255}
                                                 : Color{68, 83, 69, 255};
                    land = mix(land, contourInk, line * relief * room * .13f);

                    // A dry depression is a lowland, not a raised symbol.
                    // Shade the interpolated floor from the same right-hand
                    // light as the atlas peaks: the inner wall facing the
                    // light brightens and the far wall darkens, so the bowl
                    // reads as ground that falls away. A closer contour
                    // interval exposes the shallow terraces.
                    const float depressionCoverage = std::clamp(
                        float(a.depression * (1.0 - fx) * (1.0 - fz) +
                              b.depression * fx * (1.0 - fz) +
                              c.depression * (1.0 - fx) * fz +
                              d.depression * fx * fz),
                        0.f, 1.f);
                    if (depressionCoverage > .01f) {
                        const float slopeX =
                            float((b.elevation - a.elevation) * (1.f - fz) +
                                  (d.elevation - c.elevation) * fz);
                        const float slopeZ =
                            float((c.elevation - a.elevation) * (1.f - fx) +
                                  (d.elevation - b.elevation) * fx);
                        const float shade = std::clamp(
                            .5f - slopeX / 90.f - slopeZ / 180.f, 0.f, 1.f);
                        const float light = std::lerp(.72f, 1.24f, shade);
                        land = {clampByte(land.r * light),
                                clampByte(land.g * light),
                                clampByte(land.b * light), 255};
                        const float contour =
                            1.f -
                            smoothstep(0.f, 2.5f,
                                       std::abs(std::remainder(height, 12.f)));
                        land = mix(land, {74, 57, 43, 255},
                                   contour * depressionCoverage * relief *
                                       room * .30f);
                    }
                }
                const double wetCoverage = std::clamp(
                    a.wet * (1.0 - fx) * (1.0 - fz) + b.wet * fx * (1.0 - fz) +
                        c.wet * (1.0 - fx) * fz + d.wet * fx * fz,
                    0.0, 1.0);
                const float frozenCoverage = std::clamp(
                    float(a.frozen * (1.0 - fx) * (1.0 - fz) +
                          b.frozen * fx * (1.0 - fz) +
                          c.frozen * (1.0 - fx) * fz + d.frozen * fx * fz),
                    0.f, 1.f);

                Color water =
                    bilinearColor(a.water, b.water, c.water, d.water, fx, fz);
                if (request.illustratedAtlas)
                    water = mix(water, {107, 172, 174, 255},
                                .36f * (1.f - smoothstep(.51f, .92f,
                                                         float(wetCoverage))));
                const Color color =
                    mix(land, water, coastBlend(float(wetCoverage)));

                const size_t index = size_t(py) * image.width + size_t(px);
                if (!smoothPaint.empty())
                    smoothPaint[index] = {uint8_t(land.r),  uint8_t(land.g),
                                          uint8_t(land.b),  uint8_t(water.r),
                                          uint8_t(water.g), uint8_t(water.b)};
                Accum& target = accum[index];
                target.r = float(color.r);
                target.g = float(color.g);
                target.b = float(color.b);
                target.weight = 1.0f;
                target.wet = float(wetCoverage);
                target.frozen = frozenCoverage;
                const AtlasPaint& nearest =
                    paintAt(int64_t(std::llround(double(ix) + fx)),
                            int64_t(std::llround(double(iz) + fz)));
                image.families[index] = nearest.family;
            }
        }
        anym::measure::count("preview raster smooth pixels", count);
    } else {
        // Cheap reduced pass: area-weight each region's colour into the
        // pixels it covers. When the image is larger than the region grid one
        // cell covers several pixels; when it is smaller, several cells share
        // one pixel.
        anym::measure::ScopedPhase broadPhase(
            "Preview raster/broad fill",
            size_t(std::max<int64_t>(0, lastRegionX - firstRegionX)) *
                size_t(std::max<int64_t>(0, lastRegionZ - firstRegionZ)));
        for (int64_t regionZ = firstRegionZ; regionZ < lastRegionZ; ++regionZ) {
            if (frameCancelled(request)) return Image{};
            const int64_t cz = canonicalRegionZ(regionZ);
            if (cz < 0) continue;
            const double regionZ0 = std::max(double(regionZ), request.z0);
            const double regionZ1 = std::min(double(regionZ + 1), request.z1);
            if (!(regionZ1 > regionZ0)) continue;
            const int pixelZ0 = std::clamp(
                int(std::floor((regionZ0 - request.z0) * pixelsPerRegionZ)), 0,
                image.height - 1);
            const int pixelZ1 = std::clamp(
                int(std::ceil((regionZ1 - request.z0) * pixelsPerRegionZ)), 1,
                image.height);

            for (int64_t regionX = firstRegionX; regionX < lastRegionX;
                 ++regionX) {
                const int64_t cx = canonicalRegionX(regionX);
                if (cx < 0) continue;
                const double regionX0 = std::max(double(regionX), request.x0);
                const double regionX1 =
                    std::min(double(regionX + 1), request.x1);
                if (!(regionX1 > regionX0)) continue;
                const int pixelX0 = std::clamp(
                    int(std::floor((regionX0 - request.x0) * pixelsPerRegionX)),
                    0, image.width - 1);
                const int pixelX1 = std::clamp(
                    int(std::ceil((regionX1 - request.x0) * pixelsPerRegionX)),
                    1, image.width);

                const PreviewCell cell = request.cellAt(int(cx), int(cz));
                float tone = 0.0f;
                if (!cell.wet()) {
                    const float west =
                        heightAt(regionX - 1, regionZ, cell.height);
                    const float east =
                        heightAt(regionX + 1, regionZ, cell.height);
                    const float north =
                        heightAt(regionX, regionZ - 1, cell.height);
                    const float south =
                        heightAt(regionX, regionZ + 1, cell.height);
                    tone = std::clamp((east - west + south - north) * 3.0f,
                                      -1.0f, 1.0f);
                }
                Color color;
                if (request.illustratedAtlas) {
                    if (cell.wet() && !landIce(cell)) {
                        color = preview_surface::waterDepthColor(
                            std::max(0.f, -float(cell.landHeightSeaM)));
                        if (cell.snowDepth >= 0.f || cell.temperatureC < .5f)
                            color = mix(color, {221, 232, 239, 255},
                                        frozenWaterCover(cell));
                    } else {
                        color =
                            illustratedLand(cell, tone, isDepressionCell(cell));
                    }
                } else {
                    color = applySnow(surfaceColor(classifySurface(cell), tone),
                                      cell);
                }

                for (int py = pixelZ0; py < pixelZ1; ++py) {
                    const double overlapZ =
                        std::min(regionZ1, request.z0 + double(py + 1) /
                                                            pixelsPerRegionZ) -
                        std::max(regionZ0,
                                 request.z0 + double(py) / pixelsPerRegionZ);
                    if (!(overlapZ > 0.0)) continue;
                    for (int px = pixelX0; px < pixelX1; ++px) {
                        const double overlapX =
                            std::min(regionX1,
                                     request.x0 +
                                         double(px + 1) / pixelsPerRegionX) -
                            std::max(
                                regionX0,
                                request.x0 + double(px) / pixelsPerRegionX);
                        if (!(overlapX > 0.0)) continue;
                        const float area = float(overlapX * overlapZ);
                        Accum& target = accum[size_t(py) * image.width + px];
                        target.r += color.r * area;
                        target.g += color.g * area;
                        target.b += color.b * area;
                        target.weight += area;
                        if (cell.wet()) target.wet += area;
                        if (request.illustratedAtlas &&
                            (landIce(cell) ||
                             (cell.wet() && cell.temperatureC < 0.5f)))
                            target.frozen += area;
                    }
                }
            }
        }
    }

    // Spend extra exact samples on pixels whose reduced data is mixed, may
    // hide a lake/river/wetland, or belong to a coastal region. The sampled
    // boundary is also the one the outline below follows.
    const int sampleAxis = std::max(1, request.refineSamplesPerAxis % 2 == 0
                                           ? request.refineSamplesPerAxis + 1
                                           : request.refineSamplesPerAxis);
    const int sampleCount = sampleAxis * sampleAxis;
    int refinedPixels = 0;
    const bool canRefine =
        request.tileAt && sampleAxis > 1 && request.maxRefinedPixels > 0;
    const auto regionIsCoast = [&](int64_t x, int64_t z) {
        if (coastMask.empty()) return false;
        if (x < coastFirstX || z < coastFirstZ ||
            x >= coastFirstX + coastWidth || z >= coastFirstZ + coastHeight)
            return false;
        return coastMask[size_t(z - coastFirstZ) * size_t(coastWidth) +
                         size_t(x - coastFirstX)] != 0;
    };
    {
        anym::measure::ScopedPhase probePhase(
            "Preview raster/shoreline probes",
            size_t(image.width) * size_t(image.height));
        const auto probeRow = [&](int py, int& refinedPixels) {
            for (int px = 0; px < image.width; ++px) {
                const size_t index = size_t(py) * image.width + px;
                Accum& target = accum[index];
                if (target.weight <= 0.0f) continue;

                const double unitX =
                    request.x0 + (double(px) + 0.5) / pixelsPerRegionX;
                const double unitZ =
                    request.z0 + (double(py) + 0.5) / pixelsPerRegionZ;
                const int64_t rawRegionX = int64_t(std::floor(unitX));
                const int64_t rawRegionZ = int64_t(std::floor(unitZ));
                const int64_t centerX = canonicalRegionX(rawRegionX);
                const int64_t centerZ = canonicalRegionZ(rawRegionZ);
                const PreviewCell centerCell =
                    centerX >= 0 && centerZ >= 0
                        ? request.cellAt(int(centerX), int(centerZ))
                        : PreviewCell{};
                if (request.illustratedAtlas && isDepressionCell(centerCell) &&
                    target.wet * 2.f < target.weight)
                    image.families[index] = uint8_t(SurfaceFamily::DryBasin);
                else if (!smoothSurface)
                    image.families[index] =
                        uint8_t(classifySurface(centerCell));

                const float wetFraction = target.wet / target.weight;
                const bool mixed = wetFraction > 0.02f && wetFraction < 0.98f;
                const bool knownWater =
                    cellHas(centerCell, FeatureMask::LAKE) ||
                    cellHas(centerCell, FeatureMask::OASIS) ||
                    cellHas(centerCell, FeatureMask::SWAMP) ||
                    cellHas(centerCell, FeatureMask::MARSH);
                const bool feature =
                    knownWater || cellHas(centerCell, FeatureMask::BEACH);
                const bool coastal = request.refineBoundaries &&
                                     regionIsCoast(rawRegionX, rawRegionZ);

                if (!canRefine ||
                    (!request.refineAll && !mixed && !feature && !coastal) ||
                    refinedPixels >= request.maxRefinedPixels)
                    continue;

                const double regionX0 =
                    request.x0 + double(px) / pixelsPerRegionX;
                const double regionX1 =
                    request.x0 + double(px + 1) / pixelsPerRegionX;
                const double regionZ0 =
                    request.z0 + double(py) / pixelsPerRegionZ;
                const double regionZ1 =
                    request.z0 + double(py + 1) / pixelsPerRegionZ;
                const double tileX0 = regionX0 * double(WorldWrap::RegionSize);
                const double tileX1 = regionX1 * double(WorldWrap::RegionSize);
                const double tileZ0 = regionZ0 * double(WorldWrap::RegionSize);
                const double tileZ1 = regionZ1 * double(WorldWrap::RegionSize);

                double red = 0.0;
                double green = 0.0;
                double blue = 0.0;
                int wetSamples = 0;
                int unresolved = 0;
                for (int sy = 0; sy < sampleAxis; ++sy) {
                    const double fz = (double(sy) + 0.5) / sampleAxis;
                    int64_t tileZ =
                        int64_t(std::floor(tileZ0 + fz * (tileZ1 - tileZ0)));
                    tileZ = canonicalTileZ(tileZ);
                    const int64_t sampleRegionZ =
                        canonicalRegionZ(tileZ / WorldWrap::RegionSize);
                    for (int sx = 0; sx < sampleAxis; ++sx) {
                        const double fx = (double(sx) + 0.5) / sampleAxis;
                        int64_t tileX = int64_t(
                            std::floor(tileX0 + fx * (tileX1 - tileX0)));
                        tileX = canonicalTileX(tileX);
                        const TileSample sample = request.tileAt(tileX, tileZ);
                        if (!sample.resolved) {
                            ++unresolved;
                            continue;
                        }
                        if (smoothSurface) {
                            wetSamples += sample.wet;
                            continue;
                        }
                        Color color;
                        if (sample.wet) {
                            ++wetSamples;
                            color = waterColor(std::max(
                                0, sample.waterSurfaceY - sample.groundY));
                        } else {
                            const int64_t sampleRegionX =
                                canonicalRegionX(tileX / WorldWrap::RegionSize);
                            const PreviewCell sampleCell =
                                sampleRegionX >= 0 && sampleRegionZ >= 0
                                    ? request.cellAt(int(sampleRegionX),
                                                     int(sampleRegionZ))
                                    : centerCell;
                            color = applySnow(
                                surfaceColor(classifySurface(sampleCell), 0.0f),
                                sampleCell);
                        }
                        red += color.r;
                        green += color.g;
                        blue += color.b;
                    }
                }
                if (smoothSurface) {
                    const float coverage =
                        (wetSamples + unresolved * wetFraction) / sampleCount;
                    const auto& paint = smoothPaint[index];
                    const Color color = mix({paint[0], paint[1], paint[2], 255},
                                            {paint[3], paint[4], paint[5], 255},
                                            coastBlend(coverage));
                    target = {float(color.r), float(color.g), float(color.b),
                              1.f, coverage};
                    ++refinedPixels;
                    continue;
                }
                if (unresolved) continue;
                if (wetSamples == 0 && wetFraction > 0.5f && knownWater) {
                    // A known lake or wetland region can have a deferred exact
                    // footprint. Its published region map already proves
                    // connected water here, so a missing mask must not erase
                    // it. Ordinary coastal regions trust the exact shoreline.
                    continue;
                }
                target.r = float(red);
                target.g = float(green);
                target.b = float(blue);
                target.weight = float(sampleCount);
                target.wet = float(wetSamples);
                ++refinedPixels;
            }
        };
        // A partial budget must keep scan order. Full smooth atlases have
        // independent pixel outputs and immutable region paint by now.
        if (request.parallelShoreline && smoothSurface && canRefine &&
            size_t(request.maxRefinedPixels) >= count && count >= 65536) {
            std::vector<int> refined(image.height);
            BS::thread_pool workers(
                std::clamp(std::thread::hardware_concurrency(), 1u, 6u));
            auto jobs = workers.submit_loop(
                0, image.height,
                [&](int y) {
                    if (!frameCancelled(request)) probeRow(y, refined[y]);
                },
                workers.get_thread_count() * 8);
            jobs.wait();
            jobs.get();
            if (frameCancelled(request)) return Image{};
            for (int n : refined) refinedPixels += n;
        } else {
            for (int py = 0; py < image.height; ++py) {
                if (frameCancelled(request)) return Image{};
                probeRow(py, refinedPixels);
            }
        }
        anym::measure::count("preview refined pixels", refinedPixels);
        if (request.refineBoundaries) {
            anym::measure::count("preview atlas fine probe pixels",
                                 refinedPixels);
            anym::measure::count("preview atlas fine probe samples",
                                 size_t(refinedPixels) * size_t(sampleCount));
        }
    }
    anym::measure::count("preview raster pixels", count);
    anym::measure::noteScalar("preview atlas smooth surface",
                              smoothSurface ? 1.0 : 0.0);

    for (size_t i = 0; i < count; ++i) {
        const Accum& target = accum[i];
        if (target.weight <= 0.0f) {
            image.wet[i] = 0;
            continue;
        }
        const float inverse = 1.0f / target.weight;
        image.rgba[i * 4 + 0] = uint8_t(clampByte(target.r * inverse));
        image.rgba[i * 4 + 1] = uint8_t(clampByte(target.g * inverse));
        image.rgba[i * 4 + 2] = uint8_t(clampByte(target.b * inverse));
        image.rgba[i * 4 + 3] = 255;
        image.wet[i] = target.wet * 2.0f >= target.weight ? 1 : 0;
    }

    if (request.outline) {
        anym::measure::ScopedPhase outlinePhase(
            "Preview raster/outline",
            size_t(image.width) * size_t(image.height));
        // Narrow outline on the same sampled water/land boundary. Neighbour
        // lookups cross the X seam when the footprint covers exactly one
        // period, so a wrapped world has no false vertical line at the seam.
        const bool seamX =
            request.wrap.enabled() && std::abs(spanX - double(regionsX)) < 1e-6;
        const bool seamZ =
            request.wrap.wrapsZ() && std::abs(spanZ - double(regionsZ)) < 1e-6;
        const auto neighbourCoverage = [&](int x, int z, bool& valid) -> float {
            if (x < 0) {
                if (!seamX) {
                    valid = false;
                    return false;
                }
                x += image.width;
            } else if (x >= image.width) {
                if (!seamX) {
                    valid = false;
                    return false;
                }
                x -= image.width;
            }
            if (z < 0) {
                if (!seamZ) {
                    valid = false;
                    return false;
                }
                z += image.height;
            } else if (z >= image.height) {
                if (!seamZ) {
                    valid = false;
                    return false;
                }
                z -= image.height;
            }
            valid = true;
            const auto& sample = accum[size_t(z) * image.width + x];
            return sample.weight > 0.f ? sample.wet / sample.weight : 0.f;
        };

        for (int py = 0; py < image.height; ++py) {
            if (frameCancelled(request)) return Image{};
            for (int px = 0; px < image.width; ++px) {
                const size_t index = size_t(py) * image.width + px;
                if (image.rgba[index * 4 + 3] == 0) continue;
                const auto& sample = accum[index];
                // A frozen surface is continuous ice, not a bank: do not ink
                // the outline of lakes or seas caught under an ice sheet.
                if (sample.frozen * 2.0f >= sample.weight) continue;
                const bool wet = image.wet[index] != 0;
                const float coverage = sample.wet / sample.weight;
                float ink = 0.f;
                for (const auto [dx, dz] :
                     {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1},
                      std::pair{0, -1}}) {
                    bool valid = false;
                    const float neighbour =
                        neighbourCoverage(px + dx, py + dz, valid);
                    if (!valid) continue;
                    if (smoothSurface) {
                        const float gradient = std::abs(coverage - neighbour);
                        const float distance =
                            std::abs(coverage - .5f) / std::max(.01f, gradient);
                        ink = std::max(
                            ink, gradient *
                                     (1.f - smoothstep(.15f, 1.15f, distance)));
                    } else if ((neighbour >= .5f) != wet) {
                        ink = 1.f;
                        break;
                    }
                }
                if (ink <= 0.f) continue;

                const Color outline =
                    bankInk(wet, SurfaceFamily(image.families[index]));
                for (int channel = 0; channel < 3; ++channel) {
                    const int base = image.rgba[index * 4 + channel];
                    const int target = channel == 0   ? outline.r
                                       : channel == 1 ? outline.g
                                                      : outline.b;
                    image.rgba[index * 4 + channel] = uint8_t(clampByte(
                        std::lerp(float(base), float(target), ink / 3.f)));
                }
            }
        }
    }

    if (request.terrainRgba) *request.terrainRgba = image.rgba;
    if (request.planetReliefRgba)
        buildPlanetRelief(request, image, *request.planetReliefRgba);
    if (frameCancelled(request)) return {};
    if (request.planetRgba) {
        Image planet = image;
        Request overhead = request;
        overhead.overheadSymbols = true;
        overhead.planetSymbols = true;
        drawSymbols(planet, overhead,
                    Projection(overhead, planet.width, planet.height));
        *request.planetRgba = std::move(planet.rgba);
    }
    if (request.drawSymbols && (!request.cancelled || !request.cancelled())) {
        anym::measure::ScopedPhase symbolPhase(
            "Preview raster/symbols",
            size_t(image.width) * size_t(image.height));
        drawSymbols(image, request,
                    Projection(request, image.width, image.height));
    }
    return image;
}

namespace {

bool appendMipChain(std::vector<uint8_t>& pixels, int width, int height,
                    bool periodic, const std::function<bool()>& cancelled) {
    if (width <= 0 || height <= 0 ||
        pixels.size() != size_t(width) * height * 4)
        return false;

    size_t base = 0;
    size_t capacity = pixels.size();
    for (int w = width, h = height; w > 1 || h > 1;) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        capacity += size_t(w) * h * 4;
    }
    pixels.reserve(capacity);

    const auto at = [periodic](int index, int size) {
        if (periodic) return (index % size + size) % size;
        return std::clamp(index, 0, size - 1);
    };
    while (width > 1 || height > 1) {
        const int w = std::max(1, width / 2);
        const int h = std::max(1, height / 2);
        const size_t next = pixels.size();
        pixels.resize(next + size_t(w) * h * 4);
        for (int y = 0; y < h; ++y) {
            if (cancelled && cancelled()) return false;
            const float sy = (float(y) + .5f) * height / h - .5f;
            const int j = int(std::floor(sy));
            const int j1 = at(j + 1, height);
            const float ty = sy - j;
            for (int x = 0; x < w; ++x) {
                const float sx = (float(x) + .5f) * width / w - .5f;
                const int i = int(std::floor(sx));
                const int i1 = at(i + 1, width);
                const float tx = sx - i;
                const auto pixel = [&](int px, int py) {
                    return pixels.data() + base + (size_t(py) * width + px) * 4;
                };
                const auto* a = pixel(i, j);
                const auto* b = pixel(i1, j);
                const auto* c = pixel(i, j1);
                const auto* d = pixel(i1, j1);
                auto* out = pixels.data() + next + (size_t(y) * w + x) * 4;
                for (int channel = 0; channel < 4; ++channel) {
                    const float top =
                        std::lerp(float(a[channel]), float(b[channel]), tx);
                    const float bottom =
                        std::lerp(float(c[channel]), float(d[channel]), tx);
                    out[channel] =
                        uint8_t(std::lround(std::lerp(top, bottom, ty)));
                }
            }
        }
        base = next;
        width = w;
        height = h;
    }
    return true;
}

}  // namespace

bool appendPeriodicMipmaps(std::vector<uint8_t>& pixels, int width, int height,
                           const std::function<bool()>& cancelled) {
    return appendMipChain(pixels, width, height, true, cancelled);
}

bool appendClampedMipmaps(std::vector<uint8_t>& pixels, int width, int height,
                          const std::function<bool()>& cancelled) {
    return appendMipChain(pixels, width, height, false, cancelled);
}

void symmetrizeSphereAtlasEdges(std::vector<uint8_t>& pixels, int width,
                                int height) {
    if (width < 2 || height < 2 || pixels.size() < size_t(width) * height * 4)
        return;
    using Point = std::pair<int, int>;
    size_t offset = 0;
    int w = width;
    int h = height;
    while (w >= 2 && h >= 2 &&
           offset + size_t(w) * size_t(h) * 4 <= pixels.size()) {
        const auto* level = pixels.data() + offset;
        const auto get = [&](int x, int y, int c) {
            return int(
                level[(size_t(y) * size_t(w) + size_t(x)) * 4 + size_t(c)]);
        };
        const auto set = [&](int x, int y, const std::array<int, 4>& value) {
            auto* p = &pixels[offset + (size_t(y) * size_t(w) + size_t(x)) * 4];
            for (int c = 0; c < 4; ++c) p[c] = uint8_t(value[size_t(c)]);
        };
        const auto average = [&](std::initializer_list<Point> points) {
            std::array<int, 4> value{};
            for (const auto& [x, y] : points)
                for (int c = 0; c < 4; ++c) value[size_t(c)] += get(x, y, c);
            for (int c = 0; c < 4; ++c)
                value[size_t(c)] = int(std::lround(double(value[size_t(c)]) /
                                                   double(points.size())));
            return value;
        };
        // All four atlas corners represent the South Pole. Keep them equal.
        const std::array<Point, 4> corners{
            Point{0, 0}, Point{w - 1, 0}, Point{0, h - 1}, Point{w - 1, h - 1}};
        const auto corner =
            average({corners[0], corners[1], corners[2], corners[3]});
        for (const auto& [x, y] : corners) set(x, y, corner);
        // Each square edge folds onto itself with the opposite coordinate.
        for (int y = 1; y < h - 1 - y; ++y) {
            const auto left = average({{0, y}, {0, h - 1 - y}});
            set(0, y, left);
            set(0, h - 1 - y, left);
            const auto right = average({{w - 1, y}, {w - 1, h - 1 - y}});
            set(w - 1, y, right);
            set(w - 1, h - 1 - y, right);
        }
        for (int x = 1; x < w - 1 - x; ++x) {
            const auto bottom = average({{x, 0}, {w - 1 - x, 0}});
            set(x, 0, bottom);
            set(w - 1 - x, 0, bottom);
            const auto top = average({{x, h - 1}, {w - 1 - x, h - 1}});
            set(x, h - 1, top);
            set(w - 1 - x, h - 1, top);
        }
        offset += size_t(w) * size_t(h) * 4;
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
}

}  // namespace preview_raster
