#include "world/preview/preview_surface.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <unordered_map>

#include "core/measurement.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/topology/surface_topology.hpp"

namespace preview_surface {
namespace {

float fade(float low, float high, float value) {
    const float t = std::clamp((value - low) / (high - low), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// Chart distance from an octahedral outer edge, fading over one region. The
// projection compresses chart space to zero there, so nearby physical points
// have very different chart coordinates; the preview blends the symmetric
// pair across the fold instead of exposing the coarse region lattice.
float edgeFold(double coordinate, double period) {
    if (!(period > 0.0)) return 0.f;
    const double distance = std::min(coordinate, period - coordinate);
    const double band = double(WorldWrap::RegionSize);
    return float(std::clamp(1.0 - distance / band, 0.0, 1.0));
}

struct Paint {
    float r = 0, g = 0, b = 0;
};

Paint paint(Color c) { return {float(c.r), float(c.g), float(c.b)}; }

Paint blend(Paint a, Paint b, float w) {
    return {std::lerp(a.r, b.r, w), std::lerp(a.g, b.g, w),
            std::lerp(a.b, b.b, w)};
}

Paint groundPaint(const Source& source, const GeneratedSurfaceSample& sample) {
    const auto swatch = paint(source.swatch(sample.material));
    const float value = .25f * swatch.r + .56f * swatch.g + .19f * swatch.b;
    Paint out = blend(swatch, {value + 13, value + 10, value + 5}, .33f);
    out = blend(out, {172, 155, 128}, .13f);
    if (sample.cover.layer) {
        const auto tint = sample.cover.tint;
        const auto overlay = paint(source.swatch(sample.cover.layer - 1));
        const Paint plants{overlay.r * float(tint >> 11) / 31.f,
                           overlay.g * float((tint >> 5) & 63) / 63.f,
                           overlay.b * float(tint & 31) / 31.f};
        const auto green = blend({105, 131, 78}, plants, .33f);
        out = blend(out, green,
                    .58f * fade(.02f, .9f, sample.cover.density / 255.f));
    }
    out =
        blend(out, {232, 238, 240}, fade(.025f, .50f, sample.snowDepth) * .92f);
    return sample.lava ? Paint{218, 91, 40} : out;
}

Paint waterPaint(const GeneratedSurfaceSample& sample) {
    if (sample.ice) {
        const auto ice =
            sample.iceSheet ? Paint{182, 213, 226} : Paint{121, 173, 193};
        return blend(ice, {229, 238, 240}, fade(0.f, .55f, sample.snowDepth));
    }
    return blend({83, 141, 149}, {53, 112, 135},
                 .46f + .54f * fade(.3f, 42.f, sample.waterDepth));
}

// Regional color lives on a world-anchored climate field. The cubic kernel
// lets grass, dry ground and the snowline cross region boundaries without
// carrying the patchwork of individual generated surface columns.
class RegionalPalette {
   public:
    RegionalPalette(const preview_raster::Request& request, bool sphere);
    Paint land(double x, double z, float height, float dx, float dz,
               float snowCoverage) const;
    bool openOcean(int x, int z) const;

   private:
    enum Field { Elevation, Humidity, Warmth, Sand, Ice, Fields };
    using Sample = std::array<float, Fields>;
    struct RegionData {
        Sample sample{};
        bool deepSea = false;
    };
    const RegionData& regionData(int rx, int rz) const;
    Sample climate(double x, double z) const;
    Sample climateRaw(double x, double z) const;
    bool openOceanRaw(int x, int z) const;
    float variationAt(double x, double z) const;
    int canonicalRegionX(int x) const;
    int canonicalRegionZ(int z) const;

    const preview_raster::Request& request;
    bool sphere = false;
    bool valid = false;
    mutable std::unordered_map<uint64_t, RegionData> cache;
};

RegionalPalette::RegionalPalette(const preview_raster::Request& request,
                                 bool sphere)
    : request(request), sphere(sphere) {
    valid = request.regionalView && request.cellAt && request.regionsX > 0 &&
            request.regionsZ > 0;
}

int RegionalPalette::canonicalRegionX(int x) const {
    return request.wrap.enabled() ? int(WorldWrap::mod(x, request.regionsX))
                                  : std::clamp(x, 0, request.regionsX - 1);
}

int RegionalPalette::canonicalRegionZ(int z) const {
    return request.wrap.wrapsZ() ? int(WorldWrap::mod(z, request.regionsZ))
                                 : std::clamp(z, 0, request.regionsZ - 1);
}

const RegionalPalette::RegionData& RegionalPalette::regionData(int rx,
                                                               int rz) const {
    rx = canonicalRegionX(rx);
    rz = canonicalRegionZ(rz);
    const uint64_t key = (uint64_t(uint32_t(rx)) << 32) | uint32_t(rz);
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    constexpr int size = WorldWrap::RegionSize;
    const float seasonal =
        sphere ? world_climate::seasonalOffsetSphere(
                     sphere_octahedral::directionFromAtlas(
                         (rx + .5) * size, (rz + .5) * size,
                         request.regionsX * size)
                         .y,
                     snow::polar::StartingDay)
               : world_climate::seasonalOffsetWrappedC(rz, request.regionsZ,
                                                       snow::polar::StartingDay,
                                                       request.wrap.wrapsZ());
    const auto cell = request.cellAt(rx, rz);
    const bool dune = cell.hasOperation(TerrainOp::Dunes);
    const bool ice = cell.hasOperation(TerrainOp::Sheet) ||
                     cell.hasOperation(TerrainOp::PolarCap);
    RegionData data;
    data.sample = {float(std::max(SEA_LEVEL_Y, cell.landHeightM)),
                   cell.humidity, cell.temperatureC + seasonal, float(dune),
                   float(ice)};
    // Deep-ocean colours saturate well before 96 m, so the flat-region
    // shortcut stays representative with the 320-tile ocean basin.
    data.deepSea = cell.wet() && cell.land == int8_t(LandType::DEEP_WATER) &&
                   cell.landHeightM <= SEA_LEVEL_Y - 96 &&
                   cell.temperatureC + seasonal >= 8.f && !ice &&
                   !cell.hasOperation(TerrainOp::ThinIce) &&
                   !cell.hasOperation(TerrainOp::Cone) &&
                   !cell.hasOperation(TerrainOp::Basin);
    return cache.emplace(key, data).first->second;
}

bool RegionalPalette::openOceanRaw(int x, int z) const {
    constexpr double size = WorldWrap::RegionSize;
    const int col = int(std::floor(x / size));
    const int row = int(std::floor(z / size));
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx)
            if (!regionData(col + dx, row + dz).deepSea) return false;
    return true;
}

bool RegionalPalette::openOcean(int x, int z) const {
    if (!valid) return false;
    bool result = openOceanRaw(x, z);
    if (!sphere) return result;
    const double size = WorldWrap::RegionSize;
    const double periodX = double(request.regionsX) * size;
    const double periodZ = double(request.regionsZ) * size;
    const float foldX = edgeFold(double(x), periodX);
    if (foldX > 0.f) {
        result = result && openOceanRaw(x, int(std::lround(periodZ - z)));
    }
    const float foldZ = edgeFold(double(z), periodZ);
    if (foldZ > 0.f) {
        result = result && openOceanRaw(int(std::lround(periodX - x)), z);
    }
    return result;
}

RegionalPalette::Sample RegionalPalette::climateRaw(double x, double z) const {
    constexpr double size = WorldWrap::RegionSize;
    const double gx = x / size - .5, gz = z / size - .5;
    const int ix = int(std::floor(gx)), iz = int(std::floor(gz));
    const auto weights = [](float t) {
        const float a = 1.f - t, t2 = t * t, t3 = t2 * t;
        return std::array{a * a * a / 6.f, (4.f + t2 * (3.f * t - 6.f)) / 6.f,
                          (1.f + 3.f * t + 3.f * t2 - 3.f * t3) / 6.f,
                          t3 / 6.f};
    };
    const auto wx = weights(float(gx - ix)), wz = weights(float(gz - iz));
    Sample result{};
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) {
            const auto& region = regionData(ix + i - 1, iz + j - 1).sample;
            const float w = wx[i] * wz[j];
            for (int f = 0; f < Fields; ++f) result[f] += region[f] * w;
        }
    return result;
}

RegionalPalette::Sample RegionalPalette::climate(double x, double z) const {
    Sample result = climateRaw(x, z);
    if (!sphere) return result;
    const auto blendSamples = [](const Sample& a, const Sample& b, float w) {
        Sample out{};
        for (int f = 0; f < Fields; ++f) out[f] = std::lerp(a[f], b[f], w);
        return out;
    };
    const double size = WorldWrap::RegionSize;
    const double periodX = double(request.regionsX) * size;
    const double periodZ = double(request.regionsZ) * size;
    const float foldX = edgeFold(x, periodX);
    if (foldX > 0.f)
        result = blendSamples(result, climateRaw(x, periodZ - z), .5f * foldX);
    const float foldZ = edgeFold(z, periodZ);
    if (foldZ > 0.f)
        result = blendSamples(result, climateRaw(periodX - x, z), .5f * foldZ);
    return result;
}

float RegionalPalette::variationAt(double x, double z) const {
    return float(SoilGenerator::field(x, z, 252, request.featureSeed ^ 0xd198u,
                                      request.wrap.tiles, request.wrap.depth) -
                 .5);
}

Paint RegionalPalette::land(double x, double z, float height, float dx,
                            float dz, float snowCoverage) const {
    const auto field =
        valid ? climate(x, z) : Sample{height, .54f, 15.f, 0.f, 0.f};
    // Keep local hills in the relief, with the larger-scale elevation
    // setting the color. Broad, softly edged tiers are filled areas.
    const float elevation = std::lerp(field[Elevation], height, .38f);
    const float aboveSea = std::max(0.f, elevation - SEA_LEVEL_Y);
    const float level = aboveSea / 64.f;
    const float base = std::floor(level);
    const float tier = 64.f * (base + fade(.55f, 1.f, level - base));
    const float grass = fade(.16f, .49f, field[Humidity]) * (1.f - field[Sand]);
    const Paint soil = blend({202, 175, 131}, {177, 147, 103}, grass);
    const Paint meadow =
        blend({146, 157, 94}, {99, 132, 76}, fade(.38f, .78f, field[Humidity]));
    Paint land = blend(soil, meadow, grass);
    land = blend(land, {148, 140, 124}, fade(88.f, 300.f, tier));
    land = blend(land, {207, 181, 128},
                 field[Sand] * (1.f - fade(80.f, 165.f, tier)));
    // Actual low ground still draws a pale beach along the generated bank.
    land = blend(land, {217, 192, 145},
                 (1.f - fade(1.f, 20.f, height - SEA_LEVEL_Y)) * .86f);
    const float variation = sphere ? 0.f : variationAt(x, z);
    const float temperature =
        field[Warmth] - .008f * (height - field[Elevation]) + 3.f * variation;
    const float snow = fade(1.f, -8.f, temperature) *
                       (.72f + .28f * fade(.12f, .56f, field[Humidity]));
    // Snow shares the elevation tiers, with cooler high ground and subdued
    // rock showing on broad steep slopes. No individual column sets its tone.
    const float highland = fade(80.f, 350.f, tier);
    const auto snowTint =
        blend(blend({232, 238, 236}, {196, 211, 221}, highland),
              {151, 162, 169}, .30f * fade(.20f, 1.2f, std::hypot(dx, dz)));
    const float cover = sphere ? snowCoverage : std::max(snow, field[Ice]);
    land = blend(land, snowTint, cover);
    // Across a fold the chart turns 180 degrees, reversing the apparent
    // light direction. Fade that directional term into neutral lighting.
    const float lighting =
        sphere ? 1.f - std::max(edgeFold(x, double(request.regionsX) *
                                                WorldWrap::RegionSize),
                                edgeFold(z, double(request.regionsZ) *
                                                WorldWrap::RegionSize))
               : 1.f;
    const float slope = (dx + dz) * lighting;
    const float shade =
        (.11f + .13f * highland) * slope / (.55f + std::abs(slope));
    return blend(land, shade >= 0.f ? Paint{63, 75, 77} : Paint{238, 231, 203},
                 std::abs(shade));
}

struct RegionalShape {
    float wet = 0;
    float ice = 0;
    float sheet = 0;
    float lava = 0;
    float depth = 0;
    float glacier = 0;
};

struct Node {
    GeneratedSurfaceSample sample;
    Paint color;
    Paint filtered;
    float dx = 0, dz = 0, curve = 0;
    float regionalHeight = 0, regionalSnow = 0, glacierSnow = 0;
    bool slopeReady = false;
    bool fine = false;
    bool openOcean = false;
};

struct Cell {
    std::array<const Node*, 4> nodes;
    float x, z;

