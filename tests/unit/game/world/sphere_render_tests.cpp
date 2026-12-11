#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "render/renderer_api.hpp"
#include "test.hpp"
#include "world/chunk/chunk_coord.hpp"
#include "world/lighting/light_sources.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/sky/sky_sun_presentation.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/topology/surface_topology.hpp"

// Oriented drawing frames for the octahedral sphere
// (docs/handoff/sphere-world.md, step 6). These are CPU-only: they cover the
// image transform, chunk-image enumeration and the LOD view clamp that keeps
// distant selection inside one atlas period.
namespace {

std::array<float, 4> apply(const std::array<float, 16>& m, float x, float y,
                           float z) {
    return {m[0] * x + m[4] * y + m[8] * z + m[12],
            m[1] * x + m[5] * y + m[9] * z + m[13],
            m[2] * x + m[6] * y + m[10] * z + m[14], 1};
}

bool near(float a, float b) { return std::abs(a - b) < 1e-4f; }

uint64_t chunkKey(unsigned x, unsigned z) {
    return uint64_t(x) << 32 | uint64_t(z);
}

}  // namespace

TEST(sphere_render_image_transform_rotates_about_vertical_centre) {
    const Vec3d eye{5, 2, 7};
    // Identity: local (0,0,0) sits at the signed origin relative to the eye.
    const auto identity = imageRelativeTransform(eye, 10, 1, 20, false, 16, 16);
    const auto i0 = apply(identity, 0, 0, 0);
    CHECK(near(i0[0], 5));
    CHECK(near(i0[1], -1));
    CHECK(near(i0[2], 13));
    // Rotate180: local (0,0,0) moves to the image's far corner, and local
    // (16,0,16) to its signed origin. Y never rotates.
    const auto rotated = imageRelativeTransform(eye, 10, 1, 20, true, 16, 16);
    const auto r0 = apply(rotated, 0, 0, 0);
    CHECK(near(r0[0], 21));
    CHECK(near(r0[1], -1));
    CHECK(near(r0[2], 29));
    const auto r1 = apply(rotated, 16, 0, 16);
    CHECK(near(r1[0], 5));
    CHECK(near(r1[1], -1));
    CHECK(near(r1[2], 13));
    // The centre stays fixed; the signed square has the same bounds.
    const auto centre = apply(rotated, 8, 0, 8);
    CHECK(near(centre[0], 13));
    CHECK(near(centre[2], 21));
}

TEST(sphere_render_patch_images_use_signed_rotation) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(256);
    // Focus just past the atlas origin. The nearest image of patch (0,0,64)
    // is the rotated copy in block (0,-1), just south-west of the focus.
    const PatchImage image = topology.nearestPatchImage(0, 0, 64, 257, 5);
    EQUAL(image.canonicalX, 0, "canonical patch x");
    EQUAL(image.canonicalZ, 0, "canonical patch z");
    EQUAL(image.size, 64, "patch size");
    EQUAL(image.unwrappedX, 192, "signed rotated origin x");
    EQUAL(image.unwrappedZ, -64, "signed rotated origin z");
    EQUAL(int(image.turn), int(SurfaceTurn::Rotate180), "rotated image");

    // The continuous image transform maps patch-local corners to the signed
    // square, with the 180-degree turn.
    const auto transform = image.transform();
    const auto low = transform.point(0, 0);
    CHECK(std::abs(low.x - 256.0) < 1e-9);
    CHECK(std::abs(low.z - 0.0) < 1e-9);
    const auto high = transform.point(64, 64);
    CHECK(std::abs(high.x - 192.0) < 1e-9);
    CHECK(std::abs(high.z + 64.0) < 1e-9);

    // Away from a seam the same canonical patch stays identity at its
    // canonical origin.
    const PatchImage identity = topology.nearestPatchImage(0, 0, 64, 30, 30);
    EQUAL(identity.unwrappedX, 0, "identity origin x");
    EQUAL(identity.unwrappedZ, 0, "identity origin z");
    EQUAL(int(identity.turn), int(SurfaceTurn::Identity), "identity image");
}

