#pragma once

#include <functional>

#include "catalog.hpp"
#include "world/topology/surface_topology.hpp"

class World;

namespace features {
// A zero cell size scans individual sites. A positive size reduces each
// clipped cell to one candidate. All distances are in regions.
struct Spatial {
    int cell = 0;
    bool disc = false;
    bool members = true;
    bool fallback = false;
    std::optional<Predicate> excludeIf;
    std::optional<Predicate> removeWhen;
};

struct SiteTests {
    std::function<bool(size_t)> eligible;
    std::function<bool(size_t, SurfaceTurn)> excluded;
};

// An empty vector signals cancellation. A successful scan always returns
// one write bit per region, even if no site was selected.
std::vector<bool> selectSites(const World& world, const Rule& rule,
                              const SiteTests& tests,
                              const std::function<bool()>& cancelled);
}  // namespace features
