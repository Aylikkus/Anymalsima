#include "world/preview/preview_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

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

bool isIce(const PreviewCell& cell) {
    return cellHas(cell, FeatureMask::ICE_SHEET) ||
           cellHas(cell, FeatureMask::GLACIER) ||
           cellHas(cell, FeatureMask::SEA_ICE);
}

}  // namespace

SurfaceFamily classifySurface(const PreviewCell& cell) {
    if (cellHas(cell, FeatureMask::ICE_SHEET) ||
        cellHas(cell, FeatureMask::GLACIER))
        return SurfaceFamily::IceSheet;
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

    // Three discrete relief tones from the neighbouring region heights.
    const int step = reliefTone < -0.35f ? -8 : reliefTone > 0.35f ? 8 : 0;
    return {std::clamp(color.r + step, 0, 255),
            std::clamp(color.g + step, 0, 255),
            std::clamp(color.b + step, 0, 255), 255};
}

Color applySnow(const Color& base, const PreviewCell& cell) {
    if (cell.wet() || cell.land == int8_t(LandType::DEPRESSION)) return base;
    if (cell.height < 0.5f) return base;
    const float cold = smoothstep(2.0f, -15.0f, cell.temperatureC);
    const float humid = smoothstep(0.1f, 0.6f, cell.humidity);
    const float high = smoothstep(0.55f, 0.78f, cell.height);
    const float cover = cold * humid * high;
    if (cover <= 0.01f) return base;
    return mix(base, {228, 236, 243, 255}, cover * 0.85f);
}