TEST(sphere_render_chunk_images_keep_required_duplicates) {
    // Eight chunks per side. The query crosses the western side midpoint, so
    // canonical chunk (0,3) is required both at signed (0,3) identity and at
    // signed (-1,4) rotated.
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    const auto images = topology.chunkImages(-1, 3, 2, 5);
    std::map<uint64_t, std::set<std::pair<int, int>>> signedByCanonical;
    std::set<std::pair<int, int>> signedSet;
    for (const auto& image : images) {
        const std::pair<int, int> signedImage{image.unwrapped.x,
                                              image.unwrapped.z};
        CHECK(signedSet.insert(signedImage).second);
        signedByCanonical[chunkKey(image.canonical.x, image.canonical.z)]
            .insert(signedImage);
    }
    const auto found = signedByCanonical.find(chunkKey(0, 3));
    CHECK(found != signedByCanonical.end());
    CHECK(found->second.contains({0, 3}));
    CHECK(found->second.contains({-1, 4}));
    const auto rotated =
        std::find_if(images.begin(), images.end(), [](const ChunkImage& image) {
            return image.unwrapped.x == -1 && image.unwrapped.z == 4;
        });
    CHECK(rotated != images.end());
    CHECK(rotated->turn == SurfaceTurn::Rotate180);
    EQUAL(rotated->canonical.x, 0u, "rotated canonical chunk x");
    EQUAL(rotated->canonical.z, 3u, "rotated canonical chunk z");
}

TEST(sphere_render_patch_images_keep_required_side_midpoint_images) {
    // The west side midpoint is (0, N/2). A small window there needs both
    // distinct signed images of canonical patch (0,0,64): the identity image
    // east of the seam and the rotated image west of it.
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    const auto images = topology.patchImages(0, 0, 64, -1.0, 63.0, 1.0, 65.0);
    EQUAL(images.size(), size_t(2), "both required images");
    bool identity = false, rotated = false;
    for (const auto& image : images) {
        EQUAL(image.canonicalX, 0, "shared canonical patch x");
        EQUAL(image.canonicalZ, 0, "shared canonical patch z");
        if (image.turn == SurfaceTurn::Identity && image.unwrappedX == 0 &&
            image.unwrappedZ == 0)
            identity = true;
        if (image.turn == SurfaceTurn::Rotate180 && image.unwrappedX == -64 &&
            image.unwrappedZ == 64)
            rotated = true;
        // A Rotate180 image occupies the same signed square size.
        const auto low = image.transform().point(0, 0);
        const auto high = image.transform().point(64, 64);
        CHECK(std::abs(std::abs(high.x - low.x) - 64.0) < 1e-9);
        CHECK(std::abs(std::abs(high.z - low.z) - 64.0) < 1e-9);
    }
    CHECK(identity);
    CHECK(rotated);
}

TEST(sphere_render_image_frame_maps_rotated_world_to_canonical) {
    // Canonical chunk (0,3) drawn as the rotated image at signed (-1,4).
    // The material shader maps an unwrapped world point through K - p, so
    // canonical positions (and their texture/normal fields) are identical
    // on both sides of the side midpoint.
    const auto k = imageFrameK(0, 48, -16, 64, 16, 16);
    CHECK(near(k[0], 0));
    CHECK(near(k[1], 128));
    // Unwrapped (-3, 75) is canonical (3, 53): chunk-local (3,5).
    CHECK(near(float(k[0] - (-3.0)), 3));
    CHECK(near(float(k[1] - 75.0), 53));
    // The identity image uses the unwrapped position directly (its frame is
    // disabled, so the shader never applies K).
    const auto identity = imageFrameK(0, 48, 0, 48, 16, 16);
    CHECK(near(identity[0], 16));
    CHECK(near(identity[1], 112));
}

