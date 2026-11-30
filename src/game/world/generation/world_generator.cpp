#include "world/generation/world_generator.hpp"

#include <iostream>

#include "core/geometry.hpp"
#include "core/profiling.hpp"
#include "generation/perlin_noise.hpp"
#include "serialization/data_storage_api.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_meta.hpp"

World WorldGenerator::generate(const WorldGenSettings &settings,
                               IAssets *assets,
                               std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Generate");
    World &world = tempWorld;
    // The topology and generator version must be known before any pass runs:
    // terrain sampling, hydrology and feature selection all read wrap().
    world.width = settings.width;
    world.height = settings.height;
    world.genSettings = settings;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    workers = std::make_unique<BS::thread_pool<>>(
        std::clamp(std::thread::hardware_concurrency(), 1u, 12u));

    generateHeight(settings, shouldCancel);
    if (shouldCancel()) return {};
    generateHumidity(settings, shouldCancel);
    if (shouldCancel()) return {};
    generateTemperature(settings, shouldCancel);
    if (shouldCancel()) return {};
    generateRivers(settings, shouldCancel);
    if (shouldCancel()) return {};
    generateFeatures(settings, assets, shouldCancel);

    if (shouldCancel()) return {};
    world.genSettings = settings;
    // New worlds opt into the current surface rule through world.json. Loaded
    // worlds keep the generator recorded in their save.
    world.generatorVersion = WorldMeta::GeneratorVersion;
    std::vector<uint16_t> lakeCoverage;
    {
        ANYM_PROFILE_ZONE_NAMED("World generation/Hydrology");
        world.hydrology =
            GeneratedHydrology::build(world, shouldCancel, true, true, true,
                                      true, true, true, true, &lakeCoverage);
    }
    if (!world.hydrology) return {};
    if (lakeCoverage.empty()) return {};
    // Candidate basins often refine to a smaller lake or none at all. Label
    // the regions holding a meaningful part of an actual lake.
    constexpr int RegionArea = WorldWrap::RegionSize * WorldWrap::RegionSize;
    world.previewWater.resize(world.regions.size());
    parallelRows(0, world.height, shouldCancel, [&](int z) {
        for (int x = 0; x < world.width; ++x) {
            const int i = z * world.width + x;
            const bool sea =
                world.hydrology->candidateBody(i) == GeneratedHydrology::Sea;
            if (!sea && lakeCoverage[i] >= RegionArea / 8)
                world.regions[i].addFeature(FeatureMask::LAKE);
            world.previewWater[i] = sea || lakeCoverage[i] >= RegionArea / 2;
        }
    });
    if (shouldCancel()) return {};
    return std::move(world);
}

void WorldGenerator::generateHeight(const WorldGenSettings &settings,
                                    std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Height");
    World &world = tempWorld;
    world.width = settings.width;
    world.height = settings.height;

    world.regions.resize(settings.width * settings.height);

    const PerlinNoise noise(settings.height_seed);

    parallelRows(0, settings.height, shouldCancel, [&](int y) {
        for (int x = 0; x < settings.width; ++x) {
            Region &r = world.regions[y * settings.width + x];
            r.coord = {unsigned(x), unsigned(y)};

            float h = noise.getHeight(x, y, settings.width, settings.height);

            r.height = h;

            if (h < 0.5f) r.water_distance = 0;

            float waterLevel = 0.5f;
            float gap = 0.005f;

            if (r.height < waterLevel) {
                float t = r.height / waterLevel;  // 0..1
                r.height = t * (waterLevel - gap);
            } else {
                float t =
                    (r.height - waterLevel) / (1.0f - waterLevel);  // 0..1
                r.height = (waterLevel + gap) + t * (1.0f - (waterLevel + gap));
            }

            if (r.height < 0.33f)
                r.land = LandType::DEEP_WATER;
            else if (r.height < 0.45f)
                r.land = LandType::WATER;
            else if (r.height < 0.5f)
                r.land = LandType::SHORE;
            else if (r.height < 0.65f)
                r.land = LandType::PLAINS;
            else if (r.height < 0.7f)
                r.land = LandType::HILLS;
            else if (r.height < 0.85f)
                r.land = LandType::MOUNTAINS;
            else
                r.land = LandType::PEAK;

            if (r.height < 0.45f) {
                r.crust = CrustType::OCEANIC;
            } else if (r.height > 0.55f) {
                r.crust = CrustType::CONTINENTAL;
            } else {
                r.crust = CrustType::TRANSITIONAL;
            }

            r.land_height_m = HeightProfile::heightToY(r.height);
            r.land_height_sea_m = r.land_height_m - SEA_LEVEL_Y;
            r.energy = 0.0f;

            r.features = FeatureMask::None;
        }
    });
    if (shouldCancel()) return;

    std::queue<int> waterQ;
    for (int i = 0; i < int(world.regions.size()); ++i)
        if (world.regions[i].water_distance == 0) waterQ.push(i);
    computeDistanceToWater(world, waterQ, shouldCancel);
}

