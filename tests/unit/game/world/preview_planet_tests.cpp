#include <cmath>
#include <numbers>
#include <sstream>

#include "core/settings.hpp"
#include "test.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_planet.hpp"
#include "world/save/world_meta.hpp"

namespace {
using preview_planet::Camera;
using preview_planet::MapPoint;

// A narrow 640x480 window gives the creation atlas a 13/24-width panel.
// Use viewport pixel centres, as the widget does for SDL pointer events.
constexpr Rect Viewport{160, 0, 346, 480};
constexpr float HalfPi = std::numbers::pi_v<float> * .5f;

Vec2 pixelCenter(Vec2 p) {
    return {std::floor(p.x) + .5f, std::floor(p.y) + .5f};
}

}  // namespace

TEST(preview_planet_every_numbered_cell_is_visible) {
    for (const auto [width, depth] :
         {Vec2i{16, 32}, Vec2i{16, 16}, Vec2i{32, 16}}) {
        const auto wrap = WorldWrap::fromRegions(width, depth);
        std::ostringstream missed;
        for (int z = 0; z < depth; ++z) {
            int preferredTilt = 0;
            for (int x = 0; x < width; ++x) {
                const float u = (float(x) + .5f) / width;
                const float v = (float(z) + .5f) / depth;
                const auto point = preview_planet::surfacePoint(wrap, u, v);
                const float yaw = std::atan2(-point.x, point.z);
                const auto longitude = bx::rotateY(yaw);
                bool found = false;
                std::optional<MapPoint> lastHit;
                // Try the front hemisphere first for the exterior and both
                // directions past either pole for the far side of the passage.
                for (int offset = -1; offset < 65; ++offset) {
                    const int tilt = offset < 0 ? preferredTilt : offset - 32;
                    const auto pitch = bx::rotateX(HalfPi * tilt / 16);
                    const Camera camera{Viewport, bx::mul(pitch, longitude)};
                    const Vec2 pixel = pixelCenter(camera.project(point));
                    lastHit = camera.pick(pixel, wrap);
                    if (lastHit && int(lastHit->x) == x &&
                        int(lastHit->z) == z) {
                        preferredTilt = tilt;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    missed << "(" << x << "," << z << ")";
                    if (lastHit)
                        missed << " returned (" << lastHit->x << ","
                               << lastHit->z << ")";
                    missed << '\n';
                }
            }
        }
        if (!missed.str().empty())
            throw std::runtime_error("Unreachable " + std::to_string(width) +
                                     "x" + std::to_string(depth) + " cells:\n" +
                                     missed.str());
    }
}

TEST(preview_planet_texture_joins_and_open_centre) {
    const auto wrap = WorldWrap::fromRegions(16, 32);
    const auto& surface = preview_planet::mesh(wrap);
    constexpr size_t Row = 129;
    for (size_t i = 0; i < Row; ++i) {
        const auto& left = surface.vertices[i * Row];
        const auto& right = surface.vertices[i * Row + Row - 1];
        CHECK(left.u == 0.f && right.u == 1.f && left.v == right.v);
        CHECK(bx::isEqual(left.position, right.position, 0.f));
        CHECK(bx::isEqual(left.normal, right.normal, 0.f));
        const auto& first = surface.vertices[i];
        const auto& last = surface.vertices[surface.vertices.size() - Row + i];
        CHECK(first.v == 0.f && last.v == 1.f && first.u == last.u);
        CHECK(bx::isEqual(first.position, last.position, 0.f));
        CHECK(bx::isEqual(first.normal, last.normal, 0.f));
    }

    for (float pole : {-HalfPi, HalfPi}) {
        const Camera camera{Viewport, bx::rotateX(pole)};
        CHECK(!camera.pick(pixelCenter(camera.project({0, 0, 0})), wrap));
    }

    // Equatorial landmarks preserve the flat map's east/right and south/down
    // orientation. The same image cannot be picked as a torus with bounded Z.
    const Camera camera{Viewport};
    const auto west = camera.pick({315.5f, 224.5f}, wrap);
    const auto east = camera.pick({351.5f, 256.5f}, wrap);
    CHECK(west && east && west->x < east->x && west->z < east->z);
    CHECK(!camera.pick({315.5f, 224.5f}, WorldWrap::fromRegions(16)));
}

TEST(preview_planet_trackball_crosses_either_pole) {
    for (float direction : {-1.f, 1.f}) {
        const Vec2 from{333, 240 - direction * 103};
        const Vec2 to{333, 240 + direction * 103};
        const auto orientation = preview_planet::turn(
            Viewport, from, to, bx::Quaternion{bx::InitIdentity});
        const auto pole = bx::mul(bx::Vec3{0, direction, 0}, orientation);
        CHECK(pole.z > .99f);
    }
}

TEST(preview_planet_preference_defaults_and_round_trips) {
    Settings legacy;
    legacy.deserialize(Json{{"language", "en_US"}});
    CHECK(legacy.worldOverview() == WorldOverview::Planet);

    Settings settings;
    settings.deserialize(Json{{"extra", {{"terrainDetail", 1}}}});
    CHECK(settings.worldOverview() == WorldOverview::Planet);
    settings.setWorldOverview(WorldOverview::FlatMap);
    Settings restored;
    restored.deserialize(settings.serialize());
    CHECK(restored.worldOverview() == WorldOverview::FlatMap);
    restored.setWorldOverview(WorldOverview::Planet);
    CHECK(restored.worldOverview() == WorldOverview::Planet);
}

TEST(preview_planet_and_flat_map_pin_matching_seam_tiles) {
    constexpr int Width = 512;
    constexpr int Depth = 256;
    const auto wrap = WorldWrap::fromRegions(Width, Depth);

    // Centre a camera on the target longitude. Looking from either pole with
    // a small roll exposes the seam rows on physical viewport pixels.
    const auto aim = [&](int x, int z) -> std::optional<MapPoint> {
        const auto onSurface = preview_planet::surfacePoint(
            wrap, (float(x) + .5f) / Width, (float(z) + .5f) / Depth);
        const auto yaw = bx::rotateY(std::atan2(-onSurface.x, onSurface.z));
        const float side = z == 0 ? 1.f : -1.f;
        for (int tilt = 6; tilt <= 32; ++tilt) {
            const auto pitch = bx::rotateX(side * HalfPi * tilt / 16);
            for (int roll = -3; roll <= 3; ++roll) {
                const auto orientation =
                    bx::mul(bx::rotateZ(.02f * roll), bx::mul(pitch, yaw));
                const Camera camera{Viewport, orientation};
                const auto point = pixelCenter(camera.project(onSurface));
                for (int dz = -2; dz <= 2; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const auto hit =
                            camera.pick({point.x + dx, point.y + dz}, wrap);
                        if (hit && int(hit->x) == x && int(hit->z) == z)
                            return hit;
                    }
                }
            }
        }
        return std::nullopt;
    };
    const auto click = [](PreviewNavigation& nav, Vec2 point) {
        PreviewAction action;
        CHECK(nav.pointerDown(point.x, point.y, PreviewNavigation::LeftButton));
        CHECK(nav.pointerUp(point.x, point.y, PreviewNavigation::LeftButton,
                            &action));
        return action;
    };
    for (int x : {0, Width - 1}) {
        for (int z : {0, Depth - 1}) {
            const auto hit = aim(x, z);
            CHECK(hit);
            const Vec2u expected{uint32_t(x == 0 ? 0 : wrap.tiles - 1),
                                 uint32_t(z == 0 ? 0 : wrap.depth - 1)};
            for (bool planet : {true, false}) {
                PreviewNavigation nav;
                nav.reset(Width, Depth, wrap);
                nav.setViewport(Viewport, 1.f);
                nav.setInteractive(true);
                if (planet) {
                    CHECK(nav.openRegional(hit->x, hit->z) ==
                          PreviewAction::EnteredRegional);
                } else {
                    const auto where =
                        nav.worldTransform().toScreen(hit->x, hit->z);
                    CHECK(click(nav, where) == PreviewAction::EnteredRegional);
                }
                const double scale = WorldWrap::RegionSize;
                const auto regionPixel = nav.regionTransform().toScreen(
                    (expected.x + .5) / scale, (expected.y + .5) / scale);
                CHECK(click(nav, pixelCenter(regionPixel)) ==
                      PreviewAction::EnteredSite);
                const auto tilePixel = nav.tileTransform().toScreen(
                    expected.x + .5, expected.y + .5);
                CHECK(click(nav, pixelCenter(tilePixel)) ==
                      PreviewAction::PlacedPin);
                const auto tile = nav.pinTile();
                CHECK(tile == Vec2i(int(expected.x), int(expected.y)));
                if (planet) {
                    for (int dz = 0; dz < WorldWrap::RegionSize; ++dz) {
                        for (int dx = 0; dx < WorldWrap::RegionSize; ++dx) {
                            const Vec2i column{x * WorldWrap::RegionSize + dx,
                                               z * WorldWrap::RegionSize + dz};
                            const auto point =
                                pixelCenter(nav.tileTransform().toScreen(
                                    column.x + .5, column.y + .5));
                            CHECK(nav.tileAt(point.x, point.y) == column);
                        }
                    }
                }
                WorldMeta meta;
                meta.width = Width;
                meta.height = Depth;
                meta.setStartTile({uint32_t(tile.x), uint32_t(tile.y)});
                WorldMeta restored;
                restored.deserialize(meta.serialize());
                CHECK(restored.startColumn() == expected);
            }
        }
    }
}