TEST(sphere_render_nearest_point_image_reflects_local_offset) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    // Canonical point (0.5, 64.5) near the western side midpoint. The east
    // identity image is at focus, the west rotated image sits one tile west
    // with the fractional offset reflected.
    const PointImage identity = topology.nearestPointImage(0.5, 64.5, 1, 64);
    EQUAL(int(identity.turn), int(SurfaceTurn::Identity), "identity turn");
    CHECK(std::abs(identity.x - 0.5) < 1e-9);
    CHECK(std::abs(identity.z - 64.5) < 1e-9);
    const PointImage rotated = topology.nearestPointImage(0.5, 64.5, -1, 64);
    EQUAL(int(rotated.turn), int(SurfaceTurn::Rotate180), "rotated turn");
    CHECK(std::abs(rotated.x - (-0.5)) < 1e-9);
    CHECK(std::abs(rotated.z - 63.5) < 1e-9);
}

TEST(sphere_render_point_images_keep_side_midpoint_pair) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    const auto images = topology.pointImages(0.5, 64.5, -1.0, 63.0, 1.0, 65.0);
    EQUAL(images.size(), size_t(2), "identity and rotated images");
    bool identity = false, rotated = false;
    for (const auto& image : images) {
        if (image.turn == SurfaceTurn::Identity && image.x == 0.5 &&
            image.z == 64.5)
            identity = true;
        if (image.turn == SurfaceTurn::Rotate180 && image.x == -0.5 &&
            image.z == 63.5)
            rotated = true;
    }
    CHECK(identity);
    CHECK(rotated);
}

TEST(sphere_render_sun_frame_radial_component_is_local_daylight) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    const sphere_octahedral::SphereDirection sun = [] {
        const double x = 0.3, y = 0.4, z = 0.5;
        const double l = std::sqrt(x * x + y * y + z * z);
        return sphere_octahedral::SphereDirection{x / l, y / l, z / l};
    }();
    // Several interior points, both hemispheres and near the inner equator.
    for (const auto& [x, z] : {std::pair<double, double>{64, 64},
                               {20.5, 30.5},
                               {100.5, 40.5},
                               {10.5, 118.5}}) {
        const auto frame = topology.sunInAtlasFrame(sun, x, z);
        const auto n = topology.directionAt(x, z);
        const double radial = sun.x * n.x + sun.y * n.y + sun.z * n.z;
        CHECK(std::abs(frame.y - radial) < 1e-6);
        const double length = std::sqrt(frame.x * frame.x + frame.y * frame.y +
                                        frame.z * frame.z);
        CHECK(std::abs(length - 1.0) < 1e-6);
    }
}

TEST(sphere_render_sun_frame_at_north_pole_is_global) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    sphere_octahedral::SphereDirection sun{0.2, 0.7, -0.3};
    const double length =
        std::sqrt(sun.x * sun.x + sun.y * sun.y + sun.z * sun.z);
    sun = {sun.x / length, sun.y / length, sun.z / length};
    const auto frame = topology.sunInAtlasFrame(sun, 64.0, 64.0);
    // The atlas centre maps to +Y; the tangent frame is the atlas frame.
    CHECK(std::abs(frame.y - sun.y) < 1e-6);
    CHECK(std::abs(frame.x - sun.x) < 1e-6);
    CHECK(std::abs(frame.z - sun.z) < 1e-6);
}

TEST(sphere_render_foliage_sun_is_stable_across_an_image_turn) {
    // Flora and tree instances carry their normals in the drawn image frame
    // (foliage.vert yaw includes the image turn). Their per-instance sun is
    // the canonical atlas sun turned the same way, so both images of one
    // canopy produce the canonical chunk shading instead of the camera-
    // centred local sun that used to ease after a seam rebase.
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    sphere_octahedral::SphereDirection sun{0.3, 0.4, 0.5};
    const double length =
        std::sqrt(sun.x * sun.x + sun.y * sun.y + sun.z * sun.z);
    sun = {sun.x / length, sun.y / length, sun.z / length};
    const double anchorX = 0.5, anchorZ = 64.5;
    const auto chunkSun = topology.sunInAtlasFrame(sun, anchorX, anchorZ);
    const sphere_octahedral::SphereDirection canonicalNormal{0.3, 0.8, -0.5};
    const auto dot = [](const auto& a, const auto& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };
    const double expected = dot(canonicalNormal, chunkSun);
    const auto images =
        topology.pointImages(anchorX, anchorZ, -1.0, 63.0, 1.0, 65.0);
    EQUAL(images.size(), size_t(2), "identity and rotated images");
    for (const auto& image : images) {
        const auto canonical = topology.canonicalPoint(image.x, image.z);
        CHECK(std::abs(canonical.x - anchorX) < 1e-9);
        CHECK(std::abs(canonical.z - anchorZ) < 1e-9);
        auto local = topology.sunInAtlasFrame(sun, canonical.x, canonical.z);
        sphere_octahedral::SphereDirection normal = canonicalNormal;
        if (image.turn == SurfaceTurn::Rotate180) {
            local = {-local.x, local.y, -local.z};
            normal = {-normal.x, normal.y, -normal.z};
        }
        CHECK(std::abs(dot(normal, local) - expected) < 1e-6);
    }
}

