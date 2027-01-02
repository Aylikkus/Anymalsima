#pragma once

#include <bx/math.h>

#include <cmath>
#include <fstream>
#include <iomanip>

#include "world/climate/solar.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/lighting/light_sources.hpp"

// A real excavation, so the baseline exercises edit tracking, mesh borders,
// sunlight and LOD handoff before there is a cavern generator.
struct CavernScene {
    static constexpr int Center = 48 * 128 + 64;
    static constexpr int Sea = 44 * 128 + 64;
    struct Stop {
        const char* name;
        Vec3d eye;
        float yaw, pitch;
        bool vision = false;
        int step = -1;
    };
    std::vector<Stop> route;
    std::ofstream log;
    int top = 0;
    bool ready = false;
    double time = 0;
    double travelY = 0;

    // Find a supported, two-tile-high descent on the actual production
    // sampler. Follow every step, pausing for captures along the path.
    std::vector<TilePos> walk;
    size_t cursor = 0;
    void findDescent(const World& world, SurfaceSampler& surface) {
        for (int rz = 54; rz <= 70; rz++)
            for (int rx = 48; rx <= (world.isSphere() ? 78 : 50); rx++) {
                auto plan = world.caverns->planner().regionPlan(rx, rz);
                for (auto n : plan.nodes) {
                    if (n.kind != caves::CaveNodeKind::Entrance) continue;
                    std::unordered_map<TilePos, TilePos> parent;
                    std::deque<TilePos> queue;
                    for (int z = int(n.z) - 3; z <= int(n.z) + 3; z++)
                        for (int x = int(n.x) - 3; x <= int(n.x) + 3; x++) {
                            int top = surface.height(x, z);
                            auto col = world.caverns->column(x, z);
                            if (top < 513 || !col.containsAir(top)) continue;
                            TilePos p{x, col.intervals[col.count - 1].minY, z};
                            for (auto d :
                                 std::array<TilePos, 4>{{{1, 0, 0},
                                                         {-1, 0, 0},
                                                         {0, 0, 1},
                                                         {0, 0, -1}}}) {
                                TilePos outside{
                                    x + d.x,
                                    surface.height(x + d.x, z + d.z) + 1,
                                    z + d.z};
                                if (std::abs(p.y - outside.y) > 1 ||
                                    world.caverns->column(outside.x, outside.z)
                                        .containsAir(outside.y - 1))
                                    continue;
                                parent[p] = outside;
                                queue.push_back(p);
                                break;
                            }
                        }
                    while (!queue.empty() && parent.size() < 16000) {
                        const auto p = queue.front();
                        queue.pop_front();
                        if (p.y <= 500 && p.y < n.surfaceY - 60) {
                            walk.push_back(p);
                            while (parent.contains(walk.back()))
                                walk.push_back(parent.at(walk.back()));
                            std::reverse(walk.begin(), walk.end());
                            return;
                        }
                        for (auto d : std::array<TilePos, 4>{{{1, 0, 0},
                                                              {-1, 0, 0},
                                                              {0, 0, 1},
                                                              {0, 0, -1}}}) {
                            const int x = p.x + d.x, z = p.z + d.z;
                            auto air = world.caverns->column(x, z);
                            for (auto interval : air) {
                                const TilePos q{x, interval.minY, z};
                                const int high = std::max(p.y, q.y) + 1;
                                if (std::abs(p.y - q.y) > 1 ||
                                    parent.contains(q))
                                    continue;
                                if (high > interval.maxY &&
                                    interval.maxY < surface.height(x, z))
                                    continue;
                                if (high > surface.height(p.x, p.z) ||
                                    world.caverns->column(p.x, p.z).containsAir(
                                        high)) {
                                    parent.emplace(q, p);
                                    queue.push_back(q);
                                }
                            }
                        }
                    }
                }
            }
        throw std::runtime_error("No walkable mountain entrance");
    }