    float lerp(float a, float b, float c, float d) const {
        return std::lerp(std::lerp(a, b, x), std::lerp(c, d, x), z);
    }
    template <typename Value>
    float field(Value value) const {
        const auto& [a, b, c, d] = nodes;
        return lerp(value(*a), value(*b), value(*c), value(*d));
    }
};

class Lattice {
   public:
    Lattice(const preview_raster::Request& request, int step,
            const RegionalPalette* palette = nullptr)
        : request(request), step(step), palette(palette) {}
    bool build();
    void boundFineCache();
    size_t gridBytes() const { return grid.capacity() * sizeof(Node); }
    Cell at(double x, double z, bool slopes = true);
    Paint pixel(const Cell& cell, float pixelSize, float contour, uint8_t& wet,
                uint8_t& family);

   private:
    Node& node(int x, int z);
    Node& slopeNode(int x, int z);
    const preview_raster::Request& request;
    int step;
    const RegionalPalette* palette;
    int x0 = 0, z0 = 0, width = 0, height = 0;
    // The coarse lattice is a dense batch. Fine nodes are allocated only
    // around generated landmark bounds that need the extra probes.
    std::vector<Node> grid;
    std::unordered_map<uint64_t, Node> fineNodes;
    void sampleNode(Node& node, int x, int z, bool checkBounds);
    bool smoothRegionalField(int radius, float Node::* field);
};

uint64_t key(int x, int z) {
    return (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
}

void Lattice::sampleNode(Node& node, int x, int z, bool checkBounds) {
    // The filter halo continues into the rotated neighbouring block.
    // Keep the site sampler's bounded chart semantics unchanged.
    if (request.sphere && request.regionalView) {
        const int period = request.regionsX * WorldWrap::RegionSize;
        if (x < 0 || z < 0 || x > period || z > period) {
            const auto point =
                SurfaceTopology::forSphere(period).canonicalPoint(x, z);
            x = int(point.x);
            z = int(point.z);
        }
    }
    if (palette && palette->openOcean(x, z)) {
        node.sample.height = SEA_LEVEL_Y - 96.f;
        node.sample.waterDepth = 96.f;
        node.regionalHeight = SEA_LEVEL_Y;
        node.openOcean = true;
        return;
    }
    const auto& source = *request.surface;
    node.sample = source.column(x, z);
    node.regionalHeight = std::max(float(SEA_LEVEL_Y), node.sample.height);
    if (request.sphere && request.regionalView && node.sample.waterDepth <= 0)
        node.regionalSnow = fade(.025f, .50f, node.sample.snowDepth);
    if (!request.regionalView)
        node.color = node.sample.waterDepth > 0
                         ? waterPaint(node.sample)
                         : groundPaint(source, node.sample);
    if (checkBounds && step > 1 && source.fineTerrain)
        node.fine = source.fineTerrain(x - step / 2, z - step / 2, step);
}

bool Lattice::build() {
    constexpr int size = WorldWrap::RegionSize;
    const int radius =
        request.regionalView
            ? std::max(0, (request.regionalSmoothing + step - 1) / step)
            : 0;
    const int halo = std::max(3, radius + 2);
    x0 = int(std::floor(request.x0 * size / step)) - halo;
    z0 = int(std::floor(request.z0 * size / step)) - halo;
    width = int(std::ceil(request.x1 * size / step)) - x0 + halo + 1;
    height = int(std::ceil(request.z1 * size / step)) - z0 + halo + 1;
    grid.resize(size_t(width) * height);
    for (int z = 0; z < height; ++z) {
        if (request.cancelled && request.cancelled()) return false;
        for (int x = 0; x < width; ++x)
            sampleNode(grid[size_t(z) * width + x], (x0 + x) * step,
                       (z0 + z) * step, true);
    }
    if (radius) {
        if (!smoothRegionalField(radius, &Node::regionalHeight)) return false;
        // Average bounded coverage so a single deep drift cannot whiten
        // a whole patch. Water and ice keep their own fine boundaries.
        if (request.sphere && !smoothRegionalField(radius, &Node::regionalSnow))
            return false;
        for (int z = 1; z + 1 < height; ++z) {
            if (request.cancelled && request.cancelled()) return false;
            for (int x = 1; x + 1 < width; ++x) {
                const auto wet = [&](int dx, int dz) {
                    return grid[size_t(z + dz) * width + x + dx]
                               .sample.waterDepth > 0;
                };
                const bool center = wet(0, 0);
                grid[size_t(z) * width + x].fine |=
                    center != wet(-1, 0) || center != wet(1, 0) ||
                    center != wet(0, -1) || center != wet(0, 1);
            }
        }
    }
    return true;
}

// Filter heights on the shared world lattice before taking a derivative.
// The halo makes independently built tiles agree at their edges.
bool Lattice::smoothRegionalField(int radius, float Node::* field) {
    std::vector<float> rows(grid.size());
    const float weightSum = float((radius + 1) * (radius + 1));
    for (int z = 0; z < height; ++z) {
        if (request.cancelled && request.cancelled()) return false;
        for (int x = 0; x < width; ++x) {
            float sum = 0.f;
            for (int dx = -radius; dx <= radius; ++dx) {
                const auto& node =
                    grid[size_t(z) * width + std::clamp(x + dx, 0, width - 1)];
                sum += (node.*field) * (radius + 1 - std::abs(dx));
            }
            rows[size_t(z) * width + x] = sum / weightSum;
        }
    }
    for (int z = 0; z < height; ++z) {
        if (request.cancelled && request.cancelled()) return false;
        for (int x = 0; x < width; ++x) {
            float sum = 0.f;
            for (int dz = -radius; dz <= radius; ++dz)
                sum += rows[size_t(std::clamp(z + dz, 0, height - 1)) * width +
                            x] *
                       (radius + 1 - std::abs(dz));
            grid[size_t(z) * width + x].*field = sum / weightSum;
        }
    }
    return true;
}

void Lattice::boundFineCache() {
    if (request.regionalContours && !fineNodes.empty())
        anym::measure::noteScalar(
            "river clip coastline cache bytes (nodes and buckets)",
            double(fineNodes.size() * (sizeof(decltype(fineNodes)::value_type) +
                                       2 * sizeof(void*)) +
                   fineNodes.bucket_count() * sizeof(void*)));
    if (fineNodes.size() > (64u << 10)) fineNodes.clear();
}

Node& Lattice::node(int x, int z) {
    if (!grid.empty()) return grid[size_t(z - z0) * width + x - x0];
    auto [it, added] = fineNodes.try_emplace(key(x, z));
    if (added) sampleNode(it->second, x * step, z * step, false);
    return it->second;
}

Node& Lattice::slopeNode(int x, int z) {
    auto& n = node(x, z);
    if (n.slopeReady) return n;
    if (!request.regionalView || !grid.empty()) {
        const auto heightAt = [&](int sx, int sz) {
            const auto& neighbor = node(sx, sz);
            return request.regionalView ? neighbor.regionalHeight
                                        : neighbor.sample.height;
        };
        const float west = heightAt(x - 1, z);
        const float east = heightAt(x + 1, z);
        const float north = heightAt(x, z - 1);
        const float south = heightAt(x, z + 1);
        n.dx = (east - west) / (2.f * step);
        n.dz = (south - north) / (2.f * step);
        if (palette) {
            // Snow follows voxel terraces. Average it over the nearby ice
            // so each step does not turn into a white line on the map.
            if (n.sample.glacier) {
                float total = 0, snowy = 0;
                for (int dz = -2; dz <= 2; ++dz)
                    for (int dx = -2; dx <= 2; ++dx) {
                        const auto& sample = node(x + dx, z + dz).sample;
                        if (!sample.glacier) continue;
                        const float weight =
                            (3 - std::abs(dx)) * (3 - std::abs(dz));
                        total += weight;
                        snowy += weight * fade(.025f, .5f, sample.snowDepth);
                    }
                n.glacierSnow = snowy / total;
            }
            // Land color varies on the same broad grid as the relief. Coast
            // coverage is resolved separately at display resolution.
            if (!n.openOcean)
                n.color =
                    palette->land(double(x) * step, double(z) * step,
                                  n.regionalHeight, n.dx, n.dz, n.regionalSnow);
        } else {
            const float h = n.sample.height;
            n.curve =
                std::hypot(east - 2.f * h + west, south - 2.f * h + north) /
                step;
        }
    }
    n.filtered = n.color;
    if (!request.regionalView && !n.sample.lava &&
        request.surfaceColorSmoothing > 0.f) {
        constexpr int radius = 2;
        constexpr std::array weights{1.f, 4.f, 6.f, 4.f, 1.f};
        Paint average{};
        float total = 0;
        for (int dz = -radius; dz <= radius; ++dz) {
            for (int dx = -radius; dx <= radius; ++dx) {
                const auto& other = node(x + dx, z + dz);
                if ((other.sample.waterDepth > 0) !=
                        (n.sample.waterDepth > 0) ||
                    other.sample.ice != n.sample.ice || other.sample.lava)
                    continue;
                const float weight = weights[dz + 2] * weights[dx + 2];
                average =
                    blend(average, other.color, weight / (total + weight));
                total += weight;
            }
        }
        const float smoothing =
            (step >= 4 ? .88f : .76f) * request.surfaceColorSmoothing;
        n.filtered = blend(n.color, average, smoothing);
    }
    n.slopeReady = true;
    return n;
}

Cell Lattice::at(double x, double z, bool slopes) {
    const double gx = (x - .5) / step, gz = (z - .5) / step;
    const int ix = int(std::floor(gx)), iz = int(std::floor(gz));
    const auto sample = [this, slopes](int xx, int zz) {
        return slopes ? &slopeNode(xx, zz) : &node(xx, zz);
    };
    return {{sample(ix, iz), sample(ix + 1, iz), sample(ix, iz + 1),
             sample(ix + 1, iz + 1)},
            float(gx - ix),
            float(gz - iz)};
}

float contourInk(float height, float grade, float pixelSize, float contour) {
    // Keep continuous lines quiet on flat ground and crowded steep slopes.
    const float distance = std::abs(std::remainder(height, contour)) /
                           std::max(.01f, grade * pixelSize);
    const float visible = fade(.19f, .55f, grade) *
                          (1.f - fade(.13f, .38f, grade * pixelSize / contour));
    return (1.f - fade(.18f, .95f, distance)) * .18f * visible;
}

Paint Lattice::pixel(const Cell& cell, float pixelSize, float contour,
                     uint8_t& wet, uint8_t& family) {
    const auto wetAt = [](const Node& n) {
        return float(n.sample.waterDepth > 0);
    };
    const float coverage = cell.field(wetAt);
    const auto weighted = [&](bool water) {
        const float total = water ? coverage : 1.f - coverage;
        if (total <= 1e-5f) return Paint{};
        const auto channel = [&](float Paint::* member) {
            return cell.field([&](const Node& n) {
                return (bool(wetAt(n)) == water) ? n.filtered.*member : 0.f;
            }) / total;
        };
        return Paint{channel(&Paint::r), channel(&Paint::g),
                     channel(&Paint::b)};
    };
    Paint land = weighted(false);
    const Paint water = weighted(true);
    const float h = cell.field([](const Node& n) { return n.sample.height; });
    const float dx = cell.field([](const Node& n) { return n.dx; });
    const float dz = cell.field([](const Node& n) { return n.dz; });
    const float grade = std::hypot(dx, dz);
    const float curve = cell.field([](const Node& n) { return n.curve; });
    const float facing = (dx + dz) / std::max(.3f, grade * 1.4142f);
    const float relief = fade(.08f, .8f, grade);
    const float shadow = fade(.06f, .42f, facing);
    const float light = fade(.10f, .52f, -facing);

    land = blend(land, {53, 59, 61}, relief * shadow * .23f);
    land = blend(land, {231, 221, 193}, relief * light * .15f);
    const float ink = contourInk(h, grade, pixelSize, contour);
    const float lip = fade(.55f, 1.6f, curve) * fade(.75f, 1.8f, grade);
    land = blend(land, {45, 52, 55}, std::max(ink, lip * .47f));

    wet = uint8_t(coverage >= .5f);
    const float ice =
        cell.field([](const Node& n) { return float(n.sample.ice); });
    const float sheet =
        cell.field([](const Node& n) { return float(n.sample.iceSheet); });
    using Family = preview_raster::SurfaceFamily;
    family = uint8_t(wet ? (sheet > .5f ? Family::IceSheet
                            : ice > .5f ? Family::SeaIce
                                        : Family::Water)
                         : Family::Soil);
    const float edge = std::clamp(pixelSize / (2.f * step), .10f, .45f);
    Paint out = blend(land, water, fade(.5f - edge, .5f + edge, coverage));
    if (request.outline) {
        const float bank =
            (1.f - fade(edge * .25f, edge * 1.5f, std::abs(coverage - .5f))) *
            .52f;
        const float margin =
            wet ? (1.f - fade(.04f, .29f, std::abs(ice - .5f))) * .30f : 0.f;
        out = blend(out, {33, 54, 63}, std::max(bank, margin));
    }
    return out;
}

RegionalShape shapeAt(const Cell& cell) {
    return {cell.field(
                [](const Node& n) { return float(n.sample.waterDepth > 0); }),
            cell.field([](const Node& n) { return float(n.sample.ice); }),
            cell.field([](const Node& n) { return float(n.sample.iceSheet); }),
            cell.field([](const Node& n) { return float(n.sample.lava); }),
            cell.field([](const Node& n) { return n.sample.waterDepth; }),
            cell.field([](const Node& n) { return float(n.sample.glacier); })};
}

RegionalShape blendShape(RegionalShape a, RegionalShape b, float w) {
    return {std::lerp(a.wet, b.wet, w),     std::lerp(a.ice, b.ice, w),
            std::lerp(a.sheet, b.sheet, w), std::lerp(a.lava, b.lava, w),
            std::lerp(a.depth, b.depth, w), std::lerp(a.glacier, b.glacier, w)};
}

Paint regionalPixel(const preview_raster::Request& request, const Cell& coarse,
                    Lattice& fine, double x, double z, double dx, double dz,
                    float contour, uint8_t& wet, uint8_t& family) {
    auto shape = shapeAt(coarse);
    const float detail =
        coarse.field([](const Node& n) { return float(n.fine); });
    if (detail > 0.f) {
        // Resolve subpixel banks from actual columns. Combine coverage before
        // painting the shore so the coarse and fine banks cannot double up.
        RegionalShape refined{};
        int count = 0;
        for (double oz : {-.3, 0., .3})
            for (double ox : {-.3, 0., .3})
                refined = blendShape(
                    refined, shapeAt(fine.at(x + ox * dx, z + oz * dz, false)),
                    1.f / ++count);
        shape = blendShape(shape, refined, fade(.02f, .5f, detail));
    }
    const auto ice = blend({137, 179, 194}, {204, 222, 226}, shape.sheet);
    const auto water = blend(paint(waterDepthColor(shape.depth)), ice,
                             fade(.23f, .77f, shape.ice));
    using Family = preview_raster::SurfaceFamily;
    wet = uint8_t(shape.wet >= .5f);
    family = uint8_t(wet ? (shape.sheet > .5f ? Family::IceSheet
                            : shape.ice > .5f ? Family::SeaIce
                                              : Family::Water)
                         : Family::Soil);
    if (shape.wet >= 1.f) return water;
    const auto colorAt = [&](float Paint::* channel) {
        return coarse.field([&](const Node& n) { return n.color.*channel; });
    };
    auto land =
        blend({colorAt(&Paint::r), colorAt(&Paint::g), colorAt(&Paint::b)},
              {215, 99, 48}, fade(.05f, .95f, shape.lava));
    if (shape.glacier > 0.f) {
        // The glacier is dry ground. Shade its ice separately from both
        // climate-coloured soil and the surrounding frozen water.
        const float shade = coarse.field([](const Node& n) {
            const float slope = std::hypot(n.dx, n.dz);
            const float facing = (n.dx + n.dz) / (.12f + 1.414f * slope);
            return fade(.01f, 1.25f, slope) * (.65f + .35f * facing);
        });
        const auto blue = blend({165, 222, 244}, {82, 160, 201}, shade);
        const float snow =
            coarse.field([](const Node& n) { return n.glacierSnow; });
        const auto crest = blend(blue, {227, 245, 251}, snow);
        land = blend(land, crest,
                     std::min(1.f, shape.glacier / (1.f - shape.wet)));
    }
    if (request.regionalContours) {
        const auto height =
            coarse.field([](const Node& n) { return n.regionalHeight; });
        const auto slopeX = coarse.field([](const Node& n) { return n.dx; });
        const auto slopeZ = coarse.field([](const Node& n) { return n.dz; });
        land = blend(land, {45, 52, 55},
                     contourInk(height, std::hypot(slopeX, slopeZ),
                                float(std::max(dx, dz)), contour));
    }
    auto color = blend(land, water, fade(.17f, .83f, shape.wet));
    if (request.outline) {
        const float ink = 1.f - fade(.05f, .37f, std::abs(shape.wet - .5f));
        color = blend(color, {51, 81, 88}, ink * .40f);
    }
    return color;
}

}  // namespace

Color waterDepthColor(float depth) {
    constexpr Color shore{65, 124, 143, 255};
    constexpr Color base{53, 112, 135, 255};
    constexpr Color deep{46, 102, 126, 255};
    const auto tint =
        blend(blend(paint(shore), paint(base), fade(0.f, 12.f, depth)),
              paint(deep), fade(16.f, 72.f, depth));
    return {uint8_t(std::lround(tint.r)), uint8_t(std::lround(tint.g)),
            uint8_t(std::lround(tint.b)), 255};
}

Sampler::Sampler(const World& world, const IAssets& assets,
                 std::shared_ptr<SurfaceInputCache> inputs,
                 SurfaceSampler::PreviewSurface detail)
    : world(world), assets(assets), inputs(std::move(inputs)), detail(detail) {}

SurfaceSampler& Sampler::terrain() {
    // Recycle internal per-region shape memoization as a worker explores.
    // The independent column cache below still retains reusable results.
    if (!sampler || recentProbes >= 16384) {
        sampler = std::make_unique<SurfaceSampler>(world, assets, inputs);
        recentProbes = 0;
    }
    return *sampler;
}

GeneratedSurfaceSample Sampler::rawColumn(int x, int z) {
    auto& surface = terrain();
    if (world.isSphere()) {
        // The preview treats the octahedral atlas as one bounded square. Its
        // outer edges are a folded projection, not a repeat of the opposite
        // edge, so a sample outside the atlas clamps at the edge instead of
        // wrapping to the far side (which drew a hard seam across a site).
        x = std::clamp(x, 0, surface.width() - 1);
        z = std::clamp(z, 0, surface.depth() - 1);
    } else {
        x = surface.wrapX(x);
        z = surface.wrapZ(z);
    }
    const auto id = key(x, z);
    if (const auto it = samples.find(id); it != samples.end())
        return it->second;
    if (samples.size() >= (320u << 10)) samples.clear();
    ++recentProbes;
    return samples.emplace(id, surface.initialSurface(x, z, detail))
        .first->second;
}

namespace {

// Fade a fold correction out over one region. The chart is strongly
// anisotropic at an octahedral outer edge, so coarse per-region attributes on
// the two sides of the fold can differ even though the physical points are
// adjacent. Make the very edge symmetric and blend back to the true field
// within a region.
float foldFactor(int coordinate, int period) {
    const int distance = std::min(coordinate, period - coordinate);
    constexpr int Band = WorldWrap::RegionSize;
    return std::clamp(1.f - float(distance) / float(Band), 0.f, 1.f);
}

GeneratedSurfaceSample mixFold(const GeneratedSurfaceSample& base,
                               const GeneratedSurfaceSample& mirror, float w,
                               bool baseIsCanonical) {
    GeneratedSurfaceSample out = base;
    out.height = std::lerp(base.height, mirror.height, w);
    out.waterDepth = std::lerp(base.waterDepth, mirror.waterDepth, w);
    out.snowDepth = std::lerp(base.snowDepth, mirror.snowDepth, w);
    if (!baseIsCanonical) {
        // Discrete fields cannot be averaged; both sides of the fold take the
        // value at the same canonical member of the mirrored pair.
        out.material = mirror.material;
        out.cover = mirror.cover;
        out.coverType = mirror.coverType;
        out.ice = mirror.ice;
        out.iceSheet = mirror.iceSheet;
        out.glacier = mirror.glacier;
        out.lava = mirror.lava;
    }
    return out;
}

}  // namespace

GeneratedSurfaceSample Sampler::column(int x, int z) {
    const auto& surface = terrain();
    const int periodX = surface.width();
    const int periodZ = surface.depth();
    x = std::clamp(x, 0, periodX - 1);
    z = std::clamp(z, 0, periodZ - 1);
    GeneratedSurfaceSample sample = rawColumn(x, z);
    if (!world.isSphere()) return sample;
    // Left/right edges fold z about the atlas centre; top/bottom edges fold x
    // the same way. The mirror is the continuous chart fold N - z (clamped to
    // the last column), so both unfolded copies evaluate the same pair.
    const float foldX = foldFactor(x, periodX);
    if (foldX > 0.f) {
        const int mirrorZ = periodZ - z;
        sample =
            mixFold(sample, rawColumn(x, mirrorZ), .5f * foldX, z <= mirrorZ);
    }
    const float foldZ = foldFactor(z, periodZ);
    if (foldZ > 0.f) {
        const int mirrorX = periodX - x;
        sample =
            mixFold(sample, rawColumn(mirrorX, z), .5f * foldZ, x <= mirrorX);
    }
    return sample;
}

Source Sampler::source() {
    return {[this](int x, int z) { return column(x, z); },
            [this](int x, int z, int step) {
                if (world.isSphere()) {
                    auto& surface = terrain();
                    x = std::clamp(x, 0, surface.width() - 1);
                    z = std::clamp(z, 0, surface.depth() - 1);
                }
                return terrain().fineSurfaceIntersects(x, z, step);
            },
            [this](uint16_t material) {
                return assets.getMaterialAlbedoSwatch(material);
            }};
}

preview_raster::Image rasterize(const preview_raster::Request& request) {
    if (request.pixelWidth <= 0 || request.pixelHeight <= 0 ||
        !(request.x1 > request.x0) || !(request.z1 > request.z0))
        return {};

    constexpr int size = WorldWrap::RegionSize;
    const double dx = (request.x1 - request.x0) * size / request.pixelWidth;
    const double dz = (request.z1 - request.z0) * size / request.pixelHeight;
    const float pixelSize = float(std::max(dx, dz));
    const int step = size / int(std::bit_floor(unsigned(std::clamp(
                                request.samplesPerRegion, 1, size))));
    // Use stable, nested contour levels with enough room for a readable line.
    const float contour = float(
        std::bit_ceil(unsigned(std::max(12, int(std::ceil(pixelSize * 6.f))))));
    const RegionalPalette palette(request, request.sphere);
    const auto* regionalPalette = request.regionalView ? &palette : nullptr;
    Lattice coarse(request, step, regionalPalette),
        fine(request, 1, regionalPalette);
    anym::measure::ScopedPhase phase(
        "Preview/overhead surface",
        size_t(request.pixelWidth) * request.pixelHeight);
    if (!coarse.build()) return {};
    if (request.regionalContours)
        anym::measure::noteScalar("river clip lattice bytes",
                                  double(coarse.gridBytes()));

    preview_raster::Image image;
    image.width = request.pixelWidth;
    image.height = request.pixelHeight;
    const size_t count = size_t(image.width) * image.height;
    image.rgba.resize(count * 4);
    image.wet.resize(count);
    image.families.resize(count);
    for (int row = 0; row < image.height; ++row) {
        if (request.cancelled && request.cancelled()) return {};
        fine.boundFineCache();
        const double z = request.z0 * size + (row + .5) * dz;
        for (int col = 0; col < image.width; ++col) {
            const double x = request.x0 * size + (col + .5) * dx;
            const size_t i = size_t(row) * image.width + col;
            const auto cell = coarse.at(x, z);
            Paint color;
            if (request.regionalView) {
                color = regionalPixel(request, cell, fine, x, z, dx, dz,
                                      contour, image.wet[i], image.families[i]);
            } else {
                color = coarse.pixel(cell, pixelSize, contour, image.wet[i],
                                     image.families[i]);
                const float detail = cell.field(
                    [](const Node& node) { return float(node.fine); });
                if (detail > 0.f) {
                    Paint refined;
                    uint8_t wet = 0, family = 0;
                    refined = fine.pixel(fine.at(x, z), pixelSize, contour, wet,
                                         family);
                    if (pixelSize > 1.5f) {
                        // Resolve subpixel features at several real columns in
                        // the pixel, keeping streams and lava slivers visible.
                        Paint average{};
                        int count = 0;
                        for (double oz : {-.25, .25})
                            for (double ox : {-.25, .25}) {
                                uint8_t subWet, subFamily;
                                const auto sub = fine.pixel(
                                    fine.at(x + ox * dx, z + oz * dz),
                                    pixelSize, contour, subWet, subFamily);
                                average = blend(average, sub, 1.f / ++count);
                            }
                        refined = blend(refined, average, .75f);
                    }
                    color = blend(color, refined, fade(0.f, .65f, detail));
                    if (detail >= .325f) {
                        image.wet[i] = wet;
                        image.families[i] = family;
                    }
                }
            }
            image.rgba[i * 4] =
                uint8_t(std::clamp(std::lround(color.r), 0l, 255l));
            image.rgba[i * 4 + 1] =
                uint8_t(std::clamp(std::lround(color.g), 0l, 255l));
            image.rgba[i * 4 + 2] =
                uint8_t(std::clamp(std::lround(color.b), 0l, 255l));
            image.rgba[i * 4 + 3] = 255;
        }
    }
    return image;
}

}  // namespace preview_surface
