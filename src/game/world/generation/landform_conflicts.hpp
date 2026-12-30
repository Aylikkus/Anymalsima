#pragma once

#include <functional>

class World;

namespace landforms {
// One global placement rule: distinct terrain landforms never intersect.
//
// Every selected landform instance is represented by its real surface
// footprint (with seam-aware torus/sphere images and conservative bounds for
// noise-warped provinces). Instances are admitted in a fixed family priority
// order; a later instance that touches an admitted one is removed as a whole
// (all cluster members or all ravine memberships). Region-local relief is
// admitted between volcanoes and wetlands: a composition conflicting with an
// earlier landform is dropped from its region, and an accepted one blocks
// later landforms.
void enforceLandformExclusion(World& world,
                              const std::function<bool()>& shouldCancel = {});
}  // namespace landforms