void WorldGenerator::computeDistanceToWater(
    World &world, std::queue<int> &waterQ,
    const std::function<bool()> &shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Distance to water");
    int w = world.width;
    int h = world.height;

    // 2. BFS
    const int dx[4] = {1, -1, 0, 0};
    const int dy[4] = {0, 0, 1, -1};

    while (!waterQ.empty() && !shouldCancel()) {
        int cur = waterQ.front();
        waterQ.pop();

        int cx = cur % w;
        int cy = cur / w;

        for (int i = 0; i < 4; ++i) {
            int nx = (cx + dx[i] + w) % w;  // wrap X
            int ny = (cy + dy[i] + h) % h;  // wrap Z

            int ni = ny * w + nx;

            Region &ni_reg = world.regions[ni];
            Region &cur_reg = world.regions[cur];

            if (ni_reg.water_distance > cur_reg.water_distance + 1) {
                ni_reg.water_distance = cur_reg.water_distance + 1;
                waterQ.push(ni);
            }
        }
    }
}

void WorldGenerator::generateHumidity(const WorldGenSettings &settings,
                                      std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Humidity");
    World &world = tempWorld;
    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0 || world.regions.size() != static_cast<size_t>(w * h))
        return;

    const PerlinNoise noise(settings.humidity_seed);

    auto wrapX = [w](int x) -> int {
        x %= w;
        if (x < 0) x += w;
        return x;
    };
    auto wrapY = [h](int y) -> int {
        y %= h;
        if (y < 0) y += h;
        return y;
    };

    auto heightToWaterMoisture = [](float height) -> float {
        if (height < 0.33f) return 1.00f;  // deep ocean
        if (height < 0.45f) return 0.95f;  // ocean
        if (height < 0.50f) return 0.85f;  // shallow water / coast water
        if (height < 0.51f) return 0.75f;  // beach
        return 0.0f;
    };

    // Диагональный ветер; можно потом менять сезонно или по широте.
    Vec2 windDir = {10.0f, -5.0f};
    const float windLen =
        std::sqrt(windDir.x * windDir.x + windDir.y * windDir.y);
    windDir.x /= windLen;
    windDir.y /= windLen;

    const float maxDist = 256.0f;

    // 1) Базовая влажность: шум + близость к воде
    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[y * w + x];

            const float nx = static_cast<float>(x) / 120.0f;
            const float ny = static_cast<float>(y) / 120.0f;

            const float baseNoise =
                noise.fbmTileable(nx, ny, w / 120.0f, h / 120.0f);

            if (r.height < 0.5f) r.water_distance = 0.0f;

            const float d = static_cast<float>(r.water_distance);
            const float moistureFromWater = std::exp(-d / maxDist);

            // База: рядом с водой влажно, дальше суше, плюс мелкая
            // вариативность.
            r.humidity = moistureFromWater * 120.0f + baseNoise * 0.15f;

            // Если клетка сама вода — она всегда влажная.
            r.humidity = std::max(r.humidity, heightToWaterMoisture(r.height));
        }
    });
    if (shouldCancel()) return;

    // 2) Перенос влаги по ветру
    // Идём против ветра, ищем источник влаги, и постепенно ослабляем поток.
    const int MAX_STEPS = 128;

    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            float moisture = 0.0f;
            float shadow = 1.0f;

            float fx = static_cast<float>(x);
            float fy = static_cast<float>(y);

            for (int step = 0; step < MAX_STEPS; ++step) {
                fx -= windDir.x;
                fy -= windDir.y;

                // wrap X and Z
                fx = std::fmod(fx, static_cast<float>(w));
                if (fx < 0.0f) fx += w;
                fy = std::fmod(fy, static_cast<float>(h));
                if (fy < 0.0f) fy += h;

                int sx = static_cast<int>(std::round(fx));
                int sy = static_cast<int>(std::round(fy));

                sx = wrapX(sx);
                sy = wrapY(sy);

                const Region &src = world.regions[sy * w + sx];

                // Источник влаги
                const float srcWater = heightToWaterMoisture(src.height);
                if (srcWater > 0.0f) moisture = std::max(moisture, srcWater);

                // Горы создают влажностную тень и постепенно выжигают поток
                if (src.height > 0.70f)
                    shadow *= 0.72f;
                else if (src.height > 0.65f)
                    shadow *= 0.86f;
                else
                    shadow *= 0.97f;

                if (moisture == 0.0f) continue;

                // dot product: насколько направление луча совпадает с ветром
                float dx = static_cast<float>(x) - fx;
                if (dx > w * 0.5f) dx -= w;
                if (dx < -w * 0.5f) dx += w;

                float dy = static_cast<float>(y) - fy;
                if (dy > h * 0.5f) dy -= h;
                if (dy < -h * 0.5f) dy += h;

                float len = std::sqrt(dx * dx + dy * dy);
                if (len > 0.0f) {
                    dx /= len;
                    dy /= len;
                }

                float influence = dx * windDir.x + dy * windDir.y;
                influence = std::max(0.0f, influence);

                moisture *= 0.985f;
                moisture *= shadow;

                world.regions[y * w + x].humidity +=
                    moisture * influence * 0.55f;
            }
        }
    });
    if (shouldCancel()) return;

    // 3) Диффузия от воды во все стороны
    // Это делает прибрежные зоны влажными даже если ветер туда не дует.
    for (int pass = 0; pass < 10; ++pass) {
        std::vector<float> temp(w * h, 0.0f);

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const int xm1 = wrapX(x - 1);
                const int xp1 = wrapX(x + 1);

                float sum = 0.0f;
                float weight = 0.0f;

                auto add = [&](int xx, int yy, float wgt) {
                    sum +=
                        world.regions[wrapY(yy) * w + wrapX(xx)].humidity * wgt;
                    weight += wgt;
                };

                add(x, y, 1.0f);
                add(xm1, y, 0.8f);
                add(xp1, y, 0.8f);
                add(x, y - 1, 0.8f);
                add(x, y + 1, 0.8f);

                temp[y * w + x] = (weight > 0.0f)
                                      ? (sum / weight)
                                      : world.regions[y * w + x].humidity;
            }
        });
        if (shouldCancel()) return;

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int i = y * w; i < (y + 1) * w; ++i)
                world.regions[i].humidity = temp[i];
        });
        if (shouldCancel()) return;
    }

    // 4) Ещё немного сгладить, чтобы не было "пятен"
    {
        std::vector<float> temp(w * h, 0.0f);

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const int xm1 = wrapX(x - 1);
                const int xp1 = wrapX(x + 1);
                const int ym1 = wrapY(y - 1);
                const int yp1 = wrapY(y + 1);

                const float sum = world.regions[y * w + x].humidity +
                                  world.regions[y * w + xm1].humidity +
                                  world.regions[y * w + xp1].humidity +
                                  world.regions[ym1 * w + x].humidity +
                                  world.regions[yp1 * w + x].humidity;

                temp[y * w + x] = sum / 5.0f;
            }
        });
        if (shouldCancel()) return;

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                world.regions[y * w + x].humidity = temp[y * w + x];
            }
        });
        if (shouldCancel()) return;
    }

    // 5) Нормализация
    float minH = std::numeric_limits<float>::max();
    float maxH = std::numeric_limits<float>::lowest();

    for (const auto &r : world.regions) {
        minH = std::min(minH, r.humidity);
        maxH = std::max(maxH, r.humidity);
    }

    const float range = std::max(maxH - minH, 1e-6f);
    const float inv = 1.0f / range;

    for (auto &r : world.regions) {
        if (shouldCancel()) {
            tempWorld = World();
            return;
        }

        r.humidity = (r.humidity - minH) * inv;

        // Вода всегда влажная
        if (r.height < 0.50f) r.humidity = 1.0f;
    }
}

