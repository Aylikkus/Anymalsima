#pragma once

#include <array>

#include "core/geometry.hpp"

namespace LavaSurface {
// Give a trickle a readable cross-section even when the solver transfers
// just one unit per tick. Coordinates are relative to the upper tile.
constexpr float Film = .10f;
template <class Emit>
void spill(int dx, int dz, float bottom, float top, Emit emit) {
    const Vec3 out{float(dx), 0, float(dz)};
    const Vec3 along{float(-dz), 0, float(dx)};
    const Vec3 start{float(dx > 0 || dz > 0), bottom, float(dz > 0 || dx < 0)};
    const auto end = start + along;
    const Vec3 up{0, top - bottom, 0};
    const auto lip = out * .18f;
    const auto a = start + lip, b = end + lip;
    emit(std::array{a, a + up, b + up, b}, out);
    emit(std::array{start + up, end + up, b + up, a + up}, Vec3{0, 1, 0});
    emit(std::array{start, start + up, a + up, a}, along * -1.f);
    emit(std::array{b, b + up, end + up, end}, along);
}
}  // namespace LavaSurface