TEST(sphere_render_sky_sun_rebase_keeps_the_screen_position) {
    SkySunPresentation sun;
    sun.set({0.3, 0.4, 0.5});
    CHECK(sun.valid());
    const auto before = sun.value();
    const float yaw = 0.7f;
    const auto forward = [](float value) {
        return std::array<float, 3>{std::sin(value), 0.f, std::cos(value)};
    };
    const auto dot = [](const std::array<float, 3>& a,
                        const std::array<float, 4>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const float beforeDot = dot(forward(yaw), before);
    sun.turn180();
    constexpr float pi = 3.14159265358979323846f;
    const float afterDot = dot(forward(yaw + pi), sun.value());
    CHECK(std::abs(beforeDot - afterDot) < 1e-5f);
    CHECK(std::abs(before[1] - sun.value()[1]) < 1e-6f);
}

TEST(sphere_render_sky_sun_eases_toward_the_local_target) {
    SkySunPresentation sun;
    sun.set({1, 0, 0});
    const sphere_octahedral::SphereDirection target{0, 1, 0};
    sun.update(target, 0.f);
    CHECK(near(sun.value()[0], 1.f));
    // A single large step stays close: the sun glides instead of snapping.
    sun.update(target, .25f);
    CHECK(sun.value()[0] > .8f);
    for (int i = 0; i < 200; ++i) sun.update(target, .25f);
    // Float components stop changing once the remaining angle is below their
    // precision; this is visually settled.
    CHECK(sun.value()[0] < 1e-3f);
    CHECK(near(sun.value()[1], 1.f));
}

TEST(sphere_render_far_light_images_keep_side_midpoint_pair) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    LightSourceRegistry registry;
    LightSource source;
    source.position = {0.5, 64.0, 64.5};
    source.emission.radius = 64;
    registry.add(source);
    // The eye is west of the side midpoint, in the rotated block (-1,0).
    const auto views =
        visibleFarLights(registry, {-20.0, 64.0, 64.5}, 40.0, topology);
    EQUAL(views.size(), size_t(2), "identity and rotated light images");
    bool identity = false, rotated = false;
    for (const auto& view : views) {
        if (std::abs(view.position[0] - 0.5) < 1e-9 &&
            std::abs(view.position[2] - 64.5) < 1e-9)
            identity = true;
        if (std::abs(view.position[0] - (-0.5)) < 1e-9 &&
            std::abs(view.position[2] - 63.5) < 1e-9)
            rotated = true;
    }
    CHECK(identity);
    CHECK(rotated);
}

TEST(sphere_render_lod_view_limit_fits_one_atlas_copy) {
    // The default 512-region atlas needs no clamp at High detail.
    EQUAL(TerrainLod::sphereViewLimit(512 * 128, 8192.f), 8192.f,
          "default atlas keeps the full view");
    // A small atlas clamps the range until the root ring fits.
    const int period = 8192;
    const float limit = TerrainLod::sphereViewLimit(period, 8192.f);
    EQUAL(limit, 2048.f, "small atlas view clamp");
    CHECK(TerrainLod::wrapsExactly(period, limit));
    // Too small for even one root: distant terrain is disabled rather than
    // bounded by a wall.
    EQUAL(TerrainLod::sphereViewLimit(4096, 8192.f), 0.f,
          "atlas smaller than a root");
}