void WorldGenerator::generateRivers(const WorldGenSettings &settings,
                                    std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Rivers");
    World &world = tempWorld;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    std::vector<int> flowTo(w * h, -1);
    std::vector<float> flow(w * h, 0.0f);
    std::vector<int> order(w * h);

    auto is_water = [](const Region &r) {
        return r.land == LandType::WATER || r.land == LandType::DEEP_WATER ||
               r.land == LandType::SHORE;
    };

    auto wrapX = [w](int x) {
        x %= w;
        if (x < 0) x += w;
        return x;
    };
    auto wrapY = [h](int y) {
        y %= h;
        if (y < 0) y += h;
        return y;
    };

    // ========================
    // 1. FLOW DIRECTION
    // ========================
    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            Region &r = world.regions[i];

            float bestScore = 1e9f;
            int best = -1;

            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;

                    int nx = wrapX(x + dx);
                    int ny = wrapY(y + dy);

                    int ni = ny * w + nx;

                    float dh = world.regions[ni].height - r.height;

                    float cost = dh + 0.002f;

                    if (cost < bestScore) {
                        bestScore = cost;
                        best = ni;
                    }
                }

            flowTo[i] = best;

            // итоговый поток
            flow[i] = (0.5f + r.humidity * 2.0f);

            order[i] = i;
        }
    });
    if (shouldCancel()) return;

    // ========================
    // 2. SORT (high → low)
    // ========================
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return world.regions[a].height > world.regions[b].height;
    });

    // ========================
    // 3. FLOW ACCUMULATION
    // ========================
    for (int i : order) {
        int to = flowTo[i];
        if (to >= 0) {
            flow[to] += flow[i];
            flow[to] = std::min(flow[to], 50.0f);
        }
    }

    constexpr float sourceThreshold = 3.f;
    constexpr int maxSteps = 2048;

    // Trace the drainage graph backwards from water once. Land can flow
    // uphill into local cycles, so a height-ordered distance pass is unsafe.
    std::vector<int> upstream(w * h, -1), sibling(w * h, -1);
    std::vector<int> distanceToWater(w * h, maxSteps);
    std::vector<int> connected;
    connected.reserve(w * h);
    for (int i = 0; i < w * h; ++i) {
        if (is_water(world.regions[i])) {
            distanceToWater[i] = 0;
            connected.push_back(i);
        } else if (const int next = flowTo[i]; next >= 0) {
            sibling[i] = upstream[next];
            upstream[next] = i;
        }
    }
    for (size_t i = 0; i < connected.size(); ++i) {
        if (i % 4096 == 0 && shouldCancel()) return;
        const int downstream = connected[i];
        const int distance = distanceToWater[downstream] + 1;
        if (distance >= maxSteps) continue;
        for (int source = upstream[downstream]; source >= 0;
             source = sibling[source]) {
            distanceToWater[source] = distance;
            connected.push_back(source);
        }
    }

    const auto isSource = [&](int i) {
        return distanceToWater[i] > 0 && distanceToWater[i] < maxSteps &&
               flow[i] >= sourceThreshold &&
               world.regions[i].temperature_c >= -15.f;
    };

    world.riverMesh.chunks_x =
        (w + world.riverMesh.chunk_size.x - 1) / world.riverMesh.chunk_size.x;
    world.riverMesh.chunks_y =
        (h + world.riverMesh.chunk_size.y - 1) / world.riverMesh.chunk_size.y;

    world.riverMesh.chunks.clear();
    world.riverMesh.chunks.resize(world.riverMesh.chunks_x *
                                  world.riverMesh.chunks_y);

    for (auto &c : world.riverMesh.chunks) {
        c.vertices.clear();
    }

    // ========================
    // 4. TRACE RIVERS
    // ========================
    for (int i = 0; i < w * h; ++i) {
        if (shouldCancel()) {
            tempWorld = World();
            return;
        }

        if (!isSource(i)) continue;
        // Keep independent tributaries and their mouths. Starting another
        // polyline at every eligible downstream cell duplicates the main
        // channel, its preview mesh, and its detailed profile input.
        bool hasUpstream = false;
        for (int source = upstream[i]; source >= 0; source = sibling[source])
            hasUpstream |= isSource(source);
        if (hasUpstream) continue;

        int cur = i;
        RiverPolyline river;
        river.path.reserve(distanceToWater[i] + 1);

        // --- трассировка
        while (cur != -1) {
            auto toFlowDir = [](const Vec2 &d) -> RiverFlowDirection {
                int dx = (int)std::round(d.x);
                int dy = (int)std::round(d.y);

                if (dx == 0 && dy == 0) return RiverFlowDirection::NO;
                if (dx == -1 && dy == -1) return RiverFlowDirection::NW;
                if (dx == 0 && dy == -1) return RiverFlowDirection::N;
                if (dx == 1 && dy == -1) return RiverFlowDirection::NE;
                if (dx == 1 && dy == 0) return RiverFlowDirection::E;
                if (dx == 1 && dy == 1) return RiverFlowDirection::SE;
                if (dx == 0 && dy == 1) return RiverFlowDirection::S;
                if (dx == -1 && dy == 1) return RiverFlowDirection::SW;
                if (dx == -1 && dy == 0) return RiverFlowDirection::W;

                return RiverFlowDirection::NO;
            };

            Region &r = world.regions[cur];

            if (is_water(r)) {
                if (river.path.size() >= 2) {
                    Vec2 pos = {(float)(cur % w), (float)(cur / w)};
                    float strength = flow[cur];

                    river.path.push_back({pos, strength});

                    // direction from previous segment
                    Vec2 prev = river.path[river.path.size() - 2].first;
                    Vec2 dir{
                        float(WorldWrap::delta(int(pos.x), int(prev.x), w)),
                        float(WorldWrap::delta(int(pos.y), int(prev.y), h))};

                    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                    if (len < 1e-4f) break;

                    dir.x /= len;
                    dir.y /= len;

                    Vec2 curPos = pos;

                    const int MAX_EXTEND_STEPS = 3;  // safety cap
                    int steps = 0;
                    bool candidate_found = false;

                    while (steps < MAX_EXTEND_STEPS) {
                        if (candidate_found) break;
                        int stepsCandidates = 0;

                        Vec2 curPos = pos;

                        auto isBlocked = [&](const Region &r) {
                            // define what counts as obstacle
                            return r.land == LandType::PLAINS ||
                                   r.land == LandType::HILLS ||
                                   r.land == LandType::MOUNTAINS ||
                                   r.land == LandType::PEAK;
                        };

                        auto scoreDir = [&](const Vec2 &candidateDir,
                                            const Vec2 &curPos) {
                            Vec2 next{curPos.x + candidateDir.x,
                                      curPos.y + candidateDir.y};

                            int xi = (int)std::round(next.x);
                            int yi = (int)std::round(next.y);

                            xi = wrapX(xi);
                            yi = wrapY(yi);

                            Region &rr = world.regions[yi * w + xi];

                            if (isBlocked(rr)) return -1e6f;

                            // prefer forward direction
                            float forwardScore =
                                candidateDir.x * dir.x + candidateDir.y * dir.y;

                            // optional: prefer water proximity
                            float waterBias =
                                (rr.land == LandType::WATER) ? 2.0f : 0.0f;

                            return forwardScore + waterBias;
                        };

                        while (stepsCandidates < MAX_EXTEND_STEPS) {
                            // generate candidate directions (forward + slight
                            // turns)
                            std::array<Vec2, 5> candidates;

                            // forward
                            candidates[0] = dir;

                            // slight left/right
                            candidates[1] = {dir.x * 0.8f - dir.y * 0.6f,
                                             dir.y * 0.8f + dir.x * 0.6f};
                            candidates[2] = {dir.x * 0.8f + dir.y * 0.6f,
                                             dir.y * 0.8f - dir.x * 0.6f};

                            // stronger turns
                            candidates[3] = {-dir.y, dir.x};
                            candidates[4] = {dir.y, -dir.x};

                            // normalize candidatescandidate_found = true;
                            for (auto &c : candidates) {
                                float l = std::sqrt(c.x * c.x + c.y * c.y);
                                if (l > 1e-4f) {
                                    c.x /= l;
                                    c.y /= l;
                                }
                            }

                            // pick best direction
                            float bestScore = -1e9f;
                            Vec2 bestDir = dir;

                            for (const auto &c : candidates) {
                                float s = scoreDir(c, curPos);
                                if (s > bestScore) {
                                    bestScore = s;
                                    bestDir = c;
                                }
                            }

                            if (bestScore < -1e5f) {
                                candidate_found = true;
                                break;
                            }

                            // move
                            curPos.x += bestDir.x;
                            curPos.y += bestDir.y;

                            int xi = (int)std::round(curPos.x);
                            int yi = (int)std::round(curPos.y);

                            xi = wrapX(xi);
                            yi = wrapY(yi);
                            curPos = {float(xi), float(yi)};

                            Region &rr = world.regions[yi * w + xi];

                            // stop when reaching valid terrain
                            if (rr.land != LandType::SHORE) {
                                candidate_found = true;
                                break;
                            }

                            river.path.push_back({curPos, strength});
                            // update direction (smooth turning)
                            dir = bestDir;

                            stepsCandidates++;
                        }
                        steps++;
                    }
                }

                break;
            }

            if (r.temperature_c < -15.0f) {
                r.addFeature(FeatureMask::GLACIER);
                break;
            }

            Vec2 pos = {(float)(cur % w), (float)(cur / w)};
            float strength = flow[cur];
            river.path.push_back({pos, strength});

            int next = flowTo[cur];
            if (next != -1) {
                int x0 = cur % w;
                int y0 = cur / w;

                int x1 = next % w;
                int y1 = next / w;

                Vec2 dir{float(WorldWrap::delta(x1, x0, w)),
                         float(WorldWrap::delta(y1, y0, h))};

                float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                if (len > 1e-4f) {
                    dir.x /= len;
                    dir.y /= len;
                }

                if (strength > r.river.strength) {
                    r.river.flow = toFlowDir(dir);
                    r.river.strength = strength;
                }
            }

            // дельта
            if (r.water_distance == 1 && flow[cur] > 20.0f)
                r.addFeature(FeatureMask::DELTA);
            cur = flowTo[cur];
        }

        // --- Build river mesh once (world space) ---
        {
            const auto &path = river.path;
            if (path.size() < 2) continue;

            // ── UNWRAP PATH into continuous coordinates ──────────────
            std::vector<std::pair<Vec2, float>> unwrapped;
            unwrapped.reserve(path.size());
            unwrapped.push_back(path[0]);

            for (size_t i = 1; i < path.size(); ++i) {
                Vec2 prev = unwrapped[i - 1].first;
                Vec2 cur = path[i].first;

                float dx = WorldWrap::deltaf(cur.x, prev.x, w);
                float dy = WorldWrap::deltaf(cur.y, prev.y, h);

                unwrapped.push_back(
                    {{prev.x + dx, prev.y + dy}, path[i].second});
            }

            // ── ONE continuous left/right edge — no segment splitting ──
            std::vector<Vec2> leftPts;
            std::vector<Vec2> rightPts;
            leftPts.reserve(unwrapped.size());
            rightPts.reserve(unwrapped.size());

            Vec2 lastNormal{0.f, 0.f};

            for (size_t i = 0; i < unwrapped.size(); ++i) {
                const auto &[p, flowVal] = unwrapped[i];

                Vec2 dir{0.f, 0.f};

                if (i > 0) {
                    Vec2 pp = unwrapped[i - 1].first;
                    dir.x += p.x - pp.x;
                    dir.y += p.y - pp.y;
                }
                if (i + 1 < unwrapped.size()) {
                    Vec2 np = unwrapped[i + 1].first;
                    dir.x += np.x - p.x;
                    dir.y += np.y - p.y;
                }

                float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                if (len >= 1e-4f) {
                    dir.x /= len;
                    dir.y /= len;
                    lastNormal = {-dir.y, dir.x};
                }

                float flowQ = std::floor(flowVal * 8.0f) / 8.0f;
                float width = flowQ * 0.005f;

                leftPts.push_back(
                    {p.x - lastNormal.x * width, p.y - lastNormal.y * width});
                rightPts.push_back(
                    {p.x + lastNormal.x * width, p.y + lastNormal.y * width});
            }

            // ── build triangles ──────────────────────────────────────
            auto makeVert = [&](const Vec2 &p, float flowVal, bool isLeft,
                                float ht) -> RiverVertex {
                return RiverVertex(p.x, p.y, 0, 0, 0, 255,
                                   std::clamp(flowVal / 50.0f, 0.f, 1.f),
                                   isLeft ? 0.0f : 1.0f, ht);
            };

            const auto heightAt = [&](const Vec2 &p) {
                return world.regions[int(p.y) * w + int(p.x)].height;
            };
            river.mesh.reserve((leftPts.size() - 1) * 6);
            for (size_t i = 1; i < leftPts.size(); ++i) {
                float fA = unwrapped[i - 1].second;
                float fB = unwrapped[i].second;

                float hA = heightAt(path[i - 1].first);
                float hB = heightAt(path[i].first);

                RiverVertex vL0 = makeVert(leftPts[i - 1], fA, true, hA);
                RiverVertex vR0 = makeVert(rightPts[i - 1], fA, false, hA);
                RiverVertex vL1 = makeVert(leftPts[i], fB, true, hB);
                RiverVertex vR1 = makeVert(rightPts[i], fB, false, hB);

                river.mesh.push_back(vL0);
                river.mesh.push_back(vR0);
                river.mesh.push_back(vR1);

                river.mesh.push_back(vL0);
                river.mesh.push_back(vR1);
                river.mesh.push_back(vL1);
            }

            // ── bounds from unwrapped coords ─────────────────────────
            float min_x = std::numeric_limits<float>::max();
            float max_x = -std::numeric_limits<float>::max();
            float min_y = std::numeric_limits<float>::max();
            float max_y = -std::numeric_limits<float>::max();

            for (const auto &[p, _] : unwrapped) {
                if (p.x < min_x) min_x = p.x;
                if (p.x > max_x) max_x = p.x;
                if (p.y < min_y) min_y = p.y;
                if (p.y > max_y) max_y = p.y;
            }
            river.bounds = {min_x, min_y, max_x - min_x, max_y - min_y};
        }

        // NO clamp version (WRAPPING SAFE)
        auto getChunkCoord = [&](const Vec2 &p, int &cx, int &cy) {
            float x = std::fmod(p.x, float(w));
            if (x < 0) x += w;

            float y = std::fmod(p.y, float(h));
            if (y < 0) y += h;

            cx = int(x / world.riverMesh.chunk_size.x);
            cy = int(y / world.riverMesh.chunk_size.y);
        };

        for (size_t i = 0; i + 2 < river.mesh.size(); i += 3) {
            const RiverVertex &a = river.mesh[i + 0];
            const RiverVertex &b = river.mesh[i + 1];
            const RiverVertex &c = river.mesh[i + 2];

            Vec2 centroid{(a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f};

            int cx, cy;
            getChunkCoord(centroid, cx, cy);

            auto &chunk = world.riverMesh.getChunk(cx, cy);

            chunk.vertices.push_back(a);
            chunk.vertices.push_back(b);
            chunk.vertices.push_back(c);
        }

        // The visible copy is indexed by riverMesh. Only the path and bounds
        // are inputs to saves and detailed hydrology.
        std::vector<RiverVertex>().swap(river.mesh);
        world.rivers.push_back(std::move(river));
    }

    for (auto &chunk : world.riverMesh.chunks) {
        if (chunk.vertices.empty()) continue;

        float min_x = std::numeric_limits<float>::max();
        float max_x = -std::numeric_limits<float>::max();
        float min_y = std::numeric_limits<float>::max();
        float max_y = -std::numeric_limits<float>::max();

        for (const auto &v : chunk.vertices) {
            min_x = std::min(min_x, v.x);
            max_x = std::max(max_x, v.x);
            min_y = std::min(min_y, v.y);
            max_y = std::max(max_y, v.y);
        }

        chunk.bounds = {min_x, min_y, max_x - min_x, max_y - min_y};
    }
}

