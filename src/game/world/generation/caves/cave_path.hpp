#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Shared corridor path builder. The exact column sampler and the distant
// simplified cave LOD both trace the same winding/coil route from one
// deterministic input, so the far mass stays inside/overlapping the near
// voxel corridor.
namespace caves::path {

inline constexpr double Pi = 3.14159265358979323846;
inline constexpr double TwoPi = 2.0 * Pi;
inline constexpr uint64_t MixIncrement = 0x9e3779b97f4a7c15ULL;
// Keep these in sync with cave_sampler.hpp's tuning values.
inline constexpr int PassageHeight = 4;
inline constexpr double MaxFloorGrade = .40;

inline uint64_t mix64(uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

inline double unitHash(uint64_t seed, uint64_t a, uint64_t b = 0,
                       uint64_t c = 0, uint64_t d = 0) {
    uint64_t h = mix64(seed + MixIncrement);
    h = mix64(h ^ (a + 0x9e3779b97f4a7c15ULL));
    h = mix64(h ^ (b + 0x3c6ef372fe94f82bULL));
    h = mix64(h ^ (c + 0xdaa66d2c7ddef4a1ULL));
    h = mix64(h ^ (d + 0x78dde6e4b7d10997ULL));
    return double(h >> 11) * 0x1.0p-53;
}

inline double lerp(double a, double b, double t) { return a + (b - a) * t; }

struct PathVertex {
    double x = 0;
    double z = 0;
    double floor = 0;
    double halfWidth = 1;
    int baseHeight = PassageHeight;
};

struct PathInput {
    double startX = 0;
    double startZ = 0;
    int startFloor = 0;
    double endX = 0;
    double endZ = 0;
    int endFloor = 0;
    double baseHalfWidth = 1;
    double widthVariation = .14;
    int baseHeight = PassageHeight;
    uint32_t seed = 0;
    double maxOffset = 44.0;
};

inline std::vector<PathVertex> build(const PathInput& input) {
    const double dx = input.endX - input.startX;
    const double dz = input.endZ - input.startZ;
    double horizontal = std::hypot(dx, dz);
    double axisX = 0, axisZ = 0;
    if (horizontal > 1e-6) {
        axisX = dx / horizontal;
        axisZ = dz / horizontal;
    } else {
        const double angle = unitHash(input.seed, 0x501, 0x77) * TwoPi;
        axisX = std::cos(angle);
        axisZ = std::sin(angle);
    }
    const double perpX = -axisZ;
    const double perpZ = axisX;
    const double drop = std::abs(double(input.endFloor - input.startFloor));
    const double required = std::max(horizontal, drop / MaxFloorGrade + 3.0);
    const bool coil = horizontal < drop / MaxFloorGrade;

    const double coilRadius =
        std::min(input.maxOffset, 28.0 + unitHash(input.seed, 0x502) * 16.0);
    const double windingAmplitude =
        std::min(7.5, std::max(1.5, horizontal * .08));
    const int bends = 1 + int(input.seed % 2);
    const double phase = unitHash(input.seed, 0x503) * TwoPi;

    const auto evalCurve = [&](double t, int loops, double& outX,
                               double& outZ) {
        if (!coil) {
            const double envelope = std::sin(Pi * t);
            const double lateral =
                windingAmplitude * std::sin(TwoPi * bends * t) * envelope;
            outX = input.startX + dx * t + perpX * lateral;
            outZ = input.startZ + dz * t + perpZ * lateral;
            return;
        }
        const double envelope = std::sin(Pi * t);
        const double angle = TwoPi * double(loops) * t;
        const double offsetX =
            coilRadius * envelope *
            (perpX * std::cos(angle) + axisX * std::sin(angle));
        const double offsetZ =
            coilRadius * envelope *
            (perpZ * std::cos(angle) + axisZ * std::sin(angle));
        outX = input.startX + dx * t + offsetX;
        outZ = input.startZ + dz * t + offsetZ;
    };

    int loops = 1;
    if (coil) {
        loops = std::max(
            1, int(std::ceil(required / std::max(1.0, 3.2 * coilRadius))));
    }
    const int sampleCount = std::clamp(int(required * 5.0) + 256, 256, 3072);
    std::vector<double> denseX(size_t(sampleCount) + 1);
    std::vector<double> denseZ(size_t(sampleCount) + 1);
    std::vector<double> cumulative(size_t(sampleCount) + 1, 0.0);
    double length = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        denseX[0] = input.startX;
        denseZ[0] = input.startZ;
        cumulative[0] = 0;
        length = 0;
        double previousX = input.startX;
        double previousZ = input.startZ;
        for (int i = 1; i <= sampleCount; ++i) {
            const double t = double(i) / double(sampleCount);
            evalCurve(t, loops, denseX[size_t(i)], denseZ[size_t(i)]);
            const double step = std::hypot(denseX[size_t(i)] - previousX,
                                           denseZ[size_t(i)] - previousZ);
            length += step;
            cumulative[size_t(i)] = length;
            previousX = denseX[size_t(i)];
            previousZ = denseZ[size_t(i)];
        }
        denseX[0] = input.startX;
        denseZ[0] = input.startZ;
        denseX[size_t(sampleCount)] = input.endX;
        denseZ[size_t(sampleCount)] = input.endZ;
        if (!coil || length >= required * 1.02) break;
        ++loops;
    }
    if (!(length > 1e-6)) {
        PathVertex vertex;
        vertex.x = input.startX;
        vertex.z = input.startZ;
        vertex.floor = double(input.startFloor);
        vertex.halfWidth = input.baseHalfWidth;
        vertex.baseHeight = input.baseHeight;
        return {vertex, vertex};
    }

    const int vertices = std::max(2, int(std::ceil(length / 1.0)) + 1);
    std::vector<PathVertex> result;
    result.reserve(size_t(vertices));
    size_t cursor = 0;
    for (int i = 0; i < vertices; ++i) {
        const double distance = (i == vertices - 1)
                                    ? length
                                    : length * double(i) / double(vertices - 1);
        while (cursor + 1 < size_t(sampleCount) &&
               cumulative[cursor + 1] < distance)
            ++cursor;
        const double segStart = cumulative[cursor];
        const double segEnd = cumulative[cursor + 1];
        const double t =
            segEnd > segStart
                ? std::clamp((distance - segStart) / (segEnd - segStart), 0.0,
                             1.0)
                : 0.0;
        PathVertex vertex;
        vertex.x = lerp(denseX[cursor], denseX[cursor + 1], t);
        vertex.z = lerp(denseZ[cursor], denseZ[cursor + 1], t);
        vertex.floor = lerp(double(input.startFloor), double(input.endFloor),
                            distance / length);
        const double wobble =
            std::sin(phase + distance * (.14 + .08 * input.widthVariation));
        vertex.halfWidth =
            input.baseHalfWidth * (1.0 + input.widthVariation * wobble);
        vertex.baseHeight = input.baseHeight;
        result.push_back(vertex);
    }
    result.front().x = input.startX;
    result.front().z = input.startZ;
    result.front().floor = double(input.startFloor);
    result.back().x = input.endX;
    result.back().z = input.endZ;
    result.back().floor = double(input.endFloor);
    return result;
}

}  // namespace caves::path