TEST(preview_planet_aspect_preserves_passage_scale) {
    using namespace preview_planet;
    const auto wide = WorldWrap::fromRegions(32, 16);
    const auto square = WorldWrap::fromRegions(16, 16);
    const auto tall = WorldWrap::fromRegions(16, 32);
    CHECK(shape(wide).waistRadius > shape(square).waistRadius);
    CHECK(shape(square).waistRadius > shape(tall).waistRadius);
    CHECK(shape(tall).halfHeight > shape(square).halfHeight);
    CHECK(shape(square).halfHeight > shape(wide).halfHeight);
    for (const auto wrap : {wide, square, tall}) {
        float smallest = 1.f;
        float largest = 0.f;
        auto previous = surfacePoint(wrap, .1f, 0.f);
        for (int row = 1; row <= 128; ++row) {
            const auto point = surfacePoint(wrap, .1f, float(row) / 128);
            const float step = bx::length(bx::sub(point, previous));
            smallest = std::min(smallest, step);
            largest = std::max(largest, step);
            previous = point;
        }
        CHECK(largest / smallest < 1.60f);
    }
}

TEST(preview_planet_zoom_picking_and_orbit_clearance) {
    using namespace preview_planet;
    const auto wrap = WorldWrap::fromRegions(16, 16);
    const auto point = surfacePoint(wrap, .54f, .51f);
    Camera base{Viewport};
    const auto hit = base.pick(base.project(point), wrap);
    CHECK(hit);
    for (float wheel : {-12.f, 1.f, 12.f}) {
        Camera zoomed{Viewport};
        zoomed.zoom = zoomBy(1.f, wheel);
        const auto next = zoomed.pick(zoomed.project(point), wrap);
        CHECK(next && std::abs(next->x - hit->x) < .001);
        CHECK(next && std::abs(next->z - hit->z) < .001);
    }
    base.bodies[0] = {
        {point.x * 2, point.y * 2, 2 * point.z - Camera::Distance}, .08f};
    CHECK(base.pick(base.project(point), wrap));  // behind the point
    base.bodies[0] = {bx::mul(bx::add(point, {0, 0, Camera::Distance}), .5f),
                      .08f};
    CHECK(!base.pick(base.project(point), wrap));  // in front of the point

    for (const auto ratio : {WorldWrap::fromRegions(32, 16), wrap,
                             WorldWrap::fromRegions(16, 32)}) {
        const auto geometry = shape(ratio);
        for (int sample = 0; sample < 128; ++sample) {
            const double turn = double(sample) / 128;
            const auto sun = orbitBody(geometry, turn);
            const auto moon = orbitBody(geometry, turn + .5);
            CHECK(bx::isEqual(sun, orbitBody(geometry, turn + 1.0), 1e-6f));
            CHECK(bx::length(bx::sub(sun, moon)) > SunRadius + MoonRadius);
            for (const auto p : {sun, moon}) {
                const float radial = std::hypot(p.x, p.z);
                const float section = std::hypot(
                    (radial - geometry.majorRadius()) / geometry.tubeRadius(),
                    p.y / geometry.halfHeight);
                CHECK(section > 1.25f);
            }
        }
    }
}