void WorldGenerator::generateTemperature(const WorldGenSettings &settings,
                                         std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Temperature");
    World &world = tempWorld;

    world.min_temp_c = settings.min_temp_c;
    world.max_temp_c = settings.max_temp_c;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    const PerlinNoise noise(settings.temperature_seed);

    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[y * w + x];

            // --- 1. широта (periodic across the poles) ---
            float latitude = (float(y) + 0.5f) / h;
            float lat = 1.0f - std::abs(latitude * 2.0f - 1.0f);
            lat = std::pow(lat, 1.2f);

            // --- 2. высота ---
            float altitudeCooling = std::pow(r.height, 2.0f);

            // --- 3. шум ---
            float nx = (float)x / 200.0f;
            float ny = (float)y / 200.0f;
            float n = noise.fbmTileable(nx, ny, w / 200.0f, h / 200.0f);

            // --- 4. влажность ---
            float humidityEffect = r.humidity * 0.1f;

            // --- итог ---
            float temp = lat * 1.2f  // широта
                         - altitudeCooling * 0.8f + n * 0.15f + humidityEffect;

            r.temperature = temp;
        }
    });
    if (shouldCancel()) return;

    // --- нормализация ---
    float minT = std::numeric_limits<float>::max();
    float maxT = std::numeric_limits<float>::lowest();

    for (const auto &r : world.regions) {
        minT = std::min(minT, r.temperature);
        maxT = std::max(maxT, r.temperature);
    }

    float inv = 1.0f / std::max(maxT - minT, 1e-6f);

    for (auto &r : world.regions) {
        r.temperature = (r.temperature - minT) * inv;
        r.temperature_c =
            settings.min_temp_c +
            (settings.max_temp_c - settings.min_temp_c) * r.temperature;

        float t = r.temperature_c;

        if (t < -10)
            r.biome = BiomeType::POLAR;
        else if (t < 0)
            r.biome = BiomeType::TUNDRA;
        else if (t < 15)
            r.biome = BiomeType::TEMPERATE;
        else if (t < 25)
            r.biome = BiomeType::SUBTROPICAL;
        else if (t < 35)
            r.biome = BiomeType::TROPICAL;
        else
            r.biome = BiomeType::SCORCHING;
    }
}

