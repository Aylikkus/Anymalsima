#include "world/generation/terrain_sampler.hpp"

#include <limits>

#include "features/landform_program.hpp"
#include "world/generation/caves/floor_shapes.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/features/soil_effects.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/natural_shape.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_meta.hpp"
#include "world/weather/polar_snow.hpp"

namespace {
uint8_t namedBlock(const IAssets& assets, const char* name) {
    if (!assets.hasStorage<Block>()) return 0;
    const auto& blocks = assets.getStorage<Block>();
    const auto found = blocks.indexByName.find(name);
    return found == blocks.indexByName.end() ? 0
                                             : blocks.items[found->second].id;
}
double smooth(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3 - 2 * value);
}
double relief(LandType land) {
    switch (land) {
        case LandType::PLAINS:
            return TerrainTuning::PlainRelief;
        case LandType::HILLS:
            return TerrainTuning::HillRelief;
        case LandType::MOUNTAINS:
        case LandType::PEAK:
            return TerrainTuning::MountainRelief;
        default:
            return TerrainTuning::WaterRelief;
    }
}
template <typename GroundHeight>
double snowNeighbourhoodSlope(const GroundHeight& height) {
    constexpr std::array<Vec2i, 4> cardinal{{{-1, 0}, {0, -1}, {1, 0}, {0, 1}}};
    const double center = height(0, 0);
    std::array<double, cardinal.size()> neighbours;
    for (size_t i = 0; i < cardinal.size(); ++i)
        neighbours[i] = height(cardinal[i].x, cardinal[i].y);
    double grade = 0;
    for (size_t i = 0; i < cardinal.size(); ++i) {
        const size_t next = (i + 1) % cardinal.size();
        const auto [x, z] = cardinal[i];
        const double h = neighbours[i];
        const double outside = height(2 * x, 2 * z);
        const double corner =
            height(x + cardinal[next].x, z + cardinal[next].y);
        grade = std::max({grade, std::abs(h - center), std::abs(h - outside),
                          std::abs(h - corner),
                          std::abs(neighbours[next] - corner)});
    }
    return grade;
}
}  // namespace

namespace {
// 180-degree image rotation of the only directional regional field that
// generation stores. Scalar region data is rotation-invariant.
RiverFlowDirection rotateFlow(RiverFlowDirection flow) {
    switch (flow) {
        case RiverFlowDirection::NW:
            return RiverFlowDirection::SE;
        case RiverFlowDirection::N:
            return RiverFlowDirection::S;
        case RiverFlowDirection::NE:
            return RiverFlowDirection::SW;
        case RiverFlowDirection::E:
            return RiverFlowDirection::W;
        case RiverFlowDirection::SE:
            return RiverFlowDirection::NW;
        case RiverFlowDirection::S:
            return RiverFlowDirection::N;
        case RiverFlowDirection::SW:
            return RiverFlowDirection::NE;
        case RiverFlowDirection::W:
            return RiverFlowDirection::E;
        case RiverFlowDirection::NO:
            break;
    }
    return RiverFlowDirection::NO;
}

struct RockBlendSource {
    const TerrainRegion* region = nullptr;
    double weight = 0.0;
};

}  // namespace

TerrainRegion TerrainNeighborhood::captureRegion(const World& world, int x,
                                                 int z, const IAssets& assets) {
    const auto& source = world.regions[size_t(z) * world.width + x];
    TerrainRegion target;
    // Copy only the generation inputs, not entities and their storage.
    auto& r = target.region;
    r.coord = source.coord;
    r.land_height_m = source.land_height_m;
    r.land = source.land;
    r.biome = source.biome;
    r.features = source.features;
    r.vegetation = source.vegetation;
    r.humidity = source.humidity;
    r.temperature_c = source.temperature_c;
    r.water_distance = source.water_distance;
    r.crust = source.crust;
    r.river = source.river;
    r.landform_level_m = source.landform_level_m;
    r.ravine = source.ravine;
    if (world.generatorVersion >= WorldMeta::DepressionTerrainVersion &&
        assets.hasStorage<Rock>() && assets.hasStorage<Block>()) {
        // Every region keeps its rock column so contacts can blend on dry
        // land and underground, not only at marine depressions.
        LayersGenerator layers(world.genSettings, &assets,
                               world.featureContext.get());
        auto stack = layers.get(source, 0, true);
        if (!stack.empty())
            target.rock = {std::make_shared<const std::vector<RegionLayer>>(
                               std::move(stack)),
                           source.land_height_m};
    }
    const auto roleBlock = [&](features::MaterialRole role,
                               const char* legacyName) -> uint8_t {
        if (world.featureContext) {
            const auto& catalog = *world.featureContext->catalog;
            if (!catalog.roleFeatures[size_t(role)].empty())
                return catalog.materialBlockForRegion(
                    r, world.featureContext.get(), role);
        }
        // Context-free probes and partial selector fixtures keep the old
        // optional block lookup.
        return namedBlock(assets, legacyName);
    };
    target.caveSoil = namedBlock(assets, "blocks.loam");
    target.ice_block_id =
        roleBlock(features::MaterialRole::Glacier, "blocks.ice");
    target.basalt_block_id =
        roleBlock(features::MaterialRole::Basalt, landforms::BasaltBlockName);
    target.volcanic_vent_block_id = roleBlock(
        features::MaterialRole::VolcanicVent, landforms::VolcanicVentBlockName);
    target.salt_crust_block_id = roleBlock(features::MaterialRole::SaltCrust,
                                           landforms::SaltCrustBlockName);
    target.permafrost_block_id = roleBlock(features::MaterialRole::Permafrost,
                                           landforms::PermafrostBlockName);
    target.ash_block_id =
        roleBlock(features::MaterialRole::Ash, vegetation::AshBlockName);
    target.soil = SoilGenerator::select(
        r, assets, world.genSettings.feature_seed, world.featureContext.get());
    if (!target.soil.soil_id) return target;
    const auto& definition = assets.getStorage<Soil>().get(target.soil.soil_id);
    target.soil_rules = definition.placement;
    // Sparse grasses and moss can establish topsoil even where the regional
    // climate does not support ordinary vegetation.
    Region coverRegion = r;
    if (world.isSphere() &&
        world.generatorVersion >= WorldMeta::SphereSurfaceCoverVersion &&
        r.vegetation == VegetationType::NONE &&
        !r.hasOperation(TerrainOp::Dunes))
        coverRegion.vegetation = VegetationType::GRASS;
    if (world.generatorVersion >= WorldMeta::GroundCoverWaterColumnVersion) {
        target.cover = GroundCoverGenerator::select(
            coverRegion, target.soil.soil_id, assets,
            world.genSettings.feature_seed, false, world.featureContext.get());
        target.submerged_cover = GroundCoverGenerator::select(
            coverRegion, target.soil.soil_id, assets,
            world.genSettings.feature_seed, true, world.featureContext.get());
    } else {
        target.cover = GroundCoverGenerator::select(
            coverRegion, target.soil.soil_id, assets,
            world.genSettings.feature_seed, world.featureContext.get());
    }
    // Preserve the variant for land columns in a neighboring region.
    if (definition.topsoil_block_name)
        target.soil.topsoil_block_id =
            assets.getStorage<Block>().get(*definition.topsoil_block_name).id;
    return target;
}

TerrainNeighborhood TerrainNeighborhood::assemble(const World& world,
                                                  Vec2u center,
                                                  const RegionSource& source) {
    if (world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * world.height ||
        center.x >= unsigned(world.width) || center.y >= unsigned(world.height))
        throw std::invalid_argument("Invalid terrain world or region");
    TerrainNeighborhood result;
    result.center = center;
    result.width = world.width;
    result.height = world.height;
    result.generatorVersion = world.generatorVersion;
    result.worldSeed = world.genSettings.seed;
    result.height_seed = world.genSettings.height_seed;
    result.feature_seed = world.genSettings.feature_seed;
    result.featureContext = world.featureContext;
    result.hydrology = world.hydrology;
    result.caverns = world.caverns;
    result.topology = world.topology();
    result.field = SurfaceField::fromWorld(world);
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            if (result.isSphere()) {
                // Signed unwrapped region offsets; store each captured
                // canonical region with the turn of this image. Distinct
                // images of one canonical region stay distinct here.
                const RegionImage image = result.topology.canonicalRegion(
                    int64_t(center.x) + dx, int64_t(center.y) + dz);
                TerrainRegion region =
                    source(image.canonicalX, image.canonicalZ);
                region.turn = image.turn;
                if (image.turn == SurfaceTurn::Rotate180)
                    region.region.river.flow =
                        rotateFlow(region.region.river.flow);
                result.regions[(dz + 2) * 5 + dx + 2] = std::move(region);
                continue;
            }
            // X wraps around the world; Z wraps for wrapped worlds and
            // clamps to its edge rows for older saves.
            const int x = int(world.wrap().wrapRegion(int64_t(center.x) + dx));
            const int z =
                world.wrap().wrapsZ()
                    ? int(world.wrap().wrapRegionZ(int64_t(center.y) + dz))
                    : std::clamp(int(center.y) + dz, 0, world.height - 1);
            result.regions[(dz + 2) * 5 + dx + 2] = source(x, z);
        }
    return result;
}

TerrainNeighborhood TerrainNeighborhood::capture(const World& world,
                                                 Vec2u center,
                                                 const IAssets& assets) {
    return assemble(world, center, [&](int x, int z) {
        return captureRegion(world, x, z, assets);
    });
}

TerrainNeighborhood TerrainNeighborhood::baseCapture(const World& world,
                                                     Vec2u center,
                                                     bool includeFeatures) {
    return assemble(world, center, [&](int x, int z) {
        const auto& source = world.regions[size_t(z) * world.width + x];
        TerrainRegion target;
        auto& r = target.region;
        r.coord = source.coord;
        r.land_height_m = source.land_height_m;
        r.land = source.land;
        r.biome = source.biome;
        if (includeFeatures) {
            r.features = source.features;
            r.vegetation = source.vegetation;
        } else {
            // Feature selection writes these while the relief probe runs.
            r.vegetation = VegetationType::NONE;
        }
        r.humidity = source.humidity;
        r.temperature_c = source.temperature_c;
        r.water_distance = source.water_distance;
        r.crust = source.crust;
        r.river = source.river;
        r.landform_level_m = source.landform_level_m;
        r.ravine = source.ravine;
        return target;
    });
}

float TerrainNeighborhood::polarWeight(double x, double z) const {
    constexpr double size = TerrainTuning::RegionX;
    const double rx = x / size, rz = z / size;
    return features::iceProfile(featureContext.get())
        .polar.weight(
            rx, rz, int(std::floor(rx)), int(std::floor(rz)),
            [&](int lx, int lz) {
                return at(lx, lz).region.hasOperation(TerrainOp::PolarCap);
            });
}

TerrainSampler::TerrainSampler(const TerrainNeighborhood& data,
                               bool repeatedCenterSamples, bool baseOnly)
    : data(data) {
    volcanoes.build(data);
    if (!baseOnly) {
        landmarks.build(data);
        ravines.build(data);
        if (data.generatorVersion >= WorldMeta::GlacierLandformVersion)
            for (const auto& entry : data.regions) {
                const auto& r = entry.region;
                if (r.hasOperation(TerrainOp::IceMass))
                    glaciers.push_back(landforms::glacierAt(
                        r.coord.x, r.coord.y, data.feature_seed,
                        data.featureContext.get()));
            }
    }
    if (!repeatedCenterSamples) return;
    const int rx = int(data.center.x), rz = int(data.center.y);
    CenterControls controls;
    for (int dz = 0; dz < 3; ++dz)
        for (int dx = 0; dx < 3; ++dx) {
            const int i = dz * 3 + dx;
            controls.height[i] = control(2 * rx + dx, 2 * rz + dz, false);
            controls.relief[i] = control(2 * rx + dx, 2 * rz + dz, true);
            const auto& region = data.at(rx + dx - 1, rz + dz - 1).region;
            if (region.land_height_m >= SEA_LEVEL_Y)
                controls.landMask |= 1u << i;
            controls.cliffs |=
                region.hasOperation(TerrainOp::Ridge) ||
                (data.generatorVersion < WorldMeta::RavineLandmarkVersion &&
                 region.hasOperation(TerrainOp::Strip));
        }
    const auto axis = [&](int scale) {
        return SoilGenerator::PeriodicAxis::of(scale, data.periodX());
    };
    const int periodZ = data.wrapsZ() ? data.periodZ() : 0;
    const auto axisZ = [&](int scale) {
        return SoilGenerator::PeriodicAxis::of(scale, periodZ);
    };
    controls.broad = axis(TerrainTuning::BroadScale);
    controls.fine = axis(TerrainTuning::FineScale);
    controls.jitter = axis(TerrainTuning::CoastJitterScale);
    controls.broadZ = axisZ(TerrainTuning::BroadScale);
    controls.fineZ = axisZ(TerrainTuning::FineScale);
    controls.jitterZ = axisZ(TerrainTuning::CoastJitterScale);
    for (size_t i = 0; i < controls.coast.size(); ++i) {
        controls.coast[i] = axis(TerrainTuning::CoastWarp[i].scale);
        controls.coastZ[i] = axisZ(TerrainTuning::CoastWarp[i].scale);
    }
    for (size_t i = 0; i < controls.ridge.size(); ++i) {
        controls.ridge[i] = axis(TerrainTuning::RidgeOctaves[i].scale);
        controls.ridgeZ[i] = axisZ(TerrainTuning::RidgeOctaves[i].scale);
    }
    centerControls = controls;
}

