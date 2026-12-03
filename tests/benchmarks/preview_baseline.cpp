// Dev tool: reproducible full-world baseline for the world-creation preview.
// Generates every pass (height, climate, rivers, features, hydrology), reports
// elapsed time and peak resident memory, finds representative sites, and can
// write a region-atlas PPM for visual comparison.
//
//   preview_baseline [seed] [widthRegions] [heightRegions] [out.ppm]
//
// The world is generated with the synthetic test asset definitions, so this
// measures the CPU generation path without devices or runtime assets. Use a
// real save/app launch for asset-dependent foliage comparisons.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "core/measurement.hpp"
#include "test_assets.hpp"
#include "world/consts.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_meta.hpp"

namespace {
struct Site {
    bool found = false;
    int x = 0;
    int z = 0;
    std::string detail;
};

long peakResidentKb() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            std::istringstream in(line.substr(6));
            long kb = 0;
            in >> kb;
            return kb;
        }
    }
    return 0;
}

int canonical(int value, int period) {
    if (period <= 0) return value;
    value %= period;
    return value < 0 ? value + period : value;
}

bool isWater(const Region& r) {
    return r.land_height_m < SEA_LEVEL_Y || r.land == LandType::WATER ||
           r.land == LandType::DEEP_WATER || r.land == LandType::SHORE;
}

double centerDistance(const World& world, int x, int z) {
    const double dx = double(x) - (double(world.width) - 1.0) * 0.5;
    const double dz = double(z) - (double(world.height) - 1.0) * 0.5;
    return dx * dx + dz * dz;
}

Site findRiverMouth(const World& world) {
    Site best, fallback;
    double bestDistance = std::numeric_limits<double>::max();
    double fallbackDistance = bestDistance;
    for (int z = 0; z < world.height; ++z) {
        for (int x = 0; x < world.width; ++x) {
            const Region& r =
                world.regions[size_t(z) * world.width + size_t(x)];
            const bool flows = r.river.flow != RiverFlowDirection::NO ||
                               r.hasFeature(FeatureMask::DELTA);
            if (!flows || r.land_height_m < SEA_LEVEL_Y) continue;

            bool sea = false;
            for (int dz = -1; dz <= 1 && !sea; ++dz)
                for (int dx = -1; dx <= 1 && !sea; ++dx) {
                    if (!dx && !dz) continue;
                    const int nx = canonical(x + dx, world.width);
                    const int nz = canonical(z + dz, world.height);
                    sea = world.regions[size_t(nz) * world.width + size_t(nx)]
                              .land_height_m < SEA_LEVEL_Y;
                }
            if (!sea) continue;

            const double distance = centerDistance(world, x, z);
            const bool delta = r.hasFeature(FeatureMask::DELTA);
            Site& target = delta ? best : fallback;
            double& targetDistance = delta ? bestDistance : fallbackDistance;
            if (distance < targetDistance) {
                targetDistance = distance;
                target.found = true;
                target.x = x;
                target.z = z;
                target.detail = delta ? "delta mouth" : "river mouth";
            }
        }
    }
    return best.found ? best : fallback;
}

Site findFeature(const World& world, FeatureMask mask,
                 const std::string& detail) {
    Site site;
    double bestDistance = std::numeric_limits<double>::max();
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& r =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (!r.hasFeature(mask)) continue;
            const double distance = centerDistance(world, x, z);
            if (distance >= bestDistance) continue;
            bestDistance = distance;
            site.found = true;
            site.x = x;
            site.z = z;
            site.detail = detail;
        }
    return site;
}

Site findDepression(const World& world) {
    Site site;
    double bestDistance = std::numeric_limits<double>::max();
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& r =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (r.land != LandType::DEPRESSION) continue;
            // Prefer a true dry basin over a salt pan.
            const bool salt = r.hasFeature(FeatureMask::SALT_FLATS);
            const double distance =
                centerDistance(world, x, z) + (salt ? 1e9 : 0.0);
            if (distance >= bestDistance) continue;
            bestDistance = distance;
            site.found = true;
            site.x = x;
            site.z = z;
            site.detail = salt ? "depression with salt pan" : "dry depression";
        }
    return site;
}