void WorldGenerator::generateFeatures(const WorldGenSettings &settings,
                                      IAssets *assets,
                                      std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Features");
    World &world = tempWorld;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    const PerlinNoise noise(settings.feature_seed);
    std::mt19937 gen(settings.feature_seed);
    std::uniform_real_distribution<float> dis(0.0f, 1.0f);

    // Keep the existing row-major random stream independent of scheduling.
    std::vector<float> volcanoes(world.regions.size());
    for (auto &volcano : volcanoes) volcano = dis(gen);

    auto idx = [&w](int x, int y) { return y * w + x; };

    parallelRows(0, h, shouldCancel, [&](int y) {
        LayersGenerator lg(settings, assets);
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[idx(x, y)];

            // =========================
            // 3. ICE GRAVE (baseline)
            // =========================
            // Eligibility is decided from the final baseline temperature,
            // once per region, before any cooling is applied at sample time.
            // The ordinary biome and features are preserved.
            const bool iceGraveCandidate = ice_grave::candidateRow(y, h) &&
                                           ice_grave::eligible(r.temperature_c);
            if (iceGraveCandidate) r.addFeature(FeatureMask::ICE_GRAVE);

            // =========================
            // 3. VEGETATION
            // =========================

            auto is_water = [](const Region &reg) {
                return reg.land == LandType::WATER ||
                       reg.land == LandType::DEEP_WATER ||
                       reg.land == LandType::SHORE;
            };

            float hmd = r.humidity;

            if (iceGraveCandidate) {
                r.vegetation = VegetationType::NONE;
            } else if (is_water(r) || r.temperature_c < -10.0f || hmd < 0.2f) {
                r.vegetation = VegetationType::NONE;
            } else if (hmd < 0.4f) {
                r.vegetation = VegetationType::GRASS;
            } else if (hmd < 0.6f) {
                r.vegetation = VegetationType::SHRUB;
            } else if (hmd < 0.8f || r.temperature_c < 20.0f) {
                r.vegetation = VegetationType::FOREST;
            } else {
                r.vegetation = VegetationType::RAINFOREST;
            }

            // =========================
            // 4. FEATURES
            // =========================

            float nx = (float)x / 80.0f;
            float ny = (float)y / 80.0f;
            float n = noise.fbmTileable(nx, ny, w / 80.0f, h / 80.0f);

            // --- ICE / COLD ---
            if (is_water(r) && r.temperature_c < -5)
                r.addFeature(FeatureMask::SEA_ICE);

            if (is_water(r) && r.temperature_c < -15)
                r.addFeature(FeatureMask::ICE_SHEET);

            if (r.land == LandType::MOUNTAINS && r.temperature_c < -5)
                r.addFeature(FeatureMask::GLACIER);

            // --- PERMAFROST ---
            if (!is_water(r) && r.temperature_c < -5 && r.humidity < 0.6f) {
                r.addFeature(FeatureMask::PERMAFROST);
            }

            // --- BEACH ---
            if (r.land == LandType::PLAINS && r.water_distance == 1 &&
                r.temperature_c > -5) {
                r.addFeature(FeatureMask::BEACH);
            }

            // --- ROCKY SHORE ---
            if (r.land == LandType::HILLS && r.water_distance == 1) {
                r.addFeature(FeatureMask::ROCKY_SHORE);
            }

            // --- FLOODPLAIN ---
            if (r.river.flow != RiverFlowDirection::NO && r.humidity > 0.6f &&
                r.land == LandType::PLAINS) {
                r.addFeature(FeatureMask::FLOODPLAIN);
            }

            // --- MANGROVE ---
            if (r.river.flow != RiverFlowDirection::NO &&
                r.water_distance == 1 && r.temperature_c > 20 &&
                r.humidity > 0.7f) {
                r.addFeature(FeatureMask::MANGROVE);
            }

            // --- DESERT DUNES ---
            if (r.temperature_c >= 18.f && r.humidity < .3f &&
                (r.land == LandType::PLAINS || r.land == LandType::HILLS)) {
                const float sx = x + settings.feature_seed * 13.37f;
                const float sy = y + settings.feature_seed * 7.91f;
                if (noise.fbmTileable(sx / 320.f, sy / 320.f, w / 320.f,
                                      h / 320.f) > .35f) {
                    r.addFeature(FeatureMask::DESERT_DUNES);
                    r.vegetation = VegetationType::NONE;
                }
            }

            // --- SALT FLATS ---
            if (r.biome == BiomeType::SCORCHING && r.humidity < 0.15f &&
                r.water_distance <= 3 && n > 0.6f) {
                r.addFeature(FeatureMask::SALT_FLATS);
            }

            // --- BADLANDS ---
            if (r.humidity < 0.25f && r.land == LandType::HILLS && n > 0.5f) {
                r.addFeature(FeatureMask::BADLANDS);
            }

            // --- PLATEAU ---
            if (r.land == LandType::HILLS && r.height > 0.6f &&
                r.height < 0.7f && n > 0.55f) {
                r.addFeature(FeatureMask::PLATEAU);
            }

            // --- RAVINE ---
            if (!is_water(r) && r.land != LandType::PLAINS) {
                float minNeighbor = r.height;

                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = (x + dx + w) % w;
                        int ny = (y + dy + h) % h;

                        float h2 = world.regions[idx(nx, ny)].height;
                        minNeighbor = std::min(minNeighbor, h2);
                    }

                if (r.height - minNeighbor > 0.15f)
                    r.addFeature(FeatureMask::RAVINE);
            }

            // --- VOLCANO ---

            float volcano = volcanoes[idx(x, y)];

            // Volcanoes are mostly a few local provinces with a sparse
            // background, instead of an independent 2% roll in every region.
            const bool clustered =
                landforms::volcanoProvinceActive(x, y, settings.feature_seed);
            const double chance = clustered ? 0.88 : 0.9995;
            if (volcano > chance && landforms::siteEligible(r)) {
                r.addFeature(FeatureMask::VOLCANO);
            }
            if (r.hasFeature(FeatureMask::VOLCANO)) {
                // The cone owns its summit and rim: no competing crater,
                // basin, dune or bench cut may reshape the vent block.
                for (const auto conflict :
                     {FeatureMask::CRATER, FeatureMask::DESERT_DUNES,
                      FeatureMask::SALT_FLATS, FeatureMask::BADLANDS,
                      FeatureMask::PLATEAU, FeatureMask::RAVINE})
                    r.removeFeature(conflict);
            }

            // --- CRATER ---
            if (!r.hasFeature(FeatureMask::VOLCANO) &&
                r.land == LandType::PLAINS && n > 0.70f && n < 0.95f) {
                r.addFeature(FeatureMask::CRATER);
            }

            // --- FOREST CLEARING ---
            if (r.vegetation == VegetationType::FOREST && n > 0.6f &&
                n < 0.7f) {
                r.addFeature(FeatureMask::CLEARING);
            }

            // --- BURNED AREA ---
            if (r.temperature_c > 30 && r.humidity < 0.3f &&
                r.vegetation != VegetationType::NONE && n > 0.7f) {
                r.addFeature(FeatureMask::BURNED_AREA);
            }

            // --- CORAL REEF ---
            // Candidate shelves lie on either side of the warped macro coast;
            // final sea connectivity, temperature and depth are decided per
            // column during flora placement.
            if (r.temperature_c > 20 &&
                (is_water(r) || r.water_distance <= 1)) {
                r.addFeature(FeatureMask::CORAL_REEF);
            }

            // --- CLIFF ---
            if (!is_water(r)) {
                float maxDiff = 0.0f;

                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = (x + dx + w) % w;
                        int ny = (y + dy + h) % h;

                        float d = std::abs(r.height -
                                           world.regions[idx(nx, ny)].height);
                        maxDiff = std::max(maxDiff, d);
                    }

                if (maxDiff > 0.25f) r.addFeature(FeatureMask::CLIFF);
            }

            // --- FOREST DENSITY ---
            if (r.vegetation == VegetationType::FOREST && r.humidity > 0.7f) {
                r.addFeature(FeatureMask::DENSE_FOREST);
            }

            // --- DEAD ZONE ---
            if (r.temperature_c > 40 && r.humidity < 0.1f) {
                r.addFeature(FeatureMask::DEAD_ZONE);
            }

            // OASIS, SWAMP, MARSH

            if (r.land == LandType::DEEP_WATER || r.land == LandType::WATER ||
                r.land == LandType::SHORE ||
                r.hasFeature(FeatureMask::VOLCANO)) {
                continue;
            }

            constexpr int SurveyDepth = 20;
            if (LayersGenerator::maxAquiferSaturation(r, SurveyDepth) <= .25f)
                continue;
            const auto layers = lg.get(r, SurveyDepth);

            bool shouldHaveOasis = false;
            bool shouldHaveSwamp = false;
            bool shouldHaveMarsh = false;

            for (auto &layer : layers) {
                if (r.hasFeature(FeatureMask::DESERT_DUNES) &&
                    layer.aquifer_saturation > 0.25f) {
                    shouldHaveOasis = true;
                } else if (layer.aquifer_saturation > 0.4f) {
                    shouldHaveSwamp = true;
                } else if (layer.aquifer_saturation > 0.25f) {
                    shouldHaveMarsh = true;
                }
            }

            if (shouldHaveOasis) {
                r.addFeature(FeatureMask::OASIS);
            } else if (shouldHaveSwamp) {
                r.addFeature(FeatureMask::SWAMP);
            } else if (shouldHaveMarsh) {
                r.addFeature(FeatureMask::MARSH);
            }
        }
    });
    if (shouldCancel()) return;
}