// Hashed Perlin gradients stay constant throughout each octave's lattice cell.
double TerrainSampler::gradientField(double x, double z, size_t octave,
                                     uint32_t seed) const {
    const int scale = TerrainTuning::RidgeOctaves[octave].scale;
    const auto axis =
        centerControls ? centerControls->ridge[octave]
                       : SoilGenerator::PeriodicAxis::of(scale, data.periodX());
    const auto axisZ = centerControls
                           ? centerControls->ridgeZ[octave]
                           : SoilGenerator::PeriodicAxis::of(
                                 scale, data.wrapsZ() ? data.periodZ() : 0);
    x /= axis.cell;
    z /= axisZ.cell;
    const auto gx = int64_t(std::floor(x)), gz = int64_t(std::floor(z));
    GradientCell local;
    auto& cell = centerControls ? gradients[octave] : local;
    if (cell.x != gx || cell.z != gz) {
        cell.x = gx;
        cell.z = gz;
        for (int i = 0; i < 4; ++i) {
            const double angle =
                SoilGenerator::unit(axis.wrap(gx + i % 2),
                                    axisZ.wrap(gz + i / 2), seed) *
                6.283185307179586;
            cell.directions[i] = {std::cos(angle), std::sin(angle)};
        }
    }
    const auto dot = [&](int i) {
        const auto [dx, dz] = cell.directions[i];
        return dx * (x - (gx + i % 2)) + dz * (z - (gz + i / 2));
    };
    const auto fade = [](double t) {
        return t * t * t * (t * (t * 6 - 15) + 10);
    };
    const double u = fade(x - gx), v = fade(z - gz);
    const double value = std::lerp(std::lerp(dot(0), dot(1), u),
                                   std::lerp(dot(2), dot(3), u), v);
    return std::clamp(.5 + value * .7071, 0.0, 1.0);
}

bool TerrainNeighborhood::depressionAt(int64_t x, int64_t z) const {
    if (generatorVersion < WorldMeta::DepressionTerrainVersion || width <= 0 ||
        height <= 0)
        return false;
    if (isSphere()) {
        const auto tile = topology.canonicalTile(x, z).canonical;
        return at(tile.x / TerrainTuning::RegionX,
                  tile.z / TerrainTuning::RegionZ)
                   .region.land == LandType::DEPRESSION;
    }
    return at(int(WorldWrap::mod(x, periodX()) / TerrainTuning::RegionX),
              int(WorldWrap::mod(z, periodZ()) / TerrainTuning::RegionZ))
               .region.land == LandType::DEPRESSION;
}

RockColumn TerrainNeighborhood::rockAt(int64_t x, int64_t z) const {
    if (generatorVersion < WorldMeta::DepressionTerrainVersion || width <= 0 ||
        height <= 0)
        return {};
    if (isSphere()) {
        const auto tile = topology.canonicalTile(x, z).canonical;
        x = tile.x;
        z = tile.z;
    } else {
        x = WorldWrap::mod(x, periodX());
        z = WorldWrap::mod(z, periodZ());
    }
    const int rx = int(x / TerrainTuning::RegionX);
    const int rz = int(z / TerrainTuning::RegionZ);
    const auto& owner = at(rx, rz);
    if (!owner.rock.layers || owner.rock.layers->empty()) return {};

    RegionImage ownerImage;
    if (isSphere()) {
        ownerImage.canonicalX = rx;
        ownerImage.canonicalZ = rz;
        ownerImage =
            topology.nearestRegionImage(ownerImage, center.x, center.y);
    }
    const auto regionAt = [&](int dx, int dz) -> const TerrainRegion& {
        if (isSphere())
            return at(int(ownerImage.unwrappedX) + dx,
                      int(ownerImage.unwrappedZ) + dz);
        return at(rx + dx, rz + dz);
    };

    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    const double offset = isSphere() ? .5 : 0.;
    const double lx = double(x) + offset - rx * sx;
    const double lz = double(z) + offset - rz * sz;
    const auto axis = [](double pos, int size) {
        if (pos < TerrainTuning::RockHalfWidth)
            return std::pair{
                -1, .5 * (1 - smooth(pos / TerrainTuning::RockHalfWidth))};
        if (pos > size - TerrainTuning::RockHalfWidth)
            return std::pair{
                1,
                .5 * (1 - smooth((size - pos) / TerrainTuning::RockHalfWidth))};
        return std::pair{0, 0.0};
    };
    const auto [dx, wx] = axis(lx, sx);
    const auto [dz, wz] = axis(lz, sz);
    if (wx <= 0.0 && wz <= 0.0) return owner.rock;

    std::array<RockBlendSource, 4> sources{};
    size_t sourceCount = 0;
    const auto add = [&](const TerrainRegion& region, double weight) {
        if (weight <= 1e-6 || !region.rock.layers ||
            region.rock.layers->empty())
            return;
        for (size_t i = 0; i < sourceCount; ++i)
            if (sources[i].region == &region) {
                sources[i].weight += weight;
                return;
            }
        sources[sourceCount++] = {&region, weight};
    };
    for (int iz = 0; iz < 2; ++iz)
        for (int ix = 0; ix < 2; ++ix) {
            const double weight = (ix ? wx : 1 - wx) * (iz ? wz : 1 - wz);
            if (weight <= 0) continue;
            add(regionAt(ix ? dx : 0, iz ? dz : 0), weight);
        }
    if (sourceCount == 0) return {};
    if (sourceCount == 1) return sources[0].region->rock;

    std::sort(sources.begin(), sources.begin() + sourceCount,
              [](const RockBlendSource& a, const RockBlendSource& b) {
                  const auto& ca = a.region->region.coord;
                  const auto& cb = b.region->region.coord;
                  if (ca.y != cb.y) return ca.y < cb.y;
                  if (ca.x != cb.x) return ca.x < cb.x;
                  const int ta = int(a.region->turn);
                  const int tb = int(b.region->turn);
                  if (ta != tb) return ta < tb;
                  return a.region->rock.ceiling < b.region->rock.ceiling;
              });
    double total = 0.0;
    for (size_t i = 0; i < sourceCount; ++i) total += sources[i].weight;

    // Same rotated value-noise pattern and seam blend as soil blending, so
    // contacts interlock in organic patches instead of cell-sized squares.
    const uint32_t salt = 0x726f636bu;
    const auto rotated = [&](double px, double pz) {
        const double u = px * 0.8660254037844386 + pz * 0.5;
        const double v = pz * 0.8660254037844386 - px * 0.5;
        return SoilGenerator::field(u, v, 21, feature_seed ^ salt);
    };
    double pattern;
    if (isSphere()) {
        pattern = SoilGenerator::columnField(x, z, 21, feature_seed ^ salt,
                                             periodX(), periodZ(), true);
    } else {
        pattern = rotated(double(x), double(z));
        if (const int period = periodX(); period > 0) {
            constexpr double SeamBlend = 64;
            const double into = double(x) - (period - SeamBlend);
            if (into > 0)
                pattern =
                    std::lerp(pattern, rotated(double(x) - period, double(z)),
                              smooth(into / SeamBlend));
        }
        if (const int period = periodZ(); wrapsZ() && period > 0) {
            constexpr double SeamBlend = 64;
            const double into = double(z) - (period - SeamBlend);
            if (into > 0)
                pattern =
                    std::lerp(pattern, rotated(double(x), double(z) - period),
                              smooth(into / SeamBlend));
        }
    }
    double choice = pattern * total;
    const TerrainRegion* selected = sources[sourceCount - 1].region;
    for (size_t i = 0; i < sourceCount; ++i) {
        choice -= sources[i].weight;
        if (choice < 0) {
            selected = sources[i].region;
            break;
        }
    }
    return selected->rock;
}

bool TerrainNeighborhood::naturalShapes() const {
    return generatorVersion >= (isSphere()
                                    ? WorldMeta::SphereNaturalShapeVersion
                                    : WorldMeta::NaturalShapeVersion);
}

const TerrainRegion& TerrainNeighborhood::sphereRegionAt(int x, int z) const {
    const auto image = topology.nearestRegionImage({x, z}, center.x, center.y);
    const auto dx = std::clamp<int64_t>(image.unwrappedX - center.x, -2, 2);
    const auto dz = std::clamp<int64_t>(image.unwrappedZ - center.y, -2, 2);
    return regions[(dz + 2) * 5 + dx + 2];
}

bool TerrainNeighborhood::ridgeShapes() const {
    return generatorVersion >= WorldMeta::NaturalShapeRidgeVersion;
}

bool TerrainNeighborhood::diagonalShapes() const {
    return generatorVersion >= WorldMeta::NaturalShapeDiagonalVersion;
}

// Half-region lattice: centers take their region ceiling, edge midpoints the
// lower adjoining ceiling, and corners the minimum of the four ceilings.
// Amplitudes use the same shared lattice with averaged terrain strengths.
double TerrainSampler::control(int gx, int gz, bool amplitude) const {
    const int rx = gx / 2;
    const int rz = gz / 2;
    const int firstX = gx % 2 == 0 ? rx - 1 : rx;
    const int firstZ = gz % 2 == 0 ? rz - 1 : rz;
    double result = amplitude ? 0 : std::numeric_limits<double>::max();
    int count = 0;
    for (int z = firstZ; z <= rz; ++z)
        for (int x = firstX; x <= rx; ++x) {
            const auto& r = data.at(x, z).region;
            if (amplitude)
                result += relief(r.land);
            else
                result = std::min(result, double(r.land_height_m));
            ++count;
        }
    return amplitude ? result / count : result;
}