Image rasterize(const Request& request) {
    Image image;
    if (request.pixelWidth <= 0 || request.pixelHeight <= 0 ||
        !(request.x1 > request.x0) || !(request.z1 > request.z0) ||
        !request.cellAt)
        return image;

    image.width = request.pixelWidth;
    image.height = request.pixelHeight;
    const size_t count = size_t(image.width) * size_t(image.height);
    image.rgba.assign(count * 4, 0);
    image.wet.assign(count, 0);

    struct Accum {
        float r = 0;
        float g = 0;
        float b = 0;
        float weight = 0;
        float wet = 0;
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

    // Cheap broad pass: area-weight each region's colour into the pixels it
    // covers. When the image is larger than the region grid one cell covers
    // several pixels; when it is smaller, several cells share one pixel.
    for (int64_t regionZ = firstRegionZ; regionZ < lastRegionZ; ++regionZ) {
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

        for (int64_t regionX = firstRegionX; regionX < lastRegionX; ++regionX) {
            const int64_t cx = canonicalRegionX(regionX);
            if (cx < 0) continue;
            const double regionX0 = std::max(double(regionX), request.x0);
            const double regionX1 = std::min(double(regionX + 1), request.x1);
            if (!(regionX1 > regionX0)) continue;
            const int pixelX0 = std::clamp(
                int(std::floor((regionX0 - request.x0) * pixelsPerRegionX)), 0,
                image.width - 1);
            const int pixelX1 = std::clamp(
                int(std::ceil((regionX1 - request.x0) * pixelsPerRegionX)), 1,
                image.width);

            const PreviewCell cell = request.cellAt(int(cx), int(cz));
            float tone = 0.0f;
            if (!cell.wet() && !isIce(cell)) {
                const float west = heightAt(regionX - 1, regionZ, cell.height);
                const float east = heightAt(regionX + 1, regionZ, cell.height);
                const float north = heightAt(regionX, regionZ - 1, cell.height);
                const float south = heightAt(regionX, regionZ + 1, cell.height);
                tone = std::clamp((east - west + south - north) * 3.0f, -1.0f,
                                  1.0f);
            }
            const Color color =
                applySnow(surfaceColor(classifySurface(cell), tone), cell);

            for (int py = pixelZ0; py < pixelZ1; ++py) {
                const double overlapZ =
                    std::min(regionZ1,
                             request.z0 + double(py + 1) / pixelsPerRegionZ) -
                    std::max(regionZ0,
                             request.z0 + double(py) / pixelsPerRegionZ);
                if (!(overlapZ > 0.0)) continue;
                for (int px = pixelX0; px < pixelX1; ++px) {
                    const double overlapX =
                        std::min(regionX1, request.x0 + double(px + 1) /
                                                            pixelsPerRegionX) -
                        std::max(regionX0,
                                 request.x0 + double(px) / pixelsPerRegionX);
                    if (!(overlapX > 0.0)) continue;
                    const float area = float(overlapX * overlapZ);
                    Accum& target = accum[size_t(py) * image.width + px];
                    target.r += color.r * area;
                    target.g += color.g * area;
                    target.b += color.b * area;
                    target.weight += area;
                    if (cell.wet()) target.wet += area;
                }
            }
        }
    }

    // Spend extra exact samples on pixels whose reduced data is mixed or may
    // hide a lake, river or wetland. The sampled boundary is also the one the
    // outline below follows.
    const int sampleAxis = std::max(1, request.refineSamplesPerAxis % 2 == 0
                                           ? request.refineSamplesPerAxis + 1
                                           : request.refineSamplesPerAxis);
    const int sampleCount = sampleAxis * sampleAxis;
    int refinedPixels = 0;
    const bool canRefine =
        request.tileAt && sampleAxis > 1 && request.maxRefinedPixels > 0;

    for (int py = 0; py < image.height; ++py) {
        for (int px = 0; px < image.width; ++px) {
            const size_t index = size_t(py) * image.width + px;
            Accum& target = accum[index];
            if (target.weight <= 0.0f) continue;

            const double unitX =
                request.x0 + (double(px) + 0.5) / pixelsPerRegionX;
            const double unitZ =
                request.z0 + (double(py) + 0.5) / pixelsPerRegionZ;
            const int64_t centerX =
                canonicalRegionX(int64_t(std::floor(unitX)));
            const int64_t centerZ =
                canonicalRegionZ(int64_t(std::floor(unitZ)));
            const PreviewCell centerCell =
                centerX >= 0 && centerZ >= 0
                    ? request.cellAt(int(centerX), int(centerZ))
                    : PreviewCell{};

            const float wetFraction = target.wet / target.weight;
            const bool mixed = wetFraction > 0.02f && wetFraction < 0.98f;
            const bool feature = cellHas(centerCell, FeatureMask::LAKE) ||
                                 cellHas(centerCell, FeatureMask::OASIS) ||
                                 cellHas(centerCell, FeatureMask::SWAMP) ||
                                 cellHas(centerCell, FeatureMask::MARSH) ||
                                 centerCell.previewRiver();

            if (!canRefine || (!request.refineAll && !mixed && !feature) ||
                refinedPixels >= request.maxRefinedPixels)
                continue;

            const double regionX0 = request.x0 + double(px) / pixelsPerRegionX;
            const double regionX1 =
                request.x0 + double(px + 1) / pixelsPerRegionX;
            const double regionZ0 = request.z0 + double(py) / pixelsPerRegionZ;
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
            for (int sy = 0; sy < sampleAxis; ++sy) {
                const double fz = (double(sy) + 0.5) / sampleAxis;
                int64_t tileZ =
                    int64_t(std::floor(tileZ0 + fz * (tileZ1 - tileZ0)));
                tileZ = canonicalTileZ(tileZ);
                const int64_t sampleRegionZ =
                    canonicalRegionZ(tileZ / WorldWrap::RegionSize);
                for (int sx = 0; sx < sampleAxis; ++sx) {
                    const double fx = (double(sx) + 0.5) / sampleAxis;
                    int64_t tileX =
                        int64_t(std::floor(tileX0 + fx * (tileX1 - tileX0)));
                    tileX = canonicalTileX(tileX);
                    const int64_t sampleRegionX =
                        canonicalRegionX(tileX / WorldWrap::RegionSize);
                    const PreviewCell sampleCell =
                        sampleRegionX >= 0 && sampleRegionZ >= 0
                            ? request.cellAt(int(sampleRegionX),
                                             int(sampleRegionZ))
                            : centerCell;

                    const TileSample sample = request.tileAt(tileX, tileZ);
                    Color color;
                    if (sample.wet) {
                        ++wetSamples;
                        color = waterColor(
                            std::max(0, sample.waterSurfaceY - sample.groundY));
                    } else {
                        color = applySnow(
                            surfaceColor(classifySurface(sampleCell), 0.0f),
                            sampleCell);
                    }
                    red += color.r;
                    green += color.g;
                    blue += color.b;
                }
            }
            if (wetSamples == 0 && wetFraction > 0.5f) {
                // The published region map already proves connected water
                // here; a missing exact mask must not erase the coast.
                continue;
            }
            target.r = float(red);
            target.g = float(green);
            target.b = float(blue);
            target.weight = float(sampleCount);
            target.wet = float(wetSamples);
            ++refinedPixels;
        }
    }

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

    if (!request.outline) return image;

    // Narrow outline on the same sampled water/land boundary. Neighbour
    // lookups cross the X seam when the footprint covers exactly one period,
    // so a wrapped world has no false vertical line at the seam.
    const bool seamX =
        request.wrap.enabled() && std::abs(spanX - double(regionsX)) < 1e-6;
    const bool seamZ =
        request.wrap.wrapsZ() && std::abs(spanZ - double(regionsZ)) < 1e-6;
    const auto neighbourWet = [&](int x, int z, bool& valid) -> bool {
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
        return image.wet[size_t(z) * image.width + x] != 0;
    };

    for (int py = 0; py < image.height; ++py) {
        for (int px = 0; px < image.width; ++px) {
            const size_t index = size_t(py) * image.width + px;
            if (image.rgba[index * 4 + 3] == 0) continue;
            const bool wet = image.wet[index] != 0;
            bool edge = false;
            for (const auto [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0},
                                        std::pair{0, 1}, std::pair{0, -1}}) {
                bool valid = false;
                const bool neighbour = neighbourWet(px + dx, py + dz, valid);
                if (valid && neighbour != wet) {
                    edge = true;
                    break;
                }
            }
            if (!edge) continue;

            const Color outline =
                wet ? Color{14, 32, 54, 255} : Color{32, 46, 44, 255};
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
    return image;
}

}  // namespace preview_raster