    int gallery = 104;
    int seaX = Sea;
    int seaZ = Center;
    void findSea(const World& world, SurfaceSampler& surface) {
        if (!world.isSphere()) return;
        const int cx = Center / WorldWrap::RegionSize;
        const int cz = Center / WorldWrap::RegionSize;
        const int maxRadius = std::max(world.width, world.height);
        for (int radius = 0; radius <= maxRadius; ++radius)
            for (int dz = -radius; dz <= radius; ++dz)
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != radius)
                        continue;
                    const int rx = cx + dx;
                    const int rz = cz + dz;
                    if (rx < 0 || rz < 0 || rx >= world.width ||
                        rz >= world.height)
                        continue;
                    const int x =
                        rx * WorldWrap::RegionSize + WorldWrap::RegionSize / 2;
                    const int z =
                        rz * WorldWrap::RegionSize + WorldWrap::RegionSize / 2;
                    if (surface.height(x, z) > HeightProfile::OceanFloorY ||
                        !surface.waterAt(x, z).wet())
                        continue;
                    seaX = x;
                    seaZ = z;
                    return;
                }
        throw std::runtime_error("No deep Sphere ocean column");
    }
    bool move(Camera& camera, int phase) {
        const auto& stop = route.at(phase);
        camera.position = stop.eye;
        camera.yaw = stop.yaw;
        camera.pitch = stop.pitch;
        camera.distance = 0;
        camera.nearPlane = .08f;
        if (stop.step >= 0) {
            if (cursor < size_t(stop.step)) ++cursor;
            const auto p = walk.at(cursor);
            const auto q = walk.at(std::min(cursor + 3, walk.size() - 1));
            camera.position = {p.x + .5, p.y + 1.5, p.z + .5};
            camera.yaw = std::atan2(float(q.x - p.x), float(q.z - p.z));
            if (cursor == walk.size() - 1)
                camera.yaw = std::atan2(float(walk[cursor - 1].x - p.x),
                                        float(walk[cursor - 1].z - p.z));
            return cursor < size_t(stop.step);
        }
        if (std::string_view(stop.name) != "up" &&
            std::string_view(stop.name) != "down")
            return false;
        travelY += std::clamp(stop.eye.y - travelY, -1., 1.);
        camera.position.y = travelY;
        camera.position.x =
            Center + .5 +
            std::min(1., travelY / 4) * 1.5 * std::sin(travelY * .07);
        camera.position.z =
            Center + .5 +
            std::min(1., travelY / 4) * 1.5 * std::cos(travelY * .07);
        camera.yaw = float(travelY * .05);
        if (travelY < 4) camera.pitch = .95f;
        return travelY != stop.eye.y;
    }

    void localSun(const World& world, Camera& camera) const {
        const auto& sun = camera.sky.sun;
        const auto topology = world.topology();
        const auto pos = camera.position;
        const auto local =
            world.isSphere()
                ? topology.sunInAtlasFrame({sun[0], sun[1], sun[2]}, pos.x,
                                           pos.z)
                : world_solar::torusLocalDirection({sun[0], sun[1], sun[2]},
                                                   pos.x, topology.tilesX());
        camera.sky.localSun = {float(local.x), float(local.y), float(local.z),
                               1.f};
    }

    void configure(World& world, bool sphere) {
        time = sphere ? .5 : 0.;
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        world.generatorVersion = sphere ? WorldMeta::GeneratorVersion
                                        : WorldMeta::TorusGeneratorVersion;
        for (auto& r : world.regions) {
            if (r.coord.x >= 47 &&
                r.coord.x <= (sphere && r.coord.y >= 52 ? 79 : 51)) {
                if (r.coord.y >= 52 && r.coord.y <= 72) {
                    r.land = LandType::MOUNTAINS;
                    r.land_height_m = 550;
                    r.height = .66f;
                }
                continue;
            }
            r.land = LandType::WATER;
            r.land_height_m = HeightProfile::OceanFloorY;
            r.height = HeightProfile::OceanDeepHeight;
        }
    }

    void build(const std::string& output, SurfaceSampler& surface, TilePos lip,
               const World& world, int radius) {
        gallery = radius * 16 + 32;

        log.open(output + ".csv");
        log << "phase,frame,scene,seed,shape,terrain,lights,time,x,y,z,yaw,"
               "pitch,detail,underwater,vision,gaps\n";
        if (std::getenv("SMOKE_CAVERN_FLORA")) {
            ready = true;
            for (int rz = 53; rz < 72; ++rz)
                for (int rx = 48; rx <= 50; ++rx)
                    for (auto n :
                         world.caverns->planner().regionPlan(rx, rz).nodes) {
                        if (n.kind != caves::CaveNodeKind::Chamber ||
                            n.radius < 44)
                            continue;
                        auto air = world.caverns->column(int(n.x), int(n.z));
                        for (auto a : air) {
                            if (a.height() < 16 || !air.soilAt(a.minY - 1))
                                continue;
                            for (bool vision : {false, true})
                                route.push_back({"ferns",
                                                 {n.x, a.minY + 2.5, n.z},
                                                 .65f,
                                                 -.14f,
                                                 vision});
                            return;
                        }
                    }
            throw std::runtime_error("No tall hall with cave soil");
        }
        findSea(world, surface);
        if (!std::getenv("SMOKE_CAVERN_OCEAN")) findDescent(world, surface);
        top = surface.height(Center, Center);
        const bool full = std::getenv("SMOKE_FULL_SWEEP");
        route.push_back({"bottom", {Center + .5, 0, Center + .5}, 0, .95f});
        route.push_back({"room", {Center - .5, 15.5, Center - 5.5}, 0, -.2f});
        // Look across the X chunk boundary at the Y=20 lamp from chunk 387.
        route.push_back({"lamp",
                         {Center - 3.5, 16.5, Center - 4.5},
                         std::atan2(4.f, 6.f),
                         std::atan2(4.f, std::sqrt(52.f))});
        route.push_back({"ceiling", {Center + 1., 16, Center + 1.}, .7f, 1.2f});
        for (int offset : {0, 32, 48, 64, 48, 32, 0})
            route.push_back({"gallery",
                             {Center + offset + .5, 12.5, Center + .5},
                             bx::kPiHalf,
                             0});
        for (int sign : {1, -1}) {
            for (int i = 0; i <= 512; i += 16) {
                const int y = sign > 0 ? i : 512 - i;
                for (int offset : {-1, 0, 1}) {
                    const double h = y + offset * sign * .25;
                    if (h < 0 || h > 512 || (!full && offset)) continue;
                    route.push_back({sign > 0 ? "up" : "down",
                                     {Center, h, Center},
                                     0,
                                     sign > 0 ? .22f : -.22f});
                }
            }
        }
        route.push_back(
            {"lip", {Center + .5, top + 4., Center + .5}, 0, -1.45f});
        for (double d : {144., 65., 8., 65., 144.})
            route.push_back(
                {"cliff",
                 {lip.x + d, std::min(512., lip.y + 4. + d * .25), lip.z + .5},
                 -bx::kPiHalf,
                 -.24f});
        if (std::getenv("SMOKE_CAVERN_DESCENT")) {
            route.clear();
            ready = true;
        }
        if (!walk.empty()) {
            for (size_t i = 0; i < walk.size(); i += 24)
                route.push_back({"descent", {}, 0, -.22f, true, int(i)});
            route.push_back(
                {"descent", {}, 0, .18f, true, int(walk.size() - 1)});
            const auto p = walk.back();
            for (bool enabled : {false, true, false})
                route.push_back(
                    {"toggle", {p.x + .5, p.y + 1.5, p.z + .5}, 0, 0, enabled});
            for (size_t i = walk.size() - 1; i >= 24; i -= 24) {
                auto a = walk[i], b = walk[i - 3];
                route.push_back({"return",
                                 {a.x + .5, a.y + 1.5, a.z + .5},
                                 std::atan2(float(b.x - a.x), float(b.z - a.z)),
                                 .2f,
                                 true});
            }
            auto a = walk[0];
            route.push_back(
                {"mouth", {a.x + .5, a.y + 1.5, a.z + .5}, 0, -.18f});
        }
        if (std::getenv("SMOKE_CAVERN_OCEAN")) {
            route.clear();
            ready = true;
        }
        for (double h : {400., 385.25, 385., 384.75, 340., 256., 128.,
                         surface.height(seaX, seaZ) + 2., 128., 256., 340.,
                         384.75, 385.25})
            route.push_back({"ocean", {seaX + .5, h, seaZ + .5}, 1.55f, -.22f});
    }

    void place(ChunkManager& chunks, WorldEditor& editor,
               LightSourceRegistry& lights) {
        if (ready) return;
        bool loaded = true;
        for (unsigned x : {Center / 16 - 1, Center / 16})
            for (unsigned z : {Center / 16 - 1, Center / 16})
                for (unsigned y = 0; y <= unsigned(top + 8) / 16; ++y)
                    if (!chunks.request({x, y, z})) loaded = false;
        for (int x = Center; x <= Center + gallery; x += 16)
            for (unsigned z : {Center / 16 - 1, Center / 16})
                if (!chunks.request({unsigned(x / 16), 0, z})) loaded = false;
        if (!loaded) return;
        std::vector<EditRequest> edits;
        for (int y = 0; y <= top + 8; ++y) {
            const int radius = y == 0 ? 1 : y >= 8 && y < 22 ? 9 : 3;
            for (int x = -radius; x < radius; ++x)
                for (int z = -radius; z < radius; ++z)
                    edits.push_back(
                        {{Center + x, y, Center + z}, EditMode::Replace, 0});
        }
        for (int x = 9; x < gallery; x++)
            for (int z = -2; z <= 2; z++)
                for (int y = 10; y <= 14; y++)
                    edits.push_back(
                        {{Center + x, y, Center + z}, EditMode::Replace, 0});
        LightSource distant;
        distant.owner = LightSource::Owner::Entity;
        distant.emission.color = {.35f, .65f, 1};
        distant.position = {Center + gallery - 2.5, 12.5, Center + .5};
        lights.add(distant);
        for (auto status : editor.apply(edits))
            if (status != EditStatus::Applied &&
                status != EditStatus::Unchanged)
                throw std::runtime_error("Cavern fixture edit failed");
        for (int y = 4; y < top; y += 16) {
            LightSource lamp;
            lamp.owner = LightSource::Owner::Entity;
            lamp.emission.radius = 13;
            lamp.emission.color = {1, .68f, .36f};
            lamp.position = {Center + .5, y + .5, Center + 1.5};
            lights.add(lamp);
        }
        ready = true;
    }
};
