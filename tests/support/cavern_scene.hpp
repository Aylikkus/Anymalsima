#pragma once

#include <bx/math.h>

#include <cmath>
#include <fstream>
#include <iomanip>

#include "world/climate/solar.hpp"
#include "world/editing/world_editor.hpp"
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
    };
    std::vector<Stop> route;
    std::ofstream log;
    int top = 0;
    bool ready = false;
    double time = 0;
    double travelY = 0;

    bool move(Camera& camera, int phase) {
        const auto& stop = route.at(phase);
        camera.position = stop.eye;
        camera.yaw = stop.yaw;
        camera.pitch = stop.pitch;
        camera.distance = 0;
        camera.nearPlane = .08f;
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
            if (r.coord.x >= 47 && r.coord.x <= 51) continue;
            r.land = LandType::WATER;
            r.land_height_m = 280;
            r.height = (280 - 256) / 256.f;
        }
    }

    void build(const std::string& output, SurfaceSampler& surface,
               TilePos lip) {
        log.open(output + ".csv");
        log << "phase,frame,scene,seed,shape,terrain,lights,time,x,y,z,yaw,"
               "pitch,detail,underwater,gaps\n";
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
        if (std::getenv("SMOKE_CAVERN_OCEAN")) {
            route.clear();
            ready = true;
        }
        for (double h : {400., 385.25, 385., 384.75, 340.,
                         surface.height(Sea, Center) + 2., 384.75, 385.25})
            route.push_back(
                {"ocean", {Sea + .5, h, Center + .5}, 1.55f, -.22f});
    }

    void place(ChunkManager& chunks, WorldEditor& editor,
               LightSourceRegistry& lights) {
        if (ready) return;
        bool loaded = true;
        for (unsigned x : {Center / 16 - 1, Center / 16})
            for (unsigned z : {Center / 16 - 1, Center / 16})
                for (unsigned y = 0; y <= unsigned(top + 8) / 16; ++y)
                    if (!chunks.request({x, y, z})) loaded = false;
        if (!loaded) return;
        std::vector<EditRequest> edits;
        for (int y = 0; y <= top + 8; ++y) {
            const int radius = y == 0 ? 1 : y >= 8 && y < 22 ? 9 : 3;
            for (int x = -radius; x < radius; ++x)
                for (int z = -radius; z < radius; ++z)
                    edits.push_back(
                        {{Center + x, y, Center + z}, EditMode::Replace, 0});
        }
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