double TerrainSampler::cliffLift(int rx, int rz, double x, double z) const {
    const auto& owner = data.at(rx, rz).region;
    double lift = 0;
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    for (const auto& [dx, dz] : std::array<std::pair<int, int>, 4>{
             {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        if (!data.wrapsZ() && (rz + dz < 0 || rz + dz >= data.height)) continue;
        if (data.cliffLandmarks()) {
            // A generator-45 cliff owns its cell; the old edge lift (CLIFF or
            // RAVINE) must not add a second step inside the landmark.
            const auto active = [&](int ax, int az) {
                return cliffOwner((ax / TerrainTuning::CliffCellRegions) *
                                      TerrainTuning::CliffCellRegions,
                                  (az / TerrainTuning::CliffCellRegions) *
                                      TerrainTuning::CliffCellRegions)
                    .active;
            };
            if (active(rx, rz)) continue;
        }
        const auto& other = data.at(rx + dx, rz + dz).region;
        const int drop = owner.land_height_m - other.land_height_m;
        if (drop <= 0) continue;
        const bool cliff =
            !data.cliffLandmarks() && (owner.hasOperation(TerrainOp::Ridge) ||
                                       other.hasOperation(TerrainOp::Ridge));
        const bool ravine =
            data.generatorVersion < WorldMeta::RavineLandmarkVersion &&
            (owner.hasOperation(TerrainOp::Strip) ||
             other.hasOperation(TerrainOp::Strip)) &&
            drop >= TerrainTuning::RavineDrop;
        if (!cliff && !ravine) continue;
        const double distance = dx < 0   ? x - rx * sx
                                : dx > 0 ? (rx + 1) * sx - x
                                : dz < 0 ? z - rz * sz
                                         : (rz + 1) * sz - z;
        if (distance > TerrainTuning::CliffWidth) continue;
        const double along = dx ? z - rz * sz : x - rx * sx;
        const double length = dx ? sz : sx;
        const double ends = smooth(along / 16) * smooth((length - along) / 16);
        // The high region determines the canonical edge coordinate, regardless
        // of the caller's neighborhood or chunk loading order.
        const int edgeX = dx ? rx + (dx > 0) : rx;
        const int edgeZ = dz ? rz + (dz > 0) : rz;
        const uint32_t salt = data.feature_seed ^ (dx ? 0x6791u : 0x9b23u);
        const double segment = SoilGenerator::field(
            dx ? edgeX * sx : x, dz ? edgeZ * sz : z, 32, salt, data.periodX(),
            data.wrapsZ() ? data.periodZ() : 0);
        const double mask = smooth((segment - .25) / .35);
        lift = std::max(
            lift,
            ends * mask * (1 - smooth(distance / TerrainTuning::CliffWidth)));
    }
    return lift;
}

// Signed distance from (x, z) to the nearest land/water region boundary,
// positive on land, after warping the sample point. Only the 3x3 regions
// around the caller's region (rx, rz) are inspected: the warp is bounded by
// CoastWarpTotal, so any boundary outside them is farther than CoastCap.
double TerrainSampler::coastDistance(int rx, int rz, double x, double z) const {
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    // A bounded warp cannot reach outside this neighborhood. If all
    // regions agree, even the jittered distance is beyond the beach and
    // shelf bands. Their clamped weights and belowSea are identical.
    static_assert(
        TerrainTuning::CoastCap - TerrainTuning::CoastJitter >=
        std::max({TerrainTuning::BeachWidth, TerrainTuning::ShelfWidth,
                  TerrainTuning::BlendWidth}));
    const bool ownerLand = data.at(rx, rz).region.land_height_m >= SEA_LEVEL_Y;
    bool uniform = true;
    const bool centered =
        centerControls && rx == int(data.center.x) && rz == int(data.center.y);
    if (centered) {
        const auto mask = centerControls->landMask;
        uniform = mask == 0 || mask == 0x1ff;
    } else {
        for (int dz = -1; dz <= 1 && uniform; ++dz)
            for (int dx = -1; dx <= 1 && uniform; ++dx)
                uniform = (data.at(rx + dx, rz + dz).region.land_height_m >=
                           SEA_LEVEL_Y) == ownerLand;
    }
    if (uniform)
        return ownerLand ? TerrainTuning::CoastCap : -TerrainTuning::CoastCap;

    const uint32_t seed = data.height_seed;
    const auto warp = [&](uint32_t salt) {
        double offset = 0;
        for (size_t i = 0; i < TerrainTuning::CoastWarp.size(); ++i) {
            const auto& octave = TerrainTuning::CoastWarp[i];
            const auto axis = centerControls
                                  ? centerControls->coast[i]
                                  : SoilGenerator::PeriodicAxis::of(
                                        octave.scale, data.periodX());
            const auto axisZ =
                centerControls
                    ? centerControls->coastZ[i]
                    : SoilGenerator::PeriodicAxis::of(
                          octave.scale, data.wrapsZ() ? data.periodZ() : 0);
            offset += octave.amplitude *
                      (2 * SoilGenerator::field(x, z, octave.scale, seed ^ salt,
                                                axis, axisZ) -
                       1);
            salt = salt * 0x9e3779b1u + 0x7f4au;
        }
        return offset;
    };
    // X and Z stay unwrapped so distances below share one frame; at() wraps.
    // Keeping qz unwrapped lets a point just across the pole measure against
    // the row beyond the seam instead of against the far edge.
    const double qx = x + warp(0x2c1bu);
    double qz = z + warp(0x58d3u);
    if (!data.wrapsZ())
        qz = std::clamp(qz, 0.0, double(data.height) * sz - 1e-3);
    const bool land =
        data.at(int(std::floor(qx / sx)), int(std::floor(qz / sz)))
            .region.land_height_m >= SEA_LEVEL_Y;
    double distance = TerrainTuning::CoastCap;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = rx + dx, nz = rz + dz;
            if (!data.wrapsZ() && (nz < 0 || nz >= data.height)) continue;
            const bool neighborLand =
                centered ? (centerControls->landMask &
                            (1u << ((dz + 1) * 3 + dx + 1))) != 0
                         : data.at(nx, nz).region.land_height_m >= SEA_LEVEL_Y;
            if (neighborLand == land) continue;
            const double nzz = double(nz) * sz;
            const double ax = std::max({nx * sx - qx, 0.0, qx - (nx + 1) * sx});
            const double az = std::max({nzz - qz, 0.0, qz - (nzz + sz)});
            distance = std::min(distance, std::hypot(ax, az));
        }
    // Jitter the signed value: it stays continuous across the boundary.
    const auto jitter =
        centerControls ? centerControls->jitter
                       : SoilGenerator::PeriodicAxis::of(
                             TerrainTuning::CoastJitterScale, data.periodX());
    const auto jitterZ = centerControls
                             ? centerControls->jitterZ
                             : SoilGenerator::PeriodicAxis::of(
                                   TerrainTuning::CoastJitterScale,
                                   data.wrapsZ() ? data.periodZ() : 0);
    return (land ? distance : -distance) +
           TerrainTuning::CoastJitter *
               (2 * SoilGenerator::field(x, z, TerrainTuning::CoastJitterScale,
                                         seed ^ 0x3ad7u, jitter, jitterZ) -
                1);
}

double TerrainSampler::surface(double x, double z) const {
    return heightsAt(x, z).ground;
}

double TerrainSampler::baseHeight(double x, double z) const {
    return heightsAt(x, z, {}, true).ground;
}

int TerrainSampler::floorSurface(int64_t x, int64_t z) const {
    return int(std::floor(shapeHeights(x, z).floor));
}

CliffSample TerrainSampler::cliff(int64_t x, int64_t z) const {
    const auto h = shapeHeights(x, z);
    CliffSample result;
    result.floorY = int(std::floor(h.floor));
    result.roofTopY = int(std::floor(h.ground));
    result.roofUnderY = h.roofUnder >= 0 ? int(std::floor(h.roofUnder)) : -1;
    result.present = h.roofUnder >= 0;
    result.shaped = h.cliffShaped;
    result.ownerRegionX = h.ownerRegionX;
    result.ownerRegionZ = h.ownerRegionZ;
    return result;
}

int TerrainSampler::tileSurface(int64_t x, int64_t z) const {
    return int(std::floor(shapeHeights(x, z).ground));
}

// The height field without the projecting cliff roof. Cliff sampling calls
// this for the attachment height, so this body must never apply an overhang.
TerrainSampler::Heights TerrainSampler::normalHeightsAt(
    double x, double z, std::optional<double> knownCoast,
    bool withoutLandforms) const {
    if (data.isSphere()) {
        // One continuous surface function of the sphere direction, followed by
        // the same post-processing order as a Torus: broad volcanoes, bounded
        // landmarks, ravines and finally the hydrology carve. A sphere has no
        // per-edge cliff roof or coast warp, so the projecting cliff pass and
        // the shared ceiling blend stay off this path until their own steps.
        // `withoutLandforms` still returns the bare base height used by
        // landmark refinement probes.
        (void)knownCoast;
        double shaped = data.field.surfaceYAt(x, z);
        if (!withoutLandforms) {
            if (volcanoes.any()) shaped = volcanoes.shape(x, z, shaped);
            if (landmarks.any()) {
                const auto channel =
                    data.hydrology ? data.hydrology->riverAt(int(std::floor(x)),
                                                             int(std::floor(z)))
                                   : std::nullopt;
                const bool bank =
                    channel &&
                    channel->distance <=
                        channel->radius + GeneratedHydrology::RiverBankWidth;
                shaped = landmarks.shape(x, z, shaped, bank, this);
            }
            shaped = landforms::localRelief(data, x, z, shaped);
            if (ravines.any()) shaped = ravines.shape(x, z, shaped);
        }
        const double floorY = double(HeightProfile::OceanFloorY);
        const double y =
            std::clamp(data.hydrology && !withoutLandforms
                           ? data.hydrology->carve(int(std::floor(x)),
                                                   int(std::floor(z)), shaped)
                           : shaped,
                       floorY, double(WORLD_HEIGHT_Y - 1));
        const double original =
            data.generatorVersion >= WorldMeta::IncisedRiverVersion ? shaped
                                                                    : y;
        // Soil retention needs the slope before the channel was cut. The
        // generated ocean bed never drops below the shared floor.
        return {y, std::max(original, floorY), y};
    }
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    // X wraps around the world. Z wraps for wrapped worlds; older saves
    // clamp to their edge rows.
    const int period = data.periodX();
    if (period > 0) {
        if (x < 0 || x >= period) x = WorldWrap::modf(x, period);
    } else {
        x = std::max(x, 0.0);
    }
    const int periodY = data.periodZ();
    (void)periodY;
    if (!data.wrapsZ()) z = std::clamp(z, 0.0, double(data.height) * sz - 1);
    const int rx = int(x / sx), rz = int(z / sz);
    const int gx = int(x / (sx / 2)), gz = int(z / (sz / 2));
    const double tx = smooth(x / (sx / 2) - gx);
    const double tz = smooth(z / (sz / 2) - gz);
    const bool centered =
        centerControls && rx == int(data.center.x) && rz == int(data.center.y);
    const auto interpolate = [&](bool amplitude) {
        if (centered) {
            const auto& grid =
                amplitude ? centerControls->relief : centerControls->height;
            const int i = (gz % 2) * 3 + gx % 2;
            return std::lerp(std::lerp(grid[i], grid[i + 1], tx),
                             std::lerp(grid[i + 3], grid[i + 4], tx), tz);
        }
        return std::lerp(std::lerp(control(gx, gz, amplitude),
                                   control(gx + 1, gz, amplitude), tx),
                         std::lerp(control(gx, gz + 1, amplitude),
                                   control(gx + 1, gz + 1, amplitude), tx),
                         tz);
    };
    const auto& owner = data.at(rx, rz).region;
    double base = interpolate(false);
    const double elevation =
        std::max(0.0, base - double(HeightProfile::PlainsTopY));
    if (!centered || centerControls->cliffs)
        base = std::lerp(base, double(owner.land_height_m),
                         cliffLift(rx, rz, x, z));
    const int zPeriod = data.wrapsZ() ? data.periodZ() : 0;
    const auto broadAxis = centerControls
                               ? centerControls->broad
                               : SoilGenerator::PeriodicAxis::of(
                                     TerrainTuning::BroadScale, period);
    const auto fineAxis =
        centerControls
            ? centerControls->fine
            : SoilGenerator::PeriodicAxis::of(TerrainTuning::FineScale, period);
    const auto broadAxisZ = centerControls
                                ? centerControls->broadZ
                                : SoilGenerator::PeriodicAxis::of(
                                      TerrainTuning::BroadScale, zPeriod);
    const auto fineAxisZ = centerControls
                               ? centerControls->fineZ
                               : SoilGenerator::PeriodicAxis::of(
                                     TerrainTuning::FineScale, zPeriod);
    const double broad =
        SoilGenerator::field(x, z, TerrainTuning::BroadScale,
                             data.height_seed ^ 0x1459u, broadAxis, broadAxisZ);
    const double fine =
        SoilGenerator::field(x, z, TerrainTuning::FineScale,
                             data.height_seed ^ 0x43a1u, fineAxis, fineAxisZ);
    double valleys = broad;
    if (elevation > 0) {
        // Ridged fBm: sharp crests where each octave crosses 0.5, wide valleys
        // between them. 1 on a crest, 0 deep in a valley.
        double ridge = 0;
        uint32_t salt = 0x6c2fu;
        for (size_t i = 0; i < TerrainTuning::RidgeOctaves.size(); ++i) {
            const double crest =
                1 -
                std::abs(2 * gradientField(x, z, i, data.height_seed ^ salt) -
                         1);
            ridge += TerrainTuning::RidgeOctaves[i].amplitude * crest * crest;
            salt = salt * 0x9e3779b1u + 0x51edu;
        }
        valleys = std::lerp(broad, 1 - ridge,
                            smooth(elevation / TerrainTuning::RidgeBlend));
    }
    const double reduction =
        interpolate(true) * (.75 * broad + .25 * fine) +
        TerrainTuning::ReliefPerMetre * elevation * valleys;
    const double terrain = base - reduction;

    const double coast = knownCoast ? *knownCoast : coastDistance(rx, rz, x, z);
    const double land =
        std::max(terrain, SEA_LEVEL_Y + 1 +
                              TerrainTuning::BeachRise *
                                  smooth(coast / TerrainTuning::BeachWidth));
    const double seabed =
        std::min(terrain, SEA_LEVEL_Y - 1 -
                              TerrainTuning::ShelfDrop *
                                  smooth(-coast / TerrainTuning::ShelfWidth));
    const double shore = std::lerp(
        seabed, land, smooth(.5 + coast / (2 * TerrainTuning::BlendWidth)));
    // Broad landmarks shape the base landform before hydrology carves it, so
    // rivers and outlets follow the final volcano surface.
    double shaped = volcanoes.any() ? volcanoes.shape(x, z, shore) : shore;
    // Bounded landforms shape the base landform before hydrology carves it,
    // so rivers, pockets and outlets follow the final bench and rim.
    if (landmarks.any() && !withoutLandforms) {
        bool suppressWetland = false;
        if (data.hydrology) {
            if (const auto channel = data.hydrology->riverAt(int(x), int(z));
                channel &&
                channel->distance <=
                    channel->radius + GeneratedHydrology::RiverBankWidth)
                suppressWetland = true;
        }
        shaped = landmarks.shape(x, z, shaped, suppressWetland, this);
    }
    if (!withoutLandforms) shaped = landforms::localRelief(data, x, z, shaped);
    // Ravines are narrow dents cut after the broad landforms but before the
    // hydrology carve. Site selection keeps them away from rivers, pockets and
    // lifted landmarks, so this pass only lowers ordinary dry ground.
    if (!withoutLandforms && ravines.any())
        shaped = ravines.shape(x, z, shaped);
    // The ceiling blends across region borders (as soil does): a low land
    // region caps its beach lower than the sea region beside it, and the
    // owner's ceiling alone would step the beach along the border.
    const auto axis = [](double pos, int size) {
        if (pos < TerrainTuning::SoilHalfWidth)
            return std::pair{
                -1, .5 * (1 - smooth(pos / TerrainTuning::SoilHalfWidth))};
        if (pos > size - TerrainTuning::SoilHalfWidth)
            return std::pair{
                1,
                .5 * (1 - smooth((size - pos) / TerrainTuning::SoilHalfWidth))};
        return std::pair{0, 0.0};
    };
    const auto [dx, wx] = axis(x - double(rx) * sx, sx);
    const auto [dz, wz] = axis(z - double(rz) * sz, sz);
    double ceiling = 0;
    for (int iz = 0; iz < 2; ++iz)
        for (int ix = 0; ix < 2; ++ix) {
            const double weight = (ix ? wx : 1 - wx) * (iz ? wz : 1 - wz);
            if (weight <= 0) continue;
            ceiling +=
                weight * TerrainTuning::surfaceCeiling(
                             data.at(rx + (ix ? dx : 0), rz + (iz ? dz : 0))
                                 .region.land_height_m);
        }
    // A summit stands above its region's macro ceiling; keep it inside the
    // overworld band instead of clipping the cone at the coast cap.
    if (const int summit = volcanoes.ceilingAt(x, z); summit > ceiling)
        ceiling = summit;
    if (const int landmark = landmarks.ceilingAt(x, z); landmark > ceiling)
        ceiling = landmark;
    const double original =
        std::clamp(shaped, double(HeightProfile::OceanFloorY),
                   std::min(ceiling, double(WORLD_HEIGHT_Y - 1)));
    double ground = data.hydrology && !withoutLandforms
                        ? data.hydrology->carve(int(x), int(z), original)
                        : original;
    ground = std::clamp(ground, double(HeightProfile::OceanFloorY),
                        double(WORLD_HEIGHT_Y - 1));
    // Sparse ash piles inside a burned area raise the ground by one block.
    // Keeping the bump in the height field makes chunks, the distant LOD,
    // collision and edit baselines agree on where the ash sits.
    if (!withoutLandforms && ground > SEA_LEVEL_Y + 1 &&
        data.generatorVersion >= WorldMeta::VegetationFlagsVersion) {
        const int64_t az =
            data.wrapsZ() && data.periodZ() > 0
                ? WorldWrap::mod(int64_t(std::floor(z)), data.periodZ())
                : int64_t(std::floor(z));
        const auto flags = data.vegetationAt(int64_t(std::floor(x)), az);
        bool bump = false;
        if (data.featureContext) {
            const auto& patches = data.featureContext->catalog->patches;
            for (const auto& patch : patches) {
                if (features::patchBumpActive(
                        patch, flags, x, double(az), data.worldSeed,
                        data.periodX(), data.wrapsZ() ? data.periodZ() : 0)) {
                    bump = true;
                    break;
                }
            }
        }
        if (bump)
            ground = std::min(ground + 1,
                              std::min(ceiling, double(WORLD_HEIGHT_Y - 1)));
    }
    return {ground, original, ground};
}

TerrainSampler::Heights TerrainSampler::heightsAt(
    double x, double z, std::optional<double> knownCoast,
    bool withoutLandforms) const {
    const Heights normal = normalHeightsAt(x, z, knownCoast, withoutLandforms);
    if (withoutLandforms) return normal;
    if (!glaciers.empty()) {
        const auto point = data.topology.canonicalPoint(x, z);
        for (const auto& glacier : glaciers) {
            const int rise = glacier.heightAt(point.x, point.z);
            if (!rise) continue;
            // A grounded wall starts at the undisturbed bed, even offshore.
            // Keep the original height for sampling the underlying strata.
            const int bed = int(std::floor(normal.ground));
            // Dry depressions can lie below sea level.
            const int base = features::profiles(data.featureContext.get())
                                         .ice_mass.ground_to_sea &&
                                     bed < SEA_LEVEL_Y &&
                                     !data.depressionAt(int64_t(std::floor(x)),
                                                        int64_t(std::floor(z)))
                                 ? SEA_LEVEL_Y
                                 : bed;
            const int top = std::min(WORLD_HEIGHT_Y - 1, base + rise);
            Heights ice = normal;
            ice.ground = ice.floor = top;
            ice.glacierDepth = top - bed;
            ice.glacier = glacier.pointed ? GlacierSurface::Pointed
                                          : GlacierSurface::Shoulder;
            return ice;
        }
    }
    if (!data.cliffOverhangs()) return normal;
    if (data.cliffLandmarks()) return cliffLandmarkAt(x, z, normal);
    return cliffRoofAt(x, z, normal);
}

TerrainSampler::Heights TerrainSampler::cliffRoofAt(
    double x, double z, const Heights& normal) const {
    Heights result = normal;
    if (normal.ground <= 0) return result;
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    const int periodX = data.periodX();
    if (periodX > 0) x = WorldWrap::modf(x, periodX);
    if (!data.wrapsZ())
        z = std::clamp(z, 0.0, double(data.height) * sz - 1.0);
    else if (data.periodZ() > 0)
        z = WorldWrap::modf(z, data.periodZ());
    const int rx = int(x / sx), rz = int(z / sz);
    const double localX = x - double(rx) * sx;
    const double localZ = z - double(rz) * sz;
    const auto& own = data.at(rx, rz).region;
    struct Candidate {
        double weight = 0;
        double roofTop = 0;
        double under = 0;
        int ownerX = 0, ownerZ = 0;
    } best;
    // A roof only exists on the lower side of a flagged high neighbour. The
    // high side keeps its ordinary walkable surface and the slab attaches to
    // it across the canonical region edge.
    for (const auto& [dx, dz] : std::array<std::pair<int, int>, 4>{
             {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const int hx = rx + dx, hz = rz + dz;
        if (!data.wrapsZ() && (hz < 0 || hz >= data.height)) continue;
        const auto& high = data.at(hx, hz).region;
        const int macroDrop = high.land_height_m - own.land_height_m;
        if (macroDrop < TerrainTuning::CliffMinDrop) continue;
        if (!high.hasOperation(TerrainOp::Ridge) &&
            !own.hasOperation(TerrainOp::Ridge))
            continue;
        const double distance = dx < 0   ? localX
                                : dx > 0 ? double(sx) - localX
                                : dz < 0 ? localZ
                                         : double(sz) - localZ;
        if (distance < 0 || distance > TerrainTuning::CliffProjection) continue;
        const double along = dx ? localZ : localX;
        const double length = dx ? double(sz) : double(sx);
        const int edgeX = dx ? rx + (dx > 0) : rx;
        const int edgeZ = dz ? rz + (dz > 0) : rz;
        const uint32_t salt = data.feature_seed ^ (dx ? 0x6791u : 0x9b23u);
        const double segment = SoilGenerator::field(
            dx ? edgeX * sx : x, dz ? edgeZ * sz : z, 32, salt, periodX,
            data.wrapsZ() ? data.periodZ() : 0);
        const double mask = smooth((segment - .25) / .35);
        if (mask <= 0) continue;
        // Continue a cliff run into the next region along the edge when that
        // region also overlooks lower ground. Only a true end of the run
        // tapers, so a 2- or 3-region face reads as one long lip.
        const auto pairCliff = [&](int ox, int oz) {
            if (!data.wrapsZ() && (oz < 0 || oz >= data.height)) return false;
            const auto& low = data.at(ox, oz).region;
            const auto& highAt = data.at(ox + dx, oz + dz).region;
            return highAt.land_height_m - low.land_height_m >=
                       TerrainTuning::CliffMinDrop &&
                   (highAt.hasOperation(TerrainOp::Ridge) ||
                    low.hasOperation(TerrainOp::Ridge));
        };
        const bool joinStart =
            dx ? pairCliff(rx, rz - 1) : pairCliff(rx - 1, rz);
        const bool joinEnd = dx ? pairCliff(rx, rz + 1) : pairCliff(rx + 1, rz);
        const double ends = (joinStart ? 1.0 : smooth(along / 16)) *
                            (joinEnd ? 1.0 : smooth((length - along) / 16));
        if (ends <= 0) continue;
        const double variation = SoilGenerator::field(
            dx ? edgeX * sx : x, dz ? edgeZ * sz : z, 19, salt ^ 0x51a7u,
            periodX, data.wrapsZ() ? data.periodZ() : 0);
        const double projection = mask * ends *
                                  (TerrainTuning::CliffMinProjection +
                                   (TerrainTuning::CliffProjection -
                                    TerrainTuning::CliffMinProjection) *
                                       (.35 + .65 * variation));
        if (distance > projection) continue;
        // Sample the solid high side just inside the edge. Using the no-roof
        // shape keeps the lookup acyclic.
        const double ax =
            dx ? (dx > 0 ? (rx + 1) * sx + 1.0 : rx * sx - 1.0) : x;
        const double az =
            dz ? (dz > 0 ? (rz + 1) * sz + 1.0 : rz * sz - 1.0) : z;
        const auto attach = normalHeightsAt(ax, az, {}, false);
        // A slight fall toward the lip reads as a projecting ledge instead of
        // a copied plateau, but the top stays walkable.
        const double roofTop = attach.ground - .10 * distance;
        const double floorY = normal.ground;
        if (roofTop - floorY > TerrainTuning::CliffMaxOverhangDrop) continue;
        if (roofTop - floorY < 8) continue;
        const double rootThickness =
            std::clamp((roofTop - floorY) * .10, 3.0,
                       TerrainTuning::CliffRoofRootThickness);
        const double thickness =
            std::lerp(rootThickness, TerrainTuning::CliffRoofTipThickness,
                      smooth(distance / projection));
        const double under = roofTop - thickness;
        if (under - floorY < TerrainTuning::CliffMinGap) continue;
        const double weight = mask * projection;
        if (weight <= best.weight) continue;
        best = {weight, roofTop, under, hx, hz};
    }
    if (best.weight <= 0) return result;
    result.ground = std::max(normal.ground, best.roofTop);
    result.original = std::max(normal.original, result.ground);
    result.floor = normal.ground;
    result.roofUnder = best.under;
    result.ownerRegionX = best.ownerX;
    result.ownerRegionZ = best.ownerZ;
    return result;
}

const TerrainSampler::CliffOwner& TerrainSampler::cliffOwner(
    int cellStartX, int cellStartZ) const {
    const uint64_t key =
        (uint64_t(uint32_t(cellStartX)) << 32) | uint32_t(cellStartZ);
    if (const auto* found = cliffOwnerCache.find(key)) return *found;
    CliffOwner owner;
    const auto cell =
        landforms::cliffCellAt(cellStartX, cellStartZ, data.width, data.height);
    if (!cell.valid()) return cliffOwnerCache.insert(key, owner);
    const auto& center = (data.isSphere() && data.naturalShapes()
                              ? data.sphereRegionAt(cell.centerX, cell.centerZ)
                              : data.at(cell.centerX, cell.centerZ))
                             .region;
    if (!center.hasOperation(TerrainOp::Ridge))
        return cliffOwnerCache.insert(key, owner);
    constexpr double Region = WorldWrap::RegionSize;
    const auto& ridge = features::profiles(data.featureContext.get()).ridge;
    const uint32_t seed = data.feature_seed ^ ridge.salt;  // "CLCF"
    const double centerRoll =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x11u);
    const double centerRollZ =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x1bu);
    const double heightRoll =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x27u);
    const double sizeRoll =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x39u);
    const double widthRoll =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x4du);
    const double angleRoll =
        SoilGenerator::unit(cellStartX, cellStartZ, seed ^ 0x61u);
    const double extentX = double(cell.endX - cell.startX) * Region;
    const double extentZ = double(cell.endZ - cell.startZ) * Region;
    owner.centerX = (double(cell.startX + cell.endX) * .5 * Region) +
                    (centerRoll - .5) * ridge.jitter * Region;
    owner.centerZ = (double(cell.startZ + cell.endZ) * .5 * Region) +
                    (centerRollZ - .5) * ridge.jitter * Region;
    const double angle = angleRoll * 6.283185307179586;
    owner.dirX = std::cos(angle);
    owner.dirZ = std::sin(angle);
    owner.halfLength = std::min((.45 + .80 * sizeRoll) * Region,
                                .40 * std::min(extentX, extentZ));
    if (data.generatorVersion >= WorldMeta::CliffArrowVersion)
        owner.halfLength = std::min(
            (ridge.half_length + ridge.length_span * sizeRoll) * Region,
            .40 * std::min(extentX, extentZ));
    const double maxHalfWidth = ridge.width * std::min(extentX, extentZ);
    owner.halfWidth = maxHalfWidth * (.85 + .15 * widthRoll);
    double maxRise =
        std::min(double(ridge.max_rise_m),
                 double(WORLD_HEIGHT_Y - 1 - center.land_height_m));
    if (maxRise < 24.0) maxRise = 0;
    double rise = 0;
    switch (center.land) {
        case LandType::PLAINS:
            rise = 45 + 90 * heightRoll;
            break;
        case LandType::HILLS:
            rise = 75 + 150 * heightRoll;
            break;
        case LandType::MOUNTAINS:
            rise = 110 + 146 * heightRoll;
            break;
        case LandType::PEAK:
            rise = 140 + 116 * heightRoll;
            break;
        default:
            rise = 45 + 90 * heightRoll;
            break;
    }
    owner.rise = std::min(rise, maxRise);
    owner.centerRegionX = cell.centerX;
    owner.centerRegionZ = cell.centerZ;
    owner.active = owner.rise >= 24.0 && owner.halfLength > Region * .2 &&
                   owner.halfWidth > Region * .12;
    return cliffOwnerCache.insert(key, owner);
}

