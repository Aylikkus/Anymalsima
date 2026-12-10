#pragma once

#include <cstdint>

#include "world/enums.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

// One generation-field entry point for both world shapes.
//
// Torus delegates every continuous field to the exact periodic
// SoilGenerator::field/unit paths that produced existing saves; the generator
// version and field tuning stay untouched.
//
// SphereOctahedral evaluates continuous scalar fields from the shared unit
// sphere direction instead of atlas coordinates. A field is therefore C0
// across every outer edge and corner, and the poles have no independent seam.
// The normalized octahedral projection is not conformal: a sphere-smooth field
// can still have derivative creases in atlas coordinates across the inner
// equator and the octant boundaries. That is accepted for this projection
// version (docs/handoff/sphere-world.md).
//
// Per-cell random values may hash a canonical tile/region ID: those are
// discrete values, not continuous fields, and every signed image of a
// canonical cell must return the same value.
class SurfaceField {
   public:
    SurfaceField() = default;
    SurfaceField(const SurfaceTopology& topology, uint32_t seed,
                 uint32_t heightSeed, uint32_t humiditySeed,
                 uint32_t temperatureSeed, uint32_t featureSeed,
                 float minTemperatureC, float maxTemperatureC);

    static SurfaceField fromWorld(const World& world);

    bool enabled() const { return topology_.enabled() || topology_.isTorus(); }
    bool isSphere() const { return topology_.isSphere(); }
    const SurfaceTopology& topology() const { return topology_; }

    int atlasTiles() const { return topology_.tilesX(); }
    int periodX() const { return periodX_; }
    int periodZ() const { return periodZ_; }
    uint64_t seed() const { return seed_; }
    uint32_t featureSeed() const { return featureSeed_; }

    // Shared unit-sphere direction of a chart point. A Torus has no spherical
    // embedding, so this returns a zero direction and must not be used.
    sphere_octahedral::SphereDirection directionAt(double x, double z) const;
    // Signed latitude (sin of latitude) in [-1,1]; y of the sphere direction.
    double signedLatitudeAt(double x, double z) const;

    // Smooth scalar field in [0,1]. `scaleTiles` is the approximate spatial
    // scale in atlas tiles when the shape is a Torus. A sphere converts that
    // scale to a starting angular frequency N / (2*pi*scale).
    double value(double x, double z, int scaleTiles, uint32_t seed) const;
    // Smooth scalar field already expressed on the sphere direction, with a
    // caller-owned angular frequency. Torus callers should use value().
    double sphereValue(const sphere_octahedral::SphereDirection& direction,
                       double frequency, uint32_t seed) const;

    // Per-cell random in [0,1). Sphere hashes the canonical cell, so every
    // signed image agrees. Torus keeps the original world-coordinate hash.
    double unit(int64_t x, int64_t z, uint32_t seed) const;

    // Normalized macro elevation in [0,1] (sea level is 0.5).
    double elevation(const sphere_octahedral::SphereDirection& direction) const;
    double elevationAt(double x, double z) const;
    // Normalized annual-mean temperature in [0,1] and the mapped °C value.
    // Latitude comes from direction.y, so polar caps are cold all around the
    // sphere instead of following an atlas row.
    double temperatureNorm(
        const sphere_octahedral::SphereDirection& direction) const;
    double temperatureC(
        const sphere_octahedral::SphereDirection& direction) const;
    // Smooth base humidity in [0,1] before regional distance-to-water.
    double humidity(const sphere_octahedral::SphereDirection& direction) const;

    // Generated surface height of a sphere direction in world Y units,
    // including the shareable detail field. Kept here so region generation and
    // chunk sampling evaluate exactly the same surface.
    double surfaceY(const sphere_octahedral::SphereDirection& direction) const;
    double surfaceYAt(double x, double z) const;
    // Nominal radial height above sea level for a global sample.
    double radialOffsetAt(double x, double z) const;

   private:
    SurfaceTopology topology_{};
    uint32_t seed_ = 0;
    uint32_t heightSeed_ = 0;
    uint32_t humiditySeed_ = 0;
    uint32_t temperatureSeed_ = 0;
    uint32_t featureSeed_ = 0;
    float minTemperatureC_ = -40.f;
    float maxTemperatureC_ = 50.f;
    int periodX_ = 0;
    int periodZ_ = 0;
};
