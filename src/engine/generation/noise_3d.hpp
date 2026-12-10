#pragma once

#include <cmath>
#include <cstdint>

#include "core/geometry.hpp"

// Deterministic smooth scalar noise over 3D space, used for sphere-surface
// fields. Sampling a unit direction gives a field that is continuous over the
// whole sphere, including both poles: no atlas seam or periodic lattice is
// involved. The implementation is CPU-only, allocation-free and reproducible
// across machines (integer hashing, no floating-point global state).
//
// Value noise is C1 inside each lattice cell and C0 across cell boundaries;
// fBm keeps that property. That is enough for terrain and climate fields. The
// octahedral atlas still introduces derivative creases at its fold lines even
// for a smooth direction field; see docs/handoff/sphere-world.md section 3.
namespace generation {

class Noise3D {
   public:
    explicit Noise3D(uint32_t seed = 0) : seed_(seed) {}

    // Smooth value noise in [0,1].
    double value(double x, double y, double z) const {
        const int64_t ix = floorToInt(x);
        const int64_t iy = floorToInt(y);
        const int64_t iz = floorToInt(z);
        const double tx = fade(x - double(ix));
        const double ty = fade(y - double(iy));
        const double tz = fade(z - double(iz));
        const double c000 = cell(ix, iy, iz);
        const double c100 = cell(ix + 1, iy, iz);
        const double c010 = cell(ix, iy + 1, iz);
        const double c110 = cell(ix + 1, iy + 1, iz);
        const double c001 = cell(ix, iy, iz + 1);
        const double c101 = cell(ix + 1, iy, iz + 1);
        const double c011 = cell(ix, iy + 1, iz + 1);
        const double c111 = cell(ix + 1, iy + 1, iz + 1);
        const double lower =
            lerp(lerp(c000, c100, tx), lerp(c010, c110, tx), ty);
        const double upper =
            lerp(lerp(c001, c101, tx), lerp(c011, c111, tx), ty);
        return lerp(lower, upper, tz);
    }

    double value(const Vec3d& point) const {
        return value(point.x, point.y, point.z);
    }

    // Fractal sum over a direction/point. `frequency` scales the first octave;
    // each subsequent octave doubles it and halves its weight. The result stays
    // in [0,1] because every octave does.
    double fbm(const Vec3d& point, double frequency, int octaves = 5,
               double gain = 0.5, double lacunarity = 2.0) const {
        double total = 0;
        double weight = 1;
        double normalisation = 0;
        double scale = frequency;
        for (int i = 0; i < octaves; ++i) {
            total += weight *
                     value(point.x * scale, point.y * scale, point.z * scale);
            normalisation += weight;
            weight *= gain;
            scale *= lacunarity;
        }
        return normalisation > 0 ? total / normalisation : 0;
    }

   private:
    static int64_t floorToInt(double value) {
        return int64_t(std::floor(value));
    }

    static double fade(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }

    static double lerp(double a, double b, double t) { return a + (b - a) * t; }

    uint64_t hash(int64_t x, int64_t y, int64_t z) const {
        uint64_t h = uint64_t(x) * 0x9e3779b97f4a7c15ULL;
        h ^= uint64_t(y) * 0xc2b2ae3d27d4eb4fULL;
        h ^= uint64_t(z) * 0x165667b19e3779f9ULL;
        h ^= seed_ * 0x27d4eb2f165667c5ULL;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        return h;
    }

    double cell(int64_t x, int64_t y, int64_t z) const {
        return double(hash(x, y, z) >> 11) * 0x1.0p-53;
    }

    uint32_t seed_ = 0;
};

}  // namespace generation