bool TerrainSampler::fineSurfaceIntersects(int x, int z, int size) const {
    const double half = size * .5;
    const double radius = std::hypot(half, half);
    for (const auto& glacier : glaciers)
        if (std::abs(x + half - glacier.centerX) <= glacier.extent + half &&
            std::abs(z + half - glacier.centerZ) <= glacier.extent + half)
            return true;
    return (data.cliffLandmarks() && cliffIntersects(x, z, size)) ||
           ravines.intersects(x + half, z + half, radius) ||
           volcanoes.summitIntersects(x + half, z + half, radius);
}

bool TerrainSampler::cliffIntersects(int x, int z, int size) const {
    constexpr int cellTiles =
        TerrainTuning::CliffCellRegions * TerrainTuning::RegionX;
    const auto& owner =
        cliffOwner(x / cellTiles * TerrainTuning::CliffCellRegions,
                   z / cellTiles * TerrainTuning::CliffCellRegions);
    if (!owner.active) return false;
    // Include one proxy tile of ordinary ground around the projected ridge,
    // so the joins to smooth terrain stay clear of its roof and walls.
    const double radius = size * .5;
    const double dx = x + radius - owner.centerX;
    const double dz = z + radius - owner.centerZ;
    const double projection =
        (radius + 4) * (std::abs(owner.dirX) + std::abs(owner.dirZ));
    const double along = dx * owner.dirX + dz * owner.dirZ;
    if (std::abs(along) - projection >= owner.halfLength) return false;
    const double start =
        std::max(0.0, .5 * (1.0 + (along - projection) / owner.halfLength));
    const double width =
        data.generatorVersion >= WorldMeta::CliffArrowVersion
            ? features::profiles(data.featureContext.get()).ridge.widthAt(start)
            : std::max(.02, 1.0 - .98 * start);
    const double across = -dx * owner.dirZ + dz * owner.dirX;
    return std::abs(across) - projection <= owner.halfWidth * width;
}

