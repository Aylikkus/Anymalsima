#include "world/topology/sphere_octahedral.hpp"

#include <cmath>

namespace sphere_octahedral {
namespace {

// Preserve zero as +1. The fold must not turn an exact seam into a negative
// octant; the same convention is used by uvFromDirection.
double signNonZero(double value) { return value < 0 ? -1.0 : 1.0; }

SphereDirection normalized(double x, double y, double z) {
    const double length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 0)) return {};
    const double inverse = 1.0 / length;
    return {x * inverse, y * inverse, z * inverse};
}

}  // namespace

SphereDirection directionFromUv(double u, double v) {
    const double s = std::abs(u) + std::abs(v);
    const double h = 1.0 - s;
    if (h >= 0) {
        // Northern inner diamond: the atlas square maps directly.
        return normalized(u, h, v);
    }
    // Southern outer triangles: fold both coordinates from the original u,v.
    const double x = (1.0 - std::abs(v)) * signNonZero(u);
    const double z = (1.0 - std::abs(u)) * signNonZero(v);
    return normalized(x, h, z);
}

SphereDirection directionFromAtlas(double x, double z, int atlasSize) {
    if (atlasSize <= 0) return {};
    const double n = double(atlasSize);
    return directionFromUv(2.0 * x / n - 1.0, 2.0 * z / n - 1.0);
}

SphereDirection sunInAtlasFrame(const SphereDirection& sun, double atlasX,
                                double atlasZ, int atlasSize) {
    if (atlasSize <= 0) return {};
    const double eps = 0.5;
    const SphereDirection n = directionFromAtlas(atlasX, atlasZ, atlasSize);
    const auto dx = [&](double direction) {
        const SphereDirection a =
            directionFromAtlas(atlasX + direction * eps, atlasZ, atlasSize);
        const SphereDirection b =
            directionFromAtlas(atlasX - direction * eps, atlasZ, atlasSize);
        return SphereDirection{a.x - b.x, a.y - b.y, a.z - b.z};
    };
    const auto dz = [&](double direction) {
        const SphereDirection a =
            directionFromAtlas(atlasX, atlasZ + direction * eps, atlasSize);
        const SphereDirection b =
            directionFromAtlas(atlasX, atlasZ - direction * eps, atlasSize);
        return SphereDirection{a.x - b.x, a.y - b.y, a.z - b.z};
    };
    const auto dot = [](const SphereDirection& a, const SphereDirection& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };
    SphereDirection fx = dx(1);
    const double fxRadial = dot(fx, n);
    fx = normalized(fx.x - n.x * fxRadial, fx.y - n.y * fxRadial,
                    fx.z - n.z * fxRadial);
    SphereDirection fz = dz(1);
    const double fzRadial = dot(fz, n);
    const double fzFx = dot(fz, fx);
    fz = normalized(fz.x - n.x * fzRadial - fx.x * fzFx,
                    fz.y - n.y * fzRadial - fx.y * fzFx,
                    fz.z - n.z * fzRadial - fx.z * fzFx);
    return normalized(dot(sun, fx), dot(sun, n), dot(sun, fz));
}

AtlasUv uvFromDirection(const SphereDirection& direction) {
    const double l =
        std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z);
    if (!(l > 0)) return {};
    double u = direction.x / l;
    double v = direction.z / l;
    if (direction.y < 0) {
        // The fold uses the original u,v on the right-hand side.
        const double foldedU = (1.0 - std::abs(v)) * signNonZero(u);
        const double foldedV = (1.0 - std::abs(u)) * signNonZero(v);
        u = foldedU;
        v = foldedV;
    }
    return {u, v};
}

AtlasPoint atlasFromDirection(const SphereDirection& direction, int atlasSize) {
    if (atlasSize <= 0) return {};
    const AtlasUv uv = uvFromDirection(direction);
    const double half = double(atlasSize) * 0.5;
    // The canonical (u,v)=(1,1) South Pole representation maps to (N,N).
    return {(uv.u + 1.0) * half, (uv.v + 1.0) * half};
}

double nominalRadius(int atlasSize) {
    if (atlasSize <= 0) return 0;
    return double(atlasSize) / std::sqrt(4.0 * 3.14159265358979323846);
}

}  // namespace sphere_octahedral