Site findPolar(const World& world) {
    Site site;
    float coldest = std::numeric_limits<float>::max();
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& r =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (r.temperature_c >= coldest) continue;
            coldest = r.temperature_c;
            site.found = true;
            site.x = x;
            site.z = z;
            std::ostringstream detail;
            detail << "polar " << r.temperature_c << " C";
            if (r.hasFeature(FeatureMask::ICE_SHEET)) detail << " ice sheet";
            if (r.hasFeature(FeatureMask::SEA_ICE)) detail << " sea ice";
            if (r.hasFeature(FeatureMask::ICE_GRAVE)) detail << " ice grave";
            if (r.hasFeature(FeatureMask::GLACIER)) detail << " glacier";
            site.detail = detail.str();
        }
    return site;
}

void printSite(const char* name, const Site& site) {
    if (!site.found) {
        std::cout << name << ": none on this world\n";
        return;
    }
    std::cout << name << ": region " << site.x << ',' << site.z << " ("
              << site.detail << ")\n";
}

void writePpm(const World& world, const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        std::cerr << "could not open " << path << '\n';
        return;
    }
    out << "P6\n" << world.width << ' ' << world.height << "\n255\n";
    auto channel = [](double v) {
        return (unsigned char)std::clamp(v, 0.0, 255.0);
    };
    for (const Region& r : world.regions) {
        double red = 40, green = 150, blue = 220;
        if (r.land_height_m < SEA_LEVEL_Y) {
            const double t =
                std::clamp((SEA_LEVEL_Y - r.land_height_m) / 80.0, 0.0, 1.0);
            red = 40 - 25 * t, green = 150 - 100 * t, blue = 220 - 80 * t;
        } else if (r.land == LandType::DEPRESSION) {
            red = 190, green = 165, blue = 115;
        } else if (r.hasFeature(FeatureMask::ICE_SHEET) ||
                   r.hasFeature(FeatureMask::GLACIER)) {
            red = 235, green = 240, blue = 245;
        } else if (r.hasFeature(FeatureMask::SEA_ICE)) {
            red = 185, green = 210, blue = 225;
        } else if (r.hasFeature(FeatureMask::SWAMP) ||
                   r.hasFeature(FeatureMask::MARSH)) {
            red = 45, green = 105, blue = 60;
        } else if (r.hasFeature(FeatureMask::VOLCANO)) {
            red = 120, green = 60, blue = 45;
        } else {
            const double t =
                std::clamp((r.land_height_m - SEA_LEVEL_Y) /
                               double(HeightProfile::PeakY - SEA_LEVEL_Y),
                           0.0, 1.0);
            red = 80 + 150 * t;
            green = 135 + 80 * t;
            blue = 65 + 170 * t * t;
        }
        if (r.river.flow != RiverFlowDirection::NO) {
            red = 70, green = 190, blue = 235;
        }
        const unsigned char pixel[3] = {channel(red), channel(green),
                                        channel(blue)};
        out.write(reinterpret_cast<const char*>(pixel), 3);
    }
    std::cout << "atlas: " << path << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    const uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 90;
    WorldGenSettings settings = WorldGenSettings::fromSeed(seed);
    if (argc > 2) settings.width = std::stoi(argv[2]);
    if (argc > 3) settings.height = std::stoi(argv[3]);
    const std::string atlas = argc > 4 ? argv[4] : "";

    std::cout << "seed " << seed << " generator " << WorldMeta::GeneratorVersion
              << '\n';
    std::cout << "sub-seeds height " << settings.height_seed << " humidity "
              << settings.humidity_seed << " temperature "
              << settings.temperature_seed << " features "
              << settings.feature_seed << '\n';
    std::cout << "dimensions " << settings.width << 'x' << settings.height
              << " regions (" << settings.width * 128 << 'x'
              << settings.height * 128 << " tiles)\n";
    std::cout << "start day " << 8.0 / 24.0 << " (generator save default)\n";

    test::Assets assets;
    // The synthetic test assets carry one rock. Generation needs a base rock
    // for continental, transitional and oceanic crust.
    {
        auto templateRock = assets.getStorage<Rock>().get(1);
        std::vector<Rock> rocks;
        auto make = [&](uint8_t id, const char* name, RockType category,
                        const char* block) {
            Rock rock = templateRock;
            rock.id = id;
            rock.name = name;
            rock.block_name = block;
            rock.category = category;
            rock.placement.allowed_land.clear();
            rock.placement.allowed_crust.clear();
            rock.placement.allow_underwater = true;
            rock.placement.weight = 1.f;
            // Aquifer-bearing rock, matching the shipped sediment range so
            // wetlands and oases can be selected.
            rock.properties.porosity = .40f;
            rock.properties.permeability = .10f;
            rock.transforms.clear();
            rocks.push_back(std::move(rock));
        };
        make(1, "baseline_sedimentary", RockType::SEDIMENTARY, "block1");
        make(2, "baseline_intrusive", RockType::IGNEOUS_INTRUSIVE, "block2");
        make(3, "baseline_extrusive", RockType::IGNEOUS_EXTRUSIVE, "block3");
        assets.setData<Rock>(std::move(rocks));
    }
    WorldGenerator generator;
    const auto start = std::chrono::steady_clock::now();
    World world = generator.generate(settings, &assets, [] { return false; });
    const auto stop = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(stop - start).count();
    const uint64_t peakBytes = peakResidentKb() * 1024ull;
    std::cout << "generate seconds " << seconds << '\n';
    std::cout << "peak resident memory " << peakResidentKb() << " KiB ("
              << peakBytes << " bytes, "
              << (double(peakBytes) / (1024.0 * 1024.0 * 1024.0)) << " GiB)\n";
    if (world.hydrology) {
        anym::measure::snapshot("baseline complete",
                                world.memoryUsage().total() +
                                    world.hydrology->memoryUsage().total());
    }
    if (world.regions.empty()) {
        std::cerr << "generation produced no world\n";
        return 1;
    }

    printSite("river mouth", findRiverMouth(world));
    printSite("dry depression", findDepression(world));
    printSite("swamp", findFeature(world, FeatureMask::SWAMP, "swamp"));
    printSite("marsh", findFeature(world, FeatureMask::MARSH, "marsh"));
    printSite("polar site", findPolar(world));
    printSite("volcano", findFeature(world, FeatureMask::VOLCANO, "volcano"));
    printSite("coast with ice",
              findFeature(world, FeatureMask::SEA_ICE, "sea ice"));
    printSite("ice sheet",
              findFeature(world, FeatureMask::ICE_SHEET, "ice sheet"));
    printSite("delta", findFeature(world, FeatureMask::DELTA, "delta mouth"));

    struct Count {
        const char* name;
        FeatureMask mask;
    };
    const Count counts[] = {
        {"lake", FeatureMask::LAKE},
        {"delta", FeatureMask::DELTA},
        {"swamp", FeatureMask::SWAMP},
        {"marsh", FeatureMask::MARSH},
        {"floodplain", FeatureMask::FLOODPLAIN},
        {"depression", FeatureMask::SALT_FLATS},
        {"volcano", FeatureMask::VOLCANO},
        {"sea ice", FeatureMask::SEA_ICE},
        {"ice sheet", FeatureMask::ICE_SHEET},
        {"glacier", FeatureMask::GLACIER},
        {"ice grave", FeatureMask::ICE_GRAVE},
    };
    for (const auto& count : counts) {
        size_t total = 0;
        for (const Region& region : world.regions)
            if (region.hasFeature(count.mask)) ++total;
        std::cout << "count " << count.name << ' ' << total << '\n';
    }

    if (!atlas.empty()) writePpm(world, atlas);
    anym::measure::dump();
    return 0;
}