TerrainSampler::Heights TerrainSampler::cliffLandmarkAt(
    double x, double z, const Heights& normal) const {
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    int rx = 0, rz = 0;
    if (data.isSphere()) {
        // The canonical region owns the cell. Signed images of the same column
        // come through the topology, never an independent per-axis modulo.
        const auto image = data.topology.canonicalRegion(
            int64_t(std::floor(x / sx)), int64_t(std::floor(z / sz)));
        rx = image.canonicalX;
        rz = image.canonicalZ;
    } else {
        const int periodX = data.periodX();
        if (periodX > 0) x = WorldWrap::modf(x, periodX);
        if (!data.wrapsZ())
            z = std::clamp(z, 0.0, double(data.height) * sz - 1.0);
        else if (data.periodZ() > 0)
            z = WorldWrap::modf(z, data.periodZ());
        rx = int(x / sx);
        rz = int(z / sz);
    }
    const int cellX = (rx / TerrainTuning::CliffCellRegions) *
                      TerrainTuning::CliffCellRegions;
    const int cellZ = (rz / TerrainTuning::CliffCellRegions) *
                      TerrainTuning::CliffCellRegions;
    const auto cell =
        landforms::cliffCellAt(cellX, cellZ, data.width, data.height);
    if (!cell.valid()) return normal;
    const auto& owner = cliffOwner(cellX, cellZ);
    if (!owner.active) return normal;

    // The ridge belongs to one canonical owner. On a sphere the caller's
    // signed chart selects the nearest required image of that owner, and the
    // cell rectangle is transformed by the same turn so the edge fade matches
    // from either side of an atlas seam. Torus keeps its periodic chart.
    double dx = 0, dz = 0;
    double dirX = owner.dirX, dirZ = owner.dirZ;
    double cellMinX = double(cell.startX) * TerrainTuning::RegionX;
    double cellMaxX = double(cell.endX) * TerrainTuning::RegionX;
    double cellMinZ = double(cell.startZ) * TerrainTuning::RegionZ;
    double cellMaxZ = double(cell.endZ) * TerrainTuning::RegionZ;
    if (data.isSphere()) {
        const auto image =
            data.topology.nearestPointImage(owner.centerX, owner.centerZ, x, z);
        const bool rotate = image.turn == SurfaceTurn::Rotate180;
        dx = x - image.x;
        dz = z - image.z;
        if (rotate) {
            dirX = -dirX;
            dirZ = -dirZ;
        }
        // An identity image adds a translation; a rotated image reflects the
        // canonical cell about its origin before translating it.
        const double canonicalMinX =
            double(cell.startX) * TerrainTuning::RegionX;
        const double canonicalMaxX = double(cell.endX) * TerrainTuning::RegionX;
        const double canonicalMinZ =
            double(cell.startZ) * TerrainTuning::RegionZ;
        const double canonicalMaxZ = double(cell.endZ) * TerrainTuning::RegionZ;
        const double tx =
            rotate ? image.x + owner.centerX : image.x - owner.centerX;
        const double tz =
            rotate ? image.z + owner.centerZ : image.z - owner.centerZ;
        if (rotate) {
            cellMinX = tx - canonicalMaxX;
            cellMaxX = tx - canonicalMinX;
            cellMinZ = tz - canonicalMaxZ;
            cellMaxZ = tz - canonicalMinZ;
        } else {
            cellMinX = tx + canonicalMinX;
            cellMaxX = tx + canonicalMaxX;
            cellMinZ = tz + canonicalMinZ;
            cellMaxZ = tz + canonicalMaxZ;
        }
    } else {
        dx = x - owner.centerX;
        dz = z - owner.centerZ;
    }
    // Keep the ridge inside its cell: a small fade at the cell edge avoids a
    // vertical wall against the neighbouring cell.
    const double halfX = (cellMaxX - cellMinX) * .5;
    const double halfZ = (cellMaxZ - cellMinZ) * .5;
    if (halfX <= 0 || halfZ <= 0) return normal;
    const double cellCenterX = (cellMinX + cellMaxX) * .5;
    const double cellCenterZ = (cellMinZ + cellMaxZ) * .5;
    const double edge = std::max(std::abs(x - cellCenterX) / halfX,
                                 std::abs(z - cellCenterZ) / halfZ);
    const double cellFade = smooth((1.0 - edge) / .18);
    if (cellFade <= 0) return normal;
    const double u = (dx * dirX + dz * dirZ) / owner.halfLength;
    const double v = (-dx * dirZ + dz * dirX) / owner.halfWidth;
    if (data.generatorVersion >= WorldMeta::CliffArrowVersion) {
        if (std::abs(u) >= 1.0) return normal;
        const double t = (u + 1.0) * .5;
        const auto& ridge = features::profiles(data.featureContext.get()).ridge;
        const double width = ridge.widthAt(t);
        const double shoulder =
            smooth((1.0 - std::abs(v) / width) / ridge.shoulder);
        const double crest =
            owner.rise * std::pow(t, ridge.crest_power) * cellFade;
        const double top = std::min(double(WORLD_HEIGHT_Y - 1),
                                    normal.ground + crest * shoulder);
        if (int(top) <= int(normal.ground)) return normal;

        // Lift the whole underside across the width of the ridge. Where
        // the shoulder drops below that plane the rock ends, so thin sides
        // cannot turn into columns reaching back down to the ground.
        const double clearance =
            crest * ridge.clearance *
            smooth((t - ridge.overhang_start) / (1. - ridge.overhang_start));
        const double under = normal.ground + clearance;
        if (clearance >= TerrainTuning::CliffMinGap && top - under < 2)
            return normal;

        Heights result = normal;
        result.ground = top;
        result.original = std::max(normal.original, top);
        result.cliffShaped = true;
        result.ownerRegionX = owner.centerRegionX;
        result.ownerRegionZ = owner.centerRegionZ;
        if (clearance >= TerrainTuning::CliffMinGap)
            result.roofUnder = under;
        else
            result.floor = top;
        return result;
    }
    const double alongFade = smooth((1.0 - std::abs(u)) / .06);
    if (alongFade <= 0) return normal;
    const double t = std::clamp((u + 1) * .5, 0.0, 1.0);
    const double widthScale = std::max(.02, 1.0 - .98 * t);
    const double vNorm = v / widthScale;
    const double cross = smooth((1.0 - std::abs(vNorm)) / .12);
    if (cross <= 0) return normal;
    const double rise =
        owner.rise * std::pow(t, 1.45) * cross * alongFade * cellFade;
    if (rise <= .25) return normal;
    Heights result = normal;
    result.ground = std::min(double(WORLD_HEIGHT_Y - 1), normal.ground + rise);
    result.original = std::max(normal.original, result.ground);
    result.cliffShaped = true;
    result.ownerRegionX = owner.centerRegionX;
    result.ownerRegionZ = owner.centerRegionZ;
    // The top cap is wider than the solid support; the difference is the
    // projecting lip. Near the high tip the support ends entirely, so the
    // cap becomes a cantilever.
    const double uActual = dx * dirX + dz * dirZ;
    const double vActual = std::abs(-dx * dirZ + dz * dirX);
    const double topHalf = owner.halfWidth * widthScale;
    const double supportHalf = topHalf;
    const double supportEnd =
        owner.halfLength - TerrainTuning::CliffTipLipTiles;
    const bool supported = vActual <= supportHalf && uActual <= supportEnd;
    const double thickness = std::clamp(2.0 + .08 * rise, 2.0, 16.0);
    const double under = result.ground - thickness;
    const double gap = under - normal.ground;
    if (supported || gap < TerrainTuning::CliffMinGap ||
        result.ground - normal.ground < 8) {
        // Solid to the top: the fin body or a cap too low to walk under.
        result.floor = result.ground;
        result.roofUnder = -1;
        return result;
    }
    result.floor = normal.ground;
    result.roofUnder = under;
    return result;
}

bool TerrainSampler::belowSea(int x, int z) const {
    if (data.isSphere() || !glaciers.empty())
        return shapeHeights(x, z).ground < SEA_LEVEL_Y;
    const int rx = x / TerrainTuning::RegionX;
    const int rz = z / TerrainTuning::RegionZ;
    const double coast = coastDistance(rx, rz, x, z);
    // The land branch and the ceiling both stay above the water fill.
    // The seabed branch stays below it. Only the blend needs full relief.
    if (coast <= -TerrainTuning::BlendWidth) return true;
    if (coast >= TerrainTuning::BlendWidth) return false;
    return heightsAt(x, z, coast).ground < SEA_LEVEL_Y;
}

TerrainSample TerrainSampler::sample(int64_t x, int64_t z) const {
    const auto center = shapeHeights(x, z);
    // Compare against the center as well: central differences alone can hide
    // the slope at a narrow ridge or one-column cliff.
    TerrainSample result{int(std::floor(center.ground))};
    result.glacier = center.glacier;
    for (const auto& [dx, dz] : std::array<std::pair<int, int>, 4>{
             {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const auto neighbor = shapeHeights(x + dx, z + dz);
        result.slope = std::max(result.slope, center.slopeTo(neighbor));
        result.originalSlope =
            std::max(result.originalSlope,
                     std::abs(neighbor.original - center.original));
    }
    return result;
}

double TerrainSampler::snowSlope(int64_t x, int64_t z) const {
    const auto ice = shapeHeights(x, z).glacier;
    if (ice != GlacierSurface::None)
        return ice == GlacierSurface::Pointed ? 1 : 0;
    return snowNeighbourhoodSlope([&](int dx, int dz) {
        return shapeHeights(x + dx, z + dz).substrate();
    });
}

bool TerrainSampler::shapeEligible(int64_t x, int64_t z) const {
    if (data.periodX() <= 0) return false;
    if (data.isSphere()) {
        const auto tile = data.topology.canonicalTile(x, z).canonical;
        x = tile.x;
        z = tile.z;
    }
    const uint64_t key = (uint64_t(x) << 32) ^ uint32_t(z);
    if (const auto* found = shapeEligibleCache.find(key)) return *found;
    const auto center = shapeHeights(x, z);
    const int ground = int(std::floor(center.ground));
    if (center.glacierDepth) return false;
    // A generator-38 wetland pool is a full cube: a ramp in the pool would
    // put the water surface above the partial solid's visible top, leaving an
    // unbounded sheet that reads as if it should spill. The river bank keeps
    // its ramps because the reach owns those cells.
    if (data.generatorVersion >= WorldMeta::ShallowWetlandVersion &&
        landmarks.any()) {
        // The pool and a one-tile rim are full cubes. A ramp in that band
        // lowers the visible top below the integer waterline and leaves an
        // open side for the water to escape.
        bool pool = false;
        for (int dz = -1; dz <= 1 && !pool; ++dz)
            for (int dx = -1; dx <= 1 && !pool; ++dx) {
                if (data.isSphere()) {
                    const auto tile =
                        data.topology.canonicalTile(x + dx, z + dz).canonical;
                    pool = landmarks.needsLocalGround(tile.x, tile.z);
                } else {
                    pool = landmarks.needsLocalGround(x + dx, z + dz);
                }
            }
        if (pool) {
            bool bank = false;
            if (data.hydrology) {
                if (const auto channel =
                        data.hydrology->riverAt(int(x), int(z));
                    channel &&
                    channel->distance <=
                        channel->radius + GeneratedHydrology::RiverBankWidth)
                    bank = true;
            }
            if (!bank) return false;
        }
    }
    // Worlds before the landform baseline keep ramps out of wet ground. New
    // worlds fill the partial solid's free volume from the shared waterline.
    bool eligible = true;
    if (data.generatorVersion < WorldMeta::LandformsVersion) {
        const auto surfaceWater = water(x, z, ground);
        eligible = !(surfaceWater.wet() && surfaceWater.surfaceY > ground);
    }
    double slope = 0, originalSlope = 0;
    if (eligible) {
        for (const auto& [dx, dz] : std::array<std::pair<int, int>, 4>{
                 {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
            const auto neighbor = shapeHeights(x + dx, z + dz);
            slope = std::max(slope, std::abs(neighbor.ground - center.ground));
            originalSlope = std::max(
                originalSlope, std::abs(neighbor.original - center.original));
        }
        // Carved river banks and coastal cuts have a different ground and
        // original profile; leave them to hydrology so a ramp cannot breach
        // the water barrier.
        eligible = slope <= 1.0 + 1e-6 && originalSlope <= slope + 1e-6;
    }
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    const int wx =
        data.isSphere() ? int(x) : int(WorldWrap::mod(x, data.periodX()));
    if (eligible && data.hydrology && data.hydrology->riverAt(wx, int(z)))
        eligible = false;
    const int rx = wx / sx, rz = int(z) / sz;
    if (eligible && data.hydrology &&
        !data.hydrology->containsColumn(wx, int(z)))
        eligible = false;
    if (eligible && data.cliffOverhangs() && center.roofUnder >= 0)
        eligible = false;
    if (eligible && data.cliffLandmarks() && center.cliffShaped)
        eligible = false;
    if (eligible) {
        const auto& region =
            (data.isSphere() ? data.sphereRegionAt(rx, rz) : data.at(rx, rz))
                .region;
        const bool legacyRavine =
            data.generatorVersion < WorldMeta::RavineLandmarkVersion &&
            region.hasOperation(TerrainOp::Strip);
        eligible = !region.hasOperation(TerrainOp::Ridge) && !legacyRavine;
    }
    shapeEligibleCache.insert(key, eligible);
    return eligible;
}

TerrainSampler::Heights TerrainSampler::shapeHeights(int64_t x,
                                                     int64_t z) const {
    if (data.isSphere() && data.naturalShapes()) {
        // The voxel column owns its canonical corner sample. Rotating the
        // lattice point itself would read the far corner of the same cell.
        const auto tile = data.topology.canonicalTile(x, z).canonical;
        x = tile.x;
        z = tile.z;
    }
    const uint64_t key = (uint64_t(x) << 32) ^ uint32_t(z);
    if (const auto* found = shapeHeightCache.find(key)) return *found;
    return shapeHeightCache.insert(key, heightsAt(double(x), double(z)));
}

void TerrainSampler::ensureShapeField() const {
    if (shapeField || !data.naturalShapes()) return;
    shapeField = std::make_unique<natural_shape::Field>(
        [this](int64_t px, int64_t pz) {
            return int(std::floor(shapeHeights(px, pz).ground));
        },
        [this](int64_t px, int64_t pz) { return shapeEligible(px, pz); },
        data.ridgeShapes(), data.diagonalShapes());
}

TileShape TerrainSampler::surfaceShape(int64_t x, int64_t z) const {
    if (!data.naturalShapes()) return {};
    if (!shapeField) ensureShapeField();
    if (data.isSphere()) {
        // Resolve corner choices once in the owning frame. The field reads
        // signed neighbours around that cell and the result faces the caller.
        const auto image = data.topology.canonicalTile(x, z);
        const auto shape = shapeField->at(image.canonical.x, image.canonical.z);
        return image.turn == SurfaceTurn::Rotate180 ? shape.rotated(2) : shape;
    }
    return shapeField->at(x, z);
}

WaterSurface TerrainSampler::water(int64_t x, int64_t z, int groundY) const {
    // The summit block owns its water: lava fills the vent and neither a
    // crater lake nor a nearby basin may cut it.
    if (volcanoDry(x, z)) return {};
    // Water sits on the ordinary floor. A projecting cliff roof above the
    // column must not lift the sea or a lake off that bed.
    int bedY = groundY;
    if (data.cliffOverhangs()) {
        const auto h = shapeHeights(x, z);
        if (h.roofUnder >= 0) bedY = int(std::floor(h.floor));
    }
    if (data.isSphere()) {
        if (data.depressionAt(x, z) && !data.hydrology) return {};
        // Detached sphere samplers without hydrology keep the one global sea.
        auto result = data.hydrology
                          ? data.hydrology->waterAt(int(x), int(z), bedY)
                          : WaterSurface::sea(bedY);
        if (!data.hydrology && !result.wet() && landmarks.any()) {
            const auto tile = data.topology.canonicalTile(x, z).canonical;
            result = landmarks.waterAt(tile.x, tile.z, bedY);
        }
        if (data.naturalShapes() && result.wet() &&
            result.surfaceY <= bedY + 1 && !surfaceShape(x, z).code())
            return {};
        return result;
    }
    WaterSurface result;
    if (!data.hydrology) {
        if (data.depressionAt(x, z)) return {};
        // Detached fixture samplers still see landmark pockets; a real world
        // routes them through the hydrology owner so reservoirs can lower
        // and reconnect them.
        result = WaterSurface::sea(bedY);
        if (landmarks.any()) {
            const auto pocket = landmarks.waterAt(double(x), double(z), bedY);
            if (pocket.wet() && pocket.surfaceY > result.surfaceY)
                result = pocket;
        }
    } else {
        result = data.hydrology->waterAt(int(WorldWrap::mod(x, data.periodX())),
                                         int(z), bedY);
    }
    // A local wetland pool may not stand above an open downhill neighbour:
    // the surface would read as a one-metre waterfall or a floating sheet.
    // Lower it to the spill level, or drop it when that leaves no water.
    if (data.hydrology && result.wet() && !result.body && !result.reach &&
        data.hydrology->needsLocalGround(int(WorldWrap::mod(x, data.periodX())),
                                         int(z))) {
        // A pool whose shape was not carved owns no water. The rim or river
        // test skipped the scrape, so flooding it would leave a raised sheet
        // over untouched ground.
        if (bedY >= int(std::floor(baseHeight(double(x), double(z)))))
            return {};
        // The neighbour's own carved gate and one level of its spill rule
        // count as well. Otherwise a pool whose shape was skipped still
        // looked like a full neighbour and held this column one block high.
        const auto spillLevel = [&](int nx, int nz, int ground) {
            auto water = data.hydrology->waterAt(
                int(WorldWrap::mod(nx, data.periodX())), nz, ground);
            if (!water.wet()) return ground + 1;
            if (water.body || water.reach ||
                !data.hydrology->needsLocalGround(
                    int(WorldWrap::mod(nx, data.periodX())), nz) ||
                ground >= int(std::floor(baseHeight(double(nx), double(nz)))))
                return water.surfaceY;
            int allowed = water.surfaceY;
            for (const auto [dx, dz] : std::array<std::pair<int, int>, 4>{
                     {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                const int qx = nx + dx, qz = nz + dz;
                const int qg = int(std::floor(shapeHeights(qx, qz).floor));
                auto neighbor = data.hydrology->waterAt(
                    int(WorldWrap::mod(qx, data.periodX())), qz, qg);
                if (neighbor.wet() &&
                    data.hydrology->needsLocalGround(
                        int(WorldWrap::mod(qx, data.periodX())), qz) &&
                    qg >= int(std::floor(baseHeight(double(qx), double(qz)))))
                    neighbor = {};
                allowed = std::min(allowed,
                                   neighbor.wet() ? neighbor.surfaceY : qg + 1);
            }
            return std::min(water.surfaceY, allowed);
        };
        int allowed = std::numeric_limits<int>::max();
        for (const auto [dx, dz] : std::array<std::pair<int, int>, 4>{
                 {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
            const int nx = int(x + dx), nz = int(z + dz);
            const int ground = int(std::floor(shapeHeights(nx, nz).floor));
            allowed = std::min(allowed, spillLevel(nx, nz, ground));
        }
        if (result.surfaceY > allowed) {
            if (allowed <= bedY + 1) return {};
            result.surfaceY = allowed;
        }
    }
    // The shoreline ring admitted for partial cells is wet only where a ramp
    // or other partial solid leaves free volume. A whole cube at the same
    // level owns no water, so keep its cover, trees and ice dry.
    if (data.generatorVersion >= WorldMeta::LandformWetlandVersion &&
        result.wet() && result.surfaceY <= bedY + 1 &&
        !surfaceShape(x, z).code())
        return {};
    return result;
}

landforms::LandmarkSample TerrainSampler::landmarkAt(int64_t x,
                                                     int64_t z) const {
    if (!landmarks.any()) return {};
    if (data.isSphere() &&
        data.generatorVersion >= WorldMeta::SphereWetlandVersion) {
        const auto tile = data.topology.canonicalTile(x, z).canonical;
        auto sample = landmarks.at(tile.x, tile.z);
        if ((sample.pocket || sample.bank) && data.hydrology) {
            const auto channel = data.hydrology->riverAt(tile.x, tile.z);
            if (channel &&
                channel->distance <=
                    channel->radius + GeneratedHydrology::RiverBankWidth) {
                sample.pocket = false;
                sample.bank = false;
                sample.body = 0;
            }
        }
        return sample;
    }
    return landmarks.at(double(x), double(z));
}

SoilColumn TerrainSampler::soil(int64_t x, int64_t z,
                                const TerrainSample& terrain) const {
    return soil(x, z, terrain, water(x, z, terrain.surface_y));
}

SoilColumn TerrainSampler::soil(int64_t x, int64_t z,
                                const TerrainSample& terrain,
                                WaterSurface surfaceWater) const {
    return soilColumn(x, z, terrain, surfaceWater, false);
}

SoilColumn TerrainSampler::floorSoil(int64_t x, int64_t z,
                                     WaterSurface water) const {
    const auto center = shapeHeights(x, z);
    TerrainSample terrain{int(std::floor(center.floor))};
    for (const auto& [dx, dz] :
         std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const auto neighbor = shapeHeights(x + dx, z + dz);
        terrain.slope =
            std::max(terrain.slope, std::abs(neighbor.floor - center.floor));
    }
    // The lower ground has its own slope, waterline and topsoil. Cover
    // is a surface overlay and does not create plant candidates.
    return soilColumn(x, z, terrain, water, true);
}

SoilColumn TerrainSampler::soilColumn(int64_t x, int64_t z,
                                      const TerrainSample& terrain,
                                      WaterSurface surfaceWater,
                                      bool floorColumn) const {
    const bool blendDepressions =
        data.generatorVersion >= WorldMeta::DepressionShoulderVersion;
    if (blendDepressions || data.isSphere()) {
        const auto tile = data.topology.canonicalTile(x, z).canonical;
        x = tile.x;
        z = tile.z;
    }
    if (!glaciers.empty()) {
        const int depth = shapeHeights(x, z).glacierDepth;
        if (depth > 0) {
            SoilColumn ice;
            const auto block =
                data.at(x / TerrainTuning::RegionX, z / TerrainTuning::RegionZ)
                    .ice_block_id;
            if (block) {
                ice.layers[0] = {RegionLayerType::Rock, block, depth, 0, 0, 0};
                ice.depth_m = depth;
                ice.count = 1;
                ice.rockExposed = true;
            }
            return ice;
        }
    }
    if (data.depressionAt(x, z)) {
        const auto& owner = data.at(
            int(WorldWrap::mod(x, data.periodX()) / TerrainTuning::RegionX),
            int(WorldWrap::mod(z, data.periodZ()) / TerrainTuning::RegionZ));
        SoilColumn soil;
        if (owner.salt_crust_block_id && !surfaceWater.wet() &&
            landmarks.any() && landmarks.at(double(x), double(z)).salt) {
            soil.layers[0] = {
                RegionLayerType::Soil, owner.salt_crust_block_id, 1, 0, 0, 0};
            soil.count = 1;
            soil.depth_m = 1;
            return soil;
        }
        if (!blendDepressions) return {};
    }
    // Only the upper cone and summit bowl expose basalt. The broad lower
    // apron keeps the regional soil and vegetation, so the volcano rises out
    // of the surrounding forest instead of being a uniform rock tower.
    const auto volcano = volcanoes.any() ? volcanoes.at(double(x), double(z))
                                         : landforms::VolcanoSample{};
    if (volcano.present) {
        const double relative = double(terrain.surface_y - volcano.baseY) /
                                std::max(1, volcano.rimY - volcano.baseY);
        if (volcano.crater ||
            relative >= features::profiles(data.featureContext.get())
                            .cone.basalt_fraction) {
            SoilColumn rock;
            if (volcano.basaltBlock) {
                rock.layers[0] = {RegionLayerType::Soil,
                                  volcano.basaltBlock,
                                  6,
                                  0,
                                  0,
                                  0,
                                  false};
                rock.count = 1;
                rock.depth_m = 6;
                rock.rockExposed = true;
            }
            return rock;
        }
    }
    const auto landmark = landmarkAt(x, z);
    const auto cliff =
        data.cliffOverhangs() ? this->cliff(x, z) : CliffSample{};
    const bool roof = !floorColumn &&
                      ((data.cliffLandmarks() && cliff.shaped) ||
                       (!data.cliffLandmarks() && cliff.present)) &&
                      terrain.surface_y >= cliff.roofTopY;
    constexpr int sx = TerrainTuning::RegionX, sz = TerrainTuning::RegionZ;
    const int rx = int(x / sx), rz = int(z / sz);
    const double offset = data.isSphere() ? .5 : 0.;
    const double lx = double(x) + offset - rx * sx,
                 lz = double(z) + offset - rz * sz;
    const auto axis = [](double pos, int size) {
        if (pos < TerrainTuning::SoilHalfWidth)
            return std::pair{
                -1, .5 * (1 - smooth(pos / TerrainTuning::SoilHalfWidth))};
        if (pos > size - TerrainTuning::SoilHalfWidth)
            return std::pair{
                1,
                .5 * (1 - smooth((size - pos) / TerrainTuning::SoilHalfWidth))};
        return std::pair{0, 0.0};
    };
    const auto [dx, wx] = axis(lx, sx);
    const auto [dz, wz] = axis(lz, sz);
    struct Choice {
        const TerrainRegion* region;
        double weight;
    };
    std::array<Choice, 4> choices{};
    const auto bareDepression = [&](const TerrainRegion& region) {
        return blendDepressions && region.region.land == LandType::DEPRESSION;
    };
    double rockWeight = 0;
    // A cliff roof belongs to the high side that built it. Its soil, cover and
    // trees use that region's climate, not the low ground below the lip. The
    // floor keeps the local low-side soil.
    const bool submerged = roof
                               ? surfaceWater.wet() && surfaceWater.surfaceY >
                                                           terrain.surface_y + 1
                               : surfaceWater.wet();
    // Wetland beds keep their soil even under the shallow pocket water, so
    // emergent reeds and sedges have a supporting sediment. The one-metre
    // scrape also reads as a slope to the generic soil-retention rule, which
    // stripped the pool and its rim to bare rock; keep the local soil there.
    const bool wetlandBed = landmark.pocket && submerged;
    const bool wetland =
        landmark.present && (landmark.kind == landforms::LandmarkKind::Swamp ||
                             landmark.kind == landforms::LandmarkKind::Marsh);
    bool wetlandEdge = wetlandBed;
    int wetlandCut = 0;
    if (!wetlandEdge && wetland) {
        for (const auto [dx, dz] : std::array<std::pair<int, int>, 4>{
                 {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
            const int nx = int(x) + dx, nz = int(z) + dz;
            const int ground = int(std::floor(shapeHeights(nx, nz).ground));
            const auto neighborWater = water(nx, nz, ground);
            if (!neighborWater.wet()) continue;
            wetlandEdge = true;
            // The bank's exposed wall is the neighbouring pool's depth. Keep
            // enough local soil below the rim that a five-metre swamp does
            // not show a ring of rock below its one soil tile.
            if (landmarks.needsLocalGround(double(nx), double(nz)))
                wetlandCut =
                    std::max(wetlandCut, neighborWater.surfaceY - ground - 1);
        }
    }
    // Use the actual channel footprint. The cut can flatten a bank as
    // well as steepen it, so a slope increase alone misses some shores.
    const bool incised =
        data.generatorVersion >= WorldMeta::IncisedRiverVersion;
    const bool riverBank = incised && !submerged && data.hydrology &&
                           data.hydrology->riverAt(int(x), int(z));
    int bankDepth = 0;
    if (riverBank) {
        for (const auto [dx, dz] :
             std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
            const auto neighbor =
                data.hydrology->riverAt(int(x + dx), int(z + dz));
            if (neighbor && neighbor->distance <= neighbor->radius)
                bankDepth =
                    std::max(bankDepth, terrain.surface_y - neighbor->bedY);
        }
    }
    // A deep gorge can still expose bedrock below its soil mantle.
    bankDepth = std::min(bankDepth, 4);
    const bool riverSediment =
        data.hydrology && data.hydrology->usesRiverSediment() &&
        (surfaceWater.reach ||
         (incised ? riverBank
                  : !submerged && terrain.slope > terrain.originalSlope));
    double total = 0;
    int count = 0;
    if (roof) {
        const auto& candidate = data.at(cliff.ownerRegionX, cliff.ownerRegionZ);
        if (candidate.soil.block_id) {
            Region source = candidate.region;
            if (data.cliffLandmarks()) source.removeOperation(TerrainOp::Ridge);
            source.land_height_m = terrain.surface_y;
            const bool eligible = std::any_of(
                candidate.soil_rules.begin(), candidate.soil_rules.end(),
                [&](const auto& rule) {
                    return SoilGenerator::allowed(rule, source, submerged,
                                                  data.featureContext.get());
                });
            if (eligible) {
                choices[count++] = {&candidate, 1.0};
                total = 1.0;
            }
        }
    } else {
        for (int iz = 0; iz < 2; ++iz)
            for (int ix = 0; ix < 2; ++ix) {
                const double weight = (ix ? wx : 1 - wx) * (iz ? wz : 1 - wz);
                if (weight <= 0) continue;
                const auto& candidate =
                    data.at(rx + (ix ? dx : 0), rz + (iz ? dz : 0));
                if (bareDepression(candidate)) {
                    choices[count++] = {&candidate, weight};
                    total += weight;
                    rockWeight += weight;
                    continue;
                }
                if (!candidate.soil.block_id) continue;
                // Each region already chose its soil (SoilGenerator::select,
                // by priority). Its rules are checked against that region's
                // own features and climate, at this column's height, so a
                // soil blends across the border instead of stopping at it,
                // while the underwater rule follows the shoreline of standing
                // water. River deposits inherit the local soil of the
                // surrounding land.
                Region source = candidate.region;
                if (data.cliffLandmarks())
                    source.removeOperation(TerrainOp::Ridge);
                source.land_height_m = terrain.surface_y;
                const bool eligible = std::any_of(
                    candidate.soil_rules.begin(), candidate.soil_rules.end(),
                    [&](const auto& r) {
                        return SoilGenerator::allowed(
                            r, source,
                            submerged && !riverSediment && !wetlandBed,
                            data.featureContext.get());
                    });
                if (!eligible) continue;
                choices[count++] = {&candidate, weight};
                total += weight;
            }
    }
    if (total <= rockWeight) return {};
    // Canonical spatial ordering prevents a coin flip at the owning-region
    // boundary, where the same candidates would otherwise swap order.
    std::sort(choices.begin(), choices.begin() + count,
              [](const auto& a, const auto& b) {
                  const auto ca = a.region->region.coord,
                             cb = b.region->region.coord;
                  return ca.y == cb.y ? ca.x < cb.x : ca.y < cb.y;
              });
    // Value noise (uniform-ish weights) sampled in a domain rotated by 30
    // degrees at a scale coprime with the chunk size, so the mixed pattern
    // follows neither the axes nor chunk borders.
    const auto rotated = [&](double px, double pz) {
        const double u = px * 0.8660254037844386 + pz * 0.5;
        const double v = pz * 0.8660254037844386 - px * 0.5;
        return SoilGenerator::field(u, v, 21, data.feature_seed ^ 0x6187u);
    };
    // A rotated lattice cannot repeat along either axis, so the last tiles
    // before each seam blend into the pattern continuing from the far side.
    double pattern;
    if (data.isSphere()) {
        pattern =
            SoilGenerator::columnField(x, z, 21, data.feature_seed ^ 0x6187u,
                                       data.periodX(), data.periodZ(), true);
    } else {
        pattern = rotated(double(x), double(z));
        if (const int period = data.periodX(); period > 0) {
            constexpr double SeamBlend = 64;
            const double into = double(x) - (period - SeamBlend);
            if (into > 0)
                pattern =
                    std::lerp(pattern, rotated(double(x) - period, double(z)),
                              smooth(into / SeamBlend));
        }
        if (const int period = data.periodZ(); data.wrapsZ() && period > 0) {
            constexpr double SeamBlend = 64;
            const double into = double(z) - (period - SeamBlend);
            if (into > 0)
                pattern =
                    std::lerp(pattern, rotated(double(x), double(z) - period),
                              smooth(into / SeamBlend));
        }
    }
    double choice = pattern * total;
    const TerrainRegion* selected = choices[count - 1].region;
    for (int i = 0; i < count; ++i) {
        choice -= choices[i].weight;
        if (choice < 0) {
            selected = choices[i].region;
            break;
        }
    }
    if (bareDepression(*selected)) return {};
    // Topsoil (vegetation), bare-rock exposure and depth rules come from the
    // region the soil was taken from, not from the column's own region:
    // otherwise they switch along the region border even when both sides
    // use the same soil (e.g. a bare beach next to a vegetated one).
    Region source = selected->region;
    if (data.cliffLandmarks()) source.removeOperation(TerrainOp::Ridge);
    source.land_height_m = terrain.surface_y;
    if (data.hydrology &&
        data.hydrology->springRockAt(int(x), terrain.surface_y, int(z)))
        return {};
    // An oasis bank keeps eligible local topsoil and tree placement inside
    // otherwise barren dunes. The surrounding sand stays dry and bare.
    const bool oasisBank = landmark.bank && !submerged;
    const bool columnCoverRules =
        data.generatorVersion >= WorldMeta::GroundCoverWaterColumnVersion;
    const auto& groundCover = columnCoverRules && submerged
                                  ? selected->submerged_cover
                                  : selected->cover;
    const bool coveredHere =
        groundCover.cover_id && (!submerged || columnCoverRules);
    auto profile = selected->soil;
    if ((submerged || (source.vegetation == VegetationType::NONE &&
                       !groundCover.cover_id)) &&
        !coveredHere && !oasisBank)
        profile.topsoil_block_id = 0;
    const auto flags = data.vegetationAt(x, z);
    std::array<uint8_t, features::MaxSurfacePatches> patchBlocks{};
    size_t patchCount = 0;
    bool strongPatch = false;
    if (data.featureContext &&
        data.generatorVersion >= WorldMeta::VegetationFlagsVersion) {
        const auto& patches = data.featureContext->catalog->patches;
        for (const auto& patch : patches) {
            if (flags.channels[patch.channel] > patch.minWeight)
                strongPatch = true;
            if (submerged || landmark.salt || floorColumn ||
                !features::patchActive(patch, flags, double(x), double(z),
                                       data.worldSeed, data.periodX(),
                                       data.wrapsZ() ? data.periodZ() : 0,
                                       data.isSphere()))
                continue;
            if (patchCount < patchBlocks.size())
                patchBlocks[patchCount++] = patch.blockId;
        }
    }
    const bool ash = patchCount > 0;
    auto cover = SoilGenerator::sample(
        profile, source, x, z, data.periodX(),
        data.wrapsZ() ? data.periodZ() : 0, wetlandEdge || ash,
        std::max(ash ? 1 : wetlandCut, bankDepth), data.isSphere());
    // River cuts can create abrupt one-block steps on otherwise gentle land.
    double coverSlope = terrain.slope;
    double slope = riverSediment
                       ? std::min(terrain.slope, terrain.originalSlope)
                       : terrain.slope;
    if (!cliff.present && !floorColumn &&
        data.generatorVersion >= WorldMeta::CliffFootSoilVersion &&
        slope > TerrainTuning::SoilSlopeStart) {
        const auto center = shapeHeights(x, z);
        double groundSlope = 0;
        bool belowRoof = false;
        for (const auto& [dx, dz] :
             std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
            const auto neighbor = shapeHeights(x + dx, z + dz);
            // Air separates the roof from this tile. The continuous ground
            // below it determines soil retention at the foot of the cliff.
            const bool under = neighbor.roofUnder >= 0 &&
                               int(neighbor.roofUnder) > terrain.surface_y;
            belowRoof |= under;
            const double ground = under ? neighbor.floor : neighbor.ground;
            groundSlope =
                std::max(groundSlope, std::abs(ground - center.ground));
        }
        if (belowRoof) {
            slope = std::min(slope, groundSlope);
            coverSlope = std::min(coverSlope, groundSlope);
        }
    }
    double retention =
        1 -
        smooth((slope - TerrainTuning::SoilSlopeStart) /
               (TerrainTuning::SoilSlopeEnd - TerrainTuning::SoilSlopeStart));
    // One-block ash piles must not strip the burned ground bare. Ignore a
    // one-block step in a burned area when computing soil retention; the
    // bump still contributes to slope for ramps and collision elsewhere.
    if (ash || (strongPatch && slope <= 1.0 + 1e-6)) retention = 1.0;
    // Real stratovolcano foot slopes carry forest even on fairly steep
    // ground. Keep the regional soil on the lower apron instead of stripping
    // it at the generic terrain slope limit.
    if (volcano.present && !volcano.crater) {
        const double volcanic = 1 - smooth((slope - 1.2) / (3.2 - 1.2));
        retention = std::max(retention, volcanic);
    }
    // A wetland pool and its one-tile rim are carved ledges, not eroded
    // hillsides. Their local soil is what keeps the marsh green instead of a
    // ring of exposed rock.
    if (wetlandEdge || bankDepth > 0) retention = 1.0;
    const int depth = int(std::floor(cover.depth_m * retention));
    SoilColumn result;
    result.depth_m = depth;
    result.riverSediment = riverSediment && depth > 0;
    for (int i = 0; i < cover.count; ++i) {
        auto layer = cover.layers[i];
        layer.thickness_m =
            std::min(layer.thickness_m, depth - layer.depth_from_surface_m);
        if (layer.thickness_m > 0) result.layers[result.count++] = layer;
    }
    // Sparse ash patches replace the exposed topsoil in a burned area. The
    // layer below stays ordinary soil, and the quality field is untouched:
    // ash is a surface change here, not a fertility change.
    if (ash && result.count > 0 && result.layers[0].topsoil) {
        for (size_t i = 0; i < patchCount; ++i)
            result.layers[0].block_id = patchBlocks[i];
        result.layers[0].topsoil = false;
    }
    // A salt crust replaces the exposed top layer; frozen ground replaces
    // the substrate below the thin active surface layer. Both are material
    // changes only: soil quality, water and gameplay edits keep their usual
    // paths.
    if (result.count > 0) {
        const bool compiledSalt =
            data.featureContext &&
            !data.featureContext->catalog
                 ->roleFeatures[size_t(features::MaterialRole::SaltCrust)]
                 .empty();
        const bool compiledFrozen =
            data.featureContext &&
            !data.featureContext->catalog
                 ->roleFeatures[size_t(features::MaterialRole::Permafrost)]
                 .empty();
        if (data.featureContext) {
            const auto& catalog = *data.featureContext->catalog;
            const auto shape = data.isSphere() ? WorldShape::SphereOctahedral
                                               : WorldShape::Torus;
            if ((landmark.salt || landmark.frozen) && landmark.owner) {
                const int ownerX = int(uint32_t(landmark.owner >> 32));
                const int ownerZ = int(uint32_t(landmark.owner));
                const auto& owner = data.at(ownerX, ownerZ);
                for (features::Id id = 0; id < catalog.keys.size(); ++id) {
                    if (!owner.region.hasFeature(catalog.references[id],
                                                 data.featureContext.get()))
                        continue;
                    const bool salt =
                        landmark.salt &&
                        catalog.materialBlock(
                            id, features::MaterialRole::SaltCrust);
                    const bool frozen =
                        landmark.frozen &&
                        catalog.materialBlock(
                            id, features::MaterialRole::Permafrost);
                    if (!salt && !frozen) continue;
                    features::applySoilEffects(catalog.soilEffects[id], shape,
                                               landmark.weight, submerged,
                                               result);
                }
            }
        }
        // Partial-selector fixtures bind no material roles; keep their
        // captured substrate fallback instead of applying no crust at all.
        if (!compiledSalt && landmark.salt && !submerged &&
            selected->salt_crust_block_id) {
            result.layers[0].block_id = selected->salt_crust_block_id;
            result.layers[0].topsoil = false;
        }
        if (!compiledFrozen && landmark.frozen &&
            selected->permafrost_block_id) {
            if (result.count == 1 && result.layers[0].thickness_m > 1) {
                result.layers[1] = result.layers[0];
                result.layers[1].depth_from_surface_m = 1;
                result.layers[1].thickness_m = result.layers[0].thickness_m - 1;
                result.layers[0].thickness_m = 1;
                result.count = 2;
            }
            for (int i = 1; i < result.count; ++i)
                result.layers[i].block_id = selected->permafrost_block_id;
        }
    }
    // Cover grows on the top topsoil tile. The source region chooses the
    // species, so it blends across region borders with the soil; the column's
    // water state chooses the dry or submerged placement profile.
    if (result.count > 0 && result.layers[0].topsoil &&
        result.layers[0].depth_from_surface_m == 0 && coveredHere &&
        !landmark.salt) {
        const float polarWeight =
            data.vegetationSuppression(double(x), double(z));
        if (polarWeight < 1.f) {
            result.cover = groundCover.cover_id;
            if (volcano.present && !volcano.crater)
                coverSlope = std::min(coverSlope, 1.0);
            const int quality =
                data.usesSoilQuality()
                    ? data.naturalSoilQuality(
                          x, terrain.surface_y, z, terrain.surface_y,
                          floorColumn && cliff.present ? 1 : 0)
                    : 50;
            const float density =
                data.usesSoilQuality()
                    ? float(GroundCoverGenerator::densityFromQuality(
                          groundCover, quality, coverSlope))
                    : float(GroundCoverGenerator::density(
                          groundCover, x, z, coverSlope, data.periodX(),
                          data.wrapsZ() ? data.periodZ() : 0));
            const float coverScale = float(data.coverFactor(flags));
            result.coverDensity = uint8_t(std::clamp(
                int(std::lround(density * (1.f - polarWeight) * coverScale)), 0,
                15));
            if (!result.coverDensity) result.cover = 0;
        }
    }
    return result;
}

ChunkColumnInputs TerrainSampler::columns(unsigned chunkX,
                                          unsigned chunkZ) const {
    // The natural-shape rule inspects neighbours up to two cells away (a
    // candidate's landing can itself be inspected by an approach test). Use a
    // two-cell halo so the height field is evaluated once and shared by slope,
    // eligibility and shape lookups instead of re-sampling noise per query.
    constexpr int margin = 2;
    constexpr int pitch = Chunk::SIZE_X + margin * 2;
    shapeHeightCache.reserve(1024);
    shapeEligibleCache.reserve(1024);
    cliffOwnerCache.reserve(32);
    if (data.naturalShapes()) {
        ensureShapeField();
        shapeField->reserve(1024);
    }
    std::array<Heights, pitch*(Chunk::SIZE_Z + margin * 2)> heights{};
    const int64_t originX = int64_t(chunkX) * Chunk::SIZE_X;
    const int64_t originZ = int64_t(chunkZ) * Chunk::SIZE_Z;
    for (int z = -margin; z < Chunk::SIZE_Z + margin; ++z)
        for (int x = -margin; x < Chunk::SIZE_X + margin; ++x) {
            const auto index = (z + margin) * pitch + x + margin;
            heights[index] = shapeHeights(originX + x, originZ + z);
        }
    const auto legacyIceDepth =
        int8_t(coastalIceDepth(int(originX / TerrainTuning::RegionX),
                               int(originZ / TerrainTuning::RegionZ),
                               [&](int rx, int rz) -> const Region& {
                                   return data.at(rx, rz).region;
                               }));
    const auto caves =
        data.caverns ? data.caverns->chunk(chunkX, chunkZ) : nullptr;
    std::optional<caves::FloorShapes> slopes;
    if (caves && !caves->empty() && data.naturalShapes())
        slopes.emplace(*data.caverns);
    ChunkColumnInputs out;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const int index = (z + margin) * pitch + x + margin;
            const auto center = heights[index];
            TerrainSample terrain{int(std::floor(center.ground))};
            for (const int offset : {-1, 1, -pitch, pitch}) {
                const auto neighbor = heights[index + offset];
                terrain.slope =
                    std::max(terrain.slope, center.slopeTo(neighbor));
                terrain.originalSlope =
                    std::max(terrain.originalSlope,
                             std::abs(neighbor.original - center.original));
            }
            const int floorY = int(std::floor(center.floor));
            const auto surfaceWater = water(originX + x, originZ + z, floorY);
            const auto volcano =
                volcanoes.any()
                    ? volcanoes.at(double(originX + x), double(originZ + z))
                    : landforms::VolcanoSample{};
            const int ordinaryIce =
                surfaceWater.wet()
                    ? featureIceDepth(
                          originX + x, originZ + z,
                          !surfaceWater.reach &&
                              surfaceWater.body <= GeneratedHydrology::Sea)
                    : 0;
            const auto& cap =
                features::iceProfile(data.featureContext.get()).polar;
            const float polarWeight =
                surfaceWater.wet() && !cap.freeze_to_bed
                    ? 0.f
                    : data.polarWeight(double(originX + x),
                                       double(originZ + z));
            int ice = ordinaryIce;
            int snow = 0;
            if (polarWeight > 0.f) {
                // The available water column reaches from the first free
                // cell above the bed to the waterline. Freeze all of it in
                // the core and blend the ordinary feature thickness in.
                if (surfaceWater.wet() && surfaceWater.topTile() > floorY) {
                    const int available = surfaceWater.topTile() - floorY;
                    ice = int(std::lround(
                        ordinaryIce + (available - ordinaryIce) * polarWeight));
                }
                const int ordinarySnow = ordinaryIce ? 1 : 0;
                snow = int(std::lround(
                    ordinarySnow + (cap.snow_m - ordinarySnow) * polarWeight));
            }
            out.columns[z * Chunk::SIZE_X + x] = {
                terrain.surface_y,
                soil(originX + x, originZ + z, terrain, surfaceWater),
                terrain.slope,
                surfaceWater,
                data.naturalShapes() ? surfaceShape(originX + x, originZ + z)
                                     : TileShape{},
                surfaceWater.wet(),
                int16_t(surfaceWater.wet() ? ice : 0),
                int8_t(snow),
                !surfaceWater.wet() && terrain.slope < 1 &&
                        data.generatorVersion >= WorldMeta::PolarPackVersion
                    ? snowNeighbourhoodSlope([&](int dx, int dz) {
                          return heights[index + dx + dz * pitch].substrate();
                      })
                    : terrain.slope,
                legacyIceDepth,
                volcano.lavaTopY > terrain.surface_y ? volcano.lavaTopY : -1,
                volcano.ventCenter ? volcano.ventBlock : uint8_t(0),
                volcano.ventCenter ? terrain.surface_y : -1,
                -1,
                -1,
                {},
                data.rockAt(originX + x, originZ + z)};
            auto& column = out.columns[z * Chunk::SIZE_X + x];
            if (caves && !caves->empty()) {
                const auto& air = caves->column(originX + x, originZ + z);
                if (!air.empty()) {
                    column.air = {caves, &air};
                    column.caveSoil = data.regions[12].caveSoil;
                    if (slopes)
                        for (int i = 0; i < air.count; ++i)
                            column.caveShapes[i] =
                                slopes->at(originX + x, air.intervals[i].minY,
                                           originZ + z);
                    if (air.containsAir(terrain.surface_y)) {
                        column.surface_y =
                            air.intervals[air.count - 1].minY - 1;
                        column.soil = {};
                        column.snowDepth = 0;
                        column.groundShape = column.caveShapes[air.count - 1];
                    }
                }
            }
            column.floor_y = std::min(floorY, column.surface_y);
            column.glacier = center.glacier;
            if (center.glacierDepth)
                column.snowSlope =
                    center.glacier == GlacierSurface::Pointed ? 1 : 0;
            if (column.lavaTopY >= 0) column.lavaOwner = volcano.owner;
            // In a bed-fast column, the saturated surface ramp is solid
            // too, including shallows that only occupy the ramp cell.
            if (polarWeight == 1.f && surfaceWater.wet())
                column.iceDepth = std::max<int16_t>(column.iceDepth, 1);
            if (column.bedFast()) column.groundShape = {};
            column.roofUnderY =
                center.roofUnder >= 0 ? int(std::floor(center.roofUnder)) : -1;
            if (column.overhang()) {
                column.floorSoil =
                    floorSoil(originX + x, originZ + z, surfaceWater);
                // The roof top is the walkable surface; no lava or vent can
                // occupy an overhang column.
                column.lavaTopY = -1;
                column.ventBlockId = 0;
                column.ventY = -1;
            } else {
                column.floorSoil = column.soil;
            }
        }
    return out;
}

TerrainSampler::FeatureIce TerrainSampler::featureIce(int x, int z,
                                                      bool sea) const {
    const auto& profile = features::iceProfile(data.featureContext.get());
    const int cx = int(data.center.x), cz = int(data.center.y);
    if (data.isSphere()) {
        const auto tile = data.topology.canonicalTile(x, z).canonical;
        x = tile.x;
        z = tile.z;
        if (sphereColdWaterIce(data.field, data.generatorVersion, x, z,
                               data.featureContext.get()))
            return {profile.sheet.depth_m, true};
    }
    if (!iceFeatures) {
        iceFeatures.emplace();
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const int rz = data.isSphere() ? cz + dz
                               : data.wrapsZ()
                                   ? int(WorldWrap::mod(cz + dz, data.height))
                                   : std::clamp(cz + dz, 0, data.height - 1);
                (*iceFeatures)[(dz + 1) * 3 + dx + 1] = iceFeatureDepth(
                    cx + dx, rz, [&](int rx, int rz2) -> const Region& {
                        if (data.isSphere())
                            return data
                                .regions[(rz2 - cz + 2) * 5 + rx - cx + 2]
                                .region;
                        return data.at(rx, rz2).region;
                    });
            }
    }
    const int cover = featureIceCoverAt(
        x, z, data.periodX(), data.wrapsZ() ? data.periodZ() : 0,
        data.feature_seed, [&](int rx, int rz) {
            const int dx = rx - cx, dz = rz - cz;
            const int depth = std::abs(dx) <= 1 && std::abs(dz) <= 1
                                  ? (*iceFeatures)[(dz + 1) * 3 + dx + 1]
                                  : permanentIceDepth(data.at(rx, rz).region);
            return iceFeatureForWater(depth, sea);
        });
    return {profile.depth(cover), cover == 16};
}

int TerrainSampler::featureIceDepth(int x, int z, bool sea) const {
    return featureIce(x, z, sea).depth;
}
